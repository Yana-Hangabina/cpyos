#include "CpyTheme.h"

#include <InvokeCallback.h>
#include "booksource/BookSource.h"

#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <PanelInsets.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iterator>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "I18n.h"
#include "InxItemLayout.h"
#include "components/HeaderBackTapTarget.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "components/icons/customListIcons.h"
#include "components/icons/inx_apps.h"
#include "components/icons/listIcons.h"
#include "CpyClockDraw.h"
#include "CpyDuckDraw.h"
#include "cpy_empty_illustration.h"
#include "cpy_sleep_scene.h"
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
#include "components/icons/cpyV2ChromeIcons.h"
#include "components/icons/search32.h"
#include "components/icons/uiChromeIcons.h"
#else
#include "components/icons/inx_tabs.h"
#endif
#include "fontIds.h"
#include "util/TimeUtils.h"

namespace {
// The tab glyphs are 56x56 bitmaps (icon_tab_*_56) — the drawing stride must
// match them exactly.
constexpr int kIconSize = UiHighDpiProfile::enabled ? 35 : 38;
constexpr int kTabBarLabelGap = 1;
constexpr int kIndicatorWidth = 56;
constexpr int kIndicatorHeight = 4;
constexpr int kRowPadding = 32;
constexpr int kListIconSize = 24;
constexpr int kMenuIconSize = 32;
constexpr int kIconGap = 10;
constexpr int kMaxValueWidth = 240;
constexpr int kChipPadX = 24;
constexpr int kChipGap = 14;
// Editorial v2 scroll gutter: 18 px at the 372 px mockup, 33 px at 684.
// drawSideScrollBar paints an 11 px thumb 9 px in from the right edge; the
// reserve keeps text and values clear of that zone.
constexpr int kScrollReserve = UiHighDpiProfile::enabled ? 33 : 10;
constexpr int kSelectionBarWidth = UiHighDpiProfile::enabled ? 7 : 4;

#ifndef CROSSMUX_UI_PROFILE_HIGH_DPI
void drawIconBits(const GfxRenderer& renderer, const uint8_t* icon, const int x, const int y) {
  renderer.drawMaskAA(icon, kIconSize, kIconSize, x, y, kIconSize, kIconSize, true, true);
}

UIIcon uiIconForTab(const MainTab tab) {
  switch (tab) {
    case MainTab::Recent:
      return UIIcon::Recent;
    case MainTab::Library:
      return UIIcon::Library;
    case MainTab::Settings:
      return UIIcon::Settings;
    case MainTab::Apps:
      return UIIcon::Apps;
    case MainTab::None:
      return UIIcon::None;
  }
  return UIIcon::None;
}

const uint8_t* iconForTab(const MainTab tab) {
  switch (tab) {
    case MainTab::Recent:
      return InxRecentTabIcon;
    case MainTab::Library:
      return InxLibraryTabIcon;
    case MainTab::Settings:
      return InxSettingsTabIcon;
    case MainTab::Apps:
      return InxAppsTabIcon;
    case MainTab::None:
      return nullptr;
  }
  return nullptr;
}
#endif

#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
// Editorial v2 tab glyphs: 35 px line art (19 css in the mock) at two stroke
// weights, so the active tab is bolder rather than re-coloured.
const freeink::Icon* highDpiTabIcon(const MainTab tab, const bool active) {
  switch (tab) {
    case MainTab::Recent:
      return active ? &cpy2_tab_home_active_35 : &cpy2_tab_home_35;
    case MainTab::Library:
      return active ? &cpy2_tab_shelf_active_35 : &cpy2_tab_shelf_35;
    case MainTab::Apps:
      return active ? &cpy2_tab_search_active_35 : &cpy2_tab_search_35;
    case MainTab::Settings:
      return active ? &cpy2_tab_me_active_35 : &cpy2_tab_me_35;
    case MainTab::None:
      return nullptr;
  }
  return nullptr;
}
#endif

const char* tabLabel(const size_t index) {
  static constexpr StrId kLabels[] = {StrId::STR_HOME_SHORTCUT, StrId::STR_LIBRARY, StrId::STR_FIND_BOOKS,
                                      StrId::STR_MINE};
  return index < std::size(kLabels) ? I18N.get(kLabels[index]) : "";
}

bool batteryPercentageVisible() {
  return SETTINGS.hideBatteryPercentage != CrossPointSettings::HIDE_BATTERY_PERCENTAGE::HIDE_ALWAYS;
}
}  // namespace

void CpyTheme::drawBatteryPill(const GfxRenderer& renderer, const int right, const int top, const bool showPercent) {
  const int width = CpyMetrics::values.batteryWidth;
  const int height = CpyMetrics::values.batteryHeight;
  // Editorial v2 battery: the capsule body plus the mock's small terminal nub
  // (2x5.5 css). batteryWidth covers both, so every layout reservation that
  // already used it stays correct.
  const bool nub = UiHighDpiProfile::enabled;
  const int bodyW = nub ? width - 8 : width;
  const int x = right - width;
  // Read the cached level only: sampling belongs to the main loop (one sample
  // per second, the cadence both SoC policies are designed around). Calling
  // getBatteryPercentage() here used to make the pill's own "known" gate decide
  // whether the HAL ever sampled, which dead-locked the Plus port at "--" (no
  // caller, never known) and left Read Pico depending on a 15 s poll.
  const bool known = powerManager.batteryPercentageKnown();
  const uint16_t percentage = known ? powerManager.batteryDisplayPercent() : 0;

  renderer.drawRoundedRect(x, top, bodyW, height, 2, height / 2, true);

  // The mock fills the capsule edge to edge inside its hairline stroke; a 3 px
  // inset left a visible white ring that the design does not have.
  constexpr int inset = 1;
  const int cavityX = x + inset;
  const int cavityY = top + inset;
  const int cavityWidth = bodyW - inset * 2;
  const int cavityHeight = height - inset * 2;
  const int filledWidth =
      std::clamp(static_cast<int>(percentage) * cavityWidth / 100, 0, cavityWidth);
  if (known && filledWidth > 0) {
    renderer.fillRoundedRect(cavityX, cavityY, filledWidth, cavityHeight, cavityHeight / 2, Color::Black);
  }

  const bool charging = powerManager.isBatteryCharging();
  // Never measured (boot, gauge absent): leave the capsule empty. A dash or a
  // question mark reads as a flickering/misplaced glyph on e-ink, and a
  // fabricated 0 % is worse than no number. This is also what the vendor
  // firmware does (it clears the percentage label). Once any valid sample has
  // been seen, batteryPercentageKnown() stays true for the session, so the
  // number never blinks back to a placeholder on a single bad PMU frame.
  if (showPercent && known) {
    char text[8];
    std::snprintf(text, sizeof(text), "%u", static_cast<unsigned>(percentage));
    // The numeric face only: the UI text faces render ~27px ink at high DPI,
    // taller than the whole 26px pill (device feedback 2026-10-17: digits and
    // pill out of proportion). The fixed CJK UI faces carry no ASCII digits
    // (capture 2026-12-16), so the scaled caption role stays the smallest face
    // that can draw the level; the fit guard below omits it when the run no
    // longer fits the capsule.
    constexpr int fontId = STATUS_NUMERIC_FONT_ID;
    const int textWidth = renderer.getTextWidth(fontId, text);
    const int textY = top + (height - renderer.getLineHeight(fontId)) / 2;
    // The number lives inside the capsule (design: percentage in the pill).
    // The old outside-right fallback for a wide run ("100" against a narrow
    // cavity) drew the digits past the viewport edge instead: at 125% the pill
    // sits at the header's right end, so the extra width only clipped at the
    // panel border (device captures 2026-12-15). A slightly tighter centred
    // margin beats moving the number off the pill.
    // The stadium's end arcs take ~7 px of usable width each, and from the
    // large scales up the status face's fallback run draws wider than it
    // measures: the extra-large "100" ran onto the left stroke (XL capture
    // 2026-12-16) even though the measured width passed. The number is drawn
    // at compact/standard/large (Large shares the 12 pt face); the extra-large
    // step shrinks the face's usable width and is omitted. The measured fit
    // guard below still protects "100" against the 58 px cavity.
    const bool runFits = textWidth + 4 <= cavityWidth && SETTINGS.uiFontScale <= 2;
    if (runFits) {
      const int textX = x + (bodyW - textWidth) / 2;
      renderer.drawText(fontId, textX, textY, text, true);
      if (filledWidth > 0) {
        const GfxRenderer::ClipScope clip(renderer, cavityX, cavityY, filledWidth, cavityHeight);
        renderer.drawText(fontId, textX, textY, text, false);
      }
    }
  }
  if (nub) {
    // Mock terminal: 2x5.5 css, 2 css off the body's 33 css capsule.
    renderer.fillRoundedRect(x + bodyW + 4, top + (height - 10) / 2, 4, 10, 1, Color::Black);
  }
  if (charging) drawBatteryLightningBolt(renderer, x + inset + 1, top + (height - 14) / 2);
}

int CpyTheme::statusBarBatteryWidth(const GfxRenderer& renderer, const bool showPercent) const {
  (void)renderer;
  (void)showPercent;  // the percentage lives inside the pill, so the width is fixed
  return CpyMetrics::values.batteryWidth;
}

