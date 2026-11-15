#include "HalPowerManager.h"

#include <esp_log.h>

#include "HalGPIO.h"
#include "plus_battery.h"
#include "plus_battery_filter.h"

namespace {

constexpr const char* TAG = "PLUS-PWR";
plus_battery_sample_t s_sample{};
unsigned long s_lastPollMs = 0;
plus_battery::PercentFilter s_percent;
bool s_lowWarned = false;

}  // namespace

HalPowerManager powerManager;

void HalPowerManager::begin() {
    plus_battery_sample_t sample{};
    if (PlusBattery_Read(&sample)) {
        s_sample = sample;
        s_lastPollMs = millis();
        ESP_LOGI(TAG, "BQ27220 %d mV %d mA %d%%", sample.millivolts, sample.milliamps,
                 sample.soc_percent);
    } else {
        ESP_LOGW(TAG, "BQ27220 not answering; battery percentage unavailable");
    }
}

void HalPowerManager::startDeepSleep(HalGPIO& gpio) const { gpio.startDeepSleep(); }

void HalPowerManager::setPowerSaving(bool enable) {
    // DFS is not available on this SoC build: esp_pm_configure accepts
    // 320/240 but the clock never leaves 320 (see BRINGUP 2026-11-12), so the
    // port keeps a fixed 320 MHz and this stays a no-op.
    (void)enable;
}uint16_t HalPowerManager::getBatteryPercentage() const {
    if (millis() - s_lastPollMs >= BATTERY_POLL_MS) {
        plus_battery_sample_t sample{};
        if (PlusBattery_Read(&sample)) {
            s_sample = sample;
        }
        s_lastPollMs = millis();
    }
    if (!s_sample.valid) {
        return 100;  // unknown: show full rather than a false empty warning
    }
    // The BQ27220 reports a real state of charge. The voltage curve is only a
    // fallback: Li-ion sits between 3.7 and 4.0 V for most of its range, so a
    // millivolt-derived percentage reads ~100 % until the pack is nearly empty.
    const int raw = (s_sample.soc_percent >= 0 && s_sample.soc_percent <= 100)
                        ? s_sample.soc_percent
                        : PlusBattery_PercentFromMillivolts(s_sample.millivolts);
    // Vendor firmware applies a dead band to its voltage-derived SOC; the same
    // idea keeps the status bar from flickering, and a critical pack still warns
    // once (the vendor cuts the BATFET at 3.1 V; this port has no such cutoff
    // yet, so the warning is the safety net).
    const bool charging = PlusBattery_IsCharging();
    if (raw <= 3 && !charging) {
        if (!s_lowWarned) {
            s_lowWarned = true;
            ESP_LOGE(TAG, "battery critical: %d%% (%d mV); connect power", raw, s_sample.millivolts);
        }
    } else if (raw > 8) {
        s_lowWarned = false;
    }
    return static_cast<uint16_t>(s_percent.update(raw));
}

HalPowerManager::Lock::Lock(bool /*quiet*/) {}
HalPowerManager::Lock::~Lock() {}
