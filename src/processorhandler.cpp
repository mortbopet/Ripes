#include "processorhandler.h"

#include "processorregistry.h"
#include "processors/ripesvsrtlprocessor.h"
#include "ripessettings.h"
#include "statusmanager.h"

#include "assembler/assembler.h"
#include "assembler/program.h"
#include "io/iomanager.h"

#include "syscall/riscv_syscall.h"

#include <QMessageBox>
#include <QtConcurrent/QtConcurrent>

namespace Ripes {

ProcessorHandler::ProcessorHandler() {
  m_constructing = true;

  // Contruct the default processor
  // Processor ID
  if (RipesSettings::value(RIPES_SETTING_PROCESSOR_ID).isNull()) {
    m_currentID = ProcessorID::RV32_5S;
  } else {
    m_currentID =
        RipesSettings::value(RIPES_SETTING_PROCESSOR_ID).value<ProcessorID>();

    // Some sanity checking
    m_currentID = m_currentID >= ProcessorID::NUM_PROCESSORS
                      ? ProcessorID::RV32_5S
                      : m_currentID;
  }

  // Processor extensions
  QStringList extensions;
  if (RipesSettings::value(RIPES_SETTING_PROCESSOR_EXTENSIONS).isNull())
    extensions = ProcessorRegistry::getDescription(m_currentID)
                     .isaInfo()
                     .supportedExtensions;
  else
    extensions = RipesSettings::value(RIPES_SETTING_PROCESSOR_EXTENSIONS)
                     .value<QStringList>();

  _selectProcessor(
      m_currentID, extensions,
      ProcessorRegistry::getDescription(m_currentID).defaultRegisterVals);

  // The m_procStateChangeTimer limits maximum frequency of which the
  // procStateChangedNonRun is emitted.
  m_procStateChangeTimer.setSingleShot(true);
  m_procStateChangeTimer.setInterval(
      1000.0 / RipesSettings::value(RIPES_SETTING_UIUPDATEPS).toInt());
  connect(RipesSettings::getObserver(RIPES_SETTING_UIUPDATEPS),
          &SettingObserver::modified, this, [this] {
            m_procStateChangeTimer.setInterval(
                1000.0 /
                RipesSettings::value(RIPES_SETTING_UIUPDATEPS).toInt());
          });

  connect(&m_procStateChangeTimer, &QTimer::timeout, this, [this] {
    emit procStateChangedNonRun();
    m_enqueueStateChangeLock.lock();
    if (m_enqueueStateChangeSignal) {
      m_enqueueStateChangeSignal = false;
      m_procStateChangeTimer.start();
    }
    m_enqueueStateChangeLock.unlock();
  });

  // Connect the runwatcher finished signals
  connect(&m_runWatcher, &QFutureWatcher<void>::finished, this, [this] {
    emit runFinished();
    _triggerProcStateChangeTimer();
  });
  connect(&m_runWatcher, &QFutureWatcher<void>::finished, this,
          [] { ProcessorStatusManager::clearStatus(); });

  // Connect relevant settings changes to VSRTL
  connect(RipesSettings::getObserver(RIPES_SETTING_REWINDSTACKSIZE),
          &SettingObserver::modified, this, [this](const auto &size) {
            m_currentProcessor->setMaxReverseCycles(size.toUInt());
          });

  // Update VSRTL reverse stack size to reflect current settings
  m_currentProcessor->setMaxReverseCycles(
      RipesSettings::value(RIPES_SETTING_REWINDSTACKSIZE).toInt());

  connect(RipesSettings::getObserver(RIPES_SETTING_VCD_TRACE),
          &SettingObserver::modified, this, [this](const auto &enabled) {
            m_currentProcessor->vcdTrace(
                enabled.toBool(),
                RipesSettings::value(RIPES_SETTING_VCD_TRACE_FILE).toString());
          });

  connect(RipesSettings::getObserver(RIPES_SETTING_VCD_TRACE_FILE),
          &SettingObserver::modified, this, [this](const auto &file) {
            m_currentProcessor->vcdTrace(
                RipesSettings::value(RIPES_SETTING_VCD_TRACE).toBool(),
                file.toString());
          });

  // Reset VCD trace status.
  RipesSettings::getObserver(RIPES_SETTING_VCD_TRACE_FILE)->trigger();

  // Reset request handling
  connect(RipesSettings::getObserver(RIPES_GLOBALSIGNAL_REQRESET),
          &SettingObserver::modified, this, &ProcessorHandler::_reset);

  m_syscallManager = std::make_unique<RISCVSyscallManager>();
  m_constructing = false;
}

bool ProcessorHandler::isVSRTLProcessor() {
  return static_cast<bool>(
      dynamic_cast<const RipesVSRTLProcessor *>(getProcessor()));
}

void ProcessorHandler::_loadProgram(const std::shared_ptr<Program> &p) {
  // Stop any currently executing simulation
  stopRun();

  auto *textSection = p->getSection(TEXT_SECTION_NAME);
  if (!textSection)
    return;

  auto &mem = m_currentProcessor->getMemory();

  m_program = p;
  // Cache the resolved .text section so the per-cycle executable-address check
  // (finished()) does not have to look it up by name - which constructs a
  // temporary QString and linearly searches the section map - on every single
  // clock cycle. The pointer refers directly into m_program's (stable,
  // immutable) section map and stays valid for the lifetime of the program.
  m_textSection = textSection;
  // Memory initializations
  mem.clearInitializationMemories();
  for (const auto &seg : p->sections) {
    mem.addInitializationMemory(seg.second.address, seg.second.data.data(),
                                seg.second.data.length());
  }

  m_currentProcessor->setPCInitialValue(p->entryPoint);

  const auto textStart = textSection->address;
  const auto textEnd = textSection->address + textSection->data.length();

  // Update breakpoints to stay within the loaded program range
  std::vector<AInt> bpsToRemove;
  for (const auto &bp : m_breakpoints) {
    if ((bp < textStart) || (bp >= textEnd)) {
      bpsToRemove.push_back(bp);
    }
  }
  for (const auto &bp : bpsToRemove) {
    m_breakpoints.erase(bp);
  }

  RipesSettings::getObserver(RIPES_GLOBALSIGNAL_REQRESET)->trigger();
  emit programChanged();
}

void ProcessorHandler::_writeMem(AInt address, VInt value, int size) {
  m_currentProcessor->getMemory().writeMem(address, value, size);
}

vsrtl::core::AddressSpaceMM &ProcessorHandler::_getMemory() {
  return m_currentProcessor->getMemory();
}

void ProcessorHandler::_triggerProcStateChangeTimer() {
  m_enqueueStateChangeLock.lock();
  if (!m_procStateChangeTimer.isActive()) {
    m_enqueueStateChangeSignal = false;
    m_procStateChangeTimer.start();
  } else {
    m_enqueueStateChangeSignal = true;
  }
  m_enqueueStateChangeLock.unlock();
}

class ProcessorClocker : public QRunnable {
public:
  explicit ProcessorClocker(std::mutex &clockLock) : clockLock(clockLock) {}
  void run() override {
    std::unique_lock l(clockLock);
    ProcessorHandler::getProcessorNonConst()->clock();
    ProcessorHandler::checkProcessorFinished();
    if (ProcessorHandler::checkBreakpoint()) {
      ProcessorHandler::stopRun();
    }
  }

private:
  std::mutex &clockLock;
};

void ProcessorHandler::_clock() {
  // Attempt to grab the clock lock - if not possible to acquire, this means
  // that there already is an ongoing clock event. This _clock event will
  // therefore be ignored.
  if (m_clockLock.try_lock()) {
    QThreadPool::globalInstance()->start(new ProcessorClocker(m_clockLock));
    m_clockLock.unlock();
  }
}

void ProcessorHandler::_run() {
  ProcessorStatusManager::setStatusTimed("Running...");
  emit runStarted();
  m_maxCyclesExceeded = false;

  // Start running through the VSRTL Widget interface
  m_runWatcher.setFuture(QtConcurrent::run([this] {
    auto *vsrtl_proc =
        dynamic_cast<vsrtl::SimDesign *>(m_currentProcessor.get());

    if (vsrtl_proc) {
      vsrtl_proc->setEnableSignals(false);
    }

    // Mark that we are running before the loop, so the per-cycle clocked-signal
    // handler (_relayClockedNonRun) can cheaply skip cross-thread GUI posts.
    m_running.store(true, std::memory_order_relaxed);

    while (!(_checkBreakpoint() || m_currentProcessor->finished() ||
             m_stopRunningFlag)) {
      if (m_maxCycles != 0 &&
          uint64_t(m_currentProcessor->getCycleCount()) >= m_maxCycles) {
        m_maxCyclesExceeded = true;
        break;
      }
      // The loop condition has already established that the processor is not
      // finished, so clock without a redundant finished() re-check.
      m_currentProcessor->clockUnguarded();
    }

    m_running.store(false, std::memory_order_relaxed);

    if (vsrtl_proc) {
      vsrtl_proc->setEnableSignals(true);
    }
    emit runFinished();
  }));
}

void ProcessorHandler::_relayClockedNonRun() {
  // Invoked (via Gallant) on every processor clock, potentially from the run
  // worker thread. During a Run we must not post a per-cycle event to the GUI
  // thread - that posting dominates run time, and GUI refresh during a run is
  // driven separately by a periodic timer. Check the running flag in-thread and
  // return cheaply before doing any cross-thread work.
  if (m_running.load(std::memory_order_relaxed))
    return;

  // Not running (e.g. single-stepping), which may still occur on a thread-pool
  // thread; hop to this object's thread safely before touching GUI state.
  QMetaObject::invokeMethod(
      this,
      [this] {
        emit processorClockedNonRun();
        _triggerProcStateChangeTimer();
      },
      Qt::AutoConnection);
}

void ProcessorHandler::_setBreakpoint(const AInt address, bool enabled) {
  if (enabled && _isExecutableAddress(address)) {
    m_breakpoints.insert(address);
  } else {
    m_breakpoints.erase(address);
  }
}

void ProcessorHandler::_loadProcessorToWidget(vsrtl::VSRTLWidget *widget,
                                              bool doPlaceAndRoute) {
  m_vsrtlWidget = widget;

  // Currently, only VSRTL processors can be visualized
  if (auto *vsrtlProcessor =
          dynamic_cast<RipesVSRTLProcessor *>(m_currentProcessor.get())) {
    widget->setDesign(vsrtlProcessor, doPlaceAndRoute);
  }
}

bool ProcessorHandler::_hasBreakpoint(const AInt address) const {
  return m_breakpoints.contains(address);
}

bool ProcessorHandler::_checkBreakpoint() {
  if (m_breakpoints.empty())
    return false;

  for (const auto &stage : m_currentProcessor->breakpointTriggeringStages()) {
    const auto it =
        m_breakpoints.find(m_currentProcessor->getPcForStage(stage));
    if (it != m_breakpoints.end()) {
      return true;
    }
  }
  return false;
}

void ProcessorHandler::_toggleBreakpoint(const AInt address) {
  _setBreakpoint(address, !hasBreakpoint(address));
}

void ProcessorHandler::_clearBreakpoints() { m_breakpoints.clear(); }

void ProcessorHandler::createAssemblerForCurrentISA() {
  m_currentAssembler =
      Assembler::constructAssemblerDynamic(m_currentProcessor->implementsISA());
}

void ProcessorHandler::_reset() {
  if (m_constructing) {
    return;
  }

  SystemIO::abortSyscall();
  getProcessorNonConst()->resetProcessor();
  m_syscallManager->reset();

  // Rewrite register initializations
  for (const auto &regFileInit : m_currentRegInits) {
    for (const auto &kv : regFileInit.second) {
      _setRegisterValue(regFileInit.first, kv.first, kv.second);
    }
  }

  // Reset IO devices.
  IOManager::get().reset();

  // Forcing memory values doesn't necessarily mean that the processor will
  // notify that its state changed. Manually trigger a state change signal, to
  // ensure this.
  emit procStateChangedNonRun();
}

void ProcessorHandler::_selectProcessor(const ProcessorID &id,
                                        const QStringList &extensions,
                                        const RegisterInitialization &setup) {
  m_currentID = id;
  m_currentRegInits = setup;
  RipesSettings::setValue(RIPES_SETTING_PROCESSOR_ID, id);
  RipesSettings::setValue(RIPES_SETTING_PROCESSOR_EXTENSIONS, extensions);

  // Keep current program if the ISA between the two processors are identical
  const bool keepProgram =
      m_currentProcessor &&
      (m_currentProcessor->implementsISA()->eq(
          ProcessorRegistry::getDescription(id).isaInfo().isa.get(),
          extensions));

  // Processor initializations
  m_currentProcessor =
      ProcessorRegistry::constructProcessor(m_currentID, extensions);
  m_currentProcessor->isExecutableAddress = [this](AInt address) {
    return _isExecutableAddress(address);
  };

  // Syscall handling initialization
  m_currentProcessor->trapHandler = [this] { syscallTrap(); };

  m_currentProcessor->postConstruct();
  createAssemblerForCurrentISA();

  if (keepProgram && m_program) {
    loadProgram(m_program);
  } else {
    m_program = nullptr;
    m_textSection = nullptr;
    emit programChanged();
  }

  // Connect wrappers for making processor signal emissions thread safe.
  m_signalWrappers.clear();
  // The per-cycle "clocked" signal is handled specially: it is connected
  // directly (Gallant) to a handler that gates on the running flag in-thread,
  // so that during a Run we do not post an event to the GUI thread on every
  // single cycle (which otherwise dominates run time). See _relayClockedNonRun.
  m_currentProcessor->processorWasClocked.Connect(
      this, &ProcessorHandler::_relayClockedNonRun);
  // Connect ProcessorHandler::processorClocked since things connected to this
  // signal _must_ be updated _for each_ processor cycle, in order. Which would
  // not be possible through processorClockedNonRun, which might be cross-thread
  // and out of order.
  m_currentProcessor->processorWasClocked.Connect(
      this, &ProcessorHandler::processorClocked);

  m_signalWrappers.push_back(std::unique_ptr<vsrtl::GallantSignalWrapperBase>(
      new vsrtl::GallantSignalWrapper(
          this,
          [this] {
            emit processorReset();
            _triggerProcStateChangeTimer();
          },
          m_currentProcessor->processorWasReset)));

  m_signalWrappers.push_back(std::unique_ptr<vsrtl::GallantSignalWrapperBase>(
      new vsrtl::GallantSignalWrapper(
          this,
          [this] {
            emit processorReversed();
            _triggerProcStateChangeTimer();
          },
          m_currentProcessor->processorWasReversed)));

  emit processorChanged();

  // Finally, reset the processor
  RipesSettings::getObserver(RIPES_GLOBALSIGNAL_REQRESET)->trigger();
}

int ProcessorHandler::_getCurrentProgramSize() const {
  if (m_program) {
    const auto *textSection = m_program->getSection(TEXT_SECTION_NAME);
    if (textSection)
      return textSection->data.length();
  }

  return 0;
}

AInt ProcessorHandler::_getTextStart() const {
  if (m_program) {
    const auto *textSection = m_program->getSection(TEXT_SECTION_NAME);
    if (textSection)
      return textSection->address;
  }

  return 0;
}

QString ProcessorHandler::_disassembleInstr(const AInt addr) const {
  if (m_program) {
    const unsigned instrBytes = _currentISA()->instrBytes();
    auto disRes = m_currentAssembler->disassemble(
        m_currentProcessor->getMemory().readMem(addr, instrBytes),
        m_program->symbols, addr);
    return disRes.repr;
  }
  return QString();
}

void ProcessorHandler::syscallTrap() {
  auto futureWatcher = QFutureWatcher<bool>();
  futureWatcher.setFuture(QtConcurrent::run([this] {
    if (auto reg = _currentISA()->syscallReg(); reg.has_value()) {
      const unsigned int function =
          m_currentProcessor->getRegister(reg->file->regFileName(), reg->index);
      return m_syscallManager->execute(function);
    }
    return false;
  }));

  futureWatcher.waitForFinished();
  if (!futureWatcher.result()) {
    // Syscall handling failed, stop running processor
    setStopRunFlag();
  }
}

bool ProcessorHandler::_isRunning() { return !m_runWatcher.isFinished(); }

void ProcessorHandler::_checkProcessorFinished() {
  if (m_currentProcessor->finished())
    emit exit();
}

void ProcessorHandler::setStopRunFlag() {
  emit stopping();
  if (m_runWatcher.isRunning()) {
    m_stopRunningFlag = true;
    // We might be currently trapping for user I/O. Signal to abort the trap, in
    // this avoiding a deadlock.
    SystemIO::abortSyscall();
  }
}

void ProcessorHandler::_stopRun() {
  setStopRunFlag();
  m_runWatcher.waitForFinished();
  m_stopRunningFlag = false;
}

bool ProcessorHandler::_isExecutableAddress(AInt address) const {
  if (m_textSection) {
    const auto textStart = m_textSection->address;
    const auto textEnd = m_textSection->address + m_textSection->data.length();
    return textStart <= address && address < textEnd;
  }
  return false;
}

void ProcessorHandler::_setRegisterValue(const std::string_view &rfid,
                                         const unsigned idx, VInt value) {
  m_currentProcessor->setRegister(rfid, idx, value);
}

VInt ProcessorHandler::_getRegisterValue(const std::string_view &rfid,
                                         const unsigned idx) const {
  return m_currentProcessor->getRegister(rfid, idx);
}
} // namespace Ripes