int CpyTheme::drawStatusBarBattery(const GfxRenderer& renderer, const int x, const int y,
                                   const bool showPercent) const {
  // Same capsule as the header pill, so the reader's bar and the home chrome agree
  // on where the percentage lives. The classic icon offsets itself a few pixels
  // down to sit with the text; keep that so the pill's centre matches the lane.
  const int top = y + (UiHighDpiProfile::enabled ? 8 : 6);
  drawBatteryPill(renderer, x + CpyMetrics::values.batteryWidth, top, showPercent);
  return CpyMetrics::values.batteryWidth;
}

void CpyTheme::drawHeaderBatteryCapsule(const GfxRenderer& renderer, const Rect band, const bool showPercent) const {
  // The band may be short (the control center's 56px strip) or tall (the reader
  // menu's 112px title band); centring matches CpyTheme::drawHeader, which is
  // what the settings sub-pages paint, so every header shows one capsule in one
  // place. Wrong on purpose would be anchoring to the old FreeInkUI status
  // strip: that sits on the band's top row and would misalign the shorter band.
  const int right = band.x + band.width - CpyMetrics::values.headerSidePadding;
  const int top = band.y + (band.height - CpyMetrics::values.batteryHeight) / 2;
  drawBatteryPill(renderer, right, top, showPercent);
}

void CpyTheme::fillBatteryIcon(const GfxRenderer& renderer, const Rect rect, const uint16_t percentage) const {
  // Rounded capsule fill for the bands that still compose their own battery
  // (reader status). The shell battery re-draws through drawBatteryPill.
  const int maxWidth = rect.width - 4;
  const int height = rect.height - 4;
  if (maxWidth <= 0 || height <= 0) return;
  const int filledWidth = std::clamp(static_cast<int>(percentage) * maxWidth / 100, 2, maxWidth);
  renderer.fillRoundedRect(rect.x + 2, rect.y + 2, filledWidth, height, height / 2, Color::Black);
  if (powerManager.isBatteryCharging()) drawBatteryLightningBolt(renderer, rect.x + 4, rect.y + 2);
}

void CpyTheme::applyCompactDensity(ThemeMetrics& metrics) const {
  // Compact tightens only the row rhythm so lists and settings show more per
  // screen; the chrome (title band, tab bar, keyboard, cards) keeps its size
  // so the identity and hit targets stay put.
  if (UiHighDpiProfile::enabled) {
    metrics.listRowHeight = 80;
    metrics.listWithSubtitleRowHeight = 108;
    metrics.menuRowHeight = 80;
  } else {
    metrics.listRowHeight = 56;
    metrics.listWithSubtitleRowHeight = 68;
    metrics.menuRowHeight = 56;
  }
}

void CpyTheme::drawHeader(const GfxRenderer& renderer, const Rect rect, const char* title, const char* subtitle,
                          const bool backButton) const {
  renderer.fillRect(rect.x, rect.y, rect.width, rect.height, false);
  const int hairlineY = rect.y + rect.height - 1;
  renderer.drawLine(rect.x, hairlineY, rect.x + rect.width - 1, hairlineY, true);

  const bool showPercent = batteryPercentageVisible();
  const int pillTop = rect.y + (rect.height - CpyMetrics::values.batteryHeight) / 2;
  const int edgeInset = CpyMetrics::values.headerSidePadding;
  drawBatteryPill(renderer, rect.x + rect.width - edgeInset, pillTop, showPercent);

  int titleLeft = rect.x + kRowPadding;
  const bool showBack = backButton && title != nullptr && gpio.hasTouch();
  if (showBack) {
    constexpr int buttonSize = 56;
    const int buttonX = rect.x + edgeInset;
    const int buttonY = rect.y + (rect.height - buttonSize) / 2;
    renderer.drawRoundedRect(buttonX, buttonY, buttonSize, buttonSize, 2, buttonSize / 2, true);
    const int centerX = buttonX + buttonSize / 2;
    const int centerY = buttonY + buttonSize / 2;
    renderer.drawLine(centerX + 4, centerY - 10, centerX - 5, centerY, true);
    renderer.drawLine(centerX - 5, centerY, centerX + 4, centerY + 10, true);
    HeaderBackTapTarget::set(buttonX, buttonY, buttonSize, buttonSize);
    titleLeft = buttonX + buttonSize + 12;
  } else {
    HeaderBackTapTarget::clear();
  }

  const int pillLeft = rect.x + rect.width - edgeInset - CpyMetrics::values.batteryWidth;
  int titleRight = pillLeft - 12;
  if (subtitle && *subtitle) {
    const int subtitleWidth = renderer.getTextWidth(SMALL_FONT_ID, subtitle);
    const int subtitleX = pillLeft - 8 - subtitleWidth;
    if (subtitleWidth > 0 && subtitleX > titleLeft) {
      const int subtitleTop = rect.y + (rect.height - renderer.getLineHeight(SMALL_FONT_ID)) / 2;
      const GfxRenderer::ClipScope clip(renderer, subtitleX, rect.y, subtitleWidth + 2, rect.height - 1);
      renderer.drawText(SMALL_FONT_ID, subtitleX, subtitleTop, subtitle);
      titleRight = std::min(titleRight, subtitleX - kIconGap);
    }
  }

#if defined(CROSSMUX_UI_PROFILE_HIGH_DPI)
  constexpr int titleFont = NOTOSERIF_TITLE_FONT_ID;
#else
  constexpr int titleFont = UI_12_FONT_ID;
#endif
  if (title && *title && titleRight > titleLeft) {
    const std::string shown = renderer.truncatedText(titleFont, title, titleRight - titleLeft);
    const int textWidth = renderer.getTextWidth(titleFont, shown.c_str(), EpdFontFamily::BOLD);
    const int textX = titleLeft + (titleRight - titleLeft - textWidth) / 2;
    const int textY = rect.y + (rect.height - renderer.getLineHeight(titleFont)) / 2;
    const GfxRenderer::ClipScope clip(renderer, titleLeft, rect.y, titleRight - titleLeft, rect.height - 1);
    renderer.drawText(titleFont, textX, textY, shown.c_str(), true, EpdFontFamily::BOLD);
  }
}

void CpyTheme::drawSubHeader(const GfxRenderer& renderer, const Rect rect, const char* label,
                             const char* rightLabel) const {
  int labelRight = rect.x + rect.width - kRowPadding;
  if (rightLabel && *rightLabel) {
    const int rightWidth =
        std::min(renderer.getTextWidth(UI_10_FONT_ID, rightLabel), std::max(0, rect.width / 2 - kRowPadding));
    labelRight -= rightWidth + kIconGap;
    if (rightWidth > 0) {
      const GfxRenderer::ClipScope clip(renderer, labelRight + kIconGap, rect.y, rightWidth, rect.height - 1);
      renderer.drawText(UI_10_FONT_ID, rect.x + rect.width - kRowPadding - rightWidth,
                        rect.y + std::max(0, (rect.height - renderer.getLineHeight(UI_10_FONT_ID)) / 2), rightLabel);
    }
  }
  if (label && *label && labelRight > rect.x + kRowPadding) {
    const GfxRenderer::ClipScope clip(renderer, rect.x + kRowPadding, rect.y, labelRight - rect.x - kRowPadding,
                                      rect.height - 1);
    renderer.drawText(UI_10_FONT_ID, rect.x + kRowPadding,
                      rect.y + std::max(0, (rect.height - renderer.getLineHeight(UI_10_FONT_ID)) / 2), label, true,
                      EpdFontFamily::BOLD);
  }
  renderer.drawLine(rect.x, rect.y + rect.height - 1, rect.x + rect.width - 1, rect.y + rect.height - 1, true);
}

Rect CpyTheme::tabChipRect(const GfxRenderer& renderer, const Rect& band, const std::vector<TabInfo>& tabs,
                           const int index) {
  const int height = std::clamp(band.height - 16, 44, 64);
  const int y = band.y + (band.height - height) / 2;
  int x = band.x + kRowPadding;
  for (int i = 0; i <= index && i < static_cast<int>(tabs.size()); ++i) {
    const int width = renderer.getTextWidth(UI_10_FONT_ID, tabs[i].label,
                                            tabs[i].selected ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR) +
                      kChipPadX * 2;
    if (i == index) return Rect{x, y, width, height};
    x += width + kChipGap;
  }
  return Rect{};
}

