#pragma once
// Host double for CrossPointSettings. `periodicFullRefresh` is the Display ->
// "Periodic full refresh" toggle the cadence helper consults; 1 keeps the
// trace's expectations (a due page actually cleans) while still exercising the
// demotion branch when a test sets it to 0.
inline struct {
  int periodicFullRefresh = 1;
  int getRefreshFrequency() const { return 3; }
} SETTINGS;