#include "memguard/MemoryPool.hpp"
#include <cstdlib>
#include <cassert>
#include <algorithm>
#include <cstring>
#include <stdexcept>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <sys/mman.h>
#endif

namespace memguard {

// ─── OS-level virtual memory helpers ─────────────────────────────────────────
// Mirrors UVMCore's SSystemFramework::AllocateVMPages / FreeVMPages.

static void* osAllocPages(size_t bytes) {
#ifdef _WIN32
    return VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? nullptr : p;
#endif
}

static void osFreePages(void* p, size_t bytes) {
    if (!p) return;
#ifdef _WIN32
    (void)bytes;
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, bytes);
#endif
}

// ─── ChunkAllocator ───────────────────────────────────────────────────────────

void ChunkAllocator::init(size_t tileSz) {
    tileSize = tileSz;
}

int ChunkAllocator::tileIndexInChunk(const Chunk& c, void* p) const {
    auto diff = static_cast<uint8_t*>(p) - c.base;
    return static_cast<int>(diff / tileSize);
}

void* ChunkAllocator::allocateTile() {
    // Scan existing chunks for a free tile (bit = 1 means free).
    for (auto& c : chunks) {
        if (c.freeMask == 0) continue;
        int idx = __builtin_ctz(c.freeMask);    // index of lowest free bit
        c.freeMask &= ~(1u << idx);
        return c.base + idx * tileSize;
    }
    // No space in existing chunks; allocate a new one.
    return allocateChunk();
}

void* ChunkAllocator::allocateChunk() {
    uint32_t tiles = kMaxTilesPerChunk;
    uint8_t* base  = nullptr;

    // Retry with smaller chunks if the large allocation fails.
    while (!base && tiles > 0) {
        base = static_cast<uint8_t*>(osAllocPages(tiles * tileSize));
        if (!base) --tiles;
    }
    if (!base) return nullptr;

    // Build a free-mask: bit i = 1 means tile i is free.
    // Commit tile 0 immediately (the caller's request).
    uint32_t mask = (tiles < 32) ? ((1u << tiles) - 1) : 0xFFFFFFFFu;
    mask &= ~1u;  // tile 0 is about to be used

    chunks.push_back({base, tiles, mask});
    return base;   // tile 0
}

void ChunkAllocator::freeTile(void* p) {
    for (auto& c : chunks) {
        if (p < c.base || p >= c.base + c.totalTiles * tileSize) continue;
        int idx = tileIndexInChunk(c, p);
        assert(!(c.freeMask & (1u << idx)) && "double-free of tile");
        c.freeMask |= (1u << idx);

        // If the entire chunk is free, release it back to the OS.
        uint32_t fullMask = (c.totalTiles < 32) ? ((1u << c.totalTiles) - 1) : 0xFFFFFFFFu;
        if (c.freeMask == fullMask) {
            osFreePages(c.base, c.totalTiles * tileSize);
            c = chunks.back();
            chunks.pop_back();
        }
        return;
    }
    assert(false && "tile not owned by this allocator");
}

void ChunkAllocator::releaseAll() {
    for (auto& c : chunks)
        osFreePages(c.base, c.totalTiles * tileSize);
    chunks.clear();
}

// ─── MemoryPool ───────────────────────────────────────────────────────────────

MemoryPool::~MemoryPool() {
    shutdown();
}