void CpyTheme::drawTabBar(const GfxRenderer& renderer, const Rect rect, const std::vector<TabInfo>& tabs,
                          const bool) const {
  for (int index = 0; index < static_cast<int>(tabs.size()); ++index) {
    const Rect chip = tabChipRect(renderer, rect, tabs, index);
    if (chip.width <= 0) return;
    const bool active = tabs[index].selected;
    if (active) {
      renderer.fillRoundedRect(chip.x, chip.y, chip.width, chip.height, chip.height / 2, Color::Black);
    } else {
      renderer.drawRoundedRect(chip.x, chip.y, chip.width, chip.height, 2, chip.height / 2, true);
    }
    const int textWidth = renderer.getTextWidth(UI_10_FONT_ID, tabs[index].label,
                                                active ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    const GfxRenderer::ClipScope clip(renderer, chip.x, chip.y, chip.width, chip.height);
    renderer.drawText(UI_10_FONT_ID, chip.x + (chip.width - textWidth) / 2,
                      chip.y + (chip.height - renderer.getLineHeight(UI_10_FONT_ID)) / 2, tabs[index].label, !active,
                      active ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
  }
}

bool CpyTheme::tabIndexFromPoint(const GfxRenderer& renderer, const Rect rect, const std::vector<TabInfo>& tabs,
                                 const int x, const int y, int& index) const {
  if (tabs.empty() || y < rect.y || y >= rect.y + rect.height) return false;
  for (int i = 0; i < static_cast<int>(tabs.size()); ++i) {
    const Rect chip = tabChipRect(renderer, rect, tabs, i);
    if (chip.width > 0 && x >= chip.x && x < chip.x + chip.width && y >= chip.y && y < chip.y + chip.height) {
      index = i;
      return true;
    }
  }
  return false;
}

int CpyTheme::getListRowStep(const bool hasSubtitle) const {
  return CpyMetrics::values.listRowHeight + (hasSubtitle ? 32 : 0);
}

int CpyTheme::getListPageItems(const int contentHeight, const bool hasSubtitle) const {
  return std::max(1, contentHeight / getListRowStep(hasSubtitle));
}

void CpyTheme::drawList(const GfxRenderer& renderer, const Rect rect, const int itemCount, const int selectedIndex,
                        const std::function<std::string(int index)>& rowTitle,
                        const std::function<std::string(int index)>& rowSubtitle,
                        const std::function<UIIcon(int index)>& rowIcon,
                        const std::function<std::string(int index)>& rowValue, const bool,
                        const std::function<bool(int index)>& rowDimmed, const bool showSelection,
                        const std::function<bool(int index)>& rowHeading) const {
  if (itemCount <= 0 || rect.height <= 0) return;

  const int rowHeight = getListRowStep(rowSubtitle != nullptr);
  const int pageItems = getListPageItems(rect.height, rowSubtitle != nullptr);
  const int pageStart = selectedIndex >= 0 ? selectedIndex / pageItems * pageItems : 0;
  const int pageEnd = std::min(itemCount, pageStart + pageItems);
  const bool hasScrollBar = itemCount > pageItems;
  const int contentRight = rect.x + rect.width - (hasScrollBar ? kScrollReserve : 0);
  const int iconSize = rowSubtitle != nullptr ? kMenuIconSize : kListIconSize;
  const bool selectionVisible = showSelection && UITheme::getInstance().showSelectionCursor();
  const int cardMargin = rect.width >= 300 ? 32 : 12;
  const int cardX = rect.x + cardMargin;
  const int cardW = std::max(1, rect.width - cardMargin * 2);
  const int cardX2 = cardX + cardW;
  const int cardPad = 24;
  {
    const GfxRenderer::ClipScope cardViewport(renderer, rect.x, rect.y, rect.width,
                                              std::max(0, rect.height));
    drawCardFrame(renderer, Rect{cardX, rect.y, cardW, (pageEnd - pageStart) * rowHeight + 4}, false);
  }
  const GfxRenderer::RoundedClipScope cardClip(renderer, cardX + 2, rect.y, cardW - 4,
                                               std::max(0, (pageEnd - pageStart) * rowHeight), 18);

  for (int index = pageStart; index < pageEnd; ++index) {
    const int slot = index - pageStart;
    const int rowY = rect.y + slot * rowHeight;
    const bool selected = selectionVisible && index == selectedIndex;
    if (selected) {
      const int selW = std::min(cardW - 8, contentRight - cardX - 4);
      drawSelectionRow(renderer, Rect{cardX + 4, rowY, std::max(1, selW), rowHeight});
    }

    int textX = cardX + 2 + cardPad;
    if (rowIcon) {
      if (UiHighDpiProfile::enabled) {
        const auto bitmap = listIconFor(rowIcon(index), UiHighDpiProfile::controlIconSize);
        if (bitmap) {
          freeink::ui::GfxRendererTarget target(renderer, true);
          target.bitmap(
              freeink::ui::Rect{static_cast<int16_t>(textX), static_cast<int16_t>(rowY + (rowHeight - 48) / 2), 48, 48},
              bitmap, freeink::ui::BitmapMode::Center,
              freeink::ui::Paint::solid(freeink::ui::Color::Black));
          textX += 48 + kIconGap;
        }
      } else if (const uint8_t* bitmap = iconForName(rowIcon(index), iconSize)) {
        const int iconY = rowY + (rowHeight - iconSize) / 2;
        renderer.drawIcon(bitmap, textX, iconY, iconSize);
        textX += iconSize + kIconGap;
      }
    }

    std::string value;
    int valueWidth = 0;
    if (rowValue) {
      value = renderer.truncatedText(UI_10_FONT_ID,
                                 callbacks::callOr<std::string>("cpy.rowValue", rowValue, std::string{}, index).c_str(),
                                 kMaxValueWidth);
      valueWidth = value.empty() ? 0 : renderer.getTextWidth(UI_10_FONT_ID, value.c_str()) + kIconGap;
    }
    const bool heading = rowHeading && rowHeading(index);
    const int titleFont = heading ? UI_12_FONT_ID : UI_10_FONT_ID;
    const auto titleStyle = heading ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
    const int valueRight = cardX2 - 2 - cardPad;
    const int textWidth = std::max(1, valueRight - textX - valueWidth);
    const std::string titleText =
        callbacks::callOr<std::string>("cpy.rowTitle", rowTitle, std::string{}, index);
    const std::string title = renderer.truncatedText(titleFont, titleText.c_str(), textWidth, titleStyle);
    const int titleY = rowY + (rowSubtitle ? (UiHighDpiProfile::enabled ? 20 : 12)
                                           : (rowHeight - renderer.getLineHeight(titleFont)) / 2);
    renderer.drawText(titleFont, textX, titleY, title.c_str(), true, titleStyle);

    if (rowSubtitle) {
      const std::string subtitleText =
          callbacks::callOr<std::string>("cpy.rowSubtitle", rowSubtitle, std::string{}, index);
      const std::string subtitle = renderer.truncatedText(SMALL_FONT_ID, subtitleText.c_str(), textWidth);
      renderer.drawText(SMALL_FONT_ID, textX,
                        rowY + (UiHighDpiProfile::enabled ? 20 + renderer.getLineHeight(titleFont) + 6 : 36),
                        subtitle.c_str(), true);
    }
    if (!value.empty()) {
      const int valueX = valueRight - renderer.getTextWidth(UI_10_FONT_ID, value.c_str());
      const int valueY = rowY + (rowHeight - renderer.getLineHeight(UI_10_FONT_ID)) / 2;
      renderer.drawText(UI_10_FONT_ID, valueX, valueY, value.c_str(), true);
    }
    if (rowDimmed && rowDimmed(index) && !selected) {
      drawDitherMask(renderer, textX, rowY, std::max(0, valueRight - textX), rowHeight - 1);
    }
    if (slot + 1 < pageEnd - pageStart) {
      renderer.drawLine(cardX + 2, rowY + rowHeight - 1, cardX2 - 2, rowY + rowHeight - 1, true);
    }
  }

  drawSideScrollBar(renderer, rect, itemCount, pageStart, pageItems);
}

void CpyTheme::drawButtonMenu(GfxRenderer& renderer, const Rect rect, const int buttonCount, const int selectedIndex,
                              const std::function<std::string(int index)>& buttonLabel,
                              const std::function<UIIcon(int index)>& rowIcon, const int) const {
  const int rowHeight = CpyMetrics::values.menuRowHeight;
  const int pageItems = std::max(1, rect.height / rowHeight);
  const int clamped = selectedIndex >= 0 && selectedIndex < buttonCount ? selectedIndex : 0;
  const int pageStart = clamped / pageItems * pageItems;
  const int pageEnd = std::min(buttonCount, pageStart + pageItems);
  const bool selectionVisible = UITheme::getInstance().showSelectionCursor();
  const int cardMargin = rect.width >= 300 ? 32 : 12;
  const int cardX = rect.x + cardMargin;
  const int cardW = std::max(1, rect.width - cardMargin * 2);
  const int cardX2 = cardX + cardW;
  const int cardPad = 24;
  {
    const GfxRenderer::ClipScope cardViewport(renderer, rect.x, rect.y, rect.width, std::max(0, rect.height));
    drawCardFrame(renderer, Rect{cardX, rect.y, cardW, (pageEnd - pageStart) * rowHeight + 4}, false);
  }
  const GfxRenderer::RoundedClipScope cardClip(renderer, cardX + 2, rect.y, cardW - 4,
                                               std::max(0, (pageEnd - pageStart) * rowHeight), 18);
  for (int index = pageStart; index < pageEnd; ++index) {
    const int rowY = rect.y + (index - pageStart) * rowHeight;
    const bool selected = selectionVisible && index == selectedIndex;
    if (selected) {
      drawSelectionRow(renderer, Rect{cardX + 4, rowY, cardW - 8, rowHeight});
    }

    int textX = cardX + 2 + cardPad;
    if (rowIcon) {
      const UIIcon icon = rowIcon(index);
      if (InxAppIcons::get(icon)) {
        const int iconY = rowY + (rowHeight - kMenuIconSize) / 2;
        InxAppIcons::draw(renderer, icon, textX, iconY, 1, false);
        textX += kMenuIconSize + kIconGap;
      } else if (const uint8_t* bitmap = iconForName(icon, kMenuIconSize)) {
        const int iconY = rowY + (rowHeight - kMenuIconSize) / 2;
        renderer.drawIcon(bitmap, textX, iconY, kMenuIconSize);
        textX += kMenuIconSize + kIconGap;
      }
    }

    const std::string labelText =
        callbacks::callOr<std::string>("cpy.buttonLabel", buttonLabel, std::string{}, index);
    const std::string label = renderer.truncatedText(UI_12_FONT_ID, labelText.c_str(),
                                                     std::max(1, cardX2 - 2 - cardPad - textX));
    const int textY = rowY + (rowHeight - renderer.getLineHeight(UI_12_FONT_ID)) / 2;
    renderer.drawText(UI_12_FONT_ID, textX, textY, label.c_str(), true);
    if (index + 1 < pageEnd) {
      renderer.drawLine(cardX + 2, rowY + rowHeight - 1, cardX2 - 2, rowY + rowHeight - 1, true);
    }
  }
  drawSideScrollBar(renderer, rect, buttonCount, pageStart, pageItems);
}

CpyTheme::MenuRowGeometry CpyTheme::getMenuRowGeometry(const GfxRenderer&, const Rect& rect, const int selectedIndex,
                                                       const int rowCount) const {
  // Mirror of CpyTheme::drawButtonMenu: fixed row height, paged from rect.y.
  const int rowHeight = CpyMetrics::values.menuRowHeight;
  const int pageItems = std::max(1, rect.height / rowHeight);
  const int clamped = selectedIndex >= 0 && selectedIndex < rowCount ? selectedIndex : 0;
  const int pageStart = clamped / pageItems * pageItems;
  return {rect.y,
          rowHeight,
          rowHeight,
          pageStart,
          std::min(rowCount - pageStart, pageItems),
          rect.x + kRowPadding,
          rect.x + rect.width};
}

void CpyTheme::drawActionButton(const GfxRenderer& renderer, const Rect rect, const char* label,
                                const bool active) const {
  if (rect.width <= 0 || rect.height <= 0 || !label || !*label) return;
  const int radius = rect.height / 2;
  if (active) {
    renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, radius, Color::Black);
  } else {
    renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, radius, Color::White);
    renderer.drawRoundedRect(rect.x, rect.y, rect.width, rect.height, 2, radius, true);
  }
  const int textWidth = renderer.getTextWidth(UI_10_FONT_ID, label, EpdFontFamily::BOLD);
  const int textX = rect.x + (rect.width - textWidth) / 2;
  const int textY = rect.y + (rect.height - renderer.getLineHeight(UI_10_FONT_ID)) / 2;
  renderer.drawText(UI_10_FONT_ID, textX, textY, label, !active, EpdFontFamily::BOLD);
}

