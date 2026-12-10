#pragma once

#include <QMap>
#include <QTextStream>

#include "cachesim/cachesim.h"
#include "pipelinediagrammodel.h"
#include "processorhandler.h"
#include "radix.h"

#include <limits>
#include <memory>
#include <vector>

namespace Ripes {

/// A class for
class Telemetry {
public:
  Telemetry() = default;
  virtual ~Telemetry() = default;

  // Returns a QVariant representing representing this telemtry. If 'json' is
  // set, indicates that the output is intended for JSON export.
  virtual QVariant report(bool /*json*/) = 0;

  // Returns the name of this telemetry.
  virtual QString key() const = 0;

  // Returns a pretty version of the primary key.
  virtual QString prettyKey() const { return key(); }

  // Returns the description of this telemetry.
  virtual QString description() const = 0;

  virtual void enable() { m_enabled = true; }
  virtual void disable() { m_enabled = false; }
  bool isEnabled() const { return m_enabled; }

private:
  bool m_enabled = false;
};

class CPITelemetry : public Telemetry {
  QString key() const override { return "cpi"; }
  QString prettyKey() const override { return "CPI"; }
  QString description() const override {
    return "cycles per instruction (CPI)";
  }

  QVariant report(bool /*json*/) override {
    const auto cycleCount = ProcessorHandler::getProcessor()->getCycleCount();
    const auto instrsRetired =
        ProcessorHandler::getProcessor()->getInstructionsRetired();
    const double cpi =
        static_cast<double>(cycleCount) / static_cast<double>(instrsRetired);
    return cpi;
  }
};

class IPCTelemetry : public Telemetry {
  QString key() const override { return "ipc"; }
  QString prettyKey() const override { return "IPC"; }
  QString description() const override {
    return "instructions per cycle (IPC)";
  }
  QVariant report(bool /*json*/) override {
    const auto cycleCount = ProcessorHandler::getProcessor()->getCycleCount();
    const auto instrsRetired =
        ProcessorHandler::getProcessor()->getInstructionsRetired();
    const double cpi =
        static_cast<double>(cycleCount) / static_cast<double>(instrsRetired);
    const double ipc = 1 / cpi;
    return ipc;
  }
};

class CyclesTelemetry : public Telemetry {
  QString key() const override { return "cycles"; }
  QString description() const override { return "cycles"; }
  QVariant report(bool /*json*/) override {
    return ProcessorHandler::getProcessor()->getCycleCount();
  }
};

class InstrsRetiredTelemetry : public Telemetry {
  QString key() const override { return "iret"; }
  QString prettyKey() const override { return "# instructions retired"; }
  QString description() const override { return "instructions retired"; }
  QVariant report(bool /*json*/) override {
    return ProcessorHandler::getProcessor()->getInstructionsRetired();
  }
};

class PipelineTelemetry : public Telemetry {
public:
  PipelineTelemetry() = default;
  void enable() override {
    // The PipelineDiagramModel will automatically, upon construction, connect
    // to the ProcessorHandler and record information during execution.
    m_pipelineDiagramModel = std::make_shared<PipelineDiagramModel>();
    Telemetry::enable();
  }

