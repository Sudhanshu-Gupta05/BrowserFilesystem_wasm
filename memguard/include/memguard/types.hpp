#pragma once

#include <cstdint>
#include <cstddef>
#include <functional>

namespace memguard {

// ─── ID types ────────────────────────────────────────────────────────────────
using PageID  = uint32_t;
using BlockID = uint32_t;

constexpr PageID  kInvalidPageID  = 0;
constexpr BlockID kInvalidBlockID = 0;

// ─── Page states (mirrors UVMCore RPageState) ────────────────────────────────
//
// Transition diagram:
//
//   NoData ──► Free ──► InUse ──► Dirty ──► Saving ──► Clean
//                ▲        │                               │
//                │        └── Evicted ◄───────────────────┘
//                │              │
//                └──────────────┘  (re-loaded)
//
enum class PageState : uint8_t {
    NoData,     // physical storage not yet assigned
    Free,       // has physical storage, not assigned to any block
    InUse,      // assigned to a block, contents unmodified since load
    Dirty,      // modified, not yet written to backing store
    Saving,     // async write to backing store in flight
    Clean,      // in RAM and matches backing store
    Evicted,    // backing store has the data; physical RAM released
    RingHead,   // sentinel node in a state ring (internal)
};

// ─── Memory pressure levels (mirrors AdvancedMemoryHandler::MemoryStatus) ────
enum class PressureLevel : uint8_t {
    Okay,       // free RAM well above all thresholds
    Warning,    // approaching the soft floor; begin soft eviction
    Imminent,   // one allocation would breach the floor
    Critical,   // already below the hard floor; aggressive eviction
};

// ─── Callback types ──────────────────────────────────────────────────────────
using PressureCallback   = std::function<void(PressureLevel)>;
using EvictionCallback   = std::function<bool(BlockID, void* data, size_t bytes)>;
using ReadyCallback      = std::function<void(BlockID, void* data, size_t bytes)>;

} // namespace memguard
