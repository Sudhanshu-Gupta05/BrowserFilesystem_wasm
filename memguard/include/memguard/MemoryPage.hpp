#pragma once
// MemoryPage: a single physical RAM tile managed by the library.
//
// Directly models UVMCore's RPageInfo with:
//   – state machine (PageState enum)
//   – two intrusive rings: state ring (per-state LRU bucket) and ref ring (global LRU)
//   – read/write hold counts (prevents eviction while a caller holds the page)
//   – backing-store ID (where dirty data was saved)
//
// Threading: all access must be done with the owning MemoryPool's mutex held,
// except IsHeld() which may be checked without the lock for quick pre-checks.

#include "types.hpp"
#include "PageRing.hpp"
#include <atomic>
#include <cstring>

namespace memguard {

class MemoryPool;

struct MemoryPage {
    // ── Identity ──────────────────────────────────────────────────────────────
    PageID        id{kInvalidPageID};
    BlockID       ownedByBlock{kInvalidBlockID};
    MemoryPool*   pool{nullptr};

    // ── Physical storage ──────────────────────────────────────────────────────
    void*         data{nullptr};        // raw tile; nullptr when Evicted / NoData
    size_t        dataSize{0};

    // ── Backing store ─────────────────────────────────────────────────────────
    // Opaque token assigned by the EvictionCallback when a page is saved.
    uint64_t      backingStoreToken{0};
    bool          hasBacking{false};

    // ── Rings ─────────────────────────────────────────────────────────────────
    RingNode      node;

    // ── State ─────────────────────────────────────────────────────────────────
    PageState     state{PageState::NoData};

    // ── Hold counts ───────────────────────────────────────────────────────────
    // A page with readHolds > 0 must not be evicted.
    // writeHolds > 0 also implies readHolds > 0.
    uint8_t       readHolds{0};
    uint8_t       writeHolds{0};

    // ─────────────────────────────────────────────────────────────────────────

    bool isHeld()      const { return readHolds > 0; }
    bool isFree()      const { return state == PageState::Free; }
    bool isEvictable() const {
        return !isHeld() &&
               (state == PageState::Clean ||
                state == PageState::InUse);
    }

    void holdForRead()  { ++readHolds; }
    void holdForWrite() { ++readHolds; ++writeHolds; }

    void unholdRead() {
        assert(readHolds > 0 && "unbalanced read unhold");
        --readHolds;
    }
    void unholdWrite() {
        assert(writeHolds > 0 && "unbalanced write unhold");
        --writeHolds;
        --readHolds;
    }

    // Called when the page was recently used; moves it to the front of the
    // global ref ring so it is the last candidate for eviction.
    void hintWillReuse(RingNode* refRingHead) {
        node.removeFromRefRing();
        node.addToRefRingFront(refRingHead);
    }

    // Called to mark this page as unlikely to be reused soon.
    void hintWontReuse(RingNode* refRingHead) {
        node.removeFromRefRing();
        node.addToRefRingBack(refRingHead);
    }

    void markDirty() {
        assert(state == PageState::InUse || state == PageState::Clean ||
               state == PageState::Dirty && "unexpected state for markDirty");
        state = PageState::Dirty;
    }
};

} // namespace memguard