void CpyTheme::drawOptionPopup(const GfxRenderer& renderer, const char* title, const char* headline,
                               const int headlineHeight, const std::vector<std::string>& options,
                               const int selectedIndex, const bool confirmStyle, const uint32_t checkMask,
                               const uint32_t checkedMask) const {
  if (options.empty()) return;

  const int optionCount = static_cast<int>(options.size());
  const int selected = std::clamp(selectedIndex, 0, optionCount - 1);
  drawModalScrim(renderer);
  const Rect screen = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const auto layout = InxOptionGeometry::layout(screen, optionCount, selected, headlineHeight);
  const int visibleRows = layout.rows;
  const int start = layout.first;
  const Rect panel = layout.panel;
  const bool selectionVisible = UITheme::getInstance().showSelectionCursor();

  const int panelRadius = CpyMetrics::values.popupCornerRadius;
  // Editorial v2 modal: hard 4 CSS px (7 device px) offset shadow under the
  // paper card on the right and bottom edges.
  constexpr int kModalShadowOffset = 7;
  renderer.fillRoundedRect(panel.x + kModalShadowOffset, panel.y + kModalShadowOffset, panel.width, panel.height,
                           panelRadius, Color::Black);
  renderer.fillRoundedRect(panel.x, panel.y, panel.width, panel.height, panelRadius, Color::White);

  // Everything inside the panel goes through the rounded clip. A solid option
  // row and the scrollbar thumb are rectangular by construction; at the last
  // row their corners would otherwise cross the panel's rounded bottom-right
  // outline and print on the scrim outside it. The outline is drawn after the
  // scope so the corner restore cannot eat the frame.
  {
    const GfxRenderer::RoundedClipScope roundedPanel(renderer, panel.x, panel.y, panel.width, panel.height,
                                                     panelRadius);

    constexpr int innerPad = 28;
    const std::string shownTitle =
        renderer.truncatedText(UI_10_FONT_ID, title, panel.width - innerPad * 2, EpdFontFamily::BOLD);
    const int titleY = panel.y + (InxOptionGeometry::headerHeight - renderer.getLineHeight(UI_10_FONT_ID)) / 2;
    renderer.drawText(UI_10_FONT_ID, panel.x + innerPad, titleY, shownTitle.c_str(), true, EpdFontFamily::BOLD);

    // Optional wrapped body (a confirmation's subject) under the title. Its band
    // height was measured by the caller with this exact font / width / line cap, so
    // the lines land where the option hit rects (layout.optionRect) expect them and
    // the body can never overlap the first option.
    if (headline != nullptr && headline[0] != '\0' && headlineHeight > 0) {
      const int bodyWidth = panel.width - InxOptionGeometry::headlineInnerPad * 2;
      const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
      const auto lines =
          renderer.wrappedText(UI_10_FONT_ID, headline, bodyWidth, InxOptionGeometry::headlineMaxLines,
                               EpdFontFamily::REGULAR);
      int bodyY = panel.y + InxOptionGeometry::headerHeight +
                  std::max(0, (headlineHeight - static_cast<int>(lines.size()) * lineH) / 2);
      for (const auto& line : lines) {
        renderer.drawText(UI_10_FONT_ID, panel.x + InxOptionGeometry::headlineInnerPad, bodyY, line.c_str(), true,
                          EpdFontFamily::REGULAR);
        bodyY += lineH;
      }
    }

    for (int slot = 0; slot < visibleRows; ++slot) {
      const int optionIndex = start + slot;
      const Rect row{panel.x + 12,
                     panel.y + InxOptionGeometry::headerHeight + headlineHeight + slot * InxOptionGeometry::rowHeight + 4,
                     panel.width - 24, InxOptionGeometry::rowHeight - 8};
      const bool isCurrent = optionIndex == selected;
      const bool isSelected = confirmStyle ? isCurrent : (selectionVisible && isCurrent);
      if (isSelected) {
        // Design .eink-selected-row: paper + dither wash, 2 px ink ring and a
        // 7 px (= 4 CSS px) leading ink bar, with the label kept in black.
        const int rowRadius = CpyMetrics::values.optionPopupSelectionRadius;
        constexpr int kInkBar = 7;
        constexpr int kRing = 2;
        renderer.fillRoundedRect(row.x, row.y, row.width, row.height, rowRadius, Color::Black);
        renderer.fillRoundedRect(row.x + kInkBar, row.y + kRing, row.width - kInkBar - kRing,
                                 row.height - kRing * 2, std::max(0, rowRadius - kInkBar), Color::LightGray);
        renderer.drawRoundedRect(row.x, row.y, row.width, row.height, kRing, rowRadius, true);
      } else if (isCurrent || confirmStyle) {
        // Touch boards hide the hardware cursor, but a picker still has to say
        // which value is in force: a plain outline marks "current" without
        // inverting the label and without pretending to be the focused row.
        // An inline confirm's non-default action is an outlined button bar.
        renderer.drawRoundedRect(row.x, row.y, row.width, row.height, CpyMetrics::values.popupFrameThickness,
                                 CpyMetrics::values.optionPopupSelectionRadius, true);
      }
      const bool hasCheckbox = optionIndex < 32 && ((checkMask >> optionIndex) & 1U) != 0;
      const bool checkboxChecked = optionIndex < 32 && ((checkedMask >> optionIndex) & 1U) != 0;
      constexpr int kCheckboxSize = 32;
      constexpr int kCheckboxGap = 12;
      const int labelInset = hasCheckbox ? (16 + kCheckboxSize + kCheckboxGap) : 16;
      const int labelWidth = std::max(1, row.width - labelInset - 16);
      const std::string option =
          renderer.truncatedText(UI_10_FONT_ID, options[optionIndex].c_str(), labelWidth);
      if (hasCheckbox) {
        // Design checkbox control: a quiet 32 px ink box with a check glyph
        // when on; drawn on paper so the row dither never shows through it.
        const int boxX = row.x + 16;
        const int boxY = row.y + (row.height - kCheckboxSize) / 2;
        renderer.fillRoundedRect(boxX, boxY, kCheckboxSize, kCheckboxSize, 6, Color::White);
        renderer.drawIcon(checkboxChecked ? icon_checkbox_on_32_bits : icon_checkbox_off_32_bits, boxX, boxY,
                          kCheckboxSize);
      }
      // One text axis: the title sits at panel + 28, the row starts at
      // panel + 12, so the option text starts 16 px into the row. A dialog with
      // a single option is a button, not a menu row: centre its label.
      const int textX = optionCount == 1 && !hasCheckbox
                            ? row.x + (row.width - renderer.getTextWidth(UI_10_FONT_ID, option.c_str())) / 2
                            : row.x + labelInset;
      const int textY = row.y + (row.height - renderer.getLineHeight(UI_10_FONT_ID)) / 2;
      renderer.drawText(UI_10_FONT_ID, textX, textY, option.c_str(), true,
                        isSelected ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    }

    if (optionCount > visibleRows) {
      // Stop the run above the bottom arc instead of at the panel's last pixel:
      // the thumb columns sit 7..12 px from the right edge, where the rounded
      // outline leaves the shape up to ~5 px above the bottom edge.
      const int trackX = panel.x + panel.width - 10;
      const int trackTop = panel.y + InxOptionGeometry::headerHeight + headlineHeight + 4;
      const int trackBottom = panel.y + panel.height - (panelRadius / 2 + 2);
      const int trackHeight = std::max(1, trackBottom - trackTop);
      const int thumbHeight = std::clamp(trackHeight * visibleRows / optionCount, 8, trackHeight);
      const int maxStart = optionCount - visibleRows;
      const int thumbY = trackTop + (maxStart > 0 ? start * (trackHeight - thumbHeight) / maxStart : 0);
      renderer.fillRect(trackX, trackTop, 2, trackHeight, true);
      renderer.fillRoundedRect(trackX - 2, thumbY, 6, thumbHeight, 3, Color::Black);
    }
  }

  renderer.drawRoundedRect(panel.x, panel.y, panel.width, panel.height, CpyMetrics::values.popupFrameThickness,
                           panelRadius, true);
}

void CpyTheme::drawMainTabBar(const GfxRenderer& renderer, const Rect rect, const MainTab selected) const {
  renderer.fillRect(rect.x, rect.y, rect.width, rect.height, false);

  // The bar's own top row is its outermost ink, so only that row's corner cut
  // applies. On a square aperture the cut is 0 and both ends below span the
  // bar exactly as before.
  const int barDepth = std::max(0, renderer.getScreenHeight() - rect.y);
  const int barCut = panel_insets::cornerCut(UITheme::getInstance().getBottomCornerRadius(), barDepth);

#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  // Tab bar baseline: a shallow wave instead of a straight hairline. The
  // active item gets the mock's trio of dashed ripple ellipses behind its icon
  // and a standing duck straddling the top edge.
  constexpr float kTwoPi = 6.2831853f;
  // The mock's tab wave path is one 37.2 css wavelength (T-segments every
  // 37.2), drawn into an 8 css strip; 37.2 css = 68.4 device px.
  const auto waveY = [rect](const int x) {
    return rect.y + static_cast<int>(std::lround(3.2f * std::sin(static_cast<float>(x) * kTwoPi / 68.4f)));
  };
  for (int x = barCut; x + 1 < rect.width - barCut; ++x) {
    renderer.drawLine(rect.x + x, waveY(x), rect.x + x + 1, waveY(x + 1), true);
  }
#else
  renderer.drawLine(rect.x + barCut, rect.y, rect.x + rect.width - 1 - barCut, rect.y, true);
#endif

  const int labelFont = SMALL_FONT_ID;
  const int labelHeight = renderer.getLineHeight(labelFont);
  const int contentHeight = kIconSize + kTabBarLabelGap + labelHeight;
  const int top = rect.y + std::max(8, (rect.height - contentHeight) / 2);

  for (size_t i = 0; i < MainTabs::values.size(); ++i) {
    const MainTab tab = MainTabs::values[i];
    const auto bounds = MainTabs::tabBounds(static_cast<int>(i), rect.width);
    const int left = rect.x + bounds.left;
    const int right = rect.x + bounds.right;
    const int centerX = (left + right) / 2;
    const bool active = tab == selected;

#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
    if (active) {
      renderer.drawMaskAA(cpy2_tab_ripple_81x48.bits, 81, 48, centerX - 40, top + 2, 81, 48, true, true);
    }
    if (const freeink::Icon* icon = highDpiTabIcon(tab, active)) {
      renderer.drawMaskAA(icon->bits, icon->w, icon->h, centerX - icon->w / 2, top, icon->w, icon->h, true, true);
    }
#else
    const UIIcon ui = uiIconForTab(tab);
    const bool modern = ui != UIIcon::None &&
                        InxAppIcons::drawModern(renderer, ui, centerX - kIconSize / 2, top, kIconSize, false);
    if (!modern) {
      if (const uint8_t* icon = iconForTab(tab)) {
        drawIconBits(renderer, icon, centerX - kIconSize / 2, top);
      }
    }
#endif

    const char* label = tabLabel(i);
    const auto labelStyle = active ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
    const int labelWidth = renderer.getTextWidth(labelFont, label, labelStyle);
    const GfxRenderer::ClipScope clip(renderer, left, rect.y, right - left, rect.height);
    renderer.drawText(labelFont, centerX - labelWidth / 2, top + kIconSize + kTabBarLabelGap, label, true, labelStyle);
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
    (void)active;
#else
    if (active) {
      renderer.fillRect(centerX - kIndicatorWidth / 2, rect.y + 2, kIndicatorWidth, kIndicatorHeight);
    }
#endif
  }

#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  if (selected != MainTab::None) {
    const int index = MainTabs::indexOf(selected);
    if (index >= 0) {
      const auto bounds = MainTabs::tabBounds(index, rect.width);
      const int centerX = rect.x + (bounds.left + bounds.right) / 2;
      // The mock lifts the active duck 18 css (~33 device px) above the bar;
      // 35 px tall at y-32 keeps 3 px of it inside the tab band.
      renderer.drawMaskAA(cpy2_duck_stand_35.bits, 35, 35, centerX - 17, rect.y - 32, 35, 35, true, true);
    }
  }
#endif
}

