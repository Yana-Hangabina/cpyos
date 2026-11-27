#include <cstdio>
#include <cstdint>

#include "util/PowerGestureGate.h"

namespace {
int failures = 0;

void check(const bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL %s\n", what);
    ++failures;
  }
}
}  // namespace

int main() {
  using namespace power_gesture;

  // Before any consumer the gate is open.
  check(!activeAt(0, 0), "fresh gate is open at t=0");
  check(!activeAt(4999, 0), "open long after boot");

  // A consumed press blocks for the whole window, including the main loop's
  // 300 ms deferred decision and the PMU release bounce (~110 ms).
  const uint32_t now = 10000;
  const uint32_t until = extended(0, now, kConsumeWindowMs);
  check(until == now + kConsumeWindowMs, "window starts at now");
  check(activeAt(now, until), "blocked on the release frame");
  check(activeAt(now + 300, until), "blocked at the deferred tap decision");
  check(activeAt(now + kConsumeWindowMs - 1, until), "blocked just before expiry");
  check(!activeAt(now + kConsumeWindowMs, until), "open at the deadline");

  // Overlapping consumers never shorten an existing window.
  const uint32_t later = extended(until, now + 100, 50);
  check(later == until, "shorter overlap keeps the longer deadline");
  const uint32_t longer = extended(later, now + 100, kConsumeWindowMs);
  check(longer == now + 100 + kConsumeWindowMs, "longer overlap extends");

  // 32-bit wrap: a window that straddles the millis() rollover must still be
  // active on the "small" side and expire exactly on time.
  const uint32_t nearWrap = 0xFFFFFF00u;
  const uint32_t wrapUntil = extended(0, nearWrap, 0x400);  // 0xFFFFFF00 + 0x400 = 0x00000300
  check(activeAt(0xFFFFFEFFu, wrapUntil), "blocked before wrap");
  check(activeAt(0x10u, wrapUntil), "blocked after wrap");
  check(activeAt(0x2FFu, wrapUntil), "blocked one tick before the wrapped deadline");
  check(!activeAt(0x300u, wrapUntil), "expired exactly at the wrapped deadline");
  check(wrapUntil == 0x300u, "wrap arithmetic lands on 0x300");

  if (failures == 0) std::printf("power_gesture_gate: all checks passed\n");
  return failures == 0 ? 0 : 1;
}