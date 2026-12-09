#include "HalPowerManager.h"

#include <driver/gpio.h>
#include <esp_attr.h>

#include <cstdio>
#include <esp_log.h>
#include <esp_sleep.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "BackgroundWork.h"
#include "HalGPIO.h"
#include "PortRadioState.h"
#include "config.h"
#include "cpyos_sd.h"
#include "epd_board_metalio_eink4_plus.h"
#include "epdiy.h"
#include "plus_battery.h"
#include "plus_battery_filter.h"
// Included last: HalStorage.h defines the `Storage` singleton macro.
#include "HalStorage.h"

namespace {

constexpr const char* TAG = "PLUS-PWR";
plus_battery_sample_t s_sample{};
unsigned long s_lastPollMs = 0;
// Vendor display policy (docs/battery-soc-and-charge.md): voltage/current
// estimate, 60 s average, 5 % one-way steps, full-confirm hysteresis and a 3 s
// settle window. No use of the gauge's own (uncalibrated) SOC register.
plus_battery::SocDisplayPolicy s_soc;
bool s_lowWarned = false;
// Chrome state: the last level the policy actually reported, and whether one
// has ever been reported this session. The renderer reads these (never the
// gauge), so a repaint can no longer decide whether sampling happens at all.
int s_lastShownLevel = 100;
bool s_everKnown = false;

uint8_t s_lastFailure = static_cast<uint8_t>(HalPowerManager::LightSleepFailure::None);
int s_lastError = 0;
volatile uint32_t s_wakeSeq = 0;
volatile uint8_t s_wakeReason = 0;
bool s_debugAllowUsbSleep = false;
HalPowerManager::SleepGateFn s_sdGatePause = nullptr;
HalPowerManager::SleepGateFn s_sdGateResume = nullptr;

// Survives a panic reset but not a power loss. The shell reads it on the next
// boot: a stage number means the panic happened inside the park/sleep/restore
// sequence, which is otherwise invisible because the USB console is parked.
RTC_NOINIT_ATTR uint32_t s_sleepStage;
// Set when lightSleepFor() returns through its success path. The next boot
// turns it into a power.log line even if the activity panicked before any SD
// write could happen; a panic inside the park leaves it 0 and the stage instead.
RTC_NOINIT_ATTR uint32_t s_pendingWake;
RTC_NOINIT_ATTR uint32_t s_pendingWakeReason;

void setStage(const uint32_t stage) { s_sleepStage = stage; }

void noteWake(const HalPowerManager::LightSleepWakeReason reason) {
    s_wakeReason = static_cast<uint8_t>(reason);
    s_wakeSeq = s_wakeSeq + 1;
}

// Append one complete line to a sleep-evidence log. stdio comes first because it
// is the path the reference firmware uses; the storage wrapper (same FAT volume)
// is the fallback when stdio is unavailable in this component's link order.
bool appendLineToFile(const char* stdioPath, const char* halPath, const char* line, const size_t length) {
    FILE* f = fopen(stdioPath, "a");
    if (f != nullptr) {
        const bool written = fwrite(line, 1, length, f) == length;
        fclose(f);
        if (written) return true;
    }
    HalFile h = Storage.open(halPath, O_WRONLY | O_CREAT | O_APPEND);
    if (!h) return false;
    const bool ok = h.write(reinterpret_cast<const uint8_t*>(line), length) == length;
    h.close();
    return ok;
}

// Appended from the UI task after the board is restored, before control returns
// to the activity: a panic in that activity can no longer erase the evidence
// that the sleep/wake itself completed.
//
// Written to BOTH /.crosspoint/power.log and /.crosspoint/wake.log. Read Pico puts
// its sleep evidence in wake.log and this port put its own in power.log, so field
// tooling had to know which device it came from before it knew which file to look
// at. Neither name is renamed: a log already on a card keeps being read, and a
// support script can look for one name on either device. The line format stays
// this port's ("wake reason=..."), which is what its own reader expects.
bool appendWakeLine(const HalPowerManager::LightSleepWakeReason reason) {
    plus_battery_sample_t sample{};
    const bool have = PlusBattery_Read(&sample);
    char line[192];
    const int n = snprintf(line, sizeof(line), "wake reason=%u stage=%u ms=%lu mv=%d ma=%d soc=%d chg=%d\n",
                           static_cast<unsigned>(reason), static_cast<unsigned>(s_sleepStage),
                           static_cast<unsigned long>(millis()), have ? sample.millivolts : 0,
                           have ? sample.milliamps : 0, have ? sample.soc_percent : 0,
                           PlusBattery_IsCharging() ? 1 : 0);
    if (n <= 0) return false;
    const size_t length = static_cast<size_t>(n);
    const bool toPower = appendLineToFile("/sdcard/.crosspoint/power.log", "/.crosspoint/power.log", line, length);
    const bool toWake = appendLineToFile("/sdcard/.crosspoint/wake.log", "/.crosspoint/wake.log", line, length);
    return toPower || toWake;
}

void recordFailure(HalPowerManager::LightSleepFailure code, esp_err_t err) {
    s_lastFailure = static_cast<uint8_t>(code);
    s_lastError = static_cast<int>(err);
}

#if defined(CROSSPOINT_PLUS_PORT)

// Hardware that was parked before esp_light_sleep_start(). Every bit has a
// matching undo, and the undo runs in the vendor order on any failure path so a
// refused sleep never leaves the panel biased or the card unmounted.
enum : unsigned {
    kParkedSd = 1u << 0,
    kParkedTps = 1u << 1,
    kParkedBus = 1u << 2,
    kParkedEpd = 1u << 3,
    kMaskedKeys = 1u << 4,
    kWakePin = 1u << 5,
    kArmedWake = 1u << 6,
    kCutRails = 1u << 7,
    kLatchedBus = 1u << 8,
};

// Wake sources live in the always-on domain: map the 32-bit mask of the one
// pin we arm.
constexpr uint64_t kIntLineMask = 1ULL << static_cast<unsigned>(IO_EXPANDER_INT_GPIO);

// Vendor ordering: keys first (the expander must be back before any other I2C
// user), then the P14->P5 rails, then the EPD bus/LCD, then the card. Each step
// is attempted even when an earlier one failed, because a half-restored board is
// worse than a logged second failure.
bool restoreParkedHardware(unsigned applied, esp_err_t* firstError) {
    esp_err_t first = ESP_OK;
    auto note = [&first](esp_err_t err) {
        if (err != ESP_OK && first == ESP_OK) first = err;
    };

    if ((applied & (kMaskedKeys | kWakePin | kArmedWake)) != 0) {
        note(epd_board_metalio_eink4_plus_ioexp_restore_keys());
    }
    if ((applied & kCutRails) != 0) {
        note(epd_board_metalio_eink4_plus_sleep_restore_rails());
    }
    if ((applied & (kParkedBus | kLatchedBus)) != 0) {
        epd_board_metalio_eink4_plus_bus_restore();
    }
    if ((applied & kParkedSd) != 0) {
        if (!HalStorage::getInstance().restoreAfterLightSleep()) first = ESP_FAIL;
    }
    if (firstError != nullptr) *firstError = first;
    return first == ESP_OK;
}

// The expander INT# is open-drain (wired-OR with the accelerometer). Vendor
// policy: configure it as a pulled-up input and require it to settle high
// before arming EXT1 ANY_LOW, otherwise the wake source is already asserted and
// esp_light_sleep_start() would return immediately (or be rejected).
bool waitIntLineHigh() {
    gpio_set_direction(IO_EXPANDER_INT_GPIO, GPIO_MODE_INPUT);
    gpio_pullup_en(IO_EXPANDER_INT_GPIO);
    gpio_pulldown_dis(IO_EXPANDER_INT_GPIO);
    for (int i = 0; i < 30; ++i) {
        if (gpio_get_level(IO_EXPANDER_INT_GPIO) != 0) return true;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    ESP_LOGW(TAG, "GPIO%d still low after masking the expander", static_cast<int>(IO_EXPANDER_INT_GPIO));
    return false;
}

// Latched at the instant the CPU returns, i.e. while the rails are still dead
// and the expander still has P1.7 configured as an input. A press/release that
// happens within the wake latency is missed, which is why three samples are
// taken ~10 ms apart: the vendor firmware also treats a momentarily-low P1.7 as
// "the power key woke us".
bool readPowerKeyLowAtWake() {
    constexpr int kPort = EPD_IO_POWER >> 3;
    constexpr uint8_t kBit = static_cast<uint8_t>(1u << (EPD_IO_POWER & 7));
    for (int attempt = 0; attempt < 3; ++attempt) {
        uint8_t port = 0xFF;
        if (epd_board_metalio_eink4_plus_ioexp_read_port(kPort, &port) && (port & kBit) == 0) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

#endif  // CROSSPOINT_PLUS_PORT

}  // namespace

HalPowerManager powerManager;

void HalPowerManager::begin() {
    s_lastShownLevel = 100;
    s_everKnown = false;
    plus_battery_sample_t sample{};
    // Boot: the vendor policy waits 3 s for the load to settle before it shows a
    // level, so start the window here even before the first sample.
    s_soc.reset(millis());
    if (PlusBattery_Read(&sample)) {
        s_sample = sample;
        s_lastPollMs = millis();
        ESP_LOGI(TAG, "BQ27220 %d mV %d mA %d%% (chip SOC, not displayed)", sample.millivolts,
                 sample.milliamps, sample.soc_percent);
    } else {
        ESP_LOGW(TAG, "BQ27220 not answering; battery percentage unavailable");
    }
}

void HalPowerManager::startDeepSleep(HalGPIO& gpio) const { gpio.startDeepSleep(); }

bool HalPowerManager::powerOff() const {
    if (epd_current_board() == nullptr) return false;
    return epd_board_metalio_eink4_plus_power_off_pulse() == ESP_OK;
}

void HalPowerManager::setPowerSaving(bool enable) {
    // DFS is not available on this SoC build: esp_pm_configure accepts
    // 320/240 but the clock never leaves 320 (see BRINGUP 2026-11-12), so the
    // port keeps a fixed 320 MHz and this stays a no-op.
    (void)enable;
}

uint16_t HalPowerManager::getBatteryPercentage() const {
    const uint32_t now = millis();
    if (now - s_lastPollMs >= BATTERY_POLL_MS) {
        s_lastPollMs = now;
        plus_battery_sample_t sample{};
        // Valid means "the gauge answered and the voltage is plausible"; the
        // chip's own SOC register is deliberately NOT used (vendor doc: it is
        // uncalibrated for this cell).
        if (PlusBattery_Read(&sample) && sample.valid && sample.millivolts >= 2500 &&
            sample.millivolts <= 5000) {
            s_sample = sample;
            s_soc.update(static_cast<uint16_t>(sample.millivolts), sample.milliamps, now);
        } else {
            s_soc.noteReadFailure();
        }
    }
    if (!s_soc.known()) {
        // Not known yet (boot settle, or the gauge has missed three polls).
        // Keep the last measured level: threshold checks see an honest value,
        // and batteryPercentageKnown() (latched) decides whether the chrome
        // draws it. Never substitute a fabricated 100 here: during the 3 s
        // wake recalibration that would flash "100 %" on a half-empty pack.
        return static_cast<uint16_t>(s_lastShownLevel < 0 ? 0 : s_lastShownLevel);
    }
    const int level = s_soc.level();
    s_lastShownLevel = level;
    s_everKnown = true;
    if (level <= 3 && !s_soc.charging()) {
        if (!s_lowWarned) {
            s_lowWarned = true;
            ESP_LOGE(TAG, "battery critical: %d%% (%d mV); connect power", level, s_sample.millivolts);
        }
    } else if (level > 8) {
        s_lowWarned = false;
    }
    return static_cast<uint16_t>(level);
}

uint16_t HalPowerManager::batteryDisplayPercent() const {
    return static_cast<uint16_t>(s_lastShownLevel < 0 ? 0 : (s_lastShownLevel > 100 ? 100 : s_lastShownLevel));
}

bool HalPowerManager::batteryPercentageKnown() const { return s_everKnown; }

bool HalPowerManager::isBatteryCharging() const { return s_everKnown && s_soc.charging(); }

uint8_t HalPowerManager::lastLightSleepFailure() { return s_lastFailure; }

int HalPowerManager::lastLightSleepError() { return s_lastError; }

uint32_t HalPowerManager::wakeEventSequence() { return s_wakeSeq; }

uint8_t HalPowerManager::lastWakeReason() { return s_wakeReason; }

uint32_t HalPowerManager::sleepStage() { return s_sleepStage; }

void HalPowerManager::clearSleepStage() { s_sleepStage = 0; }

bool HalPowerManager::pendingWake(uint32_t* stage, uint8_t* reason) {
    if (s_pendingWake == 0) return false;
    if (stage != nullptr) *stage = s_sleepStage;
    if (reason != nullptr) *reason = static_cast<uint8_t>(s_pendingWakeReason);
    s_pendingWake = 0;
    return true;
}

void HalPowerManager::setDebugAllowUsbSleep(const bool allow) { s_debugAllowUsbSleep = allow; }

void HalPowerManager::setSdSleepGateHooks(SleepGateFn pause, SleepGateFn resume) {
    s_sdGatePause = pause;
    s_sdGateResume = resume;
}

void HalPowerManager::pauseSdWriters() {
    if (s_sdGatePause != nullptr) s_sdGatePause();
}

void HalPowerManager::resumeSdWriters() {
    if (s_sdGateResume != nullptr) s_sdGateResume();
}

bool HalPowerManager::debugUsbSleepAllowed() { return s_debugAllowUsbSleep; }

bool HalPowerManager::lightSleep(const HalGPIO& gpio) const {
    // There is no "nap for a few milliseconds" primitive on this board: the TCA
    // INT line is shared with the accelerometer, the panel PMIC must be parked,
    // and the SD card has to be unmounted first. Everything therefore goes
    // through lightSleepFor(); reporting success here would only hide a caller
    // that never parks anything.
    (void)gpio;
    recordFailure(LightSleepFailure::NotPorted, 0);
    return false;
}

bool HalPowerManager::canStandbyLightSleep(const HalGPIO& gpio) const {
#if defined(CROSSPOINT_PLUS_PORT)
    // Fail closed: every condition below is a state in which the park sequence
    // would either be pointless (USB power keeps the console alive and the rails
    // irrelevant) or unsafe (a live radio/worker/boot transaction touching I2C,
    // SPI or the card while the expander and the bus are masked).
    if (!epd_board_metalio_eink4_plus_ioexp_ok()) return false;  // no wake source
    if (epd_current_board() == nullptr) return false;
    if (gpio.isUsbConnected() && !s_debugAllowUsbSleep) return false;
    if (g_portRadioBusy) return false;  // radio bring-up/teardown in flight
    if (background_work::active()) return false;  // cache/comment/download worker
    // SD: either there is no card (nothing to quiesce) or the storage lock must
    // be free right now, i.e. no FAT transaction is in flight. Open handles are
    // parked and reopened by quiesceForLightSleep(), so reading a book no longer
    // blocks standby sleep.
    return HalStorage::getInstance().canParkForLightSleep();
#else
    (void)gpio;
    return false;
#endif
}

HalPowerManager::LightSleepWakeReason HalPowerManager::lightSleepFor(uint32_t seconds) const {
#if !defined(CROSSPOINT_PLUS_PORT)
    (void)seconds;
    return LightSleepWakeReason::Failed;
#else
    recordFailure(LightSleepFailure::None, 0);
    s_pendingWake = 0;
    if (seconds == 0) {
        recordFailure(LightSleepFailure::NotAllowed, 0);
        return LightSleepWakeReason::Failed;
    }
    if (!epd_board_metalio_eink4_plus_ioexp_ok() || epd_current_board() == nullptr) {
        recordFailure(LightSleepFailure::NotAllowed, ESP_ERR_INVALID_STATE);
        return LightSleepWakeReason::Failed;
    }

    unsigned applied = 0;
    // Hold every background SD writer off the card from before the FATFS park
    // until after the wake remount. Without this the mirror's periodic write can
    // still own the volume lock when the unmount runs, which asserts in
    // _lock_close and panics the whole device (field: stage 12, 5th wake).
    struct SdGateGuard {
        SdGateGuard() {
            if (s_sdGatePause != nullptr) s_sdGatePause();
        }
        ~SdGateGuard() {
            if (s_sdGateResume != nullptr) s_sdGateResume();
        }
    } sdGateGuard;
    // Restores whatever was parked and reports Failed. Used only before the CPU
    // actually sleeps: after a successful wake the restore runs on its own so a
    // single failing step still gets logged with its own code.
    auto abortPark = [&applied](LightSleepFailure code, esp_err_t err) {
        esp_err_t restoreErr = ESP_OK;
        restoreParkedHardware(applied, &restoreErr);
        // A refused attempt must not leave VDD_SDIO forced on for the rest of
        // the boot (the successful path restores AUTO after waking).
        (void)esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_AUTO);
        recordFailure(code, err);
        noteWake(LightSleepWakeReason::Failed);
        appendWakeLine(LightSleepWakeReason::Failed);
        ESP_LOGW(TAG, "light sleep refused at %u (err=%d, restore=%d)", static_cast<unsigned>(code),
                 static_cast<int>(err), static_cast<int>(restoreErr));
        return LightSleepWakeReason::Failed;
    };

    // 1. SD quiescence: flush + close every open file under the storage lock.
    //    The handles are reopened at their saved offsets on the way back, so
    //    an open book no longer prevents sleep. Failing here means the card
    //    cannot be proven safe, so never sleep.
    setStage(1);
    if (!HalStorage::getInstance().quiesceForLightSleep()) {
        return abortPark(LightSleepFailure::SdPark, ESP_FAIL);
    }
    applied |= kParkedSd;

    // 2. Panel PMIC to SLEEP, then park the parallel bus (vendor order).
    setStage(2);
    esp_err_t err = epd_board_metalio_eink4_plus_tps_enter_sleep();
    if (err != ESP_OK) return abortPark(LightSleepFailure::TpsSleep, err);
    applied |= kParkedTps;

    setStage(3);
    epd_board_metalio_eink4_plus_bus_hold_low();
    applied |= kParkedBus;

    // 3. The epdiy power-off the display driver itself uses at the end of every
    //    push: keeps VCOM/PWRUP de-asserted while the rails go away.
    setStage(4);
    epd_poweroff();
    applied |= kParkedEpd;

    // 4. Expander: TPS pins low, keys idle high, P1.7 sampled as an input.
    setStage(5);
    err = epd_board_metalio_eink4_plus_ioexp_mask_for_sleep();
    if (err != ESP_OK) return abortPark(LightSleepFailure::IoExpMask, err);
    applied |= kMaskedKeys;

    setStage(6);
    if (!epd_board_metalio_eink4_plus_ioexp_enable_power_wake_pin()) {
        return abortPark(LightSleepFailure::PowerWakePin, ESP_ERR_INVALID_STATE);
    }
    applied |= kWakePin;

    setStage(7);
    if (!waitIntLineHigh()) return abortPark(LightSleepFailure::IntLineLow, ESP_ERR_TIMEOUT);

    // 5. Wake sources: EXT1 ANY_LOW on the expander INT plus the timer.
    setStage(8);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    // The PDF engine and any open document live in PSRAM, which sits on
    // VDD_SDIO. IDF may power that domain down in light sleep; keep it on so the
    // mapping is still valid on wake. Failure is fatal to the attempt: sleeping
    // with an unretained PSRAM would execute garbage on the next PDF open.
    {
        const esp_err_t pdErr = esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_ON);
        if (pdErr != ESP_OK) return abortPark(LightSleepFailure::PdConfig, pdErr);
    }
    if (!esp_sleep_is_valid_wakeup_gpio(IO_EXPANDER_INT_GPIO)) {
        return abortPark(LightSleepFailure::WakeConfig, ESP_ERR_INVALID_ARG);
    }
    err = esp_sleep_enable_ext1_wakeup_io(kIntLineMask, ESP_EXT1_WAKEUP_ANY_LOW);
    if (err != ESP_OK) return abortPark(LightSleepFailure::WakeConfig, err);
    setStage(9);
    err = esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(seconds) * 1000000ULL);
    if (err != ESP_OK) return abortPark(LightSleepFailure::TimerConfig, err);
    applied |= kArmedWake;

