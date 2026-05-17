#include "memguard/MemGuard.hpp"
#include <cassert>
#include <stdexcept>
#include <chrono>
#include <thread>

namespace memguard {

// ─── Singleton ────────────────────────────────────────────────────────────────

MemGuard& MemGuard::instance() {
    static MemGuard s_instance;
    return s_instance;
}

// ─── Lifecycle ────────────────────────────────────────────────────────────────

void MemGuard::init(const Config& cfg) {
    assert(!fInitialized.load() && "MemGuard already initialised");
    fConfig = cfg;

    fPool = std::make_unique<MemoryPool>();
    fPool->init(cfg.poolMaxBytes, cfg.poolMinBytes, cfg.pageSize,
                cfg.evict, cfg.reload);

    fPressure = std::make_unique<PressureHandler>(cfg.thresholds);

    fInitialized.store(true);
    startMonitor();
}

void MemGuard::shutdown() {
    if (!fInitialized.exchange(false)) return;
    stopMonitor();
    {
        std::lock_guard<std::mutex> lk(fBlockMutex);
        fBlocks.clear();
    }
    if (fPool)     fPool->shutdown();
    if (fPressure) fPressure->notify(PressureLevel::Okay);
}

// ─── Block allocation ─────────────────────────────────────────────────────────

BlockID MemGuard::allocate(size_t size) {
    assert(fInitialized.load());

    // Proactively trim before allocating to avoid hitting the pool's hard cap.
    prepareForAllocation(size);

    BlockRecord rec;
    rec.requestedSize = size;

    // Assign a page from the pool.
    BlockID blkId;
    {
        std::lock_guard<std::mutex> lk(fBlockMutex);
        blkId = fNextBlockID++;
        fBlocks.resize(blkId);   // index = blkId - 1
    }

    rec.pageId = fPool->assignPage(blkId);
    if (rec.pageId == kInvalidPageID) {
        std::lock_guard<std::mutex> lk(fBlockMutex);
        // Roll back the ID reservation.
        if (blkId == fNextBlockID - 1) --fNextBlockID;
        return kInvalidBlockID;
    }

    {
        std::lock_guard<std::mutex> lk(fBlockMutex);
        fBlocks[blkId - 1] = rec;
    }
    return blkId;
}

void MemGuard::free(BlockID id) {
    assert(fInitialized.load());
    BlockRecord* rec = findBlock(id);
    assert(rec && "invalid BlockID");
    assert(rec->pageId != kInvalidPageID);

    fPool->releasePage(rec->pageId);
    rec->pageId        = kInvalidPageID;
    rec->requestedSize = 0;
}

// ─── Data access ──────────────────────────────────────────────────────────────

void* MemGuard::acquireRead(BlockID id) {
    assert(fInitialized.load());
    BlockRecord* rec = findBlock(id);
    assert(rec);
    return fPool->holdRead(rec->pageId);
}

void MemGuard::releaseRead(BlockID id) {
    assert(fInitialized.load());
    BlockRecord* rec = findBlock(id);
    assert(rec);
    fPool->unholdRead(rec->pageId);
}

void* MemGuard::acquireWrite(BlockID id) {
    assert(fInitialized.load());
    BlockRecord* rec = findBlock(id);
    assert(rec);
    return fPool->holdWrite(rec->pageId);
}

void MemGuard::releaseWrite(BlockID id) {
    assert(fInitialized.load());
    BlockRecord* rec = findBlock(id);
    assert(rec);
    fPool->unholdWrite(rec->pageId);
}

// ─── Hints ────────────────────────────────────────────────────────────────────

void MemGuard::hintWillReuse(BlockID id) {
    BlockRecord* rec = findBlock(id);
    if (rec) fPool->hintWillReuse(rec->pageId);
}

void MemGuard::hintWontReuse(BlockID id) {
    BlockRecord* rec = findBlock(id);
    if (rec) fPool->hintWontReuse(rec->pageId);
}

// ─── Pressure management ──────────────────────────────────────────────────────

void MemGuard::prepareForAllocation(size_t bytes) {
    assert(fInitialized.load());
    fPressure->prepareForAllocation(
        static_cast<uint64_t>(bytes),
        [this](uint64_t needed, PressureLevel lvl) -> uint64_t {
            return fPool->purgeUpTo(needed);
        });
}

uint64_t MemGuard::purge(uint64_t bytes) {
    assert(fInitialized.load());
    return fPool->purgeUpTo(bytes);
}

PressureLevel MemGuard::pressureLevel() const {
    assert(fInitialized.load());
    return fPressure->currentLevel();
}

// ─── Callbacks ────────────────────────────────────────────────────────────────

MemGuard::CallbackHandle MemGuard::addPressureCallback(PressureCallback cb) {
    assert(fInitialized.load());
    return fPressure->addCallback(std::move(cb));
}

void MemGuard::removePressureCallback(CallbackHandle h) {
    assert(fInitialized.load());
    fPressure->removeCallback(h);
}

// ─── Stats ────────────────────────────────────────────────────────────────────

uint64_t MemGuard::poolMaxBytes()       const { return fPool ? fPool->maxBytes()       : 0; }
uint64_t MemGuard::poolAllocatedBytes() const { return fPool ? fPool->allocatedBytes() : 0; }
uint64_t MemGuard::poolAvailableBytes() const { return fPool ? fPool->availableBytes() : 0; }
uint32_t MemGuard::totalPages()         const { return fPool ? fPool->totalPages()     : 0; }
uint32_t MemGuard::freePages()          const { return fPool ? fPool->freePageCount()  : 0; }
void     MemGuard::dumpStats()          const { if (fPool) fPool->dumpStats(); }

// ─── Background monitor ───────────────────────────────────────────────────────
// Runs on a dedicated thread and:
//   1. Polls system free RAM every `pollIntervalMs` milliseconds.
//   2. Classifies the current PressureLevel.
//   3. If the level changed, fires registered callbacks.
//   4. If pressure is Warning or above, proactively purges pages.
//
// This mirrors the idle-time DirtyPageCleanUp / WantFreePages calls in UVMCore
// but generalises them into a single background loop.

void MemGuard::startMonitor() {
    fMonitorRunning.store(true);
    fMonitorThread = std::thread([this] { monitorLoop(); });
}

void MemGuard::stopMonitor() {
    fMonitorRunning.store(false);
    if (fMonitorThread.joinable()) fMonitorThread.join();
}

void MemGuard::monitorLoop() {
    using clock = std::chrono::steady_clock;
    const auto interval = std::chrono::milliseconds(fConfig.pollIntervalMs);

    while (fMonitorRunning.load()) {
        auto wakeAt = clock::now() + interval;

        PressureLevel current = fPressure->currentLevel();

        if (current != fLastLevel) {
            fPressure->notify(current);
            fLastLevel = current;
        }

        // Under Warning or above: purge pages proactively so that the pool
        // stays within its budget before the application even asks.
        if (current >= PressureLevel::Warning && fPool) {
            // Target: free enough pages to bring the pool down to 75% of max.
            uint64_t target = fPool->allocatedBytes() / 4;
            if (target > 0) fPool->purgeUpTo(target);
        }

        // Sleep until next tick, waking early if shutdown is requested.
        while (fMonitorRunning.load() && clock::now() < wakeAt)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// ─── Internal helpers ─────────────────────────────────────────────────────────

MemGuard::BlockRecord* MemGuard::findBlock(BlockID id) {
    std::lock_guard<std::mutex> lk(fBlockMutex);
    if (id == kInvalidBlockID || id > static_cast<BlockID>(fBlocks.size()))
        return nullptr;
    return &fBlocks[id - 1];
}

} // namespace memguard
