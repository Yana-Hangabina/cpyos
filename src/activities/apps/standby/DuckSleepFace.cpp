#include "DuckSleepFace.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>
#include <SloppyDigits.h>
#include <time.h>

#include <cmath>
#include <cstdio>

#include "StandbyTime.h"
#include "components/themes/cpy/CpyDuckDraw.h"

namespace {
// Reproducible hand-drawn style for the face; any constant works, the seeds
// only need to be stable across boots.
constexpr uint32_t kStyleSeed = 0x5EED5EEDu;
constexpr float kTwoPi = 6.2831853f;
}  // namespace

void DuckSleepFace::onEnter() {
  style_ = makeUniqueNoThrow<sloppy::Style>();
  seeds_ = makeUniqueNoThrow<sloppy::Seeds>();
  if (!style_ || !seeds_) {
    LOG_ERR("STANDBY", "OOM allocating duck sleep state");
    return;  // TickResult::None / render skip work when null
  }
  sloppy::rollStyle(kStyleSeed, *style_);
  sloppy::prepareSeeds(kStyleSeed, *style_, *seeds_);
  startMs_ = millis();
  lastMin_ = -1;
}

void DuckSleepFace::onExit() {
  seeds_.reset();
  style_.reset();
}

StandbyFace::TickResult DuckSleepFace::tick() {
  if (!style_ || !seeds_) return TickResult::None;
  const uint32_t nowMin = standby_time::getMinuteTick(startMs_);
  if (static_cast<int32_t>(nowMin) == lastMin_) return TickResult::None;
  lastMin_ = static_cast<int32_t>(nowMin);

  const uint8_t currentBucket = standby_time::getTenMinuteBucket(startMs_);
  const bool cleanGhosting = standby_time::didTenMinuteBucketChange(lastTenMinuteBucket_, currentBucket);
  lastTenMinuteBucket_ = currentBucket;
  return cleanGhosting ? TickResult::RedrawWithGhostCleanup : TickResult::Redraw;
}

void DuckSleepFace::render(GfxRenderer& renderer, const Rect& viewport) {
  if (!style_ || !seeds_ || viewport.width <= 0 || viewport.height <= 0) return;

  unsigned hh = 0;
  unsigned mm = 0;
  standby_time::getNowHHMM(startMs_, hh, mm);
  char buf[8];
  std::snprintf(buf, sizeof(buf), "%02u:%02u", hh, mm);
  const sloppy::Bounds timeBounds{viewport.x, viewport.y, viewport.width, viewport.height / 2};
  sloppy::draw(renderer, *style_, *seeds_, buf, timeBounds);

  // Water band across the lower third, wave line on top of a light dither.
  const int waterTop = viewport.y + viewport.height * 2 / 3;
  constexpr int bandHeight = 40;
  const auto waveAt = [waterTop](const int x) {
    return waterTop + static_cast<int>(std::lround(3.0f * std::sin(static_cast<float>(x) * kTwoPi / 28.0f)));
  };
  for (int x = 0; x < viewport.width; ++x) {
    const int y0 = waveAt(x);
    renderer.fillRectDither(viewport.x + x, y0 + 1, 1, std::max(1, waterTop + bandHeight - y0 - 1), Color::LightGray);
    if (x + 1 < viewport.width) renderer.drawLine(viewport.x + x, y0, viewport.x + x + 1, waveAt(x + 1), true);
  }

  // Sleeping duck on the band; its waterline row is ~46/64 into the art.
  constexpr int duckSize = 200;
  const int duckX = viewport.x + (viewport.width - duckSize) / 2;
  const int duckY = waterTop - duckSize * 46 / 64;
  cpy_duck::draw(renderer, cpy_duck_sleep_200, duckX, duckY);
}

StrId DuckSleepFace::titleId() const { return StrId::STR_FACE_DUCK_SLEEP; }

uint32_t DuckSleepFace::secondsUntilNextWake() const {
  uint32_t sec;
  if (standby_time::isSynced()) {
    const time_t now = time(nullptr);
    sec = static_cast<uint32_t>(now % 60);
  } else {
    sec = static_cast<uint32_t>(((millis() - startMs_) / 1000u) % 60u);
  }
  const uint32_t remaining = (sec == 0) ? 60u : (60u - sec);
  return remaining < 1u ? 1u : remaining;
}
