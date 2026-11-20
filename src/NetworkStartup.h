#pragma once

#include <WiFi.h>

#include <cstdint>

class GfxRenderer;

namespace NetworkStartup {

// Hold the radio for the lifetime of a network operation (TLS request, download,
// upload, web-server work). While a hold is active the idle timer cannot tear
// the radio down; the reference count makes nested transport guards safe.
void hold();
void releaseHold();

class ActivityGuard {
 public:
  ActivityGuard() { hold(); }
  ~ActivityGuard() { releaseHold(); }
  ActivityGuard(const ActivityGuard&) = delete;
  ActivityGuard& operator=(const ActivityGuard&) = delete;
};

// Renew the idle deadline. Safe from any task; cheap (two relaxed stores).
void noteActivity();

// Main-loop idle check. Releases a connected STA after the configured quiet
// period when no hold, background job, or web server is using it.
void pollIdle(uint32_t nowMs);

// One snapshot per network lifecycle transition; no persistent buffers.
void logMemory(const char* stage);

// Preserve render memory when PSRAM/internal SRAM headroom is healthy; otherwise
// release it before the Wi-Fi driver starts allocating.
void prepare(GfxRenderer& renderer);

// The only entry point for enabling STA/AP mode in application code.
bool setMode(GfxRenderer& renderer, wifi_mode_t mode);

// True when the internal heap can carry the Wi-Fi driver and its PHY/timer
// objects.  esp_wifi_start() allocates the PHY tracking timer from internal
// RAM through ESP_ERROR_CHECK, so when it fails the IDF aborts the whole
// device (reproduced 2026-11-20: a second Wi-Fi attempt in a session that had
// a PDF open -> `ESP_ERROR_CHECK failed: ESP_ERR_NO_MEM at phy_track_pll_init`
// -> reboot).  Ask before starting, and let the caller show a reason instead.
bool canAffiliate();

// Drop the radio entirely (disconnect, WIFI_OFF, driver deinit). Idempotent.
// This is the immediate path: sleep/standby and screens that explicitly must
// not keep the radio use it. Normal "connect and leave" screens leave the STA
// up; pollIdle() releases it after SETTINGS.wifiIdleTimeoutSeconds of no
// network activity.
void releaseRadio();

// Nested-safe SNTP suspension for a radio session. setMode() takes one hold and
// releaseRadio() drops it, so no caller has to remember: a pending NTP DNS
// query at the moment something clears the DNS cache (on association) is what
// trips lwIP's "Required to lock TCPIP core functionality" assert. Activities
// that must keep the clock off for longer hold their own nested suspension.
void suspendTimeSync();
void resumeTimeSync();

}  // namespace NetworkStartup
