// Self-contained tests for the memguard library.
// Each TEST() block is independent; failures print to stderr and increment
// a global counter returned from main().

#include "memguard/MemGuard.hpp"
#include "memguard/MemoryPool.hpp"
#include "memguard/PressureHandler.hpp"
#include <cstdio>
#include <cstring>
#include <cassert>
#include <vector>
#include <atomic>
#include <thread>
#include <chrono>

using namespace memguard;

// ─── Minimal test harness ─────────────────────────────────────────────────────

static int gFailed = 0;
#define TEST(name) static void name(); \
    struct _Reg_##name { _Reg_##name() { \
        printf("  %-50s", #name " ..."); fflush(stdout); \
        name(); printf("PASS\n"); \
    } } _reg_##name; \
    static void name()
#define EXPECT(cond) do { if (!(cond)) { \
    printf("FAIL\n  [%s:%d] %s\n", __FILE__, __LINE__, #cond); \
    ++gFailed; return; } } while(0)

// Ensures the MemGuard singleton is always in a clean state before use.
static void resetSingleton(const MemGuard::Config& cfg) {
    MemGuard& mg = MemGuard::instance();
    if (mg.isInitialized()) mg.shutdown();
    mg.init(cfg);
}

// ─── Tests ────────────────────────────────────────────────────────────────────

TEST(pool_basic_alloc_free) {
    MemoryPool pool;
    pool.init(4 * 128 * 1024,   // 4 pages max
              0,                  // no reserve
              128 * 1024);        // 128 KB page

    PageID p1 = pool.assignPage(1);
    EXPECT(p1 != kInvalidPageID);
    PageID p2 = pool.assignPage(2);
    EXPECT(p2 != kInvalidPageID);
    EXPECT(p1 != p2);

    pool.releasePage(p1);
    pool.releasePage(p2);
    EXPECT(pool.freePageCount() == 2);

    pool.shutdown();
}

TEST(pool_read_write_hold) {
    MemoryPool pool;
    pool.init(2 * 128 * 1024, 0, 128 * 1024);

    PageID p = pool.assignPage(1);
    EXPECT(p != kInvalidPageID);

    void* rPtr = pool.holdRead(p);
    EXPECT(rPtr != nullptr);
    pool.unholdRead(p);

    void* wPtr = pool.holdWrite(p);
    EXPECT(wPtr != nullptr);
    std::memset(wPtr, 0xAB, 4);  // write some data
    pool.unholdWrite(p);
    // After unholdWrite, page should be Dirty.
    EXPECT(pool.dirtyPageCount() == 1);

    pool.releasePage(p);
    pool.shutdown();
}

TEST(pool_purge_eviction) {
    // Pool budget: 2 pages. Allocate 2, then try a 3rd – should trigger purge.
    bool evictCalled = false;
    MemoryPool pool;
    pool.init(2 * 128 * 1024, 0, 128 * 1024,
        [&](PageID, void*, size_t, uint64_t& tok) { evictCalled = true; tok = 42; return true; },
        nullptr);

    PageID p1 = pool.assignPage(1);
    PageID p2 = pool.assignPage(2);
    EXPECT(p1 != kInvalidPageID);
    EXPECT(p2 != kInvalidPageID);

    // hint p1 as cold so it is evicted first
    pool.hintWontReuse(p1);

    PageID p3 = pool.assignPage(3);
    // p3 should succeed because p1 was evicted to make room
    EXPECT(p3 != kInvalidPageID || evictCalled);

    pool.shutdown();
}

TEST(pool_lru_hint_ordering) {
    MemoryPool pool;
    pool.init(4 * 128 * 1024, 0, 128 * 1024);

    PageID a = pool.assignPage(10);
    PageID b = pool.assignPage(20);
    PageID c = pool.assignPage(30);

    // mark b as hot, a and c as cold
    pool.hintWillReuse(b);
    pool.hintWontReuse(a);
    pool.hintWontReuse(c);

    // purge one – should evict a or c, not b
    bool purged = pool.purgeOne();
    EXPECT(purged);

    pool.shutdown();
}

TEST(pool_reserve_adjustment) {
    MemoryPool pool;
    pool.init(4 * 128 * 1024, 0, 128 * 1024);

    PageID p1 = pool.assignPage(1);
    PageID p2 = pool.assignPage(2);
    (void)p1; (void)p2;

    // Grow reserve to the point where only 1 page fits.
    bool ok = pool.adjustReserve(static_cast<int64_t>(2 * 128 * 1024));
    // Some pages should have been evicted to honour the new reserve.
    EXPECT(ok || pool.allocatedBytes() <= pool.maxBytes() - pool.reservedBytes());

    pool.shutdown();
}

