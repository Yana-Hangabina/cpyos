#pragma once

#include <cstdint>

// Deadline-based "this power gesture is already spoken for" gate.
//
// A wake/exit gesture and the main loop's power-button state machine observe the
// same physical key. The loop decides taps only after a continuity window, i.e.
// *after* the screen that consumed the press has already been popped, so
// "is the standby overlay still current?" can no longer tell it that the press
// was used. A deadline that outlives the deferred decision does, and it also
// swallows the PMU's ~110 ms release bounce without a second mechanism.
//
// Pure arithmetic on 32-bit millis(): both helpers are wrap-safe.
namespace power_gesture {

// Long enough to cover the main loop's 300 ms continuity window plus the PMU
// release bounce, short enough that a deliberate second press still works.
constexpr uint32_t kConsumeWindowMs = 1500;

inline bool activeAt(const uint32_t nowMs, const uint32_t blockedUntilMs) {
  return static_cast<int32_t>(nowMs - blockedUntilMs) < 0;
}

// Never shortens an existing window: overlapping consumers extend it.
inline uint32_t extended(const uint32_t blockedUntilMs, const uint32_t nowMs, const uint32_t durationMs) {
  const uint32_t candidate = nowMs + durationMs;
  return static_cast<int32_t>(candidate - blockedUntilMs) > 0 ? candidate : blockedUntilMs;
}

}  // namespace power_gesture