int CpyTheme::drawProgressBar(const GfxRenderer& renderer, const Rect rect, const size_t current, const size_t total,
                              const bool showPercentage) const {
  if (rect.width <= 0 || rect.height <= 0) return rect.y;
  const int percent = total == 0 ? 0 : static_cast<int>(static_cast<uint64_t>(current) * 100 / total);
  const int waveY = rect.y + rect.height / 2;
  const int bottom = rect.y + rect.height;
  constexpr float kTwoPi = 6.2831853f;
  const auto waveAt = [waveY](const int x) {
    return waveY + static_cast<int>(std::lround(4.0f * std::sin(static_cast<float>(x) * kTwoPi / 40.0f)));
  };

  const int fillEnd = rect.width * percent / 100;
  for (int x = 0; x < rect.width; ++x) {
    const int y0 = waveAt(x);
    if (x < fillEnd) {
      renderer.fillRectDither(rect.x + x, y0 + 1, 1, std::max(1, bottom - y0 - 1), Color::DarkGray);
    }
    if (x + 1 < rect.width) {
      renderer.drawLine(rect.x + x, y0, rect.x + x + 1, waveAt(x + 1), true);
    }
  }

  // The duck rides the boundary; the mock's 21 css swim art (39x29 device)
  // carries its waterline ~22 px down.
  constexpr int duckW = 39;
  constexpr int duckWaterline = 22;
  const int duckX = std::clamp(fillEnd - duckW / 2, 0, std::max(0, rect.width - duckW));
  renderer.drawMaskAA(cpy2_duck_swim_39x29.bits, 39, 29, rect.x + duckX, waveY - duckWaterline, 39, 29, true,
                      true);

  if (showPercentage) {
    char percentText[16];
    std::snprintf(percentText, sizeof(percentText), "%d%%", percent);
    renderer.drawCenteredText(UI_10_FONT_ID, rect.y + rect.height + 15, percentText);
  }
  return rect.y + measureProgressBarHeight(renderer, rect.height, showPercentage);
}

void CpyTheme::drawSelectionRow(const GfxRenderer& renderer, const Rect row) {
  const int selY = row.y + 2;
  const int selH = row.height - 4;
  if (selH <= 0 || row.width <= 0) return;
  const int radius = std::min(16, std::min(row.width, selH) / 2);
  {
    const GfxRenderer::RoundedClipScope clip(renderer, row.x, selY, row.width, selH, radius);
    renderer.fillRectDither(row.x, selY, row.width, selH, Color::LightGray);
    renderer.fillRect(row.x, selY, kSelectionBarWidth, selH, true);
  }
  renderer.drawRoundedRect(row.x, selY, row.width, selH, 2, radius, true);
}

void CpyTheme::drawCardFrame(const GfxRenderer& renderer, const Rect rect, const bool focused) const {
  // Editorial v2: a card is paper with a solid ink hairline, not a 25 % ring.
  // 1.25 px at the 372 px mockup is ~2 px at 684; the focused card doubles the
  // weight instead of switching to a fill, so content inside stays black.
  constexpr int radius = 22;
  renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, radius, Color::White);
  renderer.drawRoundedRect(rect.x, rect.y, rect.width, rect.height, focused ? 3 : 2, radius, true);
}

void CpyTheme::drawModalCardFrame(const GfxRenderer& renderer, const Rect rect) const {
  // Editorial v2 modal: paper card, 2 px ink ring and a hard 7 px (4 CSS px)
  // offset shadow down-right. The previous pass drew the grid card frame and
  // then stroked it a second time at the popup radius, which read as a blurry
  // double outline and had no lift over the washed page.
  constexpr int kRadius = 20;
  constexpr int kShadowOffset = 7;
  renderer.fillRoundedRect(rect.x + kShadowOffset, rect.y + kShadowOffset, rect.width, rect.height, kRadius,
                           Color::Black);
  renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, kRadius, Color::White);
  renderer.drawRoundedRect(rect.x, rect.y, rect.width, rect.height, CpyMetrics::values.popupFrameThickness, kRadius,
                           true);
}

