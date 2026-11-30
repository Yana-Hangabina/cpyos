#include "util/Shutdown.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalPowerManager.h>
#include <Logging.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "activities/RenderLock.h"
#include "components/themes/cpy/CpyDuckDraw.h"
#include "components/themes/cpy/cpy_duck_assets.h"
#include "fontIds.h"

namespace power_off {
namespace {
// Kept as a literal like the two shutdown screens it replaces: the English
// translation blob has 2 bytes of headroom and this text is not translated on
// the panel that shows it today.
constexpr const char* kPoweredOffLine = "已关机";
}  // namespace

void drawShutdownScreen(GfxRenderer& renderer) {
  // The panel is bistable, so this frame is what the device shows while it is
  // off (the vendor firmware draws a power-off wallpaper for the same reason).
  // Full GC16 so no card residue survives the transition.
  RenderLock lock;
  const int w = renderer.getScreenWidth();
  const int h = renderer.getScreenHeight();
  renderer.clearScreen();
  constexpr int kDuck = 200;
  const int duckX = (w - kDuck) / 2;
  const int duckY = h / 2 - kDuck - 24;
  cpy_duck::draw(renderer, cpy_duck_sleep_200, duckX, duckY);
  const int textW = renderer.getTextWidth(UI_12_FONT_ID, kPoweredOffLine, EpdFontFamily::BOLD);
  renderer.drawText(UI_12_FONT_ID, (w - textW) / 2, duckY + kDuck + 32, kPoweredOffLine, true,
                    EpdFontFamily::BOLD);
  renderer.displayBuffer(HalDisplay::FULL_REFRESH);
}

void shutdownNow(GfxRenderer& renderer) {
  LOG_ERR("PWR", "power-off screen; cutting power");
  drawShutdownScreen(renderer);
  const bool cut = powerManager.powerOff();
  if (cut) {
    // The PMU normally drops EN here; survive a USB cable that keeps us up long
    // enough to see the screen, then restart instead of running a device the
    // user (or the idle policy) asked to turn off.
    vTaskDelay(pdMS_TO_TICKS(900));
  } else {
    LOG_ERR("PWR", "no power-off path on this board; restarting instead");
  }
  esp_restart();
}

}  // namespace power_off