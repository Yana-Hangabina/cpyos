#include "FontHealth.h"

#include <Arduino.h>

#include <FaultLog.h>
#include <GfxRenderer.h>

#include <cstring>

#include "CrossPointSettings.h"
#include "FontRestorePolicy.h"
#include "Logging.h"
#include "NetworkStartup.h"
#include "SdCardFontSystem.h"
#include "Typography.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"
#include "BackgroundWork.h"
#include "fontIds.h"

namespace font_health {
namespace {

// The roles every UI screen draws through. If one of these is not registered,
// the text that uses it renders as nothing (not tofu -- tofu means the face
// exists and lacks the codepoint), which is the "settings labels blank" report.
constexpr int kUiRoles[] = {UI_10_FONT_ID, UI_12_FONT_ID, SMALL_FONT_ID, CONTROL_18_FONT_ID};

bool anyRoleMissing(GfxRenderer& renderer) {
  RenderLock lock;
  for (const int id : kUiRoles) {
    if (!renderer.isFontRegistered(id)) return true;
  }
  return false;
}

void restoreReclaimedFonts(GfxRenderer& renderer, ActivityManager& activityManager) {
  font_restore::Situation situation;
  situation.pending = NetworkStartup::renderMemoryRestorePending();
  situation.radioIdle = NetworkStartup::radioIdle();
  situation.stationClaimed = NetworkStartup::stationClaimed();
  situation.networkHeld = NetworkStartup::networkHeld() || background_work::active();
  situation.elapsedMs = static_cast<uint32_t>(millis() - NetworkStartup::renderMemoryArmedAtMs());
  if (!font_restore::due(situation)) return;

  NetworkStartup::clearRenderMemoryRestore();
  const unsigned long reloadStart = millis();
  {
    // The independent render task shares the font maps and resident font objects.
    RenderLock lock;
    sdFontSystem.ensureLoaded(renderer);
    // unloadAll() cleared the role->pack bindings (SdCardFontManager), and the
    // reclaim path has no other owner that re-applies them: without this the
    // labels that draw with the smallText role stay blank until some screen
    // happens to re-apply typography. Idempotent and cheap.
    typography::apply(renderer, SETTINGS.uiFontScale);
  }
  // INFO, not DBG: this is the line that proves the reclaim was reverted, and the
  // serial default level hides debug output (the 0.8.2 report was a missing
  // revert nobody could see).
  LOG_INF("MAIN", "render memory reclaimed for the network was given back: %lu ms",
          static_cast<unsigned long>(millis() - reloadStart));
#if CROSSPOINT_VECTOR_FONTS
  if (!sdFontSystem.hasSupplementFonts()) {
    // Nothing could be stood up (usually PSRAM). Keep the pairing armed with a
    // fresh timestamp so a later quiet window tries again; re-arming is what
    // stops this from spinning the reload on every loop pass.
    LOG_ERR("MAIN", "reload left no font supplement registered; retrying in a later quiet window");
    NetworkStartup::rearmRenderMemoryRestore();
  }
#endif
  activityManager.requestUpdate();
}

void repairUnboundRoles(GfxRenderer& renderer, ActivityManager& activityManager) {
  const unsigned long repairStart = millis();
  {
    RenderLock lock;
    sdFontSystem.ensureLoaded(renderer);
    typography::apply(renderer, SETTINGS.uiFontScale);
  }
  const bool stillMissing = anyRoleMissing(renderer);
  LOG_ERR("MAIN", "UI font roles were unbound; rebuilt in %lu ms%s", static_cast<unsigned long>(millis() - repairStart),
          stillMissing ? " (still incomplete: system font pack unavailable)" : "");
  fault::raise(fault::Code::FontRolesRebuilt, stillMissing ? 1u : 0u);
  activityManager.requestUpdate();
}

}  // namespace

void tick(GfxRenderer& renderer, ActivityManager& activityManager) {
  static uint32_t nextRestoreMs = 0;
  static uint32_t nextRoleCheckMs = 0;
  const uint32_t now = millis();

  if (static_cast<int32_t>(now - nextRestoreMs) >= 0) {
    nextRestoreMs = now + 500;
    restoreReclaimedFonts(renderer, activityManager);
  }

  if (static_cast<int32_t>(now - nextRoleCheckMs) >= 0) {
    nextRoleCheckMs = now + 1000;
    if (anyRoleMissing(renderer)) repairUnboundRoles(renderer, activityManager);
  }
}

}  // namespace font_health