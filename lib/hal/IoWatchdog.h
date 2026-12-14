#pragma once

#include <cstdint>

namespace hal {

// Field failure (2026-12-04, Read Pico): a card that had fallen back to
// 1-bit/1000 kHz made one 2493 KB font read take ~21 s. The shared SdFat reader
// never blocks, so the idle task never ran and the task watchdog reset the
// device with TSK-08 ("loop heartbeat stopped for 10 s") -- which the field
// reads as a crash. A card-wide index walk (LibraryBuilder), an Epub build and
// a section file all have the same shape on such a card.
//
// The gate is pure arithmetic over a caller-supplied millisecond clock so a
// host test can prove both budgets without FreeRTOS; HalStorage.cpp owns the
// only vTaskDelay() call.
class IoWatchdogGate {
 public:
  // Hand the CPU over after this much continuous I/O. One tick per 100 ms costs
  // ~1% of throughput at any card speed and is what the Plus port already does.
  static constexpr uint32_t kIntervalMs = 100;
  // Backstop for clocks that are coarse or do not advance between bursts: many
  // short reads still give the idle task a turn. Sized so the added delay stays
  // far under 1% for small reads while bounding CPU work between yields.
  static constexpr uint32_t kCallBudget = 2048;

  // True when the caller must yield now. Call once per I/O operation.
  bool due(uint32_t nowMs) {
    if (++calls_ < kCallBudget && static_cast<uint32_t>(nowMs - lastYieldMs_) < kIntervalMs) return false;
    calls_ = 0;
    lastYieldMs_ = nowMs;
    return true;
  }

 private:
  uint32_t lastYieldMs_ = 0;
  uint32_t calls_ = 0;
};

}  // namespace hal