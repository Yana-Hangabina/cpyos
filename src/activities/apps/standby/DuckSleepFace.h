#pragma once

#include <SloppyDigits.h>

#include <cstdint>
#include <memory>

#include "StandbyFace.h"

// "Duck sleep" — the CPY default Standby face: hand-drawn HH:MM (the same
// sloppy digit engine as the clock face, for a consistent look) over the
// sleeping duck on a dithered water band, zzz included in the art.
class DuckSleepFace final : public StandbyFace {
 public:
  void onEnter() override;
  void onExit() override;
  TickResult tick() override;
  void render(GfxRenderer& renderer, const Rect& viewport) override;
  StrId titleId() const override;
  uint32_t secondsUntilNextWake() const override;

 private:
  // Fixed style seed: the face must look the same every time, unlike the
  // clock face where the shake gesture is the point.
  std::unique_ptr<sloppy::Style> style_;
  std::unique_ptr<sloppy::Seeds> seeds_;
  uint32_t startMs_ = 0;  // millis() anchor for the pre-sync fallback display
  int32_t lastMin_ = -1;  // last rendered minute tick
  int16_t lastTenMinuteBucket_ = -1;
};