void MemoryPool::init(uint64_t maxBytes, uint64_t minBytes,
                      size_t pageSize, EvictFn evict, ReloadFn reload) {
    std::lock_guard<std::mutex> lk(fMutex);
    assert(!fInitialized && "MemoryPool already initialised");

    fPageSize      = pageSize;
    fMaxBytes      = maxBytes;
    fReservedBytes = minBytes;
    fEvict         = std::move(evict);
    fReload        = std::move(reload);

    fChunkAlloc.init(pageSize);
    initRingHeads();

    uint32_t maxPages = static_cast<uint32_t>(maxBytes / pageSize);
    fPages.resize(maxPages);

    // Assign page IDs; physical memory is allocated lazily on first assignPage().
    // Directly insert pages into the NoData ring to avoid the early-return in
    // setPageState (which bails when old == newState).
    int noData = static_cast<int>(PageState::NoData);
    for (uint32_t i = 0; i < maxPages; ++i) {
        MemoryPage& p = fPages[i];
        p.id    = static_cast<PageID>(i + 1);
        p.pool  = this;
        p.state = PageState::NoData;
        p.node.initAsData();
        p.node.addToStateRing(&fStateRingHeads[noData]);
        fCounts[noData]++;
    }

    fTotalPages  = maxPages;
    fInitialized = true;
}

void MemoryPool::shutdown() {
    std::lock_guard<std::mutex> lk(fMutex);
    if (!fInitialized) return;

    // Release all physical memory.
    for (auto& p : fPages) {
        if (p.data) {
            fChunkAlloc.freeTile(p.data);
            p.data = nullptr;
        }
    }
    fPages.clear();
    fChunkAlloc.releaseAll();
    fInitialized = false;
}

void MemoryPool::initRingHeads() {
    for (int i = 0; i < kNumStates; ++i) {
        fStateRingHeads[i].initAsHead();
        fCounts[i] = 0;
    }
    fRefRingHead.initAsHead();
}

// ─── State management ─────────────────────────────────────────────────────────

MemoryPage* MemoryPool::pageById(PageID id) {
    if (id == kInvalidPageID || id > fTotalPages) return nullptr;
    return &fPages[id - 1];
}

void MemoryPool::setPageState(MemoryPage* p, PageState newState) {
    PageState old = p->state;
    if (old == newState) return;

    // Always remove from the current state ring; removeFromStateRing is a
    // no-op if the node links are null (mirrors UVMCore's ring manipulation).
    p->node.removeFromStateRing();
    fCounts[static_cast<int>(old)]--;

    p->state = newState;

    if (newState != PageState::RingHead) {
        p->node.addToStateRing(&fStateRingHeads[static_cast<int>(newState)]);
        fCounts[static_cast<int>(newState)]++;
    }
}

// ─── Allocation ───────────────────────────────────────────────────────────────

PageID MemoryPool::assignPage(BlockID blockId) {
    std::lock_guard<std::mutex> lk(fMutex);
    assert(fInitialized);

    // Check budget.
    if (fAllocatedBytes + fPageSize > fMaxBytes - fReservedBytes) {
        // Try to purge one page first.
        if (!purgeOne()) return kInvalidPageID;
    }

    MemoryPage* p = getFreePageLocked();
    if (!p) return kInvalidPageID;

    // Allocate physical storage if not already present.
    if (!p->data) {
        p->data     = fChunkAlloc.allocateTile();
        if (!p->data) return kInvalidPageID;
        p->dataSize = fPageSize;
    }

    p->ownedByBlock  = blockId;
    p->hasBacking    = false;
    p->backingStoreToken = 0;
    setPageState(p, PageState::InUse);

    // Put in the middle of the LRU ring (neither hottest nor coldest).
    p->node.addToRefRingBack(&fRefRingHead);
    fAllocatedBytes += fPageSize;
    return p->id;
}

void MemoryPool::releasePage(PageID id) {
    std::lock_guard<std::mutex> lk(fMutex);
    MemoryPage* p = pageById(id);
    assert(p && "invalid PageID");
    assert(!p->isHeld() && "releasing held page");

    p->node.removeFromRefRing();
    setPageState(p, PageState::Free);
    p->ownedByBlock = kInvalidBlockID;
    fAllocatedBytes -= fPageSize;
}