void CpyTheme::drawDuckStand(const GfxRenderer& renderer, const int x, const int y) {
  cpy_duck::draw(renderer, cpy_duck_stand_36, x, y);
}

void CpyTheme::drawDuckSwim(const GfxRenderer& renderer, const int x, const int y) {
  cpy_duck::draw(renderer, cpy_duck_swim_48, x, y);
}

void CpyTheme::drawModalScrim(const GfxRenderer& renderer) const {
  // Design §2.5 started at a g1 (12.5 %) dither, but device feedback was that
  // it read as a busy speckle and, on a 16-level page, as a large slab of grey
  // (25 % was worse, and merely lightening the dither was not perceptibly
  // different). Ink on e-ink is not alpha: adding black can only darken, never
  // blur. So the scrim now FADES the page -- it keeps a quarter of the ink and
  // sends the rest to white -- and the modal card carries the focus with its
  // own 2 px outline (drawModalCardFrame).
  // Full panel, status band included: a modal owns the whole surface, and a
  // scrim that stopped short of the header would leave a bright strip behind.
  renderer.fillRectScrim(0, 0, renderer.getScreenWidth(), renderer.getScreenHeight());
}

Rect CpyTheme::drawPopup(const GfxRenderer& renderer, const char* message) const {
  // Design overlayToast: a black capsule at the bottom of the screen with one
  // line of paper-white text, not a centred card. Same geometry as Toast.h so
  // transient acknowledgements and the sleep notice share one surface.
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, true);
  constexpr int kFontId = SMALL_FONT_ID;
  constexpr int kPillH = 56;
  // Design bottom-16: 64 CSS px at the 372 CSS reference canvas (~118 device
  // px), which clears the bottom tab bar.
  constexpr int kBottomInset = 118;
  // Design max-w-[310px] at the 372 CSS reference canvas.
  const int maxPillW = std::min(safe.width - 48, 570);
  const int maxTextW = std::max(1, maxPillW - 56);
  const std::string shown = renderer.truncatedText(kFontId, message, maxTextW);
  const int textW = renderer.getTextWidth(kFontId, shown.c_str());
  const int textH = renderer.getLineHeight(kFontId);
  const int pillW = std::min(maxPillW, textW + 56);
  const int pillY = safe.y + safe.height - kPillH - kBottomInset;
  const int pillDepth = std::max(0, safe.y + safe.height - (pillY + kPillH));
  const int pillCut = panel_insets::cornerCut(UITheme::getInstance().getBottomCornerRadius(), pillDepth);
  const int minPillX = safe.x + pillCut;
  const int maxPillX = safe.x + safe.width - pillW - pillCut;
  const int pillX = std::clamp(safe.x + (safe.width - pillW) / 2, minPillX, std::max(minPillX, maxPillX));
  renderer.fillRoundedRect(pillX, pillY, pillW, kPillH, kPillH / 2, Color::Black);
  renderer.drawText(kFontId, pillX + (pillW - textW) / 2, pillY + (kPillH - textH) / 2, shown.c_str(), false);
  // Transient capsule over a stable page: do not let a run of toasts feed the
  // periodic UI GC16 sweep. The page's next Normal push resumes it.
  renderer.displayBuffer(HalDisplay::FAST_REFRESH, DisplayRefreshContext::TransientUi);
  return Rect{pillX, pillY, pillW, kPillH};
}

void CpyTheme::drawEmptyState(const GfxRenderer& renderer, const Rect rect, const char* message) const {
  // Large empty bands (shelf, library) get the v5 illustration: a duck on a
  // stack of books, rendered as a 604x420 1-bit bitmap. Small bands (home
  // continue card, file browser) keep the old light duck lattice so the
  // message stays legible without a 31 KB bitmap squeezed into 200 px.
  constexpr int kMinIllustrationWidth = 500;
  constexpr int kMinIllustrationHeight = 470;
  if (rect.width >= kMinIllustrationWidth && rect.height >= kMinIllustrationHeight) {
    const int drawWidth = std::min(kEmptyIllustrationWidth, rect.width - 32);
    const int drawHeight = drawWidth * kEmptyIllustrationHeight / kEmptyIllustrationWidth;
    const int x = rect.x + (rect.width - drawWidth) / 2;
    const int y = rect.y + 8;
    renderer.drawMaskAA(kEmptyIllustrationBits, kEmptyIllustrationWidth, kEmptyIllustrationHeight, x, y, drawWidth,
                        drawHeight, true, true);
    if (message != nullptr && *message != '\0' && rect.height >= drawHeight + 64) {
      constexpr int fontId = UI_12_FONT_ID;
      const auto lines = renderer.wrappedText(fontId, message, std::max(1, rect.width - 96), 2);
      int textY = y + drawHeight + 12;
      for (const auto& line : lines) {
        renderer.drawText(fontId, rect.x + (rect.width - renderer.getTextWidth(fontId, line.c_str(),
                                                                               EpdFontFamily::BOLD)) / 2,
                          textY, line.c_str(), true, EpdFontFamily::BOLD);
        textY += renderer.getLineHeight(fontId);
      }
    }
    return;
  }

  // Fallback: original sparse duck lattice + white message strip.
  constexpr int cell = 96;
  for (int y = rect.y + 12; y + 48 <= rect.y + rect.height; y += cell) {
    for (int x = rect.x + 12; x + 48 <= rect.x + rect.width; x += cell) {
      cpy_duck::drawSparse(renderer, cpy_duck_swim_48, x, y);
    }
  }

  if (message == nullptr || *message == '\0') return;
  constexpr int fontId = UI_12_FONT_ID;
  const auto lines = renderer.wrappedText(fontId, message, std::max(1, rect.width - 96), 2);
  if (lines.empty()) return;
  const int lineHeight = renderer.getLineHeight(fontId);
  constexpr int padX = 24;
  constexpr int padY = 14;
  int blockWidth = 0;
  for (const auto& line : lines) {
    blockWidth = std::max(blockWidth, renderer.getTextWidth(fontId, line.c_str(), EpdFontFamily::BOLD));
  }
  const int blockHeight = static_cast<int>(lines.size()) * lineHeight + padY * 2;
  const int blockX = rect.x + (rect.width - (blockWidth + padX * 2)) / 2;
  int textY = rect.y + (rect.height - blockHeight) / 2 + padY;
  renderer.fillRoundedRect(blockX, textY - padY + 2, blockWidth + padX * 2, blockHeight - 4,
                           CpyMetrics::values.popupCornerRadius, Color::White);
  for (const auto& line : lines) {
    renderer.drawText(fontId, rect.x + (rect.width - renderer.getTextWidth(fontId, line.c_str(), EpdFontFamily::BOLD)) / 2,
                      textY, line.c_str(), true, EpdFontFamily::BOLD);
    textY += lineHeight;
  }
}

void CpyTheme::drawSleepScreen(const GfxRenderer& renderer, const char* status, const char* bookTitle,
                               const int readPercent) const {
  // Sleep face (design frame 12): a night scene only. No current book, no reading stats
  // and no Wi-Fi line -- standby must not claim anything the device cannot
  // know while asleep (ALIGNMENT-AUDIT.md).
  (void)bookTitle;
  (void)readPercent;
  renderer.clearScreen();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer);
  const int centerX = safe.x + safe.width / 2;

#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  // v5 night scene: moon, stars, a closed book, the sleeping duck, ripples and
  // the waterline. Date and time are stacked above the art, leaving the
  // designed whitespace in the middle.
  for (int row = 0; row < kSleepSceneHeight && row < renderer.getScreenHeight(); ++row) {
    const uint8_t* sourceRow = kSleepSceneBits + row * kSleepSceneStride;
    for (int column = 0; column < kSleepSceneWidth && column < renderer.getScreenWidth(); ++column) {
      if (((sourceRow[column / 8] >> (7 - (column & 7))) & 1U) == 0) {
        renderer.drawPixel(column, row, true);
      }
    }
  }
  // The raster's two stray mid-page stars are removed here; the design keeps
  // all three stars in the upper-right cluster around the moon.
  renderer.fillRect(178, 386, 26, 26, false);
  renderer.fillRect(458, 494, 26, 26, false);
  const auto star = [&renderer](const int cx, const int cy, const int arm) {
    renderer.fillRect(cx - 1, cy - arm, 3, arm * 2 + 1, true);
    renderer.fillRect(cx - arm, cy - 1, arm * 2 + 1, 3, true);
  };
  star(548, 64, 7);
  star(616, 92, 9);
  star(636, 166, 6);

  // The raster scene stops at the book; the design's three ripples and the
  // waterline below it are stroked here (1.5-2 px arcs read as hairlines and
  // were lost when the SVG was thresholded).
  const auto ripple = [&renderer](const int baseY, const int x0, const int x1, const int amplitude) {
    constexpr float kTwoPi = 6.2831853f;
    int prevY = baseY;
    for (int x = x0; x <= x1; ++x) {
      const float phase = static_cast<float>(x - x0) * kTwoPi / 64.0f;
      const int y = baseY + static_cast<int>(std::lround(static_cast<float>(amplitude) * std::sin(phase)));
      if (x > x0) renderer.drawLine(x - 1, prevY, x, y, 1, true);
      prevY = y;
    }
  };
  ripple(958, 170, 554, 4);
  ripple(982, 140, 556, 4);
  ripple(1016, 96, renderer.getScreenWidth() - 1, 3);