    // 6. Cut the shared peripheral rails (P5 then P14) and latch the parked EPD
    //    pads. Ordering and registration of the restore responsibility follow
    //    the vendor policy: mark first, then cut, because a failed write may
    //    already have changed some outputs.
    setStage(10);
    applied |= kCutRails;
    err = epd_board_metalio_eink4_plus_sleep_cut_rails();
    if (err != ESP_OK) return abortPark(LightSleepFailure::RailCut, err);
    epd_board_metalio_eink4_plus_bus_latch_for_sleep();
    applied |= kLatchedBus;

    // 7. Sleep. The UI task owns this call (never the render task): the park
    //    sequence drives I2C/GPIO directly.
    setStage(11);
    const esp_err_t sleepErr = esp_light_sleep_start();
    setStage(12);
    // Bitmap form: esp_sleep_get_wakeup_cause() is deprecated in IDF 6.x.
    const uint32_t causes = esp_sleep_get_wakeup_causes();
    const bool wokeOnExt1 = (causes & (1u << ESP_SLEEP_WAKEUP_EXT1)) != 0;

    // 8. Wake. P1.7 must be sampled before ioexp_restore_keys() re-configures
    //    the key ports, and while the rails are still dead. kiikoread requires
    //    two low samples 30 ms apart before inheriting a key: a single sample of
    //    a released contact can read low inside the wake latency.
    bool powerKeyLow = readPowerKeyLowAtWake();
    if (powerKeyLow) {
        vTaskDelay(pdMS_TO_TICKS(30));
        powerKeyLow = readPowerKeyLowAtWake();
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    // Restore the default policy now that the mapping has survived the sleep.
    (void)esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_AUTO);

