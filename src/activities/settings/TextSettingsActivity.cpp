#include "TextSettingsActivity.h"

#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <I18n.h>
#include <Logging.h>
#include <SdCardFontCache.h>
#ifdef ENABLE_CHINESE_VERSION
#include <Memory.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "NetworkStartup.h"
#include "ReaderFontSizes.h"
#include "ReaderLineSpacing.h"
#include "SdCardFontSystem.h"
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
#include "Typography.h"
#endif
#include "TextSettingsPreview.h"
#ifdef ENABLE_CHINESE_VERSION
#include "activities/settings/FontDownloadActivity.h"
#endif
#include "activities/util/IntervalSelectionActivity.h"
#include "components/FontPreloadView.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace fui = freeink::ui;

namespace {
// Tab labels for Font | Size | Layout | Style.
constexpr StrId TAB_NAME_IDS[] = {StrId::STR_FONT, StrId::STR_SIZE, StrId::STR_LAYOUT, StrId::STR_STYLE};

constexpr StrId LAYOUT_ROW_NAME_IDS[] = {StrId::STR_LINE_SPACING,      StrId::STR_LINE_SPACING_PERCENT,
                                         StrId::STR_WORD_SPACING,      StrId::STR_CHARACTER_SPACING,
                                         StrId::STR_EXTRA_SPACING,     StrId::STR_FIRST_LINE_INDENT,
                                         StrId::STR_FIRST_LINE_INDENT, StrId::STR_PARAGRAPH_INDENTATION,
                                         StrId::STR_ALIGNMENT,         StrId::STR_SCREEN_MARGIN,
                                         StrId::STR_VERTICAL_TEXT,     StrId::STR_VERTICAL_BOTTOM_ALIGN};
constexpr StrId VERTICAL_TEXT_IDS[] = {StrId::STR_VERTICAL_OFF, StrId::STR_VERTICAL_ON};
constexpr StrId STYLE_ROW_NAME_IDS[] = {StrId::STR_FOCUS_READING,
                                        StrId::STR_READING_GUIDE_LINE,
                                        StrId::STR_READING_GUIDE_LINE_STYLE,
                                        StrId::STR_READING_GUIDE_LINE_OFFSET,
                                        StrId::STR_HYPHENATION,
                                        StrId::STR_EMBEDDED_STYLE,
                                        StrId::STR_FAKE_BOLD,
                                        StrId::STR_TEXT_AA};

constexpr StrId LINE_SPACING_IDS[] = {StrId::STR_TIGHT, StrId::STR_NORMAL, StrId::STR_WIDE, StrId::STR_EXTRA_WIDE};
constexpr StrId FIRST_LINE_INDENT_IDS[] = {StrId::STR_FIRST_LINE_INDENT_AUTO, StrId::STR_FIRST_LINE_INDENT_INDENT,
                                           StrId::STR_FIRST_LINE_INDENT_NO_INDENT};
static_assert(std::size(FIRST_LINE_INDENT_IDS) == 3);
constexpr StrId EXTRA_SPACING_IDS[] = {StrId::STR_EXTRA_SPACING_OFF,  StrId::STR_EXTRA_SPACING_0_5,
                                       StrId::STR_EXTRA_SPACING_0_75, StrId::STR_EXTRA_SPACING_1,
                                       StrId::STR_EXTRA_SPACING_1_25, StrId::STR_EXTRA_SPACING_1_5};
constexpr StrId SYNTHETIC_BOLD_IDS[] = {StrId::STR_STATE_OFF, StrId::STR_FAKE_BOLD_LIGHT, StrId::STR_FAKE_BOLD_STANDARD,
                                        StrId::STR_FAKE_BOLD_HEAVY};
static_assert(std::size(SYNTHETIC_BOLD_IDS) == CrossPointSettings::SYNTHETIC_BOLD_COUNT);
int findCurrentFontIndex(const SdCardFontRegistry* registry, const char* sdFontFamilyName, uint8_t fontFamily) {
  if (sdFontFamilyName[0] != '\0' && registry) {
    const auto& families = registry->getFamilies();
    const auto family = std::find_if(families.begin(), families.end(), [sdFontFamilyName](const auto& candidate) {
      return candidate.name == sdFontFamilyName;
    });
    if (family != families.end()) {
      return CrossPointSettings::BUILTIN_FONT_COUNT + static_cast<int>(family - families.begin());
    }
  }

  return fontFamily < CrossPointSettings::BUILTIN_FONT_COUNT ? fontFamily : 0;
}

constexpr StrId WORD_SPACING_IDS[] = {StrId::STR_SPACING_50_PERCENT,  StrId::STR_SPACING_75_PERCENT,
                                      StrId::STR_SPACING_100_PERCENT, StrId::STR_SPACING_125_PERCENT,
                                      StrId::STR_SPACING_150_PERCENT, StrId::STR_SPACING_175_PERCENT,
                                      StrId::STR_SPACING_200_PERCENT};
constexpr StrId CHARACTER_SPACING_IDS[] = {StrId::STR_SPACING_MINUS_2, StrId::STR_SPACING_MINUS_1,
                                           StrId::STR_SPACING_ZERO, StrId::STR_SPACING_PLUS_1,
                                           StrId::STR_SPACING_PLUS_2};
constexpr StrId ALIGNMENT_IDS[] = {StrId::STR_JUSTIFY, StrId::STR_ALIGN_LEFT, StrId::STR_CENTER, StrId::STR_ALIGN_RIGHT,
                                   StrId::STR_BOOK_S_STYLE};
constexpr StrId GUIDE_LINE_STYLE_IDS[] = {StrId::STR_SOLID_LINE, StrId::STR_SHORT_DASH,  StrId::STR_MEDIUM_DASH,
                                          StrId::STR_LONG_DASH,  StrId::STR_DOTTED_LINE, StrId::STR_WAVY_LINE};
constexpr int MARGIN_MIN = CrossPointSettings::SCREEN_MARGIN_MIN;
constexpr int MARGIN_MAX = CrossPointSettings::SCREEN_MARGIN_MAX;
constexpr int MARGIN_STEP = CrossPointSettings::SCREEN_MARGIN_STEP;
constexpr StrId OK_OPTION[] = {StrId::STR_OK_BUTTON};
constexpr int WORD_SPACING_MIN = CrossPointSettings::WORD_SPACING_MIN;
constexpr int WORD_SPACING_MAX = CrossPointSettings::WORD_SPACING_MAX;
constexpr int WORD_SPACING_STEP = CrossPointSettings::WORD_SPACING_STEP;
static_assert(std::size(WORD_SPACING_IDS) == (WORD_SPACING_MAX - WORD_SPACING_MIN) / WORD_SPACING_STEP + 1);
}  // namespace

TextSettingsActivity::TextSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                           const SdCardFontRegistry* registry, Tab initialTab,
                                           const InitialFontState initialFontState, const StartMode startMode)
    : UiTabListActivity("TextSettings", renderer, mappedInput),
      registry_(registry),
      tab_(initialTab),
      initialFontState_(initialFontState),
      startMode_(startMode) {}

const char* TextSettingsActivity::tabLabel(const int index) const { return I18N.get(TAB_NAME_IDS[index]); }