#else
  const int waterTop = safe.y + safe.height * 79 / 100;
  constexpr int bandHeight = 40;
  constexpr float kTwoPi = 6.2831853f;
  const auto waveAt = [waterTop](const int x) {
    return waterTop + static_cast<int>(std::lround(3.0f * std::sin(static_cast<float>(x) * kTwoPi / 28.0f)));
  };
  for (int x = 0; x < safe.width; ++x) {
    const int y0 = waveAt(x);
    renderer.fillRectDither(safe.x + x, y0 + 1, 1, std::max(1, waterTop + bandHeight - y0 - 1), Color::LightGray);
    if (x + 1 < safe.width) renderer.drawLine(safe.x + x, y0, safe.x + x + 1, waveAt(x + 1), true);
  }

  constexpr int duckSize = 200;
  const int duckX = safe.x + (safe.width - duckSize) / 2;
  const int duckY = waterTop - duckSize * 46 / 64;
  cpy_duck::draw(renderer, cpy_duck_sleep_200, duckX, duckY);
#endif

  // Date line on top, clock under it (design frame 12: 20 px date at y 64,
  // 96 px clock at y 100, both flush left at 40).
  if (cpy_clock::clockPlausible()) {
    struct tm local {};
    const time_t now = time(nullptr);
    localtime_r(&now, &local);
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
    static constexpr StrId kWeekdays[7] = {
        StrId::STR_CAL_WEEKDAY_SUN, StrId::STR_CAL_WEEKDAY_MON, StrId::STR_CAL_WEEKDAY_TUE,
        StrId::STR_CAL_WEEKDAY_WED, StrId::STR_CAL_WEEKDAY_THU, StrId::STR_CAL_WEEKDAY_FRI,
        StrId::STR_CAL_WEEKDAY_SAT,
    };
    char date[64];
    std::snprintf(date, sizeof(date), "%d/%d \xc2\xb7 %s", local.tm_mon + 1, local.tm_mday,
                  I18N.get(kWeekdays[local.tm_wday % 7]));
    renderer.drawText(cpy_clock::kDateFont, safe.x + 40, safe.y + 56, date);
    // drawTime() centres a 320 px ink block; left-align it at 40.
    constexpr int kClockInkWidth = 320;
    cpy_clock::drawTime(renderer, safe.x + 40 + kClockInkWidth / 2, safe.y + 96, local.tm_hour, local.tm_min);
    // Battery capsule bottom-right, real percentage (no Wi-Fi line: standby is
    // offline by design).
    drawBatteryPill(renderer, safe.x + safe.width - 40, safe.y + safe.height - 24 - 20,
                    batteryPercentageVisible());
#else
    cpy_clock::drawDateLine(renderer, centerX, safe.y + 24);
    cpy_clock::drawTime(renderer, centerX, safe.y + 56, local.tm_hour, local.tm_min);
#endif
  } else if (status != nullptr && *status != '\0') {
    // Clock not synced yet: say so instead of drawing an implausible time.
    const int width = renderer.getTextWidth(cpy_clock::kDateFont, status);
    renderer.drawText(cpy_clock::kDateFont, centerX - width / 2, safe.y + safe.height * 21 / 100, status);
  }
}

void CpyTheme::drawSplash(const GfxRenderer& renderer, const char* status, const char* version) const {
  renderer.clearScreen();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer);

  constexpr int duckSize = 260;
  const int duckX = safe.x + (safe.width - duckSize) / 2;
  const int waterTop = safe.y + safe.height / 2 + 40;
  constexpr int bandHeight = 44;
  // The asset's wave row is y=46 of the 64-unit art grid (same geometry the
  // sleep duck uses); align it with the drawn waterline. A 30/64 guess here
  // lifted the duck ~65px and left its built-in wave detached below the band.
  constexpr int duckWaterline = 46;
  const int duckY = waterTop - duckSize * duckWaterline / 64;
  cpy_duck::draw(renderer, cpy_duck_swim_260, duckX, duckY);

  // Water band under the duck: dithered fill with a sine top edge.
  constexpr float kTwoPi = 6.2831853f;
  const auto waveAt = [waterTop](const int x) {
    return waterTop + static_cast<int>(std::lround(3.0f * std::sin(static_cast<float>(x) * kTwoPi / 28.0f)));
  };
  for (int x = 0; x < safe.width; ++x) {
    const int y0 = waveAt(x);
    renderer.fillRectDither(safe.x + x, y0 + 1, 1, std::max(1, waterTop + bandHeight - y0 - 1), Color::LightGray);
    if (x + 1 < safe.width) renderer.drawLine(safe.x + x, y0, safe.x + x + 1, waveAt(x + 1), true);
  }

  const int wordmarkY = waterTop + bandHeight + 48;
  UITheme::drawCenteredText(renderer, safe, UI_12_FONT_ID, wordmarkY, tr(STR_CPY_WORDMARK), true,
                            EpdFontFamily::BOLD);
  if (status && *status) {
    UITheme::drawCenteredText(renderer, safe, UI_10_FONT_ID, wordmarkY + renderer.getLineHeight(UI_12_FONT_ID) + 12,
                              status);
  }
  if (version) {
    UITheme::drawCenteredText(renderer, safe, SMALL_FONT_ID, safe.y + safe.height - 36, version);
  }
}

void CpyTheme::drawMainTabTitle(const GfxRenderer& renderer, const Rect rect, const char* title,
                                const bool masthead) const {
  renderer.fillRect(rect.x, rect.y, rect.width, rect.height, false);
  const int hairlineY = rect.y + rect.height - 1;
  renderer.drawLine(rect.x, hairlineY, rect.x + rect.width - 1, hairlineY, true);

#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  {
  // Masthead (design frame 01): duck + serif page title on the left, date +
  // clock + cache badge + battery capsule on the right. One quiet row; the
  // content below keeps the design's top edge.
  (void)masthead;
  constexpr int labelFont = UI_10_FONT_ID;
  constexpr int duckSize = 35;
  // Mock spacing: the right cluster is flex gap-2, i.e. 8 css = ~15 device px
  // between the cache pill, the date and the clock.
  constexpr int metaGap = 15;
  const int centerY = rect.y + (rect.height - 1) / 2;
  // The mast is the topmost ink on the page, so its ends are the rows that can
  // reach the viewable aperture's corner arc. sideClearance falls back to the
  // row padding, and the cut is 0 on a square panel, so nothing moves there.
  const int mastDepth = std::max(0, centerY);
  const int mastSide = panel_insets::sideClearance(kRowPadding, UITheme::getInstance().getCornerRadius(), mastDepth);
  int textX = rect.x + mastSide;
  if (title != nullptr) {
    renderer.drawMaskAA(cpy2_duck_stand_35.bits, 35, 35, textX, centerY - duckSize / 2, 35, 35, true, true);
    // Mock gap-1.5 (6 css ≈ 11 device) between the duck and the page title.
    textX += duckSize + 11;
  }
  const int right = rect.x + rect.width - mastSide;
  const int pillLeft = right - CpyMetrics::values.batteryWidth;
  const int pillTop = centerY - CpyMetrics::values.batteryHeight / 2;
  drawBatteryPill(renderer, right, pillTop, batteryPercentageVisible());

  // Right metadata, laid out from the pill leftwards: clock closest to the
  // battery, then the date. Keeping both in one row is the whole point of the
  // merged mast; the content below starts where the design's does.
  const int metaY = centerY - renderer.getLineHeight(labelFont) / 2;
  char clock[9] = "--:--";
  TimeUtils::formatCurrentTime(clock, sizeof(clock), SETTINGS.clockFormat == 1);
  const int clockW = renderer.getTextWidth(labelFont, clock, EpdFontFamily::BOLD);
  const int clockX = pillLeft - metaGap - clockW;
  renderer.drawText(labelFont, clockX, metaY, clock, true, EpdFontFamily::BOLD);

  const time_t now = time(nullptr);
  int metaLeft = clockX;
  if (now > 1700000000) {
    struct tm local {};
    localtime_r(&now, &local);
    char date[32];
    std::snprintf(date, sizeof(date), "%d/%d", local.tm_mon + 1, local.tm_mday);
    const int dateW = renderer.getTextWidth(labelFont, date);
    const int dateX = clockX - metaGap - dateW;
    if (dateX > textX + 8) {
      renderer.drawText(labelFont, dateX, metaY, date);
      metaLeft = dateX;
    }
  }

  // Background cache state, left of the date: a capsule with the state glyph
  // and the number of rows still to run (the mock's masthead pill). It only
  // exists while there is work or an unacknowledged completed item; the count
  // is deliberately not tappable.
  const auto cacheBadge = booksource::jobBadge();
  int cacheLeft = metaLeft;
  if (cacheBadge != booksource::JobBadge::None) {
    char pending[8] = {};
    if (cacheBadge != booksource::JobBadge::Done) {
      const uint32_t queued = booksource::pendingJobCount();
      if (queued > 0) std::snprintf(pending, sizeof(pending), "%u", static_cast<unsigned>(queued));
    }
    constexpr int glyph = 18;
    // Mock pill: px-1.5 + w-2.5 glyph + gap-0.5 + 9.5 mono number. px-1.5 is
    // 6 css ≈ 11 device; 5 still left the number's lower-right corner riding
    // the capsule's end arc (capture 2026-12-16), and the mock's own digit run
    // ends several px short of the stroke.
    constexpr int padX = 6;
    const int textW = pending[0] != '\0' ? renderer.getTextWidth(labelFont, pending) + 5 : 0;
    // The mock's capsule is ~30 px tall; 28 left the number's lower-right
    // corner riding the end arc (capture 2026-12-16).
    const int capH = std::max(30, renderer.getFontAscenderSize(labelFont) + 8);
    const int capW = padX * 2 + glyph + textW;
    const int x = metaLeft - metaGap - capW;
    const int y = centerY - capH / 2;
    cacheLeft = x;
    renderer.drawRoundedRect(x, y, capW, capH, 1, capH / 2, true);
    const int gx = x + padX;
    const int gy = centerY - glyph / 2;
    switch (cacheBadge) {
      case booksource::JobBadge::Working:
        renderer.fillRect(gx + 7, gy + 1, 4, 8, true);
        renderer.drawLine(gx + 3, gy + 9, gx + 9, gy + 15, 3, true);
        renderer.drawLine(gx + 15, gy + 9, gx + 9, gy + 15, 3, true);
        renderer.drawLine(gx + 2, gy + 17, gx + 16, gy + 17, 2, true);
        break;
      case booksource::JobBadge::Paused:
        renderer.fillRect(gx + 4, gy + 2, 4, 14, true);
        renderer.fillRect(gx + 10, gy + 2, 4, 14, true);
        break;
      case booksource::JobBadge::Done:
        renderer.drawLine(gx + 2, gy + 9, gx + 7, gy + 15, 3, true);
        renderer.drawLine(gx + 7, gy + 15, gx + 16, gy + 2, 3, true);
        break;
      default:
        break;
    }
    if (pending[0] != '\0') {
      renderer.drawText(labelFont, gx + glyph + 2, centerY - renderer.getFontAscenderSize(labelFont) / 2, pending);
    }
  }

  if (title == nullptr || *title == '\0') return;
  const int titleRight = cacheLeft - 12;
  // The page title is the one display face on the masthead, at the mock's
  // 17 css (≈33 device px). The 23 pt / 48 px face belongs to the old 48 px
  // subpage headline and dwarfed the duck here. Clock/date/badge stay on the
  // small UI face.
  constexpr int titleFont = NOTOSERIF_16_FONT_ID;
  const std::string shown =
      renderer.truncatedText(titleFont, title, std::max(1, titleRight - textX), EpdFontFamily::BOLD);
  const int titleY = centerY - renderer.getLineHeight(titleFont) / 2;
  renderer.drawText(titleFont, textX, titleY, shown.c_str(), true, EpdFontFamily::BOLD);
  return;
  }
