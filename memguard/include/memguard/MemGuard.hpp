#pragma once
// MemGuard: top-level public API for the memory manager library.
//
// Usage pattern:
//
//   // 1. Configure and initialise (once at startup)
//   MemGuard::Config cfg;
//   cfg.poolMaxBytes  = 2ULL * 1024 * 1024 * 1024; // 2 GB pool
//   cfg.poolMinBytes  = 256 * 1024 * 1024;           // 256 MB reserve floor
//   cfg.pollIntervalMs = 150;
//   cfg.evict  = [](PageID id, void* data, size_t n, uint64_t& tok) { /* save */ return true; };
//   cfg.reload = [](PageID id, void* data, size_t n, uint64_t tok)  { /* load */ return true; };
//   MemGuard::instance().init(cfg);
//
//   // 2. Allocate a managed block
//   BlockID blk = MemGuard::instance().allocate(128 * 1024);
//
//   // 3. Access data (acquires a read or write hold)
//   void* ptr = MemGuard::instance().acquireRead(blk);
//   // ... use ptr ...
//   MemGuard::instance().releaseRead(blk);
//
//   // 4. Hint to the eviction policy
//   MemGuard::instance().hintWillReuse(blk);
//
//   // 5. Free when done
//   MemGuard::instance().free(blk);
//
//   // 6. Pre-allocation hook (before any large external alloc)
//   MemGuard::instance().prepareForAllocation(bytes);
//
//   // 7. Register pressure callbacks
//   auto h = MemGuard::instance().addPressureCallback([](PressureLevel lvl) { ... });
//   MemGuard::instance().removePressureCallback(h);

#include "types.hpp"
#include "MemoryPool.hpp"
#include "PressureHandler.hpp"
#include <chrono>
#include <thread>
#include <atomic>
#include <memory>
#include <mutex>

namespace memguard {

// ─── Configuration (declared outside MemGuard to allow default parameters) ───
struct MemGuardConfig {
    uint64_t poolMaxBytes   = 512ULL * 1024 * 1024;
    uint64_t poolMinBytes   = 64ULL  * 1024 * 1024;
    size_t   pageSize       = MemoryPool::kDefaultPageSize;
    PressureHandler::Thresholds thresholds;
    uint32_t pollIntervalMs = 200;
    MemoryPool::EvictFn  evict;
    MemoryPool::ReloadFn reload;
};

class MemGuard {
public:
    using Config = MemGuardConfig;

    // ─── Singleton ────────────────────────────────────────────────────────────
    static MemGuard& instance();

    // ─── Lifecycle ────────────────────────────────────────────────────────────
    void init(const Config& cfg = MemGuardConfig{});
    void shutdown();
    bool isInitialized() const { return fInitialized.load(); }

    // ─── Block allocation ─────────────────────────────────────────────────────
    // Allocates a logical block backed by one managed page.
    // `size` must be ≤ pageSize; the library rounds up to the next page boundary.
    BlockID allocate(size_t size);

    // Returns the block to the pool.  Any outstanding holds must be released first.
    void    free(BlockID id);

    // ─── Data access ──────────────────────────────────────────────────────────
    // acquireRead: returns a pointer valid until releaseRead is called.
    //   If the page was evicted it is transparently reloaded first.
    //   The page will not be evicted while held.
    void*   acquireRead(BlockID id);
    void    releaseRead(BlockID id);

    // acquireWrite: returns a writable pointer.  The page is marked Dirty on
    //   releaseWrite so it will be serialised before next eviction.
    void*   acquireWrite(BlockID id);
    void    releaseWrite(BlockID id);

    // ─── Eviction hints ───────────────────────────────────────────────────────
    // hintWillReuse: moves block to front of LRU ring (last to evict)
    void    hintWillReuse(BlockID id);
    // hintWontReuse: moves block to back of LRU ring (first to evict)
    void    hintWontReuse(BlockID id);

    // ─── Pressure management ──────────────────────────────────────────────────
    // Call before any large external allocation to give the library a chance
    // to free pages proactively. Mirrors PrepareForAllocation() in UVMCore.
    void    prepareForAllocation(size_t bytes);

    // Manually evict pages to free at least `bytes` of managed RAM.
    uint64_t purge(uint64_t bytes);

    // Current system-level pressure classification.
    PressureLevel pressureLevel() const;

    // ─── Callbacks ────────────────────────────────────────────────────────────
    using CallbackHandle = PressureHandler::Handle;
    CallbackHandle  addPressureCallback(PressureCallback cb);
    void            removePressureCallback(CallbackHandle h);

    // ─── Pool statistics ──────────────────────────────────────────────────────
    uint64_t poolMaxBytes()       const;
    uint64_t poolAllocatedBytes() const;
    uint64_t poolAvailableBytes() const;
    uint32_t totalPages()         const;
    uint32_t freePages()          const;
    void     dumpStats()          const;

private:
    MemGuard()  = default;
    ~MemGuard() { shutdown(); }
    MemGuard(const MemGuard&)            = delete;
    MemGuard& operator=(const MemGuard&) = delete;

    // Maps BlockID → PageID (a block owns exactly one page in this design)
    struct BlockRecord {
        PageID pageId{kInvalidPageID};
        size_t requestedSize{0};
    };
    BlockRecord* findBlock(BlockID id);

    void startMonitor();
    void stopMonitor();
    void monitorLoop();

    // ── Members ──────────────────────────────────────────────────────────────
    std::atomic<bool>     fInitialized{false};
    Config                fConfig;

    std::unique_ptr<MemoryPool>     fPool;
    std::unique_ptr<PressureHandler> fPressure;

    mutable std::mutex              fBlockMutex;
    std::vector<BlockRecord>        fBlocks;        // index = BlockID - 1
    BlockID                         fNextBlockID{1};

    // Background monitor thread
    std::thread                     fMonitorThread;
    std::atomic<bool>               fMonitorRunning{false};
    PressureLevel                   fLastLevel{PressureLevel::Okay};
};

} // namespace memguard
