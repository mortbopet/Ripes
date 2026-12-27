#include "cachesim.h"
#include "binutils.h"
#include "ripessettings.h"

#include "processorhandler.h"

#include <QApplication>
#include <QThread>
#include <random>
#include <stdexcept>
#include <utility>

namespace Ripes {

void CacheInterface::reset() {
  if (m_nextLevelCache) {
    static_cast<CacheInterface *>(m_nextLevelCache.get())->reset();
  }
}

void CacheInterface::reverse() {
  if (m_nextLevelCache) {
    static_cast<CacheInterface *>(m_nextLevelCache.get())->reverse();
  }
}

CacheSim::CacheSim(QObject *parent) : CacheInterface(parent) {
  m_byteOffset = log2Ceil(ProcessorHandler::currentISA()->bytes());
  m_wordBits = ProcessorHandler::currentISA()->bits();

  // Cache the max-traces setting and keep it up to date via its observer,
  // rather than reading the QSettings-backed value on every cache access.
  m_maxTraces = static_cast<size_t>(
      RipesSettings::value(RIPES_SETTING_CACHE_MAXTRACES).toInt());
  connect(RipesSettings::getObserver(RIPES_SETTING_CACHE_MAXTRACES),
          &SettingObserver::modified, this, [this](const QVariant &v) {
            m_maxTraces = static_cast<size_t>(v.toInt());
          });

  connect(ProcessorHandler::get(), &ProcessorHandler::runFinished, this,
          [this] {
            // Given that we are not updating the graphical state of the cache
            // simulator whilst the processor is running, once running is
            // finished, the entirety of the cache view should be reloaded in
            // the graphical view.
            emit hitrateChanged();
            emit cacheInvalidated();
          });

  // A write is committed to memory at the clock edge following the cycle in
  // which the cache access was registered. Once the processor has advanced
  // past that cycle, refresh the written way so that the graphical view shows
  // the stored value.
  connect(ProcessorHandler::get(), &ProcessorHandler::processorClockedNonRun,
          this, [this] { refreshCommittedWrites(); });

  updateConfiguration();
}

void CacheSim::updateCacheLineReplFields(CacheLine &line,
                                         unsigned wayIdx) const {
  if (getReplacementPolicy() == ReplPolicy::LRU) {
    // Find previous LRU value for the updated index
    const unsigned preLRU = line[wayIdx].lru;

    // All indicies which are currently more recent than preLRU shall be
    // incremented
    for (auto &set : line) {
      if (set.second.valid && set.second.lru < preLRU) {
        set.second.lru++;
      }
    }

    // Upgrade @p lruIdx to the most recently used
    line[wayIdx].lru = 0;
  }
}

void CacheSim::revertCacheLineReplFields(CacheLine &line,
                                         const CacheWay &oldWay,
                                         unsigned wayIdx) const {
  if (getReplacementPolicy() == ReplPolicy::LRU) {
    // All indicies which are currently less than or equal to the old LRU shall
    // be decremented
    for (auto &set : line) {
      if (set.second.valid && set.second.lru <= oldWay.lru) {
        set.second.lru--;
      }
    }

    // Revert the oldWay LRU
    line[wayIdx].lru = oldWay.lru;
  }
}

CacheSim::CacheSize CacheSim::getCacheSize() const {
  CacheSize size;

  const int entries = getLines() * getWays();

  // Valid bits
  unsigned componentBits = entries; // 1 bit per entry
  size.components.push_back("Valid bits: " + QString::number(componentBits));
  size.bits += componentBits;

  if (m_wrPolicy == WritePolicy::WriteBack) {
    // Dirty bits
    componentBits = entries; // 1 bit per entry
    size.components.push_back("Dirty bits: " + QString::number(componentBits));
    size.bits += componentBits;
  }

  if (m_replPolicy == ReplPolicy::LRU) {
    // LRU bits
    componentBits = vsrtl::ceillog2(getWays()) * entries;
    size.components.push_back("LRU bits: " + QString::number(componentBits));
    size.bits += componentBits;
  }

  // Tag bits
  componentBits = vsrtl::bitcount(m_tagMask) * entries;
  size.components.push_back("Tag bits: " + QString::number(componentBits));
  size.bits += componentBits;

  // Data bits
  componentBits = m_wordBits * entries * getBlocks();
  size.components.push_back("Data bits: " + QString::number(componentBits));
  size.bits += componentBits;

  return size;
}

std::pair<unsigned, CacheSim::CacheWay *>
CacheSim::locateEvictionWay(const CacheTransaction &transaction) {
  auto &cacheLine = m_cacheLines[transaction.index.line];

  std::pair<unsigned, CacheSim::CacheWay *> ew;
  ew.first = s_invalidIndex;
  ew.second = nullptr;

  // Locate a new way based on replacement policy.
  if (m_replPolicy == ReplPolicy::Random) {
    // Lazily initialize all ways in the cacheline before starting to iterate.
    for (int i = 0; i < getWays(); ++i)
      cacheLine[i];

    // If there is an invalid cache line, select that.
    auto it =
        std::find_if(cacheLine.begin(), cacheLine.end(),
                     [this](const auto &way) { return !way.second.valid; });
    if (it != cacheLine.end()) {
      ew.first = it->first;
      ew.second = &it->second;
    }
    if (ew.second == nullptr) {
      // Else, Select a Random way.
      ew.first = std::rand() % getWays();
      ew.second = &cacheLine[ew.first];
    }
  } else if (m_replPolicy == ReplPolicy::LRU) {
    if (getWays() == 1) {
      // Nothing to do if we are in LRU and only have 1 set.
      ew.first = 0;
      ew.second = &cacheLine[ew.first];
    } else {
      // Lazily initialize all ways in the cacheline before starting to iterate.
      for (int i = 0; i < getWays(); ++i)
        cacheLine[i];

      // If there is an invalid cache line, select that.
      auto it =
          std::find_if(cacheLine.begin(), cacheLine.end(),
                       [this](const auto &way) { return !way.second.valid; });
      if (it != cacheLine.end()) {
        ew.first = it->first;
        ew.second = &it->second;
      }
      if (ew.second == nullptr) {
        // Else, Find LRU way.
        for (auto &way : cacheLine) {
          if (static_cast<long>(way.second.lru) == getWays() - 1) {
            ew.first = way.first;
            ew.second = &way.second;
            break;
          }
        }
      }
    }
  }

  Q_ASSERT(ew.first != s_invalidIndex && "Unable to locate way for eviction");
  Q_ASSERT(ew.second != nullptr && "Unable to locate way for eviction");
  return ew;
}

CacheSim::CacheWay CacheSim::evictAndUpdate(CacheTransaction &transaction) {
  const auto [wayIdx, wayPtr] = locateEvictionWay(transaction);
  if (wayPtr == nullptr)
    throw std::runtime_error("Unable to locate way for eviction");

  CacheWay eviction;

  if (!wayPtr->valid) {
    // Record that this was an invalid->valid transition
    transaction.transToValid = true;
  } else {
    // Store the old way info in our eviction trace, in case of rollbacks
    eviction = *wayPtr;

    if (eviction.dirty) {
      // The eviction will result in a writeback
      transaction.isWriteback = true;
    }
  }

  // Invalidate the target way
  *wayPtr = CacheWay();

  // Set required values in way, reflecting the newly loaded address
  wayPtr->valid = true;
  wayPtr->dirty = false;
  wayPtr->tag = getTag(transaction.address);
  transaction.tagChanged = true;
  transaction.index.way = wayIdx;

  return eviction;
}

unsigned CacheSim::getHits() const {
  if (m_accessTrace.empty()) {
    return 0;
  }
  auto &trace = m_accessTrace.rbegin()->second;
  return trace.hits;
}

unsigned CacheSim::getMisses() const {
  if (m_accessTrace.empty()) {
    return 0;
  }
  auto &trace = m_accessTrace.rbegin()->second;
  return trace.misses;
}

unsigned CacheSim::getWritebacks() const {
  if (m_accessTrace.empty()) {
    return 0;
  }
  auto &trace = m_accessTrace.rbegin()->second;
  return trace.writebacks;
}

double CacheSim::getHitRate() const {
  if (m_accessTrace.empty()) {
    return 0;
  }
  auto &trace = m_accessTrace.rbegin()->second;
  return static_cast<double>(trace.hits) / (trace.hits + trace.misses);
}

void CacheSim::analyzeCacheAccess(CacheTransaction &transaction) const {
  transaction.index.line = getLineIdx(transaction.address);
  transaction.index.block = getBlockIdx(transaction.address);

  transaction.isHit = false;
  if (m_cacheLines.contains(transaction.index.line)) {
    for (const auto &way : m_cacheLines.at(transaction.index.line)) {
      if ((way.second.tag == getTag(transaction.address)) && way.second.valid) {
        transaction.index.way = way.first;
        transaction.isHit = true;
        break;
      }
    }
  }
}

void CacheSim::pushAccessTrace(const CacheTransaction &transaction) {
  // Access traces are pushed in sorted order into the access trace map; indexed
  // by a key corresponding to the cycle of the access.
  const unsigned currentCycle =
      ProcessorHandler::getProcessor()->getCycleCount();

  const CacheAccessTrace &mostRecentTrace =
      m_accessTrace.empty() ? CacheAccessTrace()
                            : m_accessTrace.rbegin()->second;

  m_accessTrace[currentCycle] = CacheAccessTrace(mostRecentTrace, transaction);

  // Prevent continuously growing memory usage during long simulations by
  // limiting access trace size. Uses the cached limit from settings
  // (m_maxTraces) to avoid a per-access QSettings read.
  const size_t maxTraces = m_maxTraces;

  // Only cleanup every 100 insertions to reduce performance impact
  if (++m_cleanupCounter >= 100 && m_accessTrace.size() > maxTraces) {
    m_cleanupCounter = 0;

    // More efficient cleanup: remove older half when limit is exceeded
    const size_t targetSize = maxTraces / 2;
    auto it = m_accessTrace.begin();
    std::advance(it, m_accessTrace.size() - targetSize);
    m_accessTrace.erase(m_accessTrace.begin(), it);
  }

  if (!ProcessorHandler::isRunning()) {
    emit hitrateChanged();
  }
}

void CacheSim::popAccessTrace() {
  Q_ASSERT(!m_accessTrace.empty());
  // The access trace should have an entry
  m_accessTrace.erase(m_accessTrace.rbegin()->first);
  emit hitrateChanged();
}

void CacheSim::access(AInt address, unsigned bytes, MemoryAccess::Type type) {
  access(address, type);

  // An unaligned access may span two cache lines. In that case, the line
  // holding the last byte of the access is accessed as well.
  if (bytes > 1) {
    const AInt lastByte = address + bytes - 1;
    const unsigned lineOffsetBits = m_byteOffset + getBlockBits();
    if ((address >> lineOffsetBits) != (lastByte >> lineOffsetBits)) {
      access(lastByte, type);
    }
  }
}

void CacheSim::access(AInt address, MemoryAccess::Type type) {
  address = address & ~0b11; // Accesses are tracked at word granularity
  CacheTrace trace;
  CacheWay oldWay;
  CacheTransaction transaction;
  transaction.address = address;
  transaction.type = type;

  analyzeCacheAccess(transaction);

  if (!transaction.isHit) {
    if (type == MemoryAccess::Read ||
        (type == MemoryAccess::Write &&
         getWriteAllocPolicy() == WriteAllocPolicy::WriteAllocate)) {
      oldWay = evictAndUpdate(transaction);
    }
  } else {
    oldWay = m_cacheLines[transaction.index.line][transaction.index.way];
  }

  // === Update dirty and LRU bits ===

  // Initially, we need a check for the case of "write + miss + noWriteAlloc".
  // In this case, we should not update replacement/dirty fields. In all other
  // cases, this is a valid action.
  const bool writeMissNoAlloc =
      !transaction.isHit && type == MemoryAccess::Write &&
      getWriteAllocPolicy() == WriteAllocPolicy::NoWriteAllocate;

  if (!writeMissNoAlloc) {
    // Lazily ensure that the located way has been initialized
    m_cacheLines[transaction.index.line][transaction.index.way];

    if (type == MemoryAccess::Write &&
        getWritePolicy() == WritePolicy::WriteBack) {
      CacheWay &way =
          m_cacheLines[transaction.index.line][transaction.index.way];
      way.dirty = true;
      way.dirtyBlocks.insert(transaction.index.block);
    }

    updateCacheLineReplFields(m_cacheLines[transaction.index.line],
                              transaction.index.way);
  } else {
    // In case of a write miss with no write allocate, the value is always
    // written through to memory (a writeback)
    transaction.isWriteback = true;
  }

  // If our WritePolicy is WriteThrough and this access is a write, the
  // transaction will always result in a WriteBack
  if (type == MemoryAccess::Write &&
      getWritePolicy() == WritePolicy::WriteThrough) {
    transaction.isWriteback = true;
  }

  // ===========================

  // At this point, no further changes shall be made to the transaction.
  // We record the transaction as well as a possible eviction
  trace.oldWay = oldWay;
  trace.transaction = transaction;
  trace.cycle = ProcessorHandler::getProcessor()->getCycleCount();
  pushTrace(trace);
  pushAccessTrace(transaction);

  // === Some sanity checking ===
  // It should never be possible that a read returns an invalid way index
  if (type == MemoryAccess::Read) {
    transaction.index.assertValid();
  }

  // It should never be possible that a write returns an invalid way index if we
  // write-allocate
  if (type == MemoryAccess::Write &&
      getWriteAllocPolicy() == WriteAllocPolicy::WriteAllocate) {
    transaction.index.assertValid();
  }

  // ===========================
  if (writeMissNoAlloc) {
    // There are no graphical changes to perform since nothing is pulled into
    // the cache upon a missed write without write allocation
    return;
  }

  if (!ProcessorHandler::isRunning()) {
    // A write from an earlier cycle has been committed to memory by now. It
    // must be refreshed before it is replaced by a write of this cycle (e.g.
    // two stores in consecutive cycles), since processorClockedNonRun is only
    // handled after the accesses of this cycle.
    refreshCommittedWrites();
    if (type == MemoryAccess::Write) {
      const long long cycle = ProcessorHandler::getProcessor()->getCycleCount();
      if (cycle != m_pendingWriteCycle) {
        m_pendingWrites.clear();
        m_pendingWriteCycle = cycle;
      }
      m_pendingWrites.push_back(transaction);
    }
    emit dataChanged(transaction);
  }
}

void CacheSim::refreshCommittedWrites() {
  if (m_pendingWriteCycle < 0)
    return;
  if (ProcessorHandler::getProcessor()->getCycleCount() <= m_pendingWriteCycle)
    return;
  m_pendingWriteCycle = -1;
  for (const auto &write : m_pendingWrites) {
    emit wayInvalidated(write.index.line, write.index.way);
  }
  m_pendingWrites.clear();
}

void CacheSim::undo() {
  if (m_traceStack.empty())
    return;

  const auto trace = popTrace();
  // The access trace holds a single entry per cycle. Only remove it once the
  // last access of that cycle has been undone.
  const bool moreAccessesInCycle =
      !m_traceStack.empty() && m_traceStack.front().cycle == trace.cycle;
  if (!moreAccessesInCycle) {
    popAccessTrace();
  }

  const auto &oldWay = trace.oldWay;
  const unsigned &lineIdx = trace.transaction.index.line;
  const unsigned &wayIdx = trace.transaction.index.way;
  auto &line = m_cacheLines.at(lineIdx);
  auto &way = line.at(wayIdx);

  // Case 1: A cache way was transitioned to valid. In this case, we simply
  // invalidate the cache way
  if (trace.transaction.transToValid) {
    // Invalidate the way
    Q_ASSERT(m_cacheLines.at(lineIdx).contains(wayIdx));
    way = CacheWay();
  }
  // Case 2: A miss occurred on a valid entry. In this case, we have to restore
  // the old way, which was evicted
  // - Restore the old entry which was evicted
  else if (!trace.transaction.isHit) {
    way = oldWay;
  }
  // Case 3: Else, it was a cache hit; Revert replacement fields and dirty
  // blocks
  way.dirtyBlocks = oldWay.dirtyBlocks;
  revertCacheLineReplFields(line, oldWay, wayIdx);

  // Notify that changes to the way has been performed
  emit wayInvalidated(lineIdx, wayIdx);

  // Finally, re-emit the transaction which occurred in the previous cache
  // access to update the cache highlighting state
  if (!m_traceStack.empty()) {
    emit dataChanged(m_traceStack.begin()->transaction);
  } else {
    emit dataChanged(CacheTransaction());
  }
}

CacheSim::CacheTrace CacheSim::popTrace() {
  Q_ASSERT(!m_traceStack.empty());
  auto val = m_traceStack.front();
  m_traceStack.pop_front();
  return val;
}

void CacheSim::pushTrace(const CacheTrace &trace) {
  m_traceStack.push_front(trace);
  if (m_traceStack.size() > vsrtl::core::ClockedComponent::reverseStackSize()) {
    m_traceStack.pop_back();
  }
}

AInt CacheSim::buildAddress(unsigned tag, unsigned lineIdx,
                            unsigned blockIdx) const {
  AInt address = 0;
  address |= tag << (m_byteOffset + getBlockBits() + getLineBits());
  address |= lineIdx << (m_byteOffset + getBlockBits());
  address |= blockIdx << (m_byteOffset);
  return address;
}

unsigned CacheSim::getLineIdx(const AInt address) const {
  AInt maskedAddress = address & m_lineMask;
  maskedAddress >>= m_byteOffset + getBlockBits();
  return maskedAddress;
}

unsigned CacheSim::getTag(const AInt address) const {
  AInt maskedAddress = address & m_tagMask;
  maskedAddress >>= m_byteOffset + getBlockBits() + getLineBits();
  return maskedAddress;
}

unsigned CacheSim::getBlockIdx(const AInt address) const {
  AInt maskedAddress = address & m_blockMask;
  maskedAddress >>= m_byteOffset;
  return maskedAddress;
}

const CacheSim::CacheLine *CacheSim::getLine(unsigned idx) const {
  if (m_cacheLines.contains(idx)) {
    return &m_cacheLines.at(idx);
  }
  return nullptr;
}

void CacheSim::reverse() {
  if (m_accessTrace.empty()) {
    // Nothing to reverse
    return;
  }

  const unsigned cycleToUndo =
      ProcessorHandler::getProcessor()->getCycleCount() + 1;
  if (m_accessTrace.rbegin()->first != cycleToUndo) {
    // No cache access in this cycle
    return;
  }

  // It is now safe to undo the cycle at the top of our access stack(s). A
  // cycle may contain more than one access, if an unaligned access spanned two
  // cache lines.
  m_pendingWriteCycle = -1;
  m_pendingWrites.clear();
  do {
    undo();
  } while (!m_traceStack.empty() &&
           m_traceStack.front().cycle == static_cast<long long>(cycleToUndo));

  CacheInterface::reverse();
}

void CacheSim::recalculateMasks() {
  unsigned bitOffset = m_byteOffset;
  m_blockMask = vsrtl::generateBitmask(getBlockBits()) << bitOffset;
  bitOffset += getBlockBits();
  m_lineMask = vsrtl::generateBitmask(getLineBits()) << bitOffset;
  bitOffset += getLineBits();
  m_tagMask = vsrtl::generateBitmask(m_wordBits - bitOffset) << bitOffset;
}

void CacheSim::reset() {
  /** see comment of m_isResetting */
  if (m_isResetting) {
    return;
  }

  m_isResetting = true;

  m_pendingWriteCycle = -1;
  m_pendingWrites.clear();
  m_cacheLines.clear();
  m_accessTrace.clear();
  m_traceStack.clear();

  m_wordBits = ProcessorHandler::currentISA()->bits();
  m_byteOffset = log2Ceil(ProcessorHandler::currentISA()->bytes());
  recalculateMasks();
  m_isResetting = false;

  emit hitrateChanged();
  emit cacheInvalidated();

  CacheInterface::reset();
}

void CacheSim::updateConfiguration() {
  // Recalculate masks
  m_byteOffset = log2Ceil(ProcessorHandler::currentISA()->bytes());
  recalculateMasks();
  emit configurationChanged();
}

void CacheSim::setBlocks(unsigned blocks) {
  m_blocks = blocks;
  updateConfiguration();
}

void CacheSim::setLines(unsigned lines) {
  m_lines = lines;
  updateConfiguration();
}

void CacheSim::setWays(unsigned ways) {
  m_ways = std::max(1u, ways);
  updateConfiguration();
}

void CacheSim::setWritePolicy(WritePolicy policy) {
  m_wrPolicy = policy;
  updateConfiguration();
}

void CacheSim::setWriteAllocatePolicy(WriteAllocPolicy policy) {
  m_wrAllocPolicy = policy;
  updateConfiguration();
}

void CacheSim::setReplacementPolicy(ReplPolicy policy) {
  m_replPolicy = policy;
  updateConfiguration();
}

void CacheSim::setPreset(const CachePreset &preset) {
  m_blocks = preset.blocks;
  m_ways = std::max(1, preset.ways);
  m_lines = preset.lines;
  m_wrPolicy = preset.wrPolicy;
  m_wrAllocPolicy = preset.wrAllocPolicy;
  m_replPolicy = preset.replPolicy;

  updateConfiguration();
}

} // namespace Ripes