void TextSettingsActivity::onEnter() {
  UiTabListActivity::onEnter();

  if (sdFontSystem.adoptCompleteChineseNotoSans()) initialFontState_ = InitialFontState::Changed;
  // This sheet only ever draws a sample line plus UI strings, so let a vector
  // reader face load with a 128 KB glyph cache instead of 1 MB; onExit() puts the
  // full budget back. Must happen before ensureLoaded() below, which is what
  // actually builds the face. See SdCardFontSystem::setPreviewBudget().
  sdFontSystem.setPreviewBudget(true);
  {
    RenderLock lock(*this);
    sdFontSystem.ensureLoaded(renderer, false);
  }
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
  // A fixed family's fallback size needs its built-in face before the sample
  // renders; typography::apply is a no-op when the face set is unchanged.
  typography::apply(renderer, SETTINGS.uiFontScale);
#endif

  metrics_ = UITheme::getInstance().getMetrics();
  // Everything below is measured from the safe rect: in landscape (or on a board
  // that reserves a bezel/button-hint band) the raw screen metrics put the list
  // and preview under that band, which clipped the bottom rows.
  const Rect safeArea = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int safeBottom = safeArea.y + safeArea.height;
  sideInset = safeArea.x;
  rightInset = renderer.getScreenWidth() - (safeArea.x + safeArea.width);
  bottomInset = renderer.getScreenHeight() - safeBottom;
  afterHeader = safeArea.y + metrics_.topPadding + metrics_.headerHeight + metrics_.verticalSpacing;
  bottomReserved = metrics_.buttonHintsHeight + metrics_.verticalSpacing;
  usableHeight = safeBottom - afterHeader - bottomReserved;
  previewHeight = usableHeight * metrics_.previewHeightPercent / 100;

  fonts_.clear();
  fonts_.reserve(CrossPointSettings::BUILTIN_FONT_COUNT + (registry_ ? registry_->getFamilyCount() : 0));
#ifdef ENABLE_CHINESE_VERSION
  if (!registry_ || !registry_->findFamily(SdCardFontSystem::COMPLETE_CHINESE_NOTO_SANS_FAMILY)) {
    fonts_.push_back({I18N.get(StrId::STR_NOTO_SANS), true, static_cast<uint8_t>(CrossPointSettings::NOTOSANS)});
  }
#else
  fonts_.push_back({I18N.get(StrId::STR_NOTO_SERIF), true, static_cast<uint8_t>(CrossPointSettings::NOTOSERIF)});
  fonts_.push_back({I18N.get(StrId::STR_NOTO_SANS), true, static_cast<uint8_t>(CrossPointSettings::NOTOSANS)});
#endif
  if (registry_) {
    const auto& families = registry_->getFamilies();
    for (int i = 0; i < static_cast<int>(families.size()); i++) {
      FontEntry entry;
      entry.name = families[i].name;
      entry.isBuiltin = false;
      entry.settingIndex = static_cast<uint8_t>(CrossPointSettings::BUILTIN_FONT_COUNT + i);
      // 矢量字体（.ttf/.otf/.ttc）是运行时光栅化的，任意字号都能显示；其余是预烤好的
      // .cpfont 字集。标记只进 label，不进 name —— 见 FontEntry::label 的说明。
      // 标记按真实扩展名（TTF/OTF/TTC），不能把所有矢量字体都标成 TTF。
      // / Vector families are rasterized at runtime and work at any size; the rest are
      // pre-rasterized .cpfont sets. The marker goes into `label`, never into `name`,
      // and follows the file's real extension — an .otf is not a "TTF".
      if (families[i].vector) {
        const char* tag = families[i].formatTag();
        entry.label = entry.name + "  " + (tag ? tag : I18N.get(StrId::STR_VECTOR_FONT_TAG));
      }
      fonts_.push_back(std::move(entry));
    }
  }

  rebuildSizeList();

  currentFamilyIndex_ = 0;
  for (int i = 0; i < static_cast<int>(fonts_.size()); i++) {
    const auto& font = fonts_[i];
    const bool selected = font.isBuiltin
                              ? SETTINGS.sdFontFamilyName[0] == '\0' && font.settingIndex == SETTINGS.fontFamily
                              : font.name == SETTINGS.sdFontFamilyName;
    if (selected) {
      currentFamilyIndex_ = i;
      break;
    }
  }
  initialFamilyIndex_ = currentFamilyIndex_;
  initialPointSize_ = SETTINGS.fontPointSize;
  initialSdFontFlashPreload_ = SETTINGS.sdFontFlashPreload;
  // Per-tab ring positions (0 = tab bar, 1..N = row). The base reset each
  // tab's nav with followOnBuild armed, so each tab's first build shows its
  // remembered selection (Family/Size open on the current item).
  for (auto& n : tabNavs) n.selected = 1;  // default to the first list row
  tabNavs[static_cast<int>(Tab::Family)].selected = currentFamilyIndex_ + 1;
  tabNavs[static_cast<int>(Tab::Size)].selected = currentSizeIndex_ + 1;
  tabNavs[static_cast<int>(tab_)].selected = 0;  // screen opens with the tab bar focused, not a list row

  rebuildRowItems();
  if (startMode_ == StartMode::AskThenExit || startMode_ == StartMode::PreloadThenExit) {
    exitAfterFinalFont(ExitDestination::Previous);
  }
}

void TextSettingsActivity::onExit() {
  // ★ No RenderLock here: ActivityManager::exitActivity() already holds it while it
  // calls onExit() (the same contract WeReadBrowseActivity documents). Taking it
  // again on the same task blocks forever on the non-recursive mutex -- the UI froze
  // with renderHolder=loopTask and no "Exiting activity: TextSettings" line, because
  // the deadlock happened before Activity::onExit() logged.
  // Back to the reading budget before anything repaints: the reader (or the
  // settings page behind this one) calls ensureLoaded() again and must get the
  // 1 MB reader cache, not the 128 KB preview one.
  sdFontSystem.setPreviewBudget(false);
  // Release .cpfont preview faces; the vector-font cache has a separate lifetime.
  if (renderer.hasFrameBuffer()) {
    sdFontSystem.releaseLoadedFont(renderer);
  }
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
  // The reader behind this sheet was laid out for the previous size; load the
  // selected one before it repaints.
  typography::apply(renderer, SETTINGS.uiFontScale);
#endif
  Activity::onExit();
}

// Rebuilds rowItems_ (label + actionValue) for the active tab. Structural —
// call only when tab_ or its backing data (fonts_/sizes_) changes, never from
// buildScreen(), which just refreshes rowValues_/rowItems_[].value in place.
void TextSettingsActivity::rebuildRowItems() {
  const int count = listCount();
  rowValues_.assign(count, std::string());
  rowItems_.clear();
  rowItems_.reserve(count);
  for (int i = 0; i < count; i++) {
    fui::ListItem item;
    switch (tab_) {
      case Tab::Family:
        item.label = fonts_[i].label.empty() ? fonts_[i].name.c_str() : fonts_[i].label.c_str();
        break;
      case Tab::Size:
        item.label = sizes_[i].name.c_str();
        break;
      case Tab::Layout:
        item.label = I18N.get(LAYOUT_ROW_NAME_IDS[static_cast<int>(layoutRowAt(i))]);
        break;
      case Tab::Style:
        item.label = I18N.get(STYLE_ROW_NAME_IDS[static_cast<int>(styleRowAt(i))]);
        break;
      default:
        break;
    }
    item.actionValue = static_cast<int16_t>(i);
    rowItems_.push_back(item);
  }
}

// The selectable sizes belong to the active family, so this runs on entry and
// again after every family change. A family change goes through ensureLoaded(),
// which snaps SETTINGS.fontPointSize into the new family's set — but entry does
// not, so the highlight is resolved by snapping rather than by exact match.
void TextSettingsActivity::rebuildSizeList() {
  const std::vector<uint8_t> points = readerFontPointSizes(registry_, SETTINGS.sdFontFamilyName);

  // The stored size can still sit outside this family's set — e.g. the family
  // was deleted while selected, or the card was swapped. Highlight the size the
  // reader actually renders, which getReaderFontId() resolves the same way.
  const uint8_t selectedPt = snapToNearestPointSize(points, SETTINGS.fontPointSize);

  sizes_.clear();
  sizes_.reserve(points.size());
  currentSizeIndex_ = 0;
  for (const uint8_t pt : points) {
    // "pt" is deliberately not translated: it is the typographic unit symbol,
    // written the same way in every language CrossPoint ships. A fixed
    // .cpfont cannot rasterize the scalable tail, so those rows say they will
    // use the built-in face; selecting one switches the family.
    const bool native = readerFontPointSizeIsNative(registry_, SETTINGS.sdFontFamilyName, pt);
    char label[32];
    snprintf(label, sizeof(label), "%u pt%s", pt, native ? "" : tr(STR_FONT_SYSTEM_SUFFIX));
    if (pt == selectedPt) currentSizeIndex_ = static_cast<int>(sizes_.size());
    sizes_.push_back({label, pt});
  }
}

void TextSettingsActivity::onTabAction(const int index) {
  if (optionPopup_.isActive()) return;
  if (index < 0) return;
  if (tab_ != static_cast<Tab>(index)) {
    tab_ = static_cast<Tab>(index);
    rebuildRowItems();
    auto& n = activeNav();
    n.selected = 0;          // tab taps land with the tab bar focused (legacy tap behavior)
    n.followOnBuild = true;  // pull the new tab's viewport to its remembered selection
    requestUpdate();
  }
  // The switched-to tab repaints as the selected pill; a flash overlay on top
  // of it just repaints the pill in the focused style.
  app.clearTapFlash();
}

