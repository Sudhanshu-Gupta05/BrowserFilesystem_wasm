#include "memguard/PressureHandler.hpp"
#include <algorithm>

namespace memguard {

// ─── Pressure classification ──────────────────────────────────────────────────

PressureLevel PressureHandler::currentLevel() const {
    uint64_t free = platformFreeBytes();
    if (free <= fThresholds.critical)  return PressureLevel::Critical;
    if (free <= fThresholds.imminent)  return PressureLevel::Imminent;
    if (free <= fThresholds.warning)   return PressureLevel::Warning;
    return PressureLevel::Okay;
}

// Mirrors AdvancedMemoryHandler::CanAllocate():
//   – already below critical → Critical
//   – allocating would breach critical → Imminent
//   – allocating would breach warning  → Warning
//   – plenty of headroom               → Okay
PressureLevel PressureHandler::canAllocate(uint64_t bytes) const {
    uint64_t free = platformFreeBytes();
    if (free <= fThresholds.critical || free < bytes)
        return PressureLevel::Critical;
    if (free < fThresholds.critical + bytes)
        return PressureLevel::Imminent;
    if (free < fThresholds.warning + bytes)
        return PressureLevel::Warning;
    return PressureLevel::Okay;
}

// ─── Proactive preparation ────────────────────────────────────────────────────
// Mirrors AdvancedMemoryHandler::PrepareForAllocation().
// The ScopedAdjustment guard prevents recursive calls from re-entering here.

void PressureHandler::prepareForAllocation(uint64_t requestedBytes, ReleaseFunc releaser) {
    if (ScopedAdjustment::isActive(*this)) return;
    if (!releaser) return;

    ScopedAdjustment guard(*this);
    PressureLevel status = canAllocate(requestedBytes);
    if (status == PressureLevel::Okay) return;

    // Scale target: for Critical, try to free 2× the requested size; for
    // lesser levels, free exactly enough to stay above the floor.
    uint64_t floor = (status == PressureLevel::Critical)
                     ? fThresholds.critical
                     : (status == PressureLevel::Imminent)
                       ? fThresholds.imminent
                       : fThresholds.warning;

    uint64_t free   = platformFreeBytes();
    uint64_t needed = (free < floor + requestedBytes)
                      ? (floor + requestedBytes - free)
                      : requestedBytes;

    if (status == PressureLevel::Critical) needed *= 2;

    releaser(needed, status);
}

// ─── Callback management ──────────────────────────────────────────────────────

PressureHandler::Handle PressureHandler::addCallback(PressureCallback cb) {
    std::lock_guard<std::mutex> lk(fCallbackMutex);
    Handle h = fNextHandle++;
    fCallbacks[h] = std::move(cb);
    return h;
}

void PressureHandler::removeCallback(Handle h) {
    std::lock_guard<std::mutex> lk(fCallbackMutex);
    fCallbacks.erase(h);
}

void PressureHandler::notify(PressureLevel level) {
    // Copy the map under the lock; call the callbacks outside to avoid
    // deadlock if a callback itself calls addCallback / removeCallback.
    decltype(fCallbacks) snapshot;
    {
        std::lock_guard<std::mutex> lk(fCallbackMutex);
        snapshot = fCallbacks;
    }
    for (auto& [h, cb] : snapshot)
        if (cb) cb(level);
}

} // namespace memguard
