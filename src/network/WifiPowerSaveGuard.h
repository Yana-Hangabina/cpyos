#pragma once

#include <Logging.h>

#include "NetworkStartup.h"

// Network transfers can run for minutes (OPDS crawls, plugin API calls, OTA
// streams). Modem sleep powers the radio down between DTIM beacons, which adds
// multi-second latency to TLS handshakes and can stall packets mid-transfer, so
// ask for power-save off for the duration of the exchange.
//
// Two things changed when this became a thin wrapper.
//
// It used to call esp_wifi_get_ps()/esp_wifi_set_ps() directly, which is a driver
// command on any worker task that runs a transfer -- concurrent with a screen's
// join or scan, and outside the gate NetworkStartup exists to prevent exactly
// that. The request now goes through NetworkStartup::requestNoModemSleep(), which
// is gated, and the driver-down case stays a request (docs/engineering/pdf-xip.md
// records that a set_ps before esp_wifi_start() is simply rejected).
//
// It also used to restore the previous mode on scope exit, which fought the
// project's own policy: modem sleep is meant to stay off for the whole boot
// because the power manager can pick the moment that creates the PHY PLL timer
// and aborts the machine when the internal heap cannot pay for it. Restoring
// MIN_MODEM put that code path back in force at the end of every fetch, so the
// restore is gone. The idle path re-asserts the policy and can prove it
// (NetworkStartup::enforceNoModemSleep, CMD:WIFIPS); this guard only stops a long
// transfer from being the moment the re-assertion is skipped, which is what
// NetworkStartup::hold() is for.
struct WifiPowerSaveGuard {
  WifiPowerSaveGuard() {
    NetworkStartup::hold();
    NetworkStartup::requestNoModemSleep();
  }
  ~WifiPowerSaveGuard() { NetworkStartup::releaseHold(); }
  WifiPowerSaveGuard(const WifiPowerSaveGuard&) = delete;
  WifiPowerSaveGuard& operator=(const WifiPowerSaveGuard&) = delete;
};