MemoryPage* MemoryPool::getFreePageLocked() {
    // First try pages already in Free state (physical memory allocated).
    RingNode* n = RingNode::firstInStateRing(&fStateRingHeads[static_cast<int>(PageState::Free)]);
    if (n) return reinterpret_cast<MemoryPage*>(
                reinterpret_cast<char*>(n) - offsetof(MemoryPage, node));

    // Then try NoData pages (need physical alloc).
    n = RingNode::firstInStateRing(&fStateRingHeads[static_cast<int>(PageState::NoData)]);
    if (n) return reinterpret_cast<MemoryPage*>(
                reinterpret_cast<char*>(n) - offsetof(MemoryPage, node));

    return nullptr;
}

// ─── Data access ──────────────────────────────────────────────────────────────

void* MemoryPool::holdRead(PageID id) {
    std::lock_guard<std::mutex> lk(fMutex);
    MemoryPage* p = pageById(id);
    assert(p);

    if (p->state == PageState::Evicted) {
        if (!reloadPageLocked(p)) return nullptr;
    }

    p->holdForRead();
    p->hintWillReuse(&fRefRingHead);
    return p->data;
}

void* MemoryPool::holdWrite(PageID id) {
    std::lock_guard<std::mutex> lk(fMutex);
    MemoryPage* p = pageById(id);
    assert(p);

    if (p->state == PageState::Evicted) {
        if (!reloadPageLocked(p)) return nullptr;
    }

    p->holdForWrite();
    p->hintWillReuse(&fRefRingHead);
    return p->data;
}

void MemoryPool::unholdRead(PageID id) {
    std::lock_guard<std::mutex> lk(fMutex);
    MemoryPage* p = pageById(id);
    assert(p);
    p->unholdRead();
}

void MemoryPool::unholdWrite(PageID id) {
    std::lock_guard<std::mutex> lk(fMutex);
    MemoryPage* p = pageById(id);
    assert(p);
    p->unholdWrite();
    // Mark dirty because the caller had write access.
    setPageState(p, PageState::Dirty);
}

void MemoryPool::hintWillReuse(PageID id) {
    std::lock_guard<std::mutex> lk(fMutex);
    MemoryPage* p = pageById(id);
    if (p) p->hintWillReuse(&fRefRingHead);
}

void MemoryPool::hintWontReuse(PageID id) {
    std::lock_guard<std::mutex> lk(fMutex);
    MemoryPage* p = pageById(id);
    if (p) p->hintWontReuse(&fRefRingHead);
}

// ─── Eviction ─────────────────────────────────────────────────────────────────

uint64_t MemoryPool::evictPageLocked(MemoryPage* p) {
    assert(!p->isHeld() && "evicting held page");
    assert(p->isEvictable() && "evicting non-evictable page");

    if (p->state == PageState::Dirty || p->state == PageState::Saving) {
        // Must persist before releasing physical memory.
        if (fEvict) {
            uint64_t token = 0;
            bool ok = fEvict(p->id, p->data, p->dataSize, token);
            if (!ok) return 0;  // eviction refused; try next page
            p->backingStoreToken = token;
            p->hasBacking        = true;
        } else {
            // No backing store: treat as unrecoverable data loss (caller's choice
            // to not provide a backing store); free anyway.
        }
    }

    fChunkAlloc.freeTile(p->data);
    p->data = nullptr;
    p->node.removeFromRefRing();
    // Return the page slot to Free so it can be immediately reused (mirrors
    // UVMCore where the RPage returns to rpsFree after the VPage is paged out).
    // The backing-store token stays on the page record for reload if needed.
    setPageState(p, PageState::Free);
    fAllocatedBytes -= fPageSize;
    return fPageSize;
}

bool MemoryPool::reloadPageLocked(MemoryPage* p) {
    assert(p->state == PageState::Evicted);

    p->data = fChunkAlloc.allocateTile();
    if (!p->data) return false;
    p->dataSize = fPageSize;

    if (p->hasBacking && fReload) {
        bool ok = fReload(p->id, p->data, p->dataSize, p->backingStoreToken);
        if (!ok) {
            fChunkAlloc.freeTile(p->data);
            p->data = nullptr;
            return false;
        }
        setPageState(p, PageState::Clean);
    } else {
        std::memset(p->data, 0, p->dataSize);
        setPageState(p, PageState::InUse);
    }

    p->node.addToRefRingBack(&fRefRingHead);
    fAllocatedBytes += fPageSize;
    return true;
}