void TextSettingsActivity::onTabBarExtraAction() {
  if (optionPopup_.isActive()) return;
  // Tab-bar preview switch: the real reader setting, so the sample above and the
  // next page turn agree.
  const bool toSixteen = SETTINGS.fastPageTurn != 0;
  SETTINGS.fastPageTurn = toSixteen ? 0 : 1;
  if (toSixteen && SETTINGS.textAntiAliasing == 0) {
    // 16-level text needs anti-aliasing; without it the reader is 1-bit too and the
    // "16-bit" preview would be a lie. Turn it on so the sample shows the real thing.
    SETTINGS.textAntiAliasing = 1;
  }
  SETTINGS.saveToFile();
  requestUpdate();
}

void TextSettingsActivity::activateIndex(const int index) {
  if (optionPopup_.isActive()) return;
  // Most rows repaint a different surface (popup, preview, new value);
  // a lingering tap flash would gray an unrelated element.
  app.clearTapFlash();
  activateRow(index);
}

bool TextSettingsActivity::handleCustomInput() {
  if (exitPrompt_ == ExitPrompt::TooLarge) {
    if (millis() - noticeStartedAt_ >= fontpreload::NOTICE_DURATION_MS) {
      // A contact started on the notice must not release into the next screen.
      for (uint8_t button = 0; button < MappedInputManager::kButtonCount; ++button) {
        if (mappedInput.isPressed(static_cast<MappedInputManager::Button>(button))) return true;
      }
      int x = 0, y = 0;
      if (mappedInput.isScreenTouchHeld(x, y)) return true;
      completeExit();
    }
    return true;
  }
  if (exitPromptWaitForBackRelease_) {
    exitPromptWaitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
    return true;  // Consume the inherited hold and release.
  }
  const bool handled = optionPopup_.handleInput(mappedInput, [this] { requestUpdate(); });
  if (exitPrompt_ != ExitPrompt::None && !optionPopup_.isActive()) {
    const bool accepted = exitPrompt_ == ExitPrompt::Accepted;
    {
      RenderLock lock(*this);
      exitPrompt_ = ExitPrompt::None;
    }
    if (accepted) {
      finishFinalFont(true);
    } else {
      completeExit();
    }
    return true;
  }
  return handled;
}

void TextSettingsActivity::debugConfirm() {
  // Mirrors handleButtons()'s Confirm arm exactly, so a serial soak exercises the
  // same path a finger does.
  if (ringPos() == 0) {
    switchTab();
  } else {
    activateRow(ringPos() - 1);
  }
}

bool TextSettingsActivity::handleButtons() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    exitAfterFinalFont(ExitDestination::Previous);
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (ringPos() == 0) {
      switchTab();
    } else {
      activateRow(ringPos() - 1);
    }
    return true;
  }

  return false;
}

void TextSettingsActivity::buildTabBar(UiScreen& screen, const bool boldLabels) {
  if (!UITheme::getInstance().usesCpyLayout()) {
    UiTabListActivity::buildTabBar(screen, boldLabels);
    return;
  }
  // Same tab language as My -> Settings (plain text + 4 px underline + a
  // full-width rule). The SDK's default capsule strip made this subgroup look
  // like a different app from the page that opened it.
  const auto& tokens = screen.theme();
  const fui::Rect band = screen.takeTop(72, 8).inset(fui::Insets{0, 40, 0, 40});
  fui::Paint ink = fui::Paint::solid(fui::Color::Black);
  int x = band.x;
  for (int i = 0; i < tabCount(); ++i) {
    fui::TextStyle style = tokens.bodyText;
    const bool active = i == activeTab();
    style.bold = active;
    const char* label = tabLabel(i);
    const int16_t textW = screen.target().measureText(style.font, label, style).width;
    screen.target().text(fui::Rect{static_cast<int16_t>(x), band.y, textW, band.height}, label, style);
    if (active) {
      const int16_t lineH = screen.target().lineHeight(style.font);
      const int16_t underlineY = static_cast<int16_t>(band.y + (band.height + lineH) / 2 + 4);
      screen.target().fill(fui::Rect{static_cast<int16_t>(x), underlineY, textW, 4}, ink, 2);
    }
    screen.frame().hit(fui::Rect{static_cast<int16_t>(x - 8), band.y, static_cast<int16_t>(textW + 16), band.height},
                       ACTION_TAB, static_cast<int16_t>(i), fui::InputTouch);
    x += textW + 36;
  }
  // Right-aligned preview switch: toggles the reader's fast (1-bit) page-turn mode
  // so the sample above shows the two rendering paths. Label is the existing
  // STR_FAST_PAGE_TURN, cut before its parenthesis when the full name does not fit
  // beside four tabs (the state itself is shown by the capsule).
  {
    char labelBuf[64];
    const char* full = tr(STR_FAST_PAGE_TURN);
    size_t n = 0;
    while (full[n] != '\0' && full[n] != '\xEF' && n + 1 < sizeof(labelBuf)) {  // '\xEF' starts "（"
      labelBuf[n] = full[n];
      ++n;
    }
    while (n > 0 && (labelBuf[n - 1] == ' ' || labelBuf[n - 1] == '\t')) --n;
    labelBuf[n] = '\0';
    const char* label = n > 0 ? labelBuf : full;

    fui::TextStyle style = tokens.smallText;
    const int16_t labelW = screen.target().measureText(style.font, label, style).width;
    constexpr int16_t kToggleW = 68;
    constexpr int16_t kToggleH = 38;
    constexpr int16_t kGap = 8;
    const int16_t total = static_cast<int16_t>(labelW + kGap + kToggleW);
    const int16_t right = static_cast<int16_t>(band.right());
    const int16_t startX = static_cast<int16_t>(right - total);
    // `x` still holds the end of the last tab plus one gap; drop that gap before
    // deciding whether the switch fits on this row.
    const int16_t tabsEnd = static_cast<int16_t>(x - 36);
    const bool fitsInBand = startX > tabsEnd + 8;
    const int16_t rowY = fitsInBand ? band.y : static_cast<int16_t>(afterHeader + previewHeight - 40);
    // Same rect/height the tabs use, so the target centres this label exactly like
    // them instead of drifting a few pixels down.
    screen.target().text(fui::Rect{startX, rowY, labelW, band.height}, label, style);

    const bool on = SETTINGS.fastPageTurn != 0;
    const int16_t kr = 15;
    const int16_t kInset = 4;
    const fui::Rect capsule{static_cast<int16_t>(startX + labelW + kGap),
                            static_cast<int16_t>(rowY + (band.height - kToggleH) / 2), kToggleW, kToggleH};
    screen.target().fill(capsule, on ? ink : fui::Paint::solid(fui::Color::White),
                         static_cast<uint8_t>(kToggleH / 2));
    screen.target().stroke(capsule, ink, 2, static_cast<uint8_t>(kToggleH / 2));
    const fui::Rect knob{static_cast<int16_t>(capsule.x + (on ? kToggleW - kInset - kr * 2 : kInset)),
                         static_cast<int16_t>(capsule.y + kInset), static_cast<int16_t>(kr * 2),
                         static_cast<int16_t>(kr * 2)};
    // Design 07 switch: off knob is paper with an ink ring, not a black dot.
    screen.target().fill(knob, fui::Paint::solid(fui::Color::White), static_cast<uint8_t>(kr));
    if (!on) screen.target().stroke(knob, ink, 2, static_cast<uint8_t>(kr));
    screen.frame().hit(fui::Rect{static_cast<int16_t>(startX - 8), rowY, static_cast<int16_t>(total + 16), band.height},
                       ACTION_TAB, kTabBarExtraAction, fui::InputTouch);
  }
  const int16_t ruleY = static_cast<int16_t>(band.bottom() - 1);
  screen.target().fill(fui::Rect{40, ruleY, static_cast<int16_t>(renderer.getScreenWidth() - 80), 1}, ink);
}

