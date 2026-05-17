#pragma once
// PressureHandler: system-RAM pressure detection and proactive response.
//
// Directly models AdvancedMemoryHandler from UVMCore:
//   – three thresholds (warning / imminent / critical) instead of one
//   – CanAllocate(size) → PressureLevel
//   – PrepareForAllocation(size) proactively calls pool->purgeUpTo()
//   – ScopedAdjustment prevents re-entrant release cascades (mirrors ScopedCounter)
//   – NotifyLowMemory() fires registered callbacks

#include "types.hpp"
#include <atomic>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <string>
#include <cstdint>

namespace memguard {

// ─── Platform-specific free RAM query ────────────────────────────────────────
// Implemented in src/platform/{Darwin,Linux,Windows}.cpp
uint64_t platformFreeBytes();

// ─── PressureHandler ─────────────────────────────────────────────────────────

class PressureHandler {
public:
    // Default thresholds mirror UVMCore's minimumThresholdRAM (800 MB) plus
    // two softer tiers. All values are system free-RAM bytes.
    struct Thresholds {
        uint64_t critical  = 200ULL * 1024 * 1024;   //  200 MB hard floor
        uint64_t imminent  = 500ULL * 1024 * 1024;   //  500 MB – one alloc would breach
        uint64_t warning   = 800ULL * 1024 * 1024;   //  800 MB soft floor (UVMCore value)
    };

    PressureHandler() = default;
    explicit PressureHandler(const Thresholds& t) : fThresholds(t) {}

    // ── Pressure queries ──────────────────────────────────────────────────────

    // Returns the current pressure level based on free system RAM.
    PressureLevel currentLevel() const;

    // Evaluates whether an allocation of `bytes` would push the system below
    // a threshold, and returns the resulting level.
    // Mirrors AdvancedMemoryHandler::CanAllocate().
    PressureLevel canAllocate(uint64_t bytes) const;

    // True if free RAM is already below the critical threshold.
    // Mirrors AdvancedMemoryHandler::HasLowMemory().
    bool isLow() const { return platformFreeBytes() <= fThresholds.critical; }

    // ── Proactive preparation ─────────────────────────────────────────────────
    // Call before any large allocation.  If the projected free RAM after the
    // allocation would breach a threshold, `releaser` is called with the
    // number of bytes to try to free.
    // Mirrors AdvancedMemoryHandler::PrepareForAllocation().
    using ReleaseFunc = std::function<uint64_t(uint64_t targetBytes, PressureLevel)>;
    void prepareForAllocation(uint64_t requestedBytes, ReleaseFunc releaser);

    // ── Callback registration ─────────────────────────────────────────────────
    using Handle = uint32_t;
    Handle addCallback(PressureCallback cb);
    void   removeCallback(Handle h);

    // Fire all registered callbacks with the current pressure level.
    void notify(PressureLevel level);

    // ── Re-entrancy guard (mirrors ScopedCounter) ─────────────────────────────
    // Prevents a release triggered by prepareForAllocation from recursing
    // back into prepareForAllocation.
    class ScopedAdjustment {
    public:
        explicit ScopedAdjustment(PressureHandler& ph) : fPh(ph) { ++fPh.fAdjustDepth; }
        ~ScopedAdjustment() { --fPh.fAdjustDepth; }
        static bool isActive(const PressureHandler& ph) { return ph.fAdjustDepth > 0; }
    private:
        PressureHandler& fPh;
    };

    // ── Thresholds ────────────────────────────────────────────────────────────
    const Thresholds& thresholds() const { return fThresholds; }
    void setThresholds(const Thresholds& t) { fThresholds = t; }

private:
    Thresholds     fThresholds;
    std::atomic<int> fAdjustDepth{0};

    mutable std::mutex fCallbackMutex;
    std::unordered_map<Handle, PressureCallback> fCallbacks;
    Handle fNextHandle{1};
};

} // namespace memguard