bool MemoryPool::purgeOne() {
    // Walk the LRU ref ring from the back (least recently used) and find the
    // first evictable page. Mirrors TMemoryBank::PurgeOne() in UVMCore.
    RingNode* cursor = fRefRingHead.bwdRef;
    while (cursor != &fRefRingHead) {
        RingNode* prev = cursor->bwdRef;
        MemoryPage* p = reinterpret_cast<MemoryPage*>(
            reinterpret_cast<char*>(cursor) - offsetof(MemoryPage, node));
        if (p->isEvictable()) {
            uint64_t freed = evictPageLocked(p);
            if (freed > 0) return true;
        }
        cursor = prev;
    }
    return false;
}

uint64_t MemoryPool::purgeUpTo(uint64_t targetBytes) {
    std::lock_guard<std::mutex> lk(fMutex);
    uint64_t freed = 0;
    while (freed < targetBytes) {
        if (!purgeOne()) break;
        freed += fPageSize;
    }
    return freed;
}

// ─── Reserve adjustment (mirrors TMemoryBank::AdjustReservedSpace) ────────────

bool MemoryPool::adjustReserve(int64_t delta) {
    std::lock_guard<std::mutex> lk(fMutex);

    int64_t newReserve = static_cast<int64_t>(fReservedBytes) + delta;
    if (newReserve < 0) newReserve = 0;
    if (static_cast<uint64_t>(newReserve) > fMaxBytes) return false;

    fReservedBytes = static_cast<uint64_t>(newReserve);

    // If the new reserve leaves too little room for currently allocated pages,
    // evict pages until we are back within budget.
    while (fAllocatedBytes > fMaxBytes - fReservedBytes) {
        if (!purgeOne()) return false;
    }
    return true;
}

// ─── Queries ──────────────────────────────────────────────────────────────────

uint64_t MemoryPool::availableBytes() const {
    std::lock_guard<std::mutex> lk(fMutex);
    if (fMaxBytes <= fReservedBytes + fAllocatedBytes) return 0;
    return fMaxBytes - fReservedBytes - fAllocatedBytes;
}

uint32_t MemoryPool::evictablePages() const {
    std::lock_guard<std::mutex> lk(fMutex);
    return fCounts[static_cast<int>(PageState::Clean)] +
           fCounts[static_cast<int>(PageState::InUse)];
}

void MemoryPool::dumpStats() const {
    std::lock_guard<std::mutex> lk(fMutex);
    // In a real implementation this would use the app's logging system.
    // printf-style output here for portability.
    using std::printf;
    printf("MemoryPool stats:\n");
    printf("  maxBytes      : %llu\n", (unsigned long long)fMaxBytes);
    printf("  reservedBytes : %llu\n", (unsigned long long)fReservedBytes);
    printf("  allocatedBytes: %llu\n", (unsigned long long)fAllocatedBytes);
    printf("  availableBytes: %llu\n", (unsigned long long)(fMaxBytes > fReservedBytes + fAllocatedBytes
                                                             ? fMaxBytes - fReservedBytes - fAllocatedBytes : 0));
    printf("  totalPages    : %u\n",  fTotalPages);
    printf("  free pages    : %u\n",  fCounts[static_cast<int>(PageState::Free)]);
    printf("  inUse pages   : %u\n",  fCounts[static_cast<int>(PageState::InUse)]);
    printf("  dirty pages   : %u\n",  fCounts[static_cast<int>(PageState::Dirty)]);
    printf("  evicted pages : %u\n",  fCounts[static_cast<int>(PageState::Evicted)]);
}

} // namespace memguard