#endif

  // The masthead strip is retired: mainTabMastheadHeight() is 0 and the
  // wordmark + date moved into the status bar row. The branch stays for the
  // base-class contract only; with no reserved height it can never draw.
  int titleTop = rect.y;
  if (masthead && mainTabMastheadHeight() > 0) {
    const int stripH = mainTabMastheadHeight();
    titleTop = rect.y + stripH;
  }

  // 页标题 = 宋体特黑 (design doc line 42). ReadPico embeds a real Song serif
  // at the mockups' ~48px (Noto Serif SC subset, main.cpp registration);
  // C3 keeps the legacy reader face because the subset does not fit its
  // flash budget (user feedback: the 18px alias read as a label, and the
  // built-in "serif" ids all resolve to one sans fallback).
  // Same gate as the registration in main.cpp: the embedded serif exists in
  // every high-density build (the simulator included — the stray BOARD_HAS_
  // PSRAM condition kept it out of sim verification and hid a missing-glyph
  // fallback). C3 has no high-density profile and keeps the legacy face.
#if defined(CROSSMUX_UI_PROFILE_HIGH_DPI)
  constexpr int titleFont = NOTOSERIF_TITLE_FONT_ID;
#else
  constexpr int titleFont = NOTOSERIF_18_FONT_ID;
#endif
  const int titleHeight = renderer.getLineHeight(titleFont);
  const int rowHeight = rect.height - (titleTop - rect.y);
  const int centerY = titleTop + (rowHeight - 1) / 2;
  // Same corner rule as the mast above: the band's centre row is its outermost
  // ink, and the cut is 0 on every profile that ships this path today.
  const int mastDepth = std::max(0, centerY);
  const int mastSide = panel_insets::sideClearance(kRowPadding, UITheme::getInstance().getCornerRadius(), mastDepth);
  int textX = rect.x + mastSide;
  if (title != nullptr) {
    constexpr int duckSize = 36;
    const int duckY = centerY - duckSize / 2;
    cpy_duck::draw(renderer, cpy_duck_stand_36, textX, duckY);
    textX += duckSize + 16;
  }
  const int titleRight = rect.x + rect.width - mastSide;
  if (title == nullptr || *title == '\0') return;

  const std::string shown =
      renderer.truncatedText(titleFont, title, std::max(1, titleRight - textX), EpdFontFamily::BOLD);
  renderer.drawText(titleFont, textX, centerY - titleHeight / 2, shown.c_str(), true, EpdFontFamily::BOLD);
}

void CpyTheme::drawMainTabStatusBar(const GfxRenderer& renderer, const Rect rect) const {
  if (rect.width <= 0 || rect.height <= 0) return;
  // One type size for the whole meta row (device feedback): the clock used to
  // be smaller than the wordmark and date, which read as three stray elements.
  // The pill's digits keep their own mono face; the row's text does not.
  constexpr int metaFontId = UI_10_FONT_ID;
  const int edgeInset = CpyMetrics::values.headerSidePadding;
  const int right = std::min(rect.x + rect.width - 1, renderer.getScreenWidth() - edgeInset);
  const int textY = rect.y + (rect.height - renderer.getLineHeight(metaFontId)) / 2;
  const GfxRenderer::ClipScope clip(renderer, rect.x, rect.y, rect.width, rect.height);

  char timeText[9] = "--:--";
  TimeUtils::formatCurrentTime(timeText, sizeof(timeText), SETTINGS.clockFormat == 1);
  renderer.drawText(metaFontId, std::max(rect.x, edgeInset), textY, timeText);

  // Masthead merged into this row (user feedback, 2026-10-16): the wordmark
  // sits centred and the date tucks against the battery pill, replacing the
  // separate 44px wordmark/date strip that used to sit above the title band.
  const char* wordmark = tr(STR_CPY_WORDMARK);
  const int wordmarkW = renderer.getTextWidth(metaFontId, wordmark);
  renderer.drawText(metaFontId, rect.x + (rect.width - wordmarkW) / 2, textY, wordmark);
  const time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm local {};
    localtime_r(&now, &local);
    char date[16];
    std::snprintf(date, sizeof(date), "%d/%d", local.tm_mon + 1, local.tm_mday);
    const int dateW = renderer.getTextWidth(metaFontId, date);
    renderer.drawText(metaFontId, right - CpyMetrics::values.batteryWidth - 16 - dateW, textY, date);
  }
  // A single hairline under the row keeps the 报头 rule the strip carried.
  renderer.drawLine(rect.x + kRowPadding, rect.y + rect.height - 1, rect.x + rect.width - kRowPadding,
                    rect.y + rect.height - 1, true);

  const int pillTop = rect.y + (rect.height - CpyMetrics::values.batteryHeight) / 2;

  // Background paragraph-comment cache state. It sits just left of the date (or
  // the battery when the clock is not set) and only exists while there is work
  // or an unacknowledged completed item.
  const auto cacheBadge = booksource::jobBadge();
  if (cacheBadge != booksource::JobBadge::None) {
    const int size = 22;
    int iconRight = right - CpyMetrics::values.batteryWidth - 10;
    if (now > 1700000000) {
      struct tm local {};
      localtime_r(&now, &local);
      char date[16];
      std::snprintf(date, sizeof(date), "%d/%d", local.tm_mon + 1, local.tm_mday);
      iconRight -= renderer.getTextWidth(metaFontId, date) + 10;
    }
    const int x = iconRight - size;
    const int y = rect.y + (rect.height - size) / 2;
    switch (cacheBadge) {
      case booksource::JobBadge::Working:
        // Down-arrow into a tray: "downloading".
        renderer.fillRect(x + 9, y + 2, 4, 10, true);
        renderer.drawLine(x + 4, y + 11, x + 11, y + 18, 3, true);
        renderer.drawLine(x + 11, y + 18, x + 18, y + 11, 3, true);
        renderer.drawLine(x + 3, y + 21, x + 19, y + 21, 2, true);
        break;
      case booksource::JobBadge::Paused:
        renderer.fillRect(x + 6, y + 3, 4, 16, true);
        renderer.fillRect(x + 14, y + 3, 4, 16, true);
        break;
      case booksource::JobBadge::Done:
        renderer.drawLine(x + 3, y + 12, x + 9, y + 18, 3, true);
        renderer.drawLine(x + 9, y + 18, x + 19, y + 4, 3, true);
        break;
      default:
        break;
    }
  }

  drawBatteryPill(renderer, right, pillTop, batteryPercentageVisible());
}
