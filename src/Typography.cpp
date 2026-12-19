#include "Typography.h"

#include <GfxRenderer.h>
#include <SdCardFontSystem.h>

#include <algorithm>
#include <iterator>

#include "CrossPointSettings.h"
#include "ReaderFontSizes.h"
#include "SystemFontPack.h"
#include "UiRtlFontId.h"
#include "UiScriptFont.h"
#include "components/themes/BaseTheme.h"
#include "fontIds.h"

namespace typography {

namespace {
uint16_t g_layoutScalePermille = 1000;

uint8_t scalePoint(uint8_t designPoint, const uint16_t permille) {
  const int scaled = (static_cast<int>(designPoint) * permille + 500) / 1000;
  // The system pack registers 10..34pt faces. A 75% UI scale used to ask for
  // 8/9pt and fell back per glyph to different faces (mixed sizes inside one
  // label, an 8pt caption beside a 12pt core glyph). Never go below 10.
  return static_cast<uint8_t>(std::clamp(scaled, 10, 40));
}
}  // namespace

Points pointsFor(const Scale scale) {
  switch (scale) {
    case Scale::Compact:
      return {8, 10, 12, 14};
    case Scale::Standard:
      // Matches the ReadPico high-density UI spec (12/14/16 pt). The mock's
      // sub-12 pt labels read as too small once rendered on e-ink.
      return {12, 14, 16, 16};
    case Scale::Large:
      return {12, 14, 16, 16};
    case Scale::ExtraLarge:
    case Scale::Count:
    default:
      return {14, 16, 16, 16};
  }
}

Points pointsForCurrent(const Scale scale) {
  const Points design = pointsFor(scale);
  return {scalePoint(design.caption, g_layoutScalePermille), scalePoint(design.body, g_layoutScalePermille),
          scalePoint(design.title, g_layoutScalePermille), scalePoint(design.display, g_layoutScalePermille)};
}

std::size_t uiRolePointsFor(const Points points, UiRolePoint* out, const std::size_t capacity) {
#if !defined(CROSSPOINT_FONT_PACK_EMBEDDED)
  // C3 streams a single reader face and keeps the built-in 8pt UI subset, so
  // there are no pack role bindings for a supplement to follow.
  (void)points;
  (void)out;
  (void)capacity;
  return 0;
#else
  if (out == nullptr) return 0;
  const UiRolePoint roles[] = {
      {SMALL_FONT_ID, points.caption},
      {UI_10_FONT_ID, points.body},
      {UI_12_FONT_ID, points.title},
      {CONTROL_18_FONT_ID, points.title},
      // Large UI values (stats, games, web cards) follow the display role. The
      // reader's 18pt selection uses CJK_UI_18 instead, so it stays 18pt.
      {NOTOSANS_18_FONT_ID, points.display},
      // Status/estimate are single-line chrome; the caption size is what their
      // fixed bands were designed around.
      {READER_STATUS_FONT_ID, points.caption},
      {READER_ESTIMATE_FONT_ID, points.caption},
      // Paper cover templates draw at a fixed 10pt and must still reach the
      // reading-core supplement for glyphs outside the UI subset.
      {CJK_UI_10_FONT_ID, 10},
  };
  const std::size_t count = std::min(capacity, std::size(roles));
  for (std::size_t i = 0; i < count; ++i) out[i] = roles[i];
  return count;
#endif
}

int cjkFontIdForPointSize(const uint8_t pointSize) {
  switch (pointSize) {
    case 8:
      return CJK_UI_8_FONT_ID;
    case 10:
      return CJK_UI_10_FONT_ID;
    case 12:
      return CJK_UI_12_FONT_ID;
    case 14:
      return CJK_UI_14_FONT_ID;
    case 16:
      return CJK_UI_16_FONT_ID;
    case 18:
      return CJK_UI_18_FONT_ID;
    default:
      // The system pack registers a reader id for every 10..34pt face; UI
      // roles at a scaled size bind through it.
      if (pointSize >= 10 && pointSize <= 34) return CJK_READER_SIZE_FONT_ID(pointSize);
      return 0;
  }
}

size_t roleFontsFor(const uint8_t scaleIndex, RoleFont* out, const size_t capacity) {
  if (out == nullptr || capacity == 0) return 0;
  const Scale scale =
      scaleIndex < static_cast<uint8_t>(Scale::Count) ? static_cast<Scale>(scaleIndex) : Scale::Standard;
  const Points p = pointsForCurrent(scale);
  // NOTOSERIF_TITLE keeps its built-in serif design (Latin titles); it is a
  // supplement target only, so a Chinese title falls back to the reading core
  // instead of switching the whole line to the CJK sans.
  const RoleFont table[] = {
      {SMALL_FONT_ID, p.caption, true},
      {READER_STATUS_FONT_ID, p.caption, true},
      {READER_ESTIMATE_FONT_ID, p.caption, true},
      {BaseTheme::STATUS_NUMERIC_FONT_ID, p.caption, true},
      {UI_10_FONT_ID, p.body, true},
      {NOTOSERIF_12_FONT_ID, p.body, true},
      {UI_12_FONT_ID, p.title, true},
      {CONTROL_18_FONT_ID, p.title, true},
      {NOTOSERIF_14_FONT_ID, p.title, true},
      {NOTOSERIF_TITLE_FONT_ID, p.title, false},
      {NOTOSANS_18_FONT_ID, p.display, true},
      {NOTOSERIF_16_FONT_ID, p.display, true},
      {NOTOSERIF_18_FONT_ID, p.display, true},
  };
  size_t count = 0;
  for (const RoleFont& role : table) {
    if (count >= capacity) break;
    out[count++] = role;
  }
  return count;
}

namespace {

bool hasFace(const GfxRenderer& renderer, const int fontId) {
  return renderer.getFontMap().find(fontId) != renderer.getFontMap().end();
}

}  // namespace

void apply(GfxRenderer& renderer, const uint8_t scaleIndex) {
#if !defined(CROSSPOINT_SYSTEM_FONT_PACK)
  (void)renderer;
  (void)scaleIndex;
  return;
#else
  if (!system_font_pack::ready()) return;
  const Scale scale = scaleIndex < static_cast<uint8_t>(Scale::Count) ? static_cast<Scale>(scaleIndex) : Scale::Standard;
  // The theme's design point sizes scale with the renderer viewport; the
  // vector pack then supplies the matching native face for each role.
  g_layoutScalePermille = renderer.uiViewport().scalePermille;
  const Points points = pointsForCurrent(scale);

  // Load only the faces this target needs. A FreeType face keeps its own copy
  // of the font's cmap/loca/hmtx tables, so registering all six sizes at boot
  // is expensive on a PSRAM build and impossible on C3.
  uint8_t sizes[8];
  size_t sizeCount = 0;
  const auto wantSize = [&](const uint8_t pt) {
    // 8pt stays the built-in subset: it is the emergency fallback and must
    // never be replaced (a later scale change would otherwise leave no 8pt
    // family at all). Reader sizes above 18pt are loaded on demand too.
    if (pt < 8 || pt > READER_MAX_POINT_SIZE) return;
    if (std::find(sizes, sizes + sizeCount, pt) != sizes + sizeCount) return;
    if (sizeCount < std::size(sizes)) sizes[sizeCount++] = pt;
  };
#if defined(CROSSPOINT_FONT_PACK_EMBEDDED)
  // Full vector UI (Read Pico): the four role sizes plus 18 for the screens
  // that ask NOTOSANS_18 directly, and the current reader size.
  wantSize(points.caption);
  wantSize(points.body);
  wantSize(points.title);
  wantSize(points.display);
  // Compact density draws SMALL at 8pt. Register the vector face there too;
  // the built-in 3,500-glyph bitmap is not linked on embedded builds.
  wantSize(8);
  // Paper cover templates draw at a fixed 10pt independent of the UI scale.
  wantSize(10);
  wantSize(readerClampPointSizeToDevice(SETTINGS.fontPointSize));
#else
  // C3 has no PSRAM: one reader face at a time. The system UI keeps the
  // built-in 8pt CJK subset (its strings never contain unexpected glyphs);
  // the pack covers book text and titles at the reader size.
  wantSize(readerClampPointSizeToDevice(SETTINGS.fontPointSize));
#endif
  system_font_pack::configure(renderer, sizes, sizeCount);
  // Non-CJK UI scripts ride along as supplements at the same sizes.
  ui_script_font::begin();
  ui_script_font::configure(renderer, sizes, sizeCount);

#if defined(CROSSPOINT_FONT_PACK_EMBEDDED)
  RoleFont roles[16];
  const size_t roleCount = roleFontsFor(scaleIndex, roles, std::size(roles));
  for (size_t i = 0; i < roleCount; ++i) {
    if (!roles[i].bindPreferred) continue;
    const int cjkId = cjkFontIdForPointSize(roles[i].pointSize);
    if (cjkId != 0 && hasFace(renderer, cjkId)) renderer.setPreferredFont(roles[i].fontId, cjkId);
  }
#endif
  // removeFont() cleared the fallbacks that pointed at the placeholder ids.
  // Re-point every role at the 8pt built-in emergency face so an unusual
  // codepoint still draws something instead of an empty family.
  //
  // The backup slot restores the RTL/shaping chain that main.cpp wired before this ran.
  // Arabic text is shaped by lib/MiniBidi into presentation forms that neither app0 face
  // contains (0 codepoints in U+FB50-U+FDFF / U+FE70-U+FEFF), and the only face in the
  // image that does is the built-in RTL family -- so losing this binding does not merely
  // change a font, it boxes Arabic and Persian copy. Hebrew is unaffected: its letters
  // are drawn as stored. See src/UiRtlFontId.h.
  const int emergency = CJK_UI_8_FONT_ID;
  const int shaping = hasFace(renderer, ui_rtl::kFontId) ? ui_rtl::kFontId : 0;
  for (const int id : {SMALL_FONT_ID, UI_10_FONT_ID, UI_12_FONT_ID, CONTROL_18_FONT_ID, NOTOSANS_18_FONT_ID,
                       BaseTheme::STATUS_NUMERIC_FONT_ID,
                       NOTOSERIF_18_FONT_ID, CJK_UI_10_FONT_ID, CJK_UI_18_FONT_ID,
                       READER_STATUS_FONT_ID, READER_ESTIMATE_FONT_ID,
                       NOTOSANS_12_FONT_ID, NOTOSANS_14_FONT_ID, NOTOSANS_16_FONT_ID, NOTOSERIF_12_FONT_ID,
                       NOTOSERIF_14_FONT_ID, NOTOSERIF_16_FONT_ID}) {
    if (hasFace(renderer, id)) renderer.setFallbackFont(id, emergency, shaping);
  }
  for (uint8_t pt = 10; pt <= READER_MAX_POINT_SIZE; ++pt) {
    const int id = CJK_READER_SIZE_FONT_ID(pt);
    if (hasFace(renderer, id)) renderer.setFallbackFont(id, emergency, shaping);
  }
  // The page-title serif is supplement-only: it renders outside its curated
  // subset through its own fallback, which the removal above also drops. The
  // 8pt emergency face is not a substitute for it (it boxes the missing
  // characters), so re-point it at the UI body face the boot registration
  // uses (main.cpp / shell_demo). Without this every uiScale or font-scale
  // change turned page titles into .notdef boxes (Plus 125% capture
  // 2026-12-15).
  if (hasFace(renderer, NOTOSERIF_TITLE_FONT_ID)) renderer.setFallbackFont(NOTOSERIF_TITLE_FONT_ID, UI_12_FONT_ID);
#endif
#if CROSSPOINT_VECTOR_FONTS
  // Font Extras supplements follow the same scale as the roles above. Deriving
  // them here (not at each install site) is what keeps a rare-script glyph at
  // its row's size after the user changes uiFontScale.
  sdFontSystem.loadSupplementFonts(renderer, SETTINGS.fontPointSize);
#endif
}

}  // namespace typography