    esp_err_t restoreErr = ESP_OK;
    const bool restored = restoreParkedHardware(applied, &restoreErr);
    if (sleepErr != ESP_OK) {
        recordFailure(LightSleepFailure::SleepStart, sleepErr);
        noteWake(LightSleepWakeReason::Failed);
        appendWakeLine(LightSleepWakeReason::Failed);
        ESP_LOGW(TAG, "light sleep returned %s", esp_err_to_name(sleepErr));
        return LightSleepWakeReason::Failed;
    }
    if (!restored) {
        recordFailure(LightSleepFailure::Restore, restoreErr);
        noteWake(LightSleepWakeReason::Failed);
        appendWakeLine(LightSleepWakeReason::Failed);
        ESP_LOGE(TAG, "wake restore failed (%s); SD/rails may be incomplete",
                 esp_err_to_name(restoreErr));
        return LightSleepWakeReason::Failed;
    }
    setStage(13);
    // Vendor policy: after a standby wake, hide the level again, let the wake
    // load settle, then recalibrate (a multi-step jump is allowed because the
    // pack may have charged or drained while the panel was parked).
    s_soc.resetForWake(millis());

    // A bare GPIO2 wake is NOT a power key: the accelerometer shares that line,
    // and a key released inside the wake latency reads high here. Only an EXT1
    // wake with P1.7 actually low is reported as PowerButton.
    if (wokeOnExt1 && powerKeyLow) {
        recordFailure(LightSleepFailure::None, 0);
        noteWake(LightSleepWakeReason::PowerButton);
        setStage(appendWakeLine(LightSleepWakeReason::PowerButton) ? 15 : 14);
        s_pendingWake = 1;
        s_pendingWakeReason = static_cast<uint32_t>(LightSleepWakeReason::PowerButton);
        ESP_LOGI(TAG, "light sleep woke on the power key");
        return LightSleepWakeReason::PowerButton;
    }
    recordFailure(LightSleepFailure::None, 0);
    noteWake(LightSleepWakeReason::Timer);
    setStage(appendWakeLine(LightSleepWakeReason::Timer) ? 15 : 14);
    s_pendingWake = 1;
    s_pendingWakeReason = static_cast<uint32_t>(LightSleepWakeReason::Timer);
    ESP_LOGI(TAG, "light sleep woke on %s", wokeOnExt1 ? "GPIO2 (not the key)" : "timer");
    return LightSleepWakeReason::Timer;
#endif
}

HalPowerManager::Lock::Lock(bool /*quiet*/) {}
HalPowerManager::Lock::~Lock() {}