void TextSettingsActivity::buildScreen(UiScreen& screen) {
  // Content sits below the preview pane (render() draws header + preview
  // directly) and above the caption band + button hints.
  const int tabTop = afterHeader + previewHeight;
  const int captionHeight = renderer.getTextHeight(UI_10_FONT_ID) + metrics_.verticalSpacing;
  // Keep the reserved bands out of the list: right/bottom from the safe rect (the
  // caption band shares the bottom one), left from the safe area's x inset.
  const int listBottomInset = std::max(bottomReserved + captionHeight, bottomInset);
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(tabTop), static_cast<int16_t>(rightInset),
                                                static_cast<int16_t>(listBottomInset),
                                                static_cast<int16_t>(sideInset)});

  buildTabBar(screen);

  // rowItems_ (label/actionValue) was built by rebuildRowItems() when the tab
  // was last switched; only the live value text needs refreshing here, by
  // assigning into the existing rowValues_ strings (no vector growth) rather
  // than building a new items/values vector on every render.
  const int count = listCount();
  for (int i = 0; i < count; i++) {
    switch (tab_) {
      case Tab::Family:
        rowValues_[i] = (i == currentFamilyIndex_) ? tr(STR_SELECTED) : "";
        break;
      case Tab::Size:
        rowValues_[i] = (i == currentSizeIndex_) ? tr(STR_SELECTED) : "";
        break;
      case Tab::Layout:
        rowValues_[i] = layoutValueText(i);
        break;
      case Tab::Style:
        // Boolean rows are overwritten by setCheckboxRow() below (it clears value
        // and draws the capsule); the picker rows are the ones that need the text.
        rowValues_[i] = styleValueText(i);
        break;
      default:
        break;
    }
    rowItems_[i].value = rowValues_[i].empty() ? nullptr : rowValues_[i].c_str();
    rowItems_[i].toggle = false;
    if (tab_ == Tab::Layout) {
      // Boolean layout rows draw as the same capsule/checkbox the Style tab
      // uses. layoutRowAt() keeps this in step with the row list (the
      // bottom-align row is absent in vertical layout).
      if (layoutRowAt(i) == LayoutRow::VerticalBottomAlign) {
        GUI.setCheckboxRow(rowItems_[i], SETTINGS.verticalBottomAlign);
      }
    }
    if (tab_ == Tab::Style) {
      switch (styleRowAt(i)) {
        case StyleRow::FocusReading:
          GUI.setCheckboxRow(rowItems_[i], SETTINGS.focusReadingEnabled);
          break;
        case StyleRow::ReadingGuideLine:
          GUI.setCheckboxRow(rowItems_[i], SETTINGS.readingGuideLineEnabled);
          break;
        case StyleRow::Hyphenation:
          GUI.setCheckboxRow(rowItems_[i], SETTINGS.hyphenationEnabled);
          break;
        case StyleRow::EmbeddedStyle:
          GUI.setCheckboxRow(rowItems_[i], SETTINGS.embeddedStyle);
          break;
        case StyleRow::AntiAliasing:
          GUI.setCheckboxRow(rowItems_[i], SETTINGS.textAntiAliasing);
          break;
        default:
          break;
      }
    }
  }

  fui::ListProps props;
  props.items = rowItems_.data();
  props.count = static_cast<uint16_t>(rowItems_.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  props.valueInset = 8;               // air between the value and the row edge
  // Keep titles and values at the same list font size; long labels may wrap.
  props.labelText = UITheme::getInstance().hasMainTabs() ? screen.theme().bodyText : screen.theme().smallText;
  props.labelText.maxLines = 2;
  // CPY: the same row rhythm and group card as My -> Settings. Without this
  // the text-settings subgroup fell back to the legacy full-width list, which
  // is what made it look like a different app from the page that opened it.
  if (UITheme::getInstance().usesCpyLayout()) {
    props.rowHeight = 80;
    props.rowGap = 0;
    props.labelText = screen.theme().smallText;
    props.labelText.maxLines = 1;
    props.sidePadding = 24;
    props.valueInset = 0;
    props.iconSize = 40;
    props.textGap = 18;
    props.rowInset = 34;
    props.scrollIndicatorInset = 6;
    props.partialTrailingRow = true;
    props.partialTrailingMinHeight = 24;
    props.separator = fui::SeparatorStyle::None;
    props.toggleCheckbox = false;
    props.toggleWidth = 68;
    props.toggleHeight = 38;
    props.toggleRadius = 19;
    props.toggleKnobRadius = 15;
    props.toggleKnobInset = 4;
    props.toggleBorderWidth = 2;
  }
  const fui::Rect listBody = screen.body();
  listTop_ = static_cast<int16_t>(listBody.y);
  listBottom_ = static_cast<int16_t>(listBody.bottom());
  listRowH_ = props.rowHeight;
  syncTabListViewport(screen, props);
  screen.list(props);
}

const char* TextSettingsActivity::confirmLabelText() const {
  if (ringPos() == 0) {
    // Confirm on the tab bar advances to the next tab.
    return I18N.get(TAB_NAME_IDS[(static_cast<int>(tab_) + 1) % static_cast<int>(Tab::Count)]);
  }
  switch (tab_) {
    case Tab::Layout:
      return tr(STR_SELECT);
    case Tab::Style:
      if (ringPos() > 0) {
        const StyleRow row = styleRowAt(ringPos() - 1);
        if (row == StyleRow::ReadingGuideLineStyle || row == StyleRow::ReadingGuideLineOffset ||
            row == StyleRow::FakeBold) {
          return tr(STR_SELECT);
        }
      }
      return tr(STR_TOGGLE);
    default:
      return tr(STR_SELECT);
  }
}

bool TextSettingsActivity::previewUsesGrayscale() const {
  // Mirrors the reader: 16-level text exists only when anti-aliasing is on and the
  // fast (1-bit) page-turn mode is off. The tab-bar switch drives both, so what the
  // sample shows is what the next page turn will look like.
  return SETTINGS.fastPageTurn == 0 && SETTINGS.textAntiAliasing != 0;
}

void TextSettingsActivity::drawChrome() {
  const Rect safeArea = UITheme::getInstance().getScreenSafeArea(renderer, true, false);

  GUI.drawHeader(renderer, Rect{safeArea.x, safeArea.y + metrics_.topPadding, safeArea.width, metrics_.headerHeight},
                 tr(STR_TEXT_SETTINGS));

  const char* familyName = (currentFamilyIndex_ >= 0 && currentFamilyIndex_ < static_cast<int>(fonts_.size()))
                               ? fonts_[currentFamilyIndex_].name.c_str()
                               : "";
  const char* sizeName = (currentSizeIndex_ >= 0 && currentSizeIndex_ < static_cast<int>(sizes_.size()))
                             ? sizes_[currentSizeIndex_].name.c_str()
                             : "";
  // Clip to the safe rect so a wide sample line cannot draw into a reserved band.
  const auto [savedX, savedY, savedWidth, savedHeight] = renderer.getClipRect();
  const int clipLeft = std::max(safeArea.x, savedX);
  const int clipTop = std::max(afterHeader, savedY);
  const int clipRight = std::min(safeArea.x + safeArea.width, savedX + savedWidth);
  const int clipBottom = std::min(afterHeader + previewHeight, savedY + savedHeight);
  renderer.setClipRect(clipLeft, clipTop, std::max(0, clipRight - clipLeft), std::max(0, clipBottom - clipTop));
  textsettings::renderPreview(renderer, previewLayout_, metrics_.previewPadding, metrics_.verticalSpacing, afterHeader,
                              previewHeight, familyName, sizeName, sideInset, rightInset);
  renderer.setClipRect(savedX, savedY, savedWidth, savedHeight);
}

