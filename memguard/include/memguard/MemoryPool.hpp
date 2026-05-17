#pragma once
// MemoryPool: manages a fixed set of physical pages.
//
// Models TMemoryBank + TMemoryLevel from UVMCore:
//   – chunk-based physical tile allocation (avoids per-tile OS calls)
//   – per-state rings for O(1) page selection
//   – global LRU ref ring for eviction ordering
//   – reserved/available space accounting
//   – PurgeOne() evicts the least-recently-used evictable page
//   – AdjustReserve(delta) shrinks/grows the memory budget at runtime

#include "types.hpp"
#include "PageRing.hpp"
#include "MemoryPage.hpp"
#include <array>
#include <mutex>
#include <vector>
#include <functional>
#include <cstdint>

namespace memguard {

// ─── Chunk allocator ─────────────────────────────────────────────────────────
// Allocates tiles in large OS-level chunks to amortise syscall overhead,
// directly mirroring UVMCore's ChunkAlloc / sChunkSizeMap / sChunkAllocMap.

struct ChunkAllocator {
    static constexpr int kMaxTilesPerChunk = 32;

    struct Chunk {
        uint8_t* base{nullptr};
        uint32_t totalTiles{0};
        uint32_t freeMask{0};   // bit=1 means tile is free
    };

    size_t              tileSize{0};
    std::vector<Chunk>  chunks;

    void     init(size_t tileSz);
    void*    allocateTile();
    void     freeTile(void* p);
    void     releaseAll();

private:
    void*    allocateChunk();
    int      tileIndexInChunk(const Chunk& c, void* p) const;
};

// ─── MemoryPool ──────────────────────────────────────────────────────────────

class MemoryPool {
public:
    // page size must be a multiple of the OS page size (e.g. 128 KB)
    static constexpr size_t kDefaultPageSize = 128 * 1024;

    // Callbacks the application must provide:
    //   evict: serialise a dirty page's data to a backing store
    //          return true on success, false on failure (page stays Dirty)
    //   reload: deserialise a previously evicted page back into `data`
    //           return true on success
    using EvictFn  = std::function<bool(PageID, void* data, size_t bytes, uint64_t& tokenOut)>;
    using ReloadFn = std::function<bool(PageID, void* data, size_t bytes, uint64_t token)>;

    MemoryPool() = default;
    ~MemoryPool();

    // ── Lifecycle ─────────────────────────────────────────────────────────────
    // maxBytes:     total physical RAM budget for this pool
    // minBytes:     minimum bytes always kept free (reserve floor)
    // pageSize:     size of each individual tile (default 128 KB)
    void init(uint64_t maxBytes, uint64_t minBytes,
              size_t pageSize = kDefaultPageSize,
              EvictFn evict = nullptr, ReloadFn reload = nullptr);

    void shutdown();

    // ── Allocation ────────────────────────────────────────────────────────────
    // Assigns a free (or freshly evicted) page to `blockId`.
    // Returns kInvalidPageID if no page is available even after a purge.
    PageID assignPage(BlockID blockId);

    // Releases a page back to the free pool.
    void   releasePage(PageID id);

    // ── Access ────────────────────────────────────────────────────────────────
    // Hold the page for reading; prevents eviction while held.
    // If the page was Evicted, this synchronously reloads it.
    void*  holdRead(PageID id);

    // Hold for writing; marks the page Dirty on unhold.
    void*  holdWrite(PageID id);

    void   unholdRead(PageID id);
    void   unholdWrite(PageID id);

    // Hints to the eviction policy.
    void   hintWillReuse(PageID id);
    void   hintWontReuse(PageID id);

    // ── Pressure response ─────────────────────────────────────────────────────
    // Evicts the single least-recently-used evictable page.
    // Mirrors TMemoryBank::PurgeOne().
    // Returns true if a page was evicted.
    bool   purgeOne();

    // Evict pages until at least `targetBytes` of RAM are freed, or no more
    // evictable pages remain.
    uint64_t purgeUpTo(uint64_t targetBytes);

    // Adjusts the reserved-space floor by `delta` bytes (positive = grow reserve,
    // negative = shrink). Mirrors TMemoryBank::AdjustReservedSpace().
    // When the reserve grows, pages are purged to make room.
    bool   adjustReserve(int64_t delta);

    // ── Queries ───────────────────────────────────────────────────────────────
    uint64_t maxBytes()        const { return fMaxBytes;       }
    uint64_t reservedBytes()   const { return fReservedBytes;  }
    uint64_t allocatedBytes()  const { return fAllocatedBytes; }
    uint64_t availableBytes()  const;
    uint32_t totalPages()      const { return fTotalPages;     }
    uint32_t freePageCount()   const { return fCounts[static_cast<int>(PageState::Free)];  }
    uint32_t dirtyPageCount()  const { return fCounts[static_cast<int>(PageState::Dirty)]; }
    uint32_t evictablePages()  const;

    // Diagnostic dump (for debug builds).
    void     dumpStats() const;

    // ── Internal access (for MemoryPage callbacks) ────────────────────────────
    std::mutex& mutex() { return fMutex; }
    RingNode*   refRingHead()  { return &fRefRingHead; }

private:
    // ── Page management ───────────────────────────────────────────────────────
    MemoryPage* pageById(PageID id);
    MemoryPage* getFreePageLocked();
    void        setPageState(MemoryPage* p, PageState newState);
    void        initRingHeads();

    // Evict one page (must hold fMutex). Returns bytes freed.
    uint64_t    evictPageLocked(MemoryPage* page);

    // Reload a previously evicted page into physical memory.
    bool        reloadPageLocked(MemoryPage* page);

    // ── Members ───────────────────────────────────────────────────────────────
    mutable std::mutex fMutex;

    ChunkAllocator   fChunkAlloc;
    std::vector<MemoryPage> fPages;         // indexed by (PageID - 1)

    // One ring head per PageState value.
    static constexpr int kNumStates = 8;
    std::array<RingNode, kNumStates> fStateRingHeads;
    std::array<uint32_t, kNumStates> fCounts{};

    RingNode   fRefRingHead;                // global LRU reference ring

    uint64_t   fMaxBytes{0};
    uint64_t   fReservedBytes{0};           // current reserve floor
    uint64_t   fAllocatedBytes{0};          // bytes currently assigned to blocks
    uint32_t   fTotalPages{0};
    size_t     fPageSize{kDefaultPageSize};

    [[maybe_unused]] PageID fNextPageID{1};

    EvictFn    fEvict;
    ReloadFn   fReload;

    bool       fInitialized{false};
};

} // namespace memguard
