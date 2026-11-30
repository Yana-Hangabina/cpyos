#pragma once

#include <Arduino.h>
#include <BatteryMonitor.h>
#include <InputManager.h>
#include <Logging.h>
#include <freertos/semphr.h>

#include <cassert>

#include "HalGPIO.h"
#include "BatterySocFilter.h"

class HalPowerManager;
extern HalPowerManager powerManager;  // Singleton

class HalPowerManager {
  int normalFreq = 0;  // MHz
  bool isLowPower = false;

  mutable int _batteryCachedPercent = 0;         // Last read battery percentage (0-100)
  mutable unsigned long _batteryLastPollMs = 0;  // Timestamp of last battery read in milliseconds
  // Read Pico display filter (see BatterySocFilter.h): the PMU's SoC is the only
  // source; this only keeps it steady. Every other board reports raw readings.
  mutable BatterySocFilter _batterySocFilter;
  mutable bool _batteryEverKnown = false;  // a valid level has been read this session
  mutable bool _batteryTelemetryValid = false;
  mutable uint8_t _batteryChargeState = 0;   // PMU charge_state of the last poll

  enum LockMode { None, NormalSpeed };
  LockMode currentLockMode = None;
  // How many Lock objects are alive. The first one raises the clock, the last one
  // releases it: two independent holders are a normal state, not an error.
  uint8_t lockDepth = 0;
  SemaphoreHandle_t modeMutex = nullptr;
 public:
  // Serial-only diagnostics (see HalStorage::debugMutexHolderName).
  const char* debugModeMutexHolderName() const;
  // How many Lock holders are alive. Read without the mutex on purpose: this is a
  // diagnostic snapshot, and a dump that could block behind a holder is worse than
  // a count that is one tick stale.
  uint8_t debugLockDepth() const { return lockDepth; }
 private:  // Protect lock mode, clock transitions, and isLowPower

 public:
  enum class LightSleepWakeReason : uint8_t {
    Timer,        // the requested sleep window elapsed
    PowerButton,  // the PMU key produced an event
    Failed
  };

#if BOARD_HAS_PSRAM
  static constexpr int LOW_POWER_FREQ = 80;  // MHz
#else
  static constexpr int LOW_POWER_FREQ = 10;  // MHz
#endif
  static constexpr unsigned long IDLE_POWER_SAVING_MS = 3000;  // ms
  static constexpr unsigned long BATTERY_POLL_MS = 1500;       // ms

  void begin();

  // Control CPU frequency for power saving
  void setPowerSaving(bool enabled);

  // Setup wake up GPIO and enter deep sleep
  // Should be called inside main loop() to handle the currentLockMode
  void startDeepSleep(HalGPIO& gpio) const;

  // Cut power the way this board's "off" works: the PMU cooperates on Read Pico,
  // the panel PMIC pulses on the Plus port. Returns false when the board has no
  // such path, in which case the caller restarts instead of pretending the
  // device is off.
  bool powerOff() const;

  // True when this board can run a light-sleep cycle at all. Only the
  // runtime-selected X3 profiles and Read Pico have validated standby wake
  // wiring; every other target reports false. Read Pico's is valid whenever the
  // FCA9555 came up, and its wake set is armed in HalPowerManager.cpp (IOE INT#
  // GPIO41, low level) rather than from a GPIO power pin.
  bool canStandbyLightSleep(const HalGPIO& gpio) const;

  // Enter one light-sleep cycle. GPIO and timer wake sources are removed before returning.
  LightSleepWakeReason lightSleepFor(uint32_t seconds) const;
  // Why the most recent light-sleep attempt returned Failed (0 = not a failure):
  // 1 invalid request, 2 board not ready, 3 failed to arm GPIO wake,
  // 4 failed to arm the timer, 5 esp_light_sleep_start() error,
  // 6 too many non-key GPIO wakes, 7 unexpected wake cause,
  // 8 IOE INT# still asserted after draining.
  static uint8_t lastLightSleepFailure();
  // Raw esp_err_t from the last light-sleep failure (0 when none).
  static int lastLightSleepError();

  // Get battery percentage (range 0-100). Polls the gauge when the 1.5 s
  // throttle allows, so callers that need a reading (low-battery guards, OTA)
  // still work; chrome must use batteryDisplayPercent() instead so sampling
  // stays on the main loop.
  uint16_t getBatteryPercentage() const;

  // Cached display level, no sampling: safe to call from the render task.
  uint16_t batteryDisplayPercent() const;

  // False only until the first valid reading has been seen in this session.
  // A transient PMU miss after that keeps the last known level instead of
  // blinking a placeholder; the chrome draws an empty capsule (no digits) when
  // this is false, matching the vendor firmware's cleared percentage label.
  bool batteryPercentageKnown() const;

  // True while the battery is actually taking charge (Read Pico: the PMU's
  // charge-state says charging and the pack is not full). Falls back to USB
  // presence on boards that do not report a charge state, so the bolt is never
  // shown on a full pack.
  bool isBatteryCharging() const;

  // Raw pack telemetry for diagnostics (mV / PMU SOC / charge state). `valid`
  // is false on boards without a PMU or when the read/CRC fails.
  struct BatteryTelemetry {
    bool valid = false;
    uint16_t millivolts = 0;
    uint16_t socPermille = 0;
    uint8_t chargeState = 0;
  };
  BatteryTelemetry readBatteryTelemetry() const;

  // RAII helper class to manage power saving locks
  // Usage: create an instance of Lock in a scope to disable power saving, for example when running a task that needs
  // full performance. When the Lock instance is destroyed (goes out of scope), power saving will be re-enabled.
  class Lock {
    friend class HalPowerManager;
    bool valid = false;

   public:
    // The argument is accepted for source compatibility and ignored: nesting is
    // counted now, so a second holder is never dropped and there is nothing to be
    // quiet about. Kept because ~30 call sites pass it, and the case they were
    // distinguishing (a network request competing with a render pass) is exactly
    // the one counting fixes.
    explicit Lock(bool quiet = false);
    ~Lock();

    // Non-copyable and non-movable
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    Lock(Lock&&) = delete;
    Lock& operator=(Lock&&) = delete;
  };
};
