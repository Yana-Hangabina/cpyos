#include <cstdint>

// Read Pico's `armScanWatchdog`/`disarmScanWatchdog` live in its excluded
// src/main.cpp. This port has the same deadline/poll/restart watchdog for the
// windowed scan (HalDisplay.cpp), and both are armed before the scan and disarmed
// after it, so these entry points forward to it instead of doing nothing:
// lib/GfxRenderer/GfxRenderer.cpp and EpubReaderActivity call them around a
// windowed push, and a silent no-op there reads as "protected" while nothing is
// armed. The bound itself is unchanged -- the shared guard always disarms in the
// same straight-line scope it armed in, and the push paths keep their own pair.
extern "C" void plus_scanWatchdogArm(unsigned long ms);
extern "C" void plus_scanWatchdogDisarm(void);

void armScanWatchdog(uint32_t timeoutMs) { plus_scanWatchdogArm(timeoutMs); }
void disarmScanWatchdog() { plus_scanWatchdogDisarm(); }
