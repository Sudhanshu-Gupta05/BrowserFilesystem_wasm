#pragma once
// Doubly-linked intrusive circular ring, directly modelled on UVMCore's
// RPageInfo fFwdStateLink / fBwdStateLink and fFwdRefLink / fBwdRefLink rings.
//
// Each node lives in exactly one StateRing and optionally one RefRing at a time.
// The ring head is a sentinel node whose state is PageState::RingHead.

#include "types.hpp"
#include <cassert>

namespace memguard {

struct RingNode {
    RingNode* fwdState{nullptr};
    RingNode* bwdState{nullptr};
    RingNode* fwdRef{nullptr};
    RingNode* bwdRef{nullptr};

    // Used only for sentinel ring-head nodes.
    void initAsHead() {
        fwdState = bwdState = this;
        fwdRef   = bwdRef   = this;
    }

    // Used for all regular (data) nodes before they are inserted into a ring.
    void initAsData() {
        fwdState = bwdState = nullptr;
        fwdRef   = bwdRef   = nullptr;
    }

    // ── State ring operations ─────────────────────────────────────────────────

    void addToStateRing(RingNode* head) {
        assert(fwdState == nullptr && bwdState == nullptr && "already in a state ring");
        RingNode* prev = head->bwdState;
        prev->fwdState  = this;
        fwdState        = head;
        bwdState        = prev;
        head->bwdState  = this;
    }

    void removeFromStateRing() {
        if (!fwdState) return;
        bwdState->fwdState = fwdState;
        fwdState->bwdState = bwdState;
        fwdState = bwdState = nullptr;
    }

    // ── LRU ref ring operations ────────────────────────────────────────────────
    // Adding to the *back* means least-recently-used.
    // Adding to the *front* means most-recently-used (HintWillReuse).

    void addToRefRingBack(RingNode* head) {
        assert(fwdRef == nullptr && bwdRef == nullptr && "already in ref ring");
        RingNode* prev = head->bwdRef;
        prev->fwdRef  = this;
        fwdRef        = head;
        bwdRef        = prev;
        head->bwdRef  = this;
    }

    void addToRefRingFront(RingNode* head) {
        assert(fwdRef == nullptr && bwdRef == nullptr && "already in ref ring");
        RingNode* next = head->fwdRef;
        head->fwdRef  = this;
        fwdRef        = next;
        bwdRef        = head;
        next->bwdRef  = this;
    }

    void removeFromRefRing() {
        if (!fwdRef) return;
        bwdRef->fwdRef = fwdRef;
        fwdRef->bwdRef = bwdRef;
        fwdRef = bwdRef = nullptr;
    }

    // Returns true if there are nodes other than the sentinel head.
    static bool hasEntries(const RingNode* head) {
        return head->fwdState != head;
    }

    // Returns the first real node after the sentinel, or nullptr if empty.
    static RingNode* firstInStateRing(RingNode* head) {
        RingNode* n = head->fwdState;
        return (n == head) ? nullptr : n;
    }

    static RingNode* firstInRefRing(RingNode* head) {
        RingNode* n = head->fwdRef;
        return (n == head) ? nullptr : n;
    }
};

} // namespace memguard
