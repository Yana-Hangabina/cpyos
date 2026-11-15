#include "plus_ai_key.h"

#include <Arduino.h>
#include <driver/gpio.h>

namespace plus_ai_key {
namespace {

constexpr gpio_num_t kPin = GPIO_NUM_61;
constexpr uint32_t kDebounceMs = 25;
constexpr uint32_t kLongMs = 500;
constexpr uint32_t kPollGapMs = 2000;

bool s_rawDown = false;
bool s_stableDown = false;
bool s_longFired = false;
bool s_armed = false;
uint32_t s_rawSince = 0;
uint32_t s_pressMs = 0;
uint32_t s_lastPollMs = 0;
Event s_injected = Event::None;

void reset(const bool down, const uint32_t nowMs) {
    s_rawDown = down;
    s_stableDown = down;
    s_longFired = false;
    s_rawSince = nowMs;
    s_pressMs = down ? nowMs : 0;
}

}  // namespace

void begin() {
    gpio_config_t cfg{};
    cfg.pin_bit_mask = 1ULL << static_cast<unsigned>(kPin);
    cfg.mode = GPIO_MODE_INPUT;
    cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    (void)gpio_config(&cfg);

    const uint32_t now = millis();
    const bool down = gpio_get_level(kPin) == 0;
    reset(down, now);
    // A key held at boot powered the unit on; do not turn that into a gesture.
    s_armed = !down;
    s_lastPollMs = now;
}

void clear() {
    const uint32_t now = millis();
    const bool down = gpio_get_level(kPin) == 0;
    reset(down, now);
    s_armed = !down;
    s_lastPollMs = now;
}

bool down() { return s_stableDown; }

void debugInject(const Event event) { s_injected = event; }

Event poll(const uint32_t nowMs) {
    if (s_injected != Event::None) {
        const Event event = s_injected;
        s_injected = Event::None;
        s_lastPollMs = nowMs;
        return event;
    }
    if (s_lastPollMs != 0 && nowMs - s_lastPollMs > kPollGapMs) {
        // Sleep or a long blocking write: the press may belong to another
        // context. Re-arm only after a released sample.
        clear();
        s_lastPollMs = nowMs;
        return Event::None;
    }
    s_lastPollMs = nowMs;

    const bool raw = gpio_get_level(kPin) == 0;
    if (raw != s_rawDown) {
        s_rawDown = raw;
        s_rawSince = nowMs;
    }
    if (!s_armed) {
        if (!raw && nowMs - s_rawSince >= kDebounceMs) {
            reset(false, nowMs);
            s_armed = true;
        }
        return Event::None;
    }
    if (nowMs - s_rawSince < kDebounceMs) {
        if (s_stableDown && !s_longFired && nowMs - s_pressMs >= kLongMs) {
            s_longFired = true;
            return Event::Long;
        }
        return Event::None;
    }
    if (raw == s_stableDown) {
        if (s_stableDown && !s_longFired && nowMs - s_pressMs >= kLongMs) {
            s_longFired = true;
            return Event::Long;
        }
        return Event::None;
    }

    s_stableDown = raw;
    if (raw) {
        s_pressMs = nowMs;
        s_longFired = false;
        return Event::None;
    }
    if (s_longFired) {
        s_longFired = false;
        return Event::None;
    }
    return (nowMs - s_pressMs) >= kDebounceMs ? Event::Short : Event::None;
}

}  // namespace plus_ai_key