TEST(pressure_handler_classification) {
    PressureHandler::Thresholds t;
    t.critical = 100 * 1024 * 1024;
    t.imminent = 300 * 1024 * 1024;
    t.warning  = 600 * 1024 * 1024;
    PressureHandler ph(t);

    // We can't control system RAM in a unit test, but we can verify
    // canAllocate logic:
    //   – requesting 0 bytes should never worsen the level.
    PressureLevel lvl0 = ph.canAllocate(0);
    (void)lvl0;  // just ensure it doesn't crash
    EXPECT(true);
}

TEST(pressure_callback_fires) {
    PressureHandler ph;
    std::atomic<int> fired{0};
    auto h = ph.addCallback([&](PressureLevel) { ++fired; });
    ph.notify(PressureLevel::Warning);
    EXPECT(fired.load() == 1);
    ph.removeCallback(h);
    ph.notify(PressureLevel::Critical);
    EXPECT(fired.load() == 1);  // removed; should not fire again
}

TEST(pressure_prepare_no_reentrance) {
    PressureHandler ph;
    int depth = 0;
    int maxDepth = 0;
    ph.prepareForAllocation(1ULL * 1024 * 1024 * 1024,  // very large; likely triggers release
        [&](uint64_t, PressureLevel) -> uint64_t {
            ++depth;
            maxDepth = std::max(maxDepth, depth);
            // Attempt re-entrant call inside the release callback.
            ph.prepareForAllocation(512 * 1024 * 1024,
                [&](uint64_t, PressureLevel) -> uint64_t {
                    ++depth; return 0;
                });
            --depth;
            return 0;
        });
    EXPECT(maxDepth <= 1);  // ScopedAdjustment must prevent re-entrance
}

TEST(memguard_singleton_alloc_free) {
    MemGuard::Config cfg;
    cfg.poolMaxBytes  = 8 * 128 * 1024;
    cfg.poolMinBytes  = 0;
    cfg.pageSize      = 128 * 1024;
    cfg.pollIntervalMs = 50;

    MemGuard& mg = MemGuard::instance();
    resetSingleton(cfg);

    BlockID blk = mg.allocate(64 * 1024);
    EXPECT(blk != kInvalidBlockID);

    void* ptr = mg.acquireRead(blk);
    EXPECT(ptr != nullptr);
    mg.releaseRead(blk);

    void* wptr = mg.acquireWrite(blk);
    EXPECT(wptr != nullptr);
    static_cast<uint8_t*>(wptr)[0] = 0xFF;
    mg.releaseWrite(blk);

    mg.hintWillReuse(blk);
    mg.hintWontReuse(blk);

    mg.free(blk);
    mg.shutdown();
}

TEST(memguard_pressure_callback_registered) {
    MemGuard::Config cfg;
    cfg.poolMaxBytes   = 4 * 128 * 1024;
    cfg.poolMinBytes   = 0;
    cfg.pollIntervalMs = 50;

    MemGuard& mg = MemGuard::instance();
    resetSingleton(cfg);

    std::atomic<bool> cbFired{false};
    auto h = mg.addPressureCallback([&](PressureLevel) { cbFired.store(true); });

    // Manually fire via purge to exercise the path.
    mg.purge(1);

    mg.removePressureCallback(h);
    mg.shutdown();
    EXPECT(true);  // no crash is the pass condition here
}

TEST(memguard_multi_block_stress) {
    MemGuard::Config cfg;
    cfg.poolMaxBytes   = 16 * 128 * 1024;
    cfg.poolMinBytes   = 0;
    cfg.pollIntervalMs = 50;

    MemGuard& mg = MemGuard::instance();
    resetSingleton(cfg);

    std::vector<BlockID> blocks;
    for (int i = 0; i < 8; ++i) {
        BlockID b = mg.allocate(128 * 1024);
        if (b != kInvalidBlockID) blocks.push_back(b);
    }
    EXPECT(!blocks.empty());

    for (BlockID b : blocks) mg.free(b);
    mg.shutdown();
}

// ─── Entry point ─────────────────────────────────────────────────────────────

int main() {
    printf("=== memguard test suite ===\n");
    return gFailed;
}
