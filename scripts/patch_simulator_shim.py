#!/usr/bin/env python3
"""Add the firmware HAL methods the native simulator shim is missing.

The `crosspoint-simulator` dependency is pinned by PlatformIO and its shim
headers lag the firmware. The simulator env cannot put an include override
ahead of the library dep, so this pre-build script patches the installed shim
headers in place (idempotent, marker `CPYOS_SIM_OVERLAY`).

Only the simulator env runs it; device toolchains never load these files.
Delete the marker blocks (or the whole file) when the dependency pin ships the
same API.
"""
import os

MARK = "// CPYOS_SIM_OVERLAY"


def patch(path, anchor, insert, present=None):
    if not os.path.isfile(path):
        print(f"[sim-shim] skip missing {path}")
        return
    text = open(path, encoding="utf-8").read()
    if present is not None:
        if present in text:
            return
    elif MARK in text:
        return
    if anchor not in text:
        print(f"[sim-shim] anchor not found in {path}")
        return
    text = text.replace(anchor, anchor + "\n" + insert.replace("MARK", MARK), 1)
    open(path, "w", encoding="utf-8").write(text)
    print(f"[sim-shim] patched {path}")


def run(project, env_name):
    src = os.path.join(project, ".pio", "libdeps", env_name, "simulator", "src")

    patch(
        os.path.join(src, "HalPowerManager.h"),
        "  uint16_t getBatteryPercentage() const;",
        """  // MARK: firmware-only API, stubbed for the host build.
  uint16_t batteryDisplayPercent() const { return getBatteryPercentage(); }
  bool batteryPercentageKnown() const { return true; }
  bool isBatteryCharging() const { return false; }
  bool canStandbyLightSleep(const HalGPIO&) const { return false; }
  enum class LightSleepWakeReason : uint8_t { Timer, PowerButton, Failed };
  LightSleepWakeReason lightSleepFor(uint32_t) const { return LightSleepWakeReason::Timer; }
  static uint8_t lastLightSleepFailure() { return 0; }
  static int lastLightSleepError() { return 0; }
  struct BatteryTelemetry {
    bool valid = false;
    uint16_t millivolts = 0;
    uint16_t socPermille = 0;
    uint8_t chargeState = 0;
  };
  BatteryTelemetry readBatteryTelemetry() const { return {}; }
  const char* debugModeMutexHolderName() const { return "(sim)"; }""",
    )
    patch(
        os.path.join(src, "HalPowerManager.h"),
        "    explicit Lock();",
        "    // MARK: `quiet` only suppresses a device-only warning.\n"
        "    explicit Lock(bool) : Lock() {}",
        present="explicit Lock(bool)",
    )
    patch(
        os.path.join(src, "HalSystem.h"),
        "HeapInfo getHeapInfo();",
        "// MARK: firmware-only USB download mode (Plus); not available on host.\n"
        "inline bool supportsUsbDownloadMode() { return false; }\n"
        "inline bool rebootToUsbDownload() { return false; }",
    )
    patch(
        os.path.join(src, "HalDisplay.h"),
        "  void begin(bool seamless);",
        "  // MARK: firmware-only scan barrier (band/area pushes).\n"
        "  bool waitForScanIdle(int = 3000) const { return true; }\n"
        "  const char* getControllerName() const { return \"sim\"; }",
    )
    patch(
        os.path.join(src, "HalTiltSensor.h"),
        "  bool wasTiltedBack() { return false; }",
        "  // MARK: firmware motion gestures.\n"
        "  bool wasMotionForward() { return false; }\n"
        "  bool wasMotionBack() { return false; }",
    )
    patch(
        os.path.join(src, "HalStorage.h"),
        "  bool ready() const;",
        "  // MARK: firmware-only diagnostics.\n"
        '  const char* debugMutexHolderName() const { return "(sim)"; }',
    )


try:
    Import("env")  # noqa: F821 - defined by the PlatformIO SCons runner.

    run(env.subst("$PROJECT_DIR"), env.subst("$PIOENV"))
except NameError:
    run(os.environ["PROJECT_DIR"], os.environ["PIOENV"])