void TextSettingsActivity::drawFooter() {
  // The group card ring, drawn after the list pass so the rows cannot cover
  // its side strokes (same ordering as SettingsActivity::drawFooter). An open
  // end past the viewport keeps a long list from looking like a closed box.
  if (UITheme::getInstance().usesCpyLayout() && listRowH_ > 0 && listBottom_ > listTop_ && listCount() > 0) {
    const Rect content = pageContentRect();
    constexpr int kCardMargin = 32;
    const int rx = content.x + kCardMargin;
    const int rw = content.width - kCardMargin * 2;
    const int bandH = listBottom_ - listTop_;
    const int used = listCount() * listRowH_;
    // Close the card once the list is scrolled to its end; until then leave the
    // bottom open so a long list does not look like a finished box. `top` is the
    // first row the list actually drew (ListNav, updated by screen.list()).
    const auto& nav = activeNav();
    const bool atEnd = nav.top + nav.visibleRows >= listCount();
    const int scrolledPast = nav.top * listRowH_;
    const int remaining = used - scrolledPast;
    // -3 keeps the closing stroke inside the clip below: the ring is clipped to the
    // list band, so a border drawn exactly on the boundary loses its bottom pixels
    // and the card looks open-ended even at the last row.
    const int drawH = atEnd ? std::min(remaining, bandH - 3) : bandH + 24;
    const GfxRenderer::ClipScope clip(renderer, content.x, listTop_, content.width, bandH);
    renderer.drawRoundedRect(rx, listTop_, rw, drawH, 2, 20, true);
  }

  if (tab_ == Tab::Size && readerFontHasSystemSizeFallback(registry_, SETTINGS.sdFontFamilyName)) {
    // The list marks fallback rows with the suffix; state once what that means.
    // This is the only place the distinction matters, so it does not add a row
    // (or another permanently-scrolling line) to the picker.
    const int captionHeight = renderer.getTextHeight(UI_10_FONT_ID) + metrics_.verticalSpacing;
    const int capY = afterHeader + usableHeight - captionHeight + metrics_.verticalSpacing;
    renderer.drawText(UI_10_FONT_ID, metrics_.previewPadding, capY, tr(STR_FONT_FIXED_NOTE));
  } else if (focusedRowHasNoPreview()) {
    const int captionHeight = renderer.getTextHeight(UI_10_FONT_ID) + metrics_.verticalSpacing;
    const int capY = afterHeader + usableHeight - captionHeight + metrics_.verticalSpacing;
    renderer.drawText(UI_10_FONT_ID, metrics_.previewPadding, capY, tr(STR_NOT_IN_PREVIEW));
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), confirmLabelText(), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void TextSettingsActivity::render(RenderLock&& lock) {
  const FontLoadState fontLoadState = fontLoadState_.load();
  if (fontLoadState != FontLoadState::Idle) {
    fontpreload::draw(renderer, preloadFamilyName_, preloadPointSize_, preloadCompleted_.load(), preloadTotal_.load(),
                      fontLoadState == FontLoadState::Ready ? fontpreload::State::Ready : fontpreload::State::Progress);
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    return;
  }

  if (exitPrompt_ == ExitPrompt::TooLarge) {
    fontpreload::drawTooLargeNotice(renderer);
    renderer.displayBuffer();
    return;
  }
  if (optionPopup_.processRender(renderer, mappedInput)) return;  // picker draws over everything
  UiListActivity::render(std::move(lock));
}

// Font switching runs on the main task from loop(), which deliberately holds no
// RenderLock. ensureLoaded() deletes the resident SdCardFont before loading the
// next one, and the render task walks that same object inside the preview's
// prewarmCache() — so without this lock a font switch can free the mini glyph
// arrays out from under prewarmStyle() (crash: null s.miniGlyphs mid-read/sort).
void TextSettingsActivity::applyFamily(int listIndex) {
  RenderLock lock;
  const auto& font = fonts_[listIndex];
  if (font.isBuiltin) {
    SETTINGS.fontFamily = font.settingIndex;
    SETTINGS.sdFontFamilyName[0] = '\0';
    SETTINGS.sdFontFlashPreload = 0;
    sdFontSystem.ensureLoaded(renderer);  // unloads the previously resident SD font
    currentFamilyIndex_ = listIndex;
  } else if (registry_) {
    const int sdIdx = font.settingIndex - CrossPointSettings::BUILTIN_FONT_COUNT;
    const auto& families = registry_->getFamilies();
    if (sdIdx < static_cast<int>(families.size())) {
      strncpy(SETTINGS.sdFontFamilyName, families[sdIdx].name.c_str(), sizeof(SETTINGS.sdFontFamilyName) - 1);
      SETTINGS.sdFontFamilyName[sizeof(SETTINGS.sdFontFamilyName) - 1] = '\0';
      SETTINGS.sdFontFlashPreload = 0;
      sdFontSystem.ensureLoaded(renderer);
      currentFamilyIndex_ = listIndex;
    }
  }

  if (currentFamilyIndex_ != listIndex) return;  // switch failed — keep the old size list

  // The new family ships its own set of point sizes, and ensureLoaded() may have
  // snapped the selection into it, so the Size tab's list and its nav position
  // both have to be rebuilt.
  rebuildSizeList();
  tabNavs[static_cast<int>(Tab::Size)].selected = currentSizeIndex_ + 1;
}

void TextSettingsActivity::activateRow(int row) {
  switch (tab_) {
    case Tab::Family:
      if (row != currentFamilyIndex_) {
        applyFamily(row);
        // Persist immediately (like SettingsActivity's per-change saves): the
        // parent's result callback only runs on a normal finish(), so relying
        // on it loses the change when this screen is left via the home
        // gesture/key or a sleep. Saved here, not inside applyFamily, so the
        // SD write happens outside its RenderLock.
        if (currentFamilyIndex_ == row) {
          SETTINGS.saveToFile();
        }
#ifdef ENABLE_CHINESE_VERSION
        maybeOfferCompleteChineseFont();
#endif
        requestUpdate();
      }
      break;
    case Tab::Size:
      if (row != currentSizeIndex_) {
        applySize(row);
        SETTINGS.saveToFile();
#ifdef ENABLE_CHINESE_VERSION
        maybeOfferCompleteChineseFont();
#endif
        requestUpdate();
      }
      break;
    case Tab::Layout:
      confirmLayoutRow(row);
      break;
    case Tab::Style:
      confirmStyleRow(row);
      break;
    default:
      break;
  }
}

// Same RenderLock rationale as applyFamily(): a size change reloads the SD font
// file, which frees and replaces the SdCardFont the render task may be reading.
void TextSettingsActivity::applySize(int listIndex) {
  RenderLock lock;

  const uint8_t pointSize = sizes_[listIndex].pointSize;
  const bool useSystemFace = !readerFontPointSizeIsNative(registry_, SETTINGS.sdFontFamilyName, pointSize);
  if (useSystemFace) {
    // Do not leave the Font tab naming a bitmap family that cannot render the
    // chosen size. The size survives; the face becomes the built-in scalable one.
    SETTINGS.useBuiltinReaderFontAt(pointSize);
    int firstBuiltin = -1;
    for (int i = 0; i < static_cast<int>(fonts_.size()); ++i) {
      if (!fonts_[i].isBuiltin) continue;
      if (firstBuiltin < 0) firstBuiltin = i;
      if (fonts_[i].settingIndex == SETTINGS.fontFamily) {
        currentFamilyIndex_ = i;
        firstBuiltin = i;
        break;
      }
    }
    if (firstBuiltin >= 0 && (!fonts_[currentFamilyIndex_].isBuiltin)) currentFamilyIndex_ = firstBuiltin;
  } else {
    SETTINGS.fontPointSize = pointSize;
  }
  currentSizeIndex_ = listIndex;
  if (SETTINGS.sdFontFamilyName[0] != '\0') SETTINGS.sdFontFlashPreload = 0;
  sdFontSystem.ensureLoaded(renderer);
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
  typography::apply(renderer, SETTINGS.uiFontScale);
#endif
  if (useSystemFace) {
    // The Size tab now lists the built-in ladder; keep both tabs on the row the
    // user just picked instead of leaving a stale index in the old family list.
    rebuildSizeList();
    rebuildRowItems();
    tabNavs[static_cast<int>(Tab::Size)].selected = currentSizeIndex_ + 1;
    tabNavs[static_cast<int>(Tab::Family)].selected = currentFamilyIndex_ + 1;
  }
}

void TextSettingsActivity::confirmLayoutRow(int row) {
  switch (layoutRowAt(row)) {
    case LayoutRow::ParaSpacing:
      optionPopup_.show(StrId::STR_EXTRA_SPACING, EXTRA_SPACING_IDS, static_cast<int>(std::size(EXTRA_SPACING_IDS)),
                        SETTINGS.extraParagraphSpacing, [](int idx) {
                          SETTINGS.extraParagraphSpacing = static_cast<uint8_t>(idx);
                          SETTINGS.saveToFile();
                        });
      requestUpdate();
      break;
    case LayoutRow::VerticalText:
      optionPopup_.show(StrId::STR_VERTICAL_TEXT, VERTICAL_TEXT_IDS,
                        static_cast<int>(std::size(VERTICAL_TEXT_IDS)), SETTINGS.verticalText ? 1 : 0, [](int idx) {
                          SETTINGS.verticalText = static_cast<uint8_t>(idx);
                          SETTINGS.saveToFile();
                        });
      // The bottom-align row disappears in vertical layout, so rebuild the row
      // list and keep the ring inside it (same pattern as the guide rows).
      rebuildRowItems();
      activeNav().selected = std::min<int>(activeNav().selected, listCount());
      requestUpdate();
      break;
    case LayoutRow::VerticalBottomAlign:
      // Plain on/off toggle, like the Style tab's boolean rows.
      SETTINGS.verticalBottomAlign = SETTINGS.verticalBottomAlign ? 0 : 1;
      SETTINGS.saveToFile();
      requestUpdate();
      break;
    case LayoutRow::FirstLineIndent:
      optionPopup_.show(StrId::STR_FIRST_LINE_INDENT, FIRST_LINE_INDENT_IDS,
                        static_cast<int>(std::size(FIRST_LINE_INDENT_IDS)), SETTINGS.firstLineIndent, [](int idx) {
                          SETTINGS.firstLineIndent = static_cast<uint8_t>(idx);
                          SETTINGS.saveToFile();
                        });
      requestUpdate();
      break;
    case LayoutRow::IndentAdjust: {
      // Reuses the first-line-indent label (no new i18n key) and shows the
      // signed pixel value as the row's value text.
      static constexpr int8_t kSteps[] = {-12, -10, -8, -6, -4, -2, 0, 2, 4, 6, 8, 10, 12};
      std::vector<std::string> options;
      options.reserve(std::size(kSteps));
      for (const int8_t px : kSteps) options.push_back(std::to_string(px) + " px");
      const int current = static_cast<int>(SETTINGS.firstLineIndentPx);
      int selected = 0;
      for (size_t i = 0; i < std::size(kSteps); ++i) {
        if (kSteps[i] == current) selected = static_cast<int>(i);
      }
      optionPopup_.show(StrId::STR_FIRST_LINE_INDENT, options, selected, [](int idx) {
        static constexpr int8_t kStepsInner[] = {-12, -10, -8, -6, -4, -2, 0, 2, 4, 6, 8, 10, 12};
        if (idx >= 0 && idx < static_cast<int>(std::size(kStepsInner))) {
          SETTINGS.firstLineIndentPx = kStepsInner[idx];
          SETTINGS.saveToFile();
        }
      });
      requestUpdate();
      break;
    }
    case LayoutRow::ParaIndentation: {
      std::vector<std::string> options;
      options.reserve(6);
      for (int spaces = 0; spaces <= 5; ++spaces) options.push_back(std::to_string(spaces));
      optionPopup_.show(StrId::STR_PARAGRAPH_INDENTATION, options, SETTINGS.paragraphIndentSpaces, [](int idx) {
        SETTINGS.paragraphIndentSpaces = static_cast<uint8_t>(idx);
        SETTINGS.saveToFile();
      });
      requestUpdate();
      break;
    }
    case LayoutRow::LineSpacing:
      optionPopup_.show(StrId::STR_LINE_SPACING, LINE_SPACING_IDS, static_cast<int>(std::size(LINE_SPACING_IDS)),
                        SETTINGS.lineSpacing, [](int idx) {
                          SETTINGS.lineSpacing = static_cast<uint8_t>(idx);
                          SETTINGS.saveToFile();
                        });
      requestUpdate();
      break;
    case LayoutRow::LineSpacingPercent: {
      // 0 = off (keep the four levels and their per-family factors), then a
      // 10 % grid so 100/110/.../200 and the 130/160 points are all reachable.
      // The popup is used instead of a stepper because this sheet has no
      // stepper rows; the same field also has a stepper in Settings > Reader.
      constexpr int kFirstPercent = 80;
      constexpr int kLastPercent = reader_line_spacing::PERCENT_MAX;
      constexpr int kGrid = reader_line_spacing::PERCENT_STEP;
      constexpr int kPercentCount = (kLastPercent - kFirstPercent) / kGrid + 1;
      std::vector<std::string> options;
      options.reserve(kPercentCount + 1);
      options.push_back(I18N.get(StrId::STR_EXTRA_SPACING_OFF));
      int selected = 0;
      for (int i = 0; i < kPercentCount; ++i) {
        const int percent = kFirstPercent + i * kGrid;
        if (percent == SETTINGS.readerLineSpacingPercent) selected = i + 1;
        options.push_back(std::to_string(percent) + "%");
      }
      optionPopup_.show(StrId::STR_LINE_SPACING_PERCENT, options, selected, [](int idx) {
        SETTINGS.readerLineSpacingPercent = idx <= 0 ? reader_line_spacing::PERCENT_OFF
                                                     : static_cast<uint8_t>(kFirstPercent + (idx - 1) * kGrid);
        SETTINGS.saveToFile();
      });
      requestUpdate();
      break;
    }
    case LayoutRow::Alignment:
      optionPopup_.show(StrId::STR_ALIGNMENT, ALIGNMENT_IDS, static_cast<int>(std::size(ALIGNMENT_IDS)),
                        SETTINGS.paragraphAlignment, [](int idx) {
                          SETTINGS.paragraphAlignment = static_cast<uint8_t>(idx);
                          SETTINGS.saveToFile();
                        });
      requestUpdate();
      break;
    case LayoutRow::WordSpacing: {
      const int cur = (std::clamp<int>(SETTINGS.wordSpacing, WORD_SPACING_MIN, WORD_SPACING_MAX) - WORD_SPACING_MIN) /
                      WORD_SPACING_STEP;
      optionPopup_.show(StrId::STR_WORD_SPACING, WORD_SPACING_IDS, static_cast<int>(std::size(WORD_SPACING_IDS)), cur,
                        [](int idx) {
                          SETTINGS.wordSpacing = static_cast<uint8_t>(WORD_SPACING_MIN + idx * WORD_SPACING_STEP);
                          SETTINGS.saveToFile();
                        });
      requestUpdate();
      break;
    }
    case LayoutRow::CharacterSpacing:
      optionPopup_.show(StrId::STR_CHARACTER_SPACING, CHARACTER_SPACING_IDS,
                        static_cast<int>(std::size(CHARACTER_SPACING_IDS)), SETTINGS.characterSpacing, [](int idx) {
                          SETTINGS.characterSpacing = static_cast<uint8_t>(idx);
                          SETTINGS.saveToFile();
                        });
      requestUpdate();
      break;
    case LayoutRow::ScreenMargin: {
      std::vector<std::string> options;
      options.reserve((MARGIN_MAX - MARGIN_MIN) / MARGIN_STEP + 1);
      for (int m = MARGIN_MIN; m <= MARGIN_MAX; m += MARGIN_STEP) options.push_back(std::to_string(m));
      const int cur = (std::clamp<int>(SETTINGS.screenMargin, MARGIN_MIN, MARGIN_MAX) - MARGIN_MIN) / MARGIN_STEP;
      optionPopup_.show(StrId::STR_SCREEN_MARGIN, options, cur, [](int idx) {
        SETTINGS.screenMargin = static_cast<uint8_t>(MARGIN_MIN + idx * MARGIN_STEP);
        SETTINGS.saveToFile();
      });
      requestUpdate();
      break;
    }

    default:
      break;
  }
}

std::string TextSettingsActivity::layoutValueText(int row) const {
  switch (layoutRowAt(row)) {
    case LayoutRow::LineSpacing: {
      const uint8_t v = SETTINGS.lineSpacing;
      return v < std::size(LINE_SPACING_IDS) ? I18N.get(LINE_SPACING_IDS[v]) : I18N.get(StrId::STR_NORMAL);
    }
    case LayoutRow::LineSpacingPercent:
      return SETTINGS.readerLineSpacingPercent == reader_line_spacing::PERCENT_OFF
                 ? I18N.get(StrId::STR_EXTRA_SPACING_OFF)
                 : std::to_string(SETTINGS.readerLineSpacingPercent) + "%";
    case LayoutRow::ParaSpacing: {
      const uint8_t v = SETTINGS.extraParagraphSpacing;
      return v < std::size(EXTRA_SPACING_IDS) ? I18N.get(EXTRA_SPACING_IDS[v]) : I18N.get(StrId::STR_EXTRA_SPACING_OFF);
    }
    case LayoutRow::IndentAdjust: {
      const int px = SETTINGS.firstLineIndentPx;
      return (px > 0 ? std::string("+") : std::string()) + std::to_string(px) + " px";
    }
    case LayoutRow::ParaIndentation:
      return std::to_string(SETTINGS.paragraphIndentSpaces);
    case LayoutRow::FirstLineIndent: {
      const uint8_t v = SETTINGS.firstLineIndent;
      return v < std::size(FIRST_LINE_INDENT_IDS) ? I18N.get(FIRST_LINE_INDENT_IDS[v])
                                                  : I18N.get(StrId::STR_FIRST_LINE_INDENT_AUTO);
    }
    case LayoutRow::VerticalText:
      return I18N.get(SETTINGS.verticalText ? StrId::STR_VERTICAL_ON : StrId::STR_VERTICAL_OFF);
    case LayoutRow::Alignment: {
      const uint8_t v = SETTINGS.paragraphAlignment;
      return v < std::size(ALIGNMENT_IDS) ? I18N.get(ALIGNMENT_IDS[v]) : I18N.get(StrId::STR_JUSTIFY);
    }
    case LayoutRow::WordSpacing:
      return std::to_string(SETTINGS.wordSpacing) + "%";
    case LayoutRow::CharacterSpacing: {
      const uint8_t v = SETTINGS.characterSpacing;
      return v < std::size(CHARACTER_SPACING_IDS) ? I18N.get(CHARACTER_SPACING_IDS[v])
                                                  : I18N.get(StrId::STR_SPACING_ZERO);
    }
    case LayoutRow::ScreenMargin:
      return std::to_string(SETTINGS.screenMargin);
    case LayoutRow::VerticalBottomAlign:
      // Drawn as a checkbox row; no trailing value text.
      return "";

    default:
      return "";
  }
}

void TextSettingsActivity::confirmStyleRow(int row) {
  switch (styleRowAt(row)) {
    case StyleRow::FocusReading:
      SETTINGS.focusReadingEnabled = !SETTINGS.focusReadingEnabled;
      break;
    case StyleRow::ReadingGuideLine:
      SETTINGS.readingGuideLineEnabled = !SETTINGS.readingGuideLineEnabled;
      rebuildRowItems();
      activeNav().selected = std::min<int>(activeNav().selected, listCount());
      break;
    case StyleRow::ReadingGuideLineStyle:
      optionPopup_.show(StrId::STR_READING_GUIDE_LINE_STYLE, GUIDE_LINE_STYLE_IDS,
                        static_cast<int>(std::size(GUIDE_LINE_STYLE_IDS)), SETTINGS.readingGuideLineStyle, [](int idx) {
                          SETTINGS.readingGuideLineStyle = static_cast<uint8_t>(idx);
                          SETTINGS.saveToFile();
                        });
      requestUpdate();
      return;
    case StyleRow::ReadingGuideLineOffset:
      startActivityForResultWith<IntervalSelectionActivity>(
          [this](const ActivityResult& result) {
            if (!result.isCancelled) {
              const int value = std::get<IntervalResult>(result.data).value;
              SETTINGS.readingGuideLineOffset = static_cast<int8_t>(
                  std::clamp(value, static_cast<int>(CrossPointSettings::READING_GUIDE_LINE_OFFSET_MIN),
                             static_cast<int>(CrossPointSettings::READING_GUIDE_LINE_OFFSET_MAX)));
              SETTINGS.saveToFile();
            }
            requestUpdate();
          },
          "ReadingGuideLineOffset", StrId::STR_READING_GUIDE_LINE_OFFSET, SETTINGS.readingGuideLineOffset,
          CrossPointSettings::READING_GUIDE_LINE_OFFSET_MIN, CrossPointSettings::READING_GUIDE_LINE_OFFSET_MAX, 1, 5,
          StrId::STR_NONE_OPT, false);
      return;
    case StyleRow::Hyphenation:
      SETTINGS.hyphenationEnabled = !SETTINGS.hyphenationEnabled;
      break;
    case StyleRow::EmbeddedStyle:
      SETTINGS.embeddedStyle = !SETTINGS.embeddedStyle;
      break;
    case StyleRow::FakeBold:
      optionPopup_.show(StrId::STR_FAKE_BOLD, SYNTHETIC_BOLD_IDS, static_cast<int>(std::size(SYNTHETIC_BOLD_IDS)),
                        SETTINGS.fakeBold, [](int idx) {
                          SETTINGS.fakeBold = static_cast<uint8_t>(idx);
                          SETTINGS.saveToFile();
                        });
      requestUpdate();
      return;
    case StyleRow::AntiAliasing:
      SETTINGS.textAntiAliasing = !SETTINGS.textAntiAliasing;
      break;

    default:
      return;
  }
  SETTINGS.saveToFile();
  requestUpdate();
}

std::string TextSettingsActivity::styleValueText(int row) const {
  switch (styleRowAt(row)) {
    case StyleRow::FocusReading:
      return SETTINGS.focusReadingEnabled ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case StyleRow::ReadingGuideLine:
      return SETTINGS.readingGuideLineEnabled ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case StyleRow::ReadingGuideLineStyle: {
      const uint8_t style = SETTINGS.readingGuideLineStyle;
      return style < std::size(GUIDE_LINE_STYLE_IDS) ? I18N.get(GUIDE_LINE_STYLE_IDS[style])
                                                     : I18N.get(StrId::STR_SHORT_DASH);
    }
    case StyleRow::ReadingGuideLineOffset:
      return std::to_string(SETTINGS.readingGuideLineOffset);
    case StyleRow::Hyphenation:
      return SETTINGS.hyphenationEnabled ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case StyleRow::EmbeddedStyle:
      return SETTINGS.embeddedStyle ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case StyleRow::FakeBold: {
      const uint8_t value = SETTINGS.fakeBold;
      return value < std::size(SYNTHETIC_BOLD_IDS) ? I18N.get(SYNTHETIC_BOLD_IDS[value]) : tr(STR_STATE_OFF);
    }
    case StyleRow::AntiAliasing:
      return SETTINGS.textAntiAliasing ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);

    default:
      return "";
  }
}