  QString key() const override { return "pipeline"; }
  QString description() const override { return "pipeline state"; }
  QVariant report(bool /*json*/) override {
    // Simply grab the current state of the pipeline diagram model and print it.
    return m_pipelineDiagramModel->toString();
  }

private:
  std::shared_ptr<PipelineDiagramModel> m_pipelineDiagramModel;
};

class RegisterTelemetry : public Telemetry {
public:
  QString key() const override { return "regs"; }
  QString prettyKey() const override { return "registers"; }
  QString description() const override { return "register values"; }
  QVariant report(bool json) override {
    QVariantMap registerMap;
    auto isa = ProcessorHandler::currentISA();

    if (json) {
      for (const auto &regFile : isa->regInfos()) {
        for (unsigned i = 0; i < regFile->regCnt(); i++) {
          registerMap[regFile->regName(i)] = QVariant::fromValue(
              ProcessorHandler::getRegisterValue(regFile->regFileName(), i));
        }
      }
      return registerMap;
    }
    QString outStr;
    QTextStream out(&outStr);
    for (const auto &regFile : isa->regInfos()) {
      for (unsigned i = 0; i < regFile->regCnt(); i++) {
        auto v = ProcessorHandler::getRegisterValue(regFile->regFileName(), i);
        out << regFile->regName(i) << ":\t"
            << encodeRadixValue(v, Radix::Signed, isa->bytes()) << "\t";
        out << "(" << encodeRadixValue(v, Radix::Hex, isa->bytes()) << ")\n";
      }
    }
    return outStr;
  }
};

/// Read requested memory without changing the simulated memory or caches.
class MemoryTelemetry : public Telemetry {
public:
  void addDump(const QString &name, unsigned words) {
    m_dumps.emplace_back(name, words);
  }
  QString key() const override { return "mem"; }
  QString description() const override { return "memory at requested symbols"; }
  QVariant report(bool /*json*/) override {
    QMap<QString, AInt> symbols;
    if (const auto program = ProcessorHandler::getProgram())
      for (const auto &[address, symbol] : program->symbols)
        symbols[symbol.v] = address;
    QVariantMap result;
    for (const auto &[name, words] : m_dumps) {
      const auto maxAddress = ProcessorHandler::currentISA()->bytes() == 4
                                  ? uint64_t{0xffffffff}
                                  : std::numeric_limits<uint64_t>::max();
      if (!symbols.contains(name) ||
          symbols[name] > maxAddress - (uint64_t{words} * 4 - 1)) {
        result[name] = QVariant();
        continue;
      }
      QVariantList values;
      for (unsigned i = 0; i < words; ++i)
        values.append(
            QString::number(ProcessorHandler::getMemory().readMemConst(
                symbols[name] + uint64_t{i} * 4, 4)));
      result[name] = values;
    }
    return result;
  }

private:
  std::vector<std::pair<QString, unsigned>> m_dumps;
};

class ExecutionTimeTelemetry : public Telemetry {
public:
  QString key() const override { return "exectime"; }
  QString prettyKey() const override { return "execution time (ms)"; }
  QString description() const override {
    return "wall-clock model execution time (ms)";
  }
  QVariant report(bool /*json*/) override {
    return QVariant::fromValue(m_elapsedMs);
  }
  void setElapsedMs(qint64 ms) { m_elapsedMs = ms; }

private:
  qint64 m_elapsedMs = 0;
};

class CacheTelemetry : public Telemetry {
public:
  QString key() const override { return "cache"; }
  QString prettyKey() const override { return "cache statistics"; }
  QString description() const override {
    return "L1 instruction/data cache statistics";
  }

  // Attach the instruction- and data-cache simulators whose statistics should
  // be reported. Ownership stays with the caller (the CLIRunner).
  void setCaches(std::shared_ptr<CacheSim> icache,
                 std::shared_ptr<CacheSim> dcache) {
    m_icache = std::move(icache);
    m_dcache = std::move(dcache);
  }

  QVariant report(bool /*json*/) override {
    QVariantMap m;
    const auto add = [&m](const QString &prefix, CacheSim *c) {
      const auto hits = c->getHits();
      const auto misses = c->getMisses();
      const auto total = hits + misses;
      m[prefix + " accesses"] = total;
      m[prefix + " hits"] = hits;
      m[prefix + " misses"] = misses;
      m[prefix + " writebacks"] = c->getWritebacks();
      m[prefix + " hit rate"] =
          total == 0 ? 0.0 : static_cast<double>(hits) / total;
    };
    if (m_icache)
      add("L1i", m_icache.get());
    if (m_dcache)
      add("L1d", m_dcache.get());
    return m;
  }

private:
  std::shared_ptr<CacheSim> m_icache;
  std::shared_ptr<CacheSim> m_dcache;
};

class RunInfoTelemetry : public Telemetry {
public:
  RunInfoTelemetry(QCommandLineParser *parser) {
    // Store a handle to the parser so we can look up the input file name upon
    // reporting.
    m_parser = parser;
  }
  QString key() const override { return "runinfo"; }
  QString description() const override {
    return "simulation information (processor "
           "configuration, input file, ...)";
  }
  QVariant report(bool /*json*/) override {
    QVariantMap m;
    m["processor"] = enumToString<ProcessorID>(ProcessorHandler::getID());
    m["ISA extensions"] = ProcessorHandler::currentISA()->enabledExtensions();
    m["source file"] = m_parser->value("src");
    return m;
  }

private:
  QCommandLineParser *m_parser = nullptr;
};

} // namespace Ripes
