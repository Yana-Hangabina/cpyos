#pragma once

#include "activities/Activity.h"

// Read-only, one-screen state report for field support (docs/plans
// 2026-11-26-..., §25.2 G4).
//
// Three field reports could not be decided without the serial log that a
// release user cannot produce: "boxes after using the network", "Wi-Fi fails
// everywhere", "English after the upgrade". Each of them is a fact about the
// state the device is in, and every fact below was already known to the
// firmware -- it just had no way to say it aloud. This page says it on the
// panel so a photograph carries the answer.
//
// Constraints that decide the shape:
//   * it must exist in release builds (no bench gate): the reporter runs one;
//   * no persistent indicator anywhere -- this is a page, not a status badge
//     (docs/plans §25.5 rule 6), and it leaves on Back/Confirm or after 30 s so
//     it cannot be left glowing on a resting e-ink panel;
//   * nothing allocates and nothing reads internal flash inside render(): the
//     render task's stack is in PSRAM (AGENTS §71), where a flash read trips
//     IDF's cache assert. Everything is gathered once from loop() (the UI task,
//     internal stack) into the fixed buffers below, and render() only draws.
class DiagnosticsActivity final : public Activity {
 public:
  // Exposed so the clipping helper in the .cpp sizes its buffer from the same
  // constants the member arrays use (same pattern as CrashActivity).
  static constexpr uint8_t kMaxLines = 24;
  static constexpr uint8_t kLineChars = 48;

  explicit DiagnosticsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Diagnostics", renderer, mappedInput) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  char lines_[kMaxLines][kLineChars] = {};
  uint8_t lineCount_ = 0;

  // True once collect() has run. Until then render() paints nothing, so the
  // page cannot flash an empty frame before the values are in hand.
  bool collected_ = false;
  uint32_t enteredMs_ = 0;
  uint32_t lastInputMs_ = 0;

  void collect();
  // snprintf into the next free line; silently drops overflow lines.
  void addf(const char* format, ...);
};