// Only Focus Reading shows in the preview (bold prefixes); the other Style rows
// have no distinct preview.
bool TextSettingsActivity::focusedRowHasNoPreview() const {
  if (ringPos() == 0 || tab_ != Tab::Style) return false;
  const StyleRow row = styleRowAt(ringPos() - 1);
  return row == StyleRow::Hyphenation || row == StyleRow::EmbeddedStyle || row == StyleRow::AntiAliasing;
}

void TextSettingsActivity::switchTab(const int direction) {
  const bool onTabBar = ringPos() == 0;
  constexpr int count = static_cast<int>(Tab::Count);
  tab_ = static_cast<Tab>((static_cast<int>(tab_) + direction + count) % count);
  rebuildRowItems();
  auto& n = activeNav();
  if (onTabBar) n.selected = 0;
  n.followOnBuild = true;  // pull the new tab's viewport to its remembered selection
  requestUpdate();
}

int TextSettingsActivity::listCount() const {
  switch (tab_) {
    case Tab::Family:
      return static_cast<int>(fonts_.size());
    case Tab::Size:
      return static_cast<int>(sizes_.size());
    case Tab::Layout: {
      static_assert(std::size(LAYOUT_ROW_NAME_IDS) == static_cast<size_t>(LayoutRow::Count),
                    "LAYOUT_ROW_NAME_IDS must list every LayoutRow in order");
      // The bottom-align row is hidden in vertical layout; it is the last row,
      // so dropping it cannot shift any other row's index.
      return static_cast<int>(LayoutRow::Count) - (SETTINGS.verticalText != 0 ? 1 : 0);
    }
    case Tab::Style:
      return styleRowCount();

    default:
      return 0;
  }
}

