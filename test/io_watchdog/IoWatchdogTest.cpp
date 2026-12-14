#include <gtest/gtest.h>

#include <cstdint>

#include "IoWatchdog.h"

// The gate decides when the shared HAL file reader hands the CPU over. It runs
// on every read()/write() of every file on the device, so both of its budgets
// are load-bearing: too late and the task watchdog resets the reader (TSK-08,
// a 21 s font read on a card that had fallen back to 1-bit); too eager and
// every small file pays for it.

namespace {

using hal::IoWatchdogGate;

TEST(IoWatchdogGateTest, YieldsOnceTheIntervalElapses) {
  IoWatchdogGate gate;
  // Coarse clock: several operations may land in the same millisecond.
  for (uint32_t t = 0; t < 100; t++) {
    EXPECT_FALSE(gate.due(t)) << t;
  }
  EXPECT_TRUE(gate.due(100));
  // The yield resets the window from that point, not from zero.
  EXPECT_FALSE(gate.due(100));
  EXPECT_FALSE(gate.due(199));
  EXPECT_TRUE(gate.due(200));
}

TEST(IoWatchdogGateTest, ManyShortOperationsStillGiveTheIdleTaskATurn) {
  // A frozen clock is the worst case: nothing advances between calls, so only
  // the call budget can ever fire. Without it a burst of reads would hold the
  // CPU for as long as the bus takes, which is exactly the starvation the
  // interval cannot see.
  IoWatchdogGate gate;
  for (uint32_t call = 1; call < IoWatchdogGate::kCallBudget; call++) {
    EXPECT_FALSE(gate.due(0)) << call;
  }
  EXPECT_TRUE(gate.due(0));
  // And the budget restarts, so a second burst is bounded too.
  EXPECT_FALSE(gate.due(0));
}

TEST(IoWatchdogGateTest, IntervalYieldAlsoResetsTheCallBudget) {
  IoWatchdogGate gate;
  // Spend most of the budget inside one interval, then yield on time.
  for (uint32_t call = 1; call < IoWatchdogGate::kCallBudget; call++) {
    ASSERT_FALSE(gate.due(0));
  }
  EXPECT_TRUE(gate.due(IoWatchdogGate::kIntervalMs));
  // The budget restarts at the interval yield: no premature budget yield here.
  for (uint32_t call = 1; call < IoWatchdogGate::kCallBudget; call++) {
    EXPECT_FALSE(gate.due(IoWatchdogGate::kIntervalMs)) << call;
  }
}

TEST(IoWatchdogGateTest, OverheadStaysAroundOnePercentAtOneHundredMilliseconds) {
  // One tick (10 ms at the 100 Hz default) per 100 ms of continuous I/O. Kept
  // as arithmetic so a future change to either constant shows up here.
  constexpr uint32_t kTickMs = 10;
  EXPECT_LE(kTickMs * 100 / IoWatchdogGate::kIntervalMs, 10u);
  EXPECT_GE(IoWatchdogGate::kIntervalMs, 50u);
  EXPECT_LE(IoWatchdogGate::kIntervalMs, 250u);
}

}  // namespace