TextSettingsActivity::LayoutRow TextSettingsActivity::layoutRowAt(const int visibleIndex) const {
  const int row = (SETTINGS.verticalText != 0 && visibleIndex >= static_cast<int>(LayoutRow::VerticalBottomAlign))
                      ? visibleIndex + 1
                      : visibleIndex;
  if (row < 0 || row >= static_cast<int>(LayoutRow::Count)) return LayoutRow::LineSpacing;
  return static_cast<LayoutRow>(row);
}

const SdCardFontFileInfo* TextSettingsActivity::fontFileForFamily(const int listIndex, const uint8_t pointSize) const {
  if (!registry_ || listIndex < 0 || listIndex >= static_cast<int>(fonts_.size()) || fonts_[listIndex].isBuiltin) {
    return nullptr;
  }
  const int familyIndex = fonts_[listIndex].settingIndex - CrossPointSettings::BUILTIN_FONT_COUNT;
  const auto& families = registry_->getFamilies();
  return familyIndex >= 0 && familyIndex < static_cast<int>(families.size())
             ? families[familyIndex].findNearestSize(pointSize)
             : nullptr;
}

SdCardFontCache::Result TextSettingsActivity::preloadFont(const SdCardFontFileInfo& file, const char* familyName) {
  const auto* family = registry_ ? registry_->findFamily(familyName) : nullptr;
  char fontPath[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
  if (!family || !family->filePath(file, fontPath, sizeof(fontPath))) return SdCardFontCache::Result::InvalidFont;
  NetworkStartup::logMemory("font preload begin");
  {
    RenderLock lock(*this);
    preloadFamilyName_ = familyName;
    preloadPointSize_ = file.pointSize;
    preloadVerifying_ = false;
    preloadCompleted_.store(0);
    preloadTotal_.store(1);
    lastPreloadPercent_ = 0;
    fontLoadState_.store(FontLoadState::Preloading);
    sdFontSystem.releaseLoadedFont(renderer);
  }
  requestUpdateAndWait();

  const auto result = SdCardFontCache::preload(
      fontPath,
      [](size_t completed, size_t total, void* context) {
        auto* self = static_cast<TextSettingsActivity*>(context);
        bool refresh = false;
        {
          RenderLock lock(*self);
          self->preloadTotal_.store(total);
          self->preloadCompleted_.store(completed);
          const bool verifying = completed > total / 2;
          const bool phaseChanged = self->preloadVerifying_ != verifying;
          self->preloadVerifying_ = verifying;
          const unsigned percent = total > 0 ? static_cast<unsigned>(completed * 100 / total) : 0;
          if (phaseChanged || percent == 100 || percent >= self->lastPreloadPercent_ + 10) {
            self->lastPreloadPercent_ = percent;
            refresh = true;
          }
        }
        // Finish the panel refresh before the cache writer resumes Flash operations.
        if (refresh) self->requestUpdateAndWait();
      },
      this);

  LOG_INF("SDFCACHE", "Manual preload: %s", SdCardFontCache::resultName(result));
  NetworkStartup::logMemory("font preload finished");
  const bool succeeded = result == SdCardFontCache::Result::Ok || result == SdCardFontCache::Result::AlreadyCached;
  if (succeeded) {
    requestUpdateAndWait();
    {
      RenderLock lock(*this);
      fontLoadState_.store(FontLoadState::Ready);
    }
    requestUpdateAndWait();
  }
  return result;
}

void TextSettingsActivity::exitAfterFinalFont(const ExitDestination destination) {
  if (exitInProgress_) return;
  exitInProgress_ = true;
  exitDestination_ = destination;

  if (startMode_ == StartMode::PreviewOnly) {
    // The reader owns the complete preview session and asks only on return to
    // the page. Home/sleep must not turn a preview into a Flash write either.
    SETTINGS.saveToFile();
    completeExit();
    return;
  }

  const bool fontChanged = initialFontState_ == InitialFontState::Changed ||
                           currentFamilyIndex_ != initialFamilyIndex_ || SETTINGS.fontPointSize != initialPointSize_;
  if (!fontChanged) {
    const bool restoreFlash = initialSdFontFlashPreload_ != 0 && SETTINGS.sdFontFlashPreload == 0;
    SETTINGS.sdFontFlashPreload = initialSdFontFlashPreload_;
    SETTINGS.saveToFile();
    if (restoreFlash) {
      RenderLock lock(*this);
      sdFontSystem.releaseLoadedFont(renderer);
      sdFontSystem.ensureLoaded(renderer);
    }
    completeExit();
    return;
  }

  if (SETTINGS.sdFontFamilyName[0] == '\0') {
    SETTINGS.sdFontFlashPreload = 0;
    SETTINGS.saveToFile();
    completeExit();
    return;
  }

  finishFinalFont(startMode_ == StartMode::PreloadThenExit);
}

void TextSettingsActivity::finishFinalFont(const bool accepted) {
  SETTINGS.sdFontFlashPreload = 0;
  SETTINGS.saveToFile();
  const auto* family = registry_ ? registry_->findFamily(SETTINGS.sdFontFamilyName) : nullptr;
  if (family && family->vector) {
    completeExit();
    return;
  }
  const auto* file = fontFileForFamily(currentFamilyIndex_, SETTINGS.fontPointSize);
  char fontPath[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
  const bool havePath = file && family && family->filePath(*file, fontPath, sizeof(fontPath));
  const auto check = havePath ? SdCardFontCache::preflight(fontPath) : SdCardFontCache::Result::InvalidFont;
  if (check != SdCardFontCache::Result::Ok && check != SdCardFontCache::Result::AlreadyCached) {
    showPreloadFailure(check);
    return;
  }

  if (check == SdCardFontCache::Result::Ok && !accepted) {
    {
      RenderLock lock(*this);
      constexpr StrId options[] = {StrId::STR_FONT_PRELOAD_START, StrId::STR_FONT_PRELOAD_SKIP};
      exitPrompt_ = ExitPrompt::Waiting;
      exitPromptWaitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
      optionPopup_.show(StrId::STR_FONT_PRELOAD_CONFIRM, options, static_cast<int>(std::size(options)), 0,
                        [this](int index) {
                          RenderLock lock(*this);
                          if (index == 0) exitPrompt_ = ExitPrompt::Accepted;
                        },
                        true);
    }
    requestUpdate();
    return;
  }

  const auto result =
      check == SdCardFontCache::Result::AlreadyCached ? check : preloadFont(*file, SETTINGS.sdFontFamilyName);
  const bool succeeded = result == SdCardFontCache::Result::Ok || result == SdCardFontCache::Result::AlreadyCached;
  SETTINGS.sdFontFlashPreload = succeeded ? 1 : 0;
  SETTINGS.saveToFile();
  {
    RenderLock lock(*this);
    fontLoadState_.store(FontLoadState::Idle);
    // ensureLoaded's same-family/size fast path otherwise retains the SD source.
    if (succeeded) sdFontSystem.releaseLoadedFont(renderer);
    sdFontSystem.ensureLoaded(renderer, succeeded);
  }
  if (succeeded) {
    completeExit();
    return;
  }
  showPreloadFailure(result);
}

void TextSettingsActivity::showPreloadFailure(const SdCardFontCache::Result result) {
  if (result == SdCardFontCache::Result::TooLarge) {
    {
      RenderLock lock(*this);
      exitPrompt_ = ExitPrompt::TooLarge;
    }
    requestUpdateAndWait();
    noticeStartedAt_ = millis();  // Start the dwell after the e-ink frame is visible.
    return;
  }
  {
    RenderLock lock(*this);
    exitPrompt_ = ExitPrompt::Waiting;
    exitPromptWaitForBackRelease_ = mappedInput.isPressed(MappedInputManager::Button::Back);
    optionPopup_.show(fontpreload::failureMessage(result), OK_OPTION, static_cast<int>(std::size(OK_OPTION)), 0, {});
  }
  requestUpdate();
}

void TextSettingsActivity::completeExit() {
  exitInProgress_ = true;
  if (exitDestination_ == ExitDestination::Home) {
    onGoHome();
  } else {
    finish();
  }
}

bool TextSettingsActivity::handleHomeGesture() {
  if (exitPrompt_ != ExitPrompt::None) {
    exitDestination_ = ExitDestination::Home;
    completeExit();
    return true;
  }
  exitAfterFinalFont(ExitDestination::Home);
  return true;
}

void TextSettingsActivity::maybeOfferCompleteChineseFont() {
  if (FontDownloadActivity::wasChineseFontPromptShownThisBoot() || SETTINGS.sdFontFamilyName[0] != '\0' ||
      SETTINGS.fontPointSize < 14) {
    return;
  }

  SETTINGS.saveToFile();
  auto downloader = makeUniqueNoThrow<FontDownloadActivity>(
      renderer, mappedInput, FontDownloadActivity::Purpose::PromptThenManage,
      startMode_ == StartMode::PreviewOnly ? FontDownloadActivity::StartMode::PreviewOnly
                                           : FontDownloadActivity::StartMode::Normal);
  if (!downloader) {
    LOG_ERR("FONT", "OOM allocating FontDownloadActivity (%zu bytes)", sizeof(FontDownloadActivity));
    return;
  }
  startActivityForResult(std::move(downloader), [this](const ActivityResult&) { requestUpdate(); });
}

TextSettingsActivity::StyleRow TextSettingsActivity::styleRowAt(int visibleIndex) const {
  if (visibleIndex < 0 || visibleIndex >= styleRowCount()) return StyleRow::Count;
  if (!SETTINGS.readingGuideLineEnabled && visibleIndex >= static_cast<int>(StyleRow::ReadingGuideLineStyle)) {
    visibleIndex += HIDDEN_GUIDE_ROW_COUNT;
  }
  return static_cast<StyleRow>(visibleIndex);
}

int TextSettingsActivity::styleRowCount() const {
  return static_cast<int>(StyleRow::Count) - (SETTINGS.readingGuideLineEnabled ? 0 : HIDDEN_GUIDE_ROW_COUNT);
}
