#include "ReaderToolbarUi.h"

#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "components/UIThemeTokens.h"
#include "components/icons/readerToolbarIcons.h"
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
#include "components/icons/readerToolbarIcons48.h"
#endif

namespace fui = freeink::ui;

namespace {
constexpr fui::ActionId ACTION_DISMISS = 1;  // tap anywhere on the page above the sheet
constexpr fui::ActionId ACTION_TOOL = 2;     // value = 0 Contents, 1 Text, 2 More
constexpr fui::ActionId ACTION_PREV = 3;     // scrub row: previous chapter
constexpr fui::ActionId ACTION_NEXT = 4;     // scrub row: next chapter
constexpr fui::ActionId ACTION_SCRUB = 5;    // progress track: dragPermille along the book
constexpr fui::ActionId ACTION_ROW = 6;      // panel list row, value = row index
// Text panel's grid steppers. They map onto the reader's existing row-edge
// stepping by replaying a synthetic touch x (left third / right third), so the
// panel keeps one stepping implementation with the physical Left/Right keys.
constexpr fui::ActionId ACTION_STEP_MINUS = 7;
constexpr fui::ActionId ACTION_STEP_PLUS = 8;

constexpr int kTextTool = 1;
constexpr int kToolTabs = 4;
constexpr int16_t kPanelTabH = UiHighDpiProfile::enabled ? 72 : 44;
constexpr int16_t kPanelTabGap = 10;
constexpr int16_t kTextFontRowH = UiHighDpiProfile::enabled ? 72 : 44;
constexpr int16_t kTextCardH = UiHighDpiProfile::enabled ? 132 : 88;
constexpr int16_t kTextCardGap = 14;
constexpr int16_t kTextCardPad = UiHighDpiProfile::enabled ? 16 : 10;
constexpr int16_t kTextStepSize = UiHighDpiProfile::enabled ? 40 : 26;
constexpr int16_t kTextProgressH = UiHighDpiProfile::enabled ? 76 : 48;
constexpr int16_t kTextKnob = UiHighDpiProfile::enabled ? 20 : 12;

// The reader hands the Text rows as "- 12 pt +" / "- 宽松 +" strings (the
// inline stepper affordance its edge taps use). The grid card draws its own
// minus/plus buttons, so keep only the value in the middle.
std::string stepValueText(const char* raw) {
  if (raw == nullptr) return {};
  std::string text(raw);
  if (text.rfind("- ", 0) == 0) text.erase(0, 2);
  static const char* const kSuffixes[] = {" +", " ＋", "+", "＋"};
  for (const char* suffix : kSuffixes) {
    const size_t length = std::strlen(suffix);
    if (text.size() >= length && text.compare(text.size() - length, length, suffix) == 0) {
      text.erase(text.size() - length);
      break;
    }
  }
  while (!text.empty() && text.back() == ' ') text.pop_back();
  return text;
}

// D11 (design frames 09/10): the focused row's marker -- a solid ink bar at the
// row's left edge, the design's alternative to a full-row inversion (inversion
// stays reserved for current-value semantics). 6x40, BW1: set bit = ink, one
// byte per row, MSB first.
constexpr uint8_t kCpyFocusBarBits[40] = {0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC,
                                          0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC,
                                          0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC,
                                          0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC, 0xFC};
constexpr fui::BitmapRef kCpyFocusBar{kCpyFocusBarBits, 6, 40, fui::BitmapFormat::BW1, true};

// Scrub row: two small round-cornered chapter buttons flanking a thin progress
// track with a round knob -- the reading page's chrome is light, so the
// controls stay slim rather than control-center sized.
constexpr int16_t kScrubButton =
    UiHighDpiProfile::enabled ? UiHighDpiProfile::buttonHeight : 36;  // chapter step buttons (square)
constexpr int16_t kScrubKnob = UiHighDpiProfile::enabled ? 28 : 16;   // round knob on the 2px progress track
constexpr int16_t kScrubGap = 12;                                     // air between the buttons and the track
// Tool row: a 24px glyph centred in each slot, the active slot in an outline
// pill. The whole slot is the tap target; the row height sets its size.
constexpr int16_t kToolRowH = UiHighDpiProfile::enabled ? 112 : 80;
constexpr int16_t kToolPillInset = 10;
constexpr int kToolCount = 4;
// Bottom sheet height for the panels. ListNav fits whole rows in the remaining
// list area; any spare pixels stay between the list and the switcher.
constexpr int kPanelHeightPercent = 62;
// Cap the sheet may grow to when rounding the list area up to a whole row.
constexpr int kPanelHeightMaxPercent = 72;
// Landscape has less vertical room; leave a narrow page strip for tap-to-dismiss.
constexpr int kLandscapePanelHeightPercent = 88;
}  // namespace

ReaderToolbarUi::ReaderToolbarUi(GfxRenderer& renderer) : UiAppHost(renderer, true) {}

void ReaderToolbarUi::begin() {
  resetUi();
  pending_ = Routed{};
  nav_.reset();
  for (fui::ActionId id = ACTION_DISMISS; id <= ACTION_ROW; ++id) {
    app.on(id, &ReaderToolbarUi::onAction, this);
  }
  app.on(ACTION_STEP_MINUS, &ReaderToolbarUi::onAction, this);
  app.on(ACTION_STEP_PLUS, &ReaderToolbarUi::onAction, this);
  app.setScreen(&ReaderToolbarUi::screenFn, this);
}

void ReaderToolbarUi::render() {
  renderUi();
  // Wrapped rows can fit fewer than the fixed-height estimate; the nav then
  // advances the viewport after layout and asks for a rebuild. Converges (top
  // only moves forward toward the selection); the bound is a backstop.
  for (int pass = 0; pass < 3 && nav_.consumeRebuildNeeded(); ++pass) renderUi();
}

ReaderToolbarUi::Routed ReaderToolbarUi::route(const MappedInputManager& input) {
  pending_ = Routed{};
  // routeHeld: the scrub track is a drag target, so held frames must reach it.
  const auto touch = routeTouch(input, false, /*routeHeld=*/true);
  pending_.routed = touch.routed;
  if (!pending_.syntheticX) {
    pending_.x = touch.snap.touchX;
    pending_.y = touch.snap.touchY;
  }
  // Only the release commits a scrub: every held frame dispatches too
  // (dragPermille set), and re-paginating a chapter per frame would be seconds
  // of work per swipe.
  if (pending_.event == Event::Scrub && !touch.snap.touchReleased) pending_.event = Event::None;
  return pending_;
}

void ReaderToolbarUi::onAction(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<ReaderToolbarUi*>(user);
  Routed& out = self->pending_;
  out.value = event.value;
  out.permille = event.dragPermille;
  if (event.action == ACTION_STEP_MINUS || event.action == ACTION_STEP_PLUS) {
    // The reader's Text panel already steps a row from a touch in the screen's
    // left/right third. Feed it a synthetic x instead of duplicating the
    // setting mutation here. Stay clear of the right-edge page strip.
    const int16_t third = static_cast<int16_t>(self->screenWidth_ / 3);
    out.event = Event::Row;
    out.syntheticX = true;
    out.x = event.action == ACTION_STEP_MINUS ? static_cast<int16_t>(third > 0 ? third - 1 : 0)
                                              : static_cast<int16_t>(self->screenWidth_ - third + 1);
  } else if (event.action >= ACTION_DISMISS && event.action <= ACTION_ROW) {
    out.event = static_cast<Event>(event.action);
  }
  if (out.event == Event::Scrub && event.dragPermille < 0) out.event = Event::None;
  // A handled action repaints through the reader's own fast path, not through
  // app.invalidate(): the page underneath is the reader's to draw.
  self->app.clearTapFlash();
}

void ReaderToolbarUi::screenFn(UiScreen& screen, void* user) {
  auto* self = static_cast<ReaderToolbarUi*>(user);
  self->screenWidth_ = screen.frame().screen().width;
  if (self->model_.panel) {
    self->buildPanel(screen);
  } else {
    self->buildToolbar(screen);
  }
}

// The Contents / Text / More row: three equal slots, an icon centred in each,
// the active one inside an outline pill (the theme's control radius). Each
// slot is registered as one tap target, so the row stays light (no filled
// tiles, no labels -- the glyphs carry the meaning).
void ReaderToolbarUi::buildToolRow(UiScreen& screen, const fui::LayoutAnchor anchor, const int16_t sideInset) {
  const auto& tokens = screen.theme();
  constexpr int iconSize = UiHighDpiProfile::enabled ? UiHighDpiProfile::controlIconSize : 24;
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  const fui::BitmapRef icons[kToolCount] = {fui::bitmapFromIcon(icon_reader_contents_48),
                                            fui::bitmapFromIcon(icon_reader_text_48),
                                            fui::bitmapFromIcon(icon_reader_bookmark_48),
                                            fui::bitmapFromIcon(icon_reader_more_48)};
#else
  const fui::BitmapRef icons[kToolCount] = {fui::bitmapFromIcon(icon_reader_contents_24),
                                            fui::bitmapFromIcon(icon_reader_text_24),
                                            fui::bitmapFromIcon(icon_reader_bookmark_24),
                                            fui::bitmapFromIcon(icon_reader_more_24)};
#endif
  // sideInset absorbs the difference between the two hosts' content bands
  // (the toolbar's is spaceLg-inset, the panel's is full width): the slots
  // must land on the same x either way, or the icons jump when a tap swaps
  // the toolbar for a panel.
  const fui::Rect row = screen.take(anchor, kToolRowH).inset(fui::Insets{0, sideInset, 0, sideInset});
  const int16_t slotW = static_cast<int16_t>(row.width / kToolCount);
  // Theme radius as-is (the frontlight panel pattern); the fill clamps to
  // the shape's own height so round themes cannot overshoot.
  const uint8_t pillRadius = tokens.controlRadius;
  for (int i = 0; i < kToolCount; ++i) {
    const fui::Rect slot{static_cast<int16_t>(row.x + slotW * i), row.y, slotW, row.height};
    if (i == model_.activeTool) {
      screen.target().stroke(slot.inset(fui::Insets{4, kToolPillInset, 4, kToolPillInset}),
                             fui::Paint::solid(fui::Color::Black), 2, pillRadius);
    }
    const fui::Rect iconRect{static_cast<int16_t>(slot.x + (slot.width - iconSize) / 2),
                             static_cast<int16_t>(slot.y + (slot.height - iconSize) / 2),
                             static_cast<int16_t>(iconSize), static_cast<int16_t>(iconSize)};
    screen.target().bitmap(iconRect, icons[i], fui::BitmapMode::Center);
    screen.frame().hit(slot, ACTION_TOOL, static_cast<int16_t>(i), fui::InputTouch);
  }
}

void ReaderToolbarUi::buildToolbar(UiScreen& screen) {
  const auto& tokens = screen.theme();

  // Sheet height from its content: scrub row, meta line, tool row, and the
  // air between them (a full spaceLg under the scrub row, so the progress
  // track and its chapter buttons don't crowd the meta line).
  const int16_t metaH = screen.target().lineHeight(tokens.smallText.font);
  const int16_t contentH = static_cast<int16_t>(tokens.spaceMd + kScrubButton + tokens.spaceLg + metaH +
                                                tokens.spaceSm + kToolRowH + tokens.spaceSm);
  fui::SheetProps sheetProps;
  sheetProps.anchor = fui::SheetEdge::Bottom;
  sheetProps.dismissAction = ACTION_DISMISS;
  // Grabber air matches the frontlight panel's card language (spaceLg around
  // the grabber, spaceMd more toward the free edge) so the two sheets read as
  // the same family.
  sheetProps.grabberMargin = tokens.spaceLg;
  sheetProps.grabberInset = static_cast<int16_t>(tokens.spaceLg + tokens.spaceMd);
  const int16_t grabberBand =
      static_cast<int16_t>(sheetProps.grabberMargin + sheetProps.grabberHeight + sheetProps.grabberInset);
  screen.sheet(sheetProps, static_cast<int16_t>(contentH + grabberBand));
  screen.insetContent(fui::Insets{0, tokens.spaceLg, 0, tokens.spaceLg});
  screen.spacer(tokens.spaceMd);

  // Scrub row: < [progress track + knob: tap/drag to jump] >
  {
    const fui::Rect band = screen.takeTop(kScrubButton, tokens.spaceLg);
    stepProps_.label = nullptr;
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
    stepProps_.icon = fui::bitmapFromIcon(icon_reader_back_48);
#else
    stepProps_.icon = fui::bitmapFromIcon(icon_reader_back_24);
#endif
    stepProps_.action = ACTION_PREV;
    stepProps_.inputMask = fui::InputTouch;
    stepProps_.styles.explicitlySet = true;
    stepProps_.styles.normal.background = fui::Paint::solid(fui::Color::White);
    stepProps_.styles.normal.foreground = fui::Paint::solid(fui::Color::Black);
    stepProps_.styles.normal.border = fui::Paint::solid(fui::Color::Black);
    stepProps_.styles.normal.borderWidth = 1;
    stepProps_.styles.normal.radius = tokens.controlRadius;
    stepProps_.styles.selected = stepProps_.styles.normal;
    stepProps_.styles.focused = stepProps_.styles.normal;
    stepProps_.styles.disabled = stepProps_.styles.normal;
    stepProps_.styles.active = stepProps_.styles.normal;
    stepProps_.styles.active.background = fui::Paint::solid(fui::Color::Black);
    stepProps_.styles.active.foreground = fui::Paint::solid(fui::Color::White);
    screen.button(stepProps_, fui::Rect{band.x, band.y, kScrubButton, kScrubButton});
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
    stepProps_.icon = fui::bitmapFromIcon(icon_reader_next_48);
#else
    stepProps_.icon = fui::bitmapFromIcon(icon_reader_next_24);
#endif
    stepProps_.action = ACTION_NEXT;
    screen.button(stepProps_,
                  fui::Rect{static_cast<int16_t>(band.right() - kScrubButton), band.y, kScrubButton, kScrubButton});

    // Progress: a 2px track with a solid round knob at the book position (the
    // fill edge IS the handle, so nothing else is drawn), the scrub hit rect
    // spanning the whole band height so a finger a little off the line still
    // scrubs. Tap-to-jump / drag arrive as dragPermille along this rect.
    const int16_t trackX = static_cast<int16_t>(band.x + kScrubButton + kScrubGap);
    const int16_t trackW = static_cast<int16_t>(band.width - 2 * (kScrubButton + kScrubGap));
    const int16_t trackY = static_cast<int16_t>(band.y + band.height / 2);
    const fui::Paint ink = fui::Paint::solid(fui::Color::Black);
    screen.target().fill(fui::Rect{trackX, static_cast<int16_t>(trackY - 1), trackW, 2}, ink);
    const int permille = std::clamp(model_.progressPermille, 0, 1000);
    const int16_t knobX = static_cast<int16_t>(trackX + (static_cast<int32_t>(trackW - 1) * permille) / 1000);
    screen.target().fill(fui::Rect{static_cast<int16_t>(knobX - kScrubKnob / 2),
                                   static_cast<int16_t>(trackY - kScrubKnob / 2), kScrubKnob, kScrubKnob},
                         ink, static_cast<uint8_t>(kScrubKnob / 2));
    screen.frame().hit(fui::Rect{trackX, band.y, trackW, band.height}, ACTION_SCRUB, 0,
                       fui::InputTouch | fui::InputDrag);
  }

  // Meta line: chapter title (left), chapter page / book percent (right).
  {
    const fui::Rect line = screen.takeTop(metaH, tokens.spaceSm);
    fui::TextStyle titleStyle = tokens.smallText;
    titleStyle.bold = true;
    fui::TextStyle infoStyle = tokens.smallText;
    infoStyle.align = fui::TextAlign::Right;
    const int16_t infoW =
        model_.pageInfo ? screen.target().measureText(infoStyle.font, model_.pageInfo, infoStyle).width : 0;
    const fui::Rect titleRect{line.x, line.y, static_cast<int16_t>(line.width - infoW - tokens.spaceMd), line.height};
    if (model_.chapterTitle) screen.target().text(titleRect, model_.chapterTitle, titleStyle);
    if (model_.pageInfo) screen.target().text(line, model_.pageInfo, infoStyle);
  }

  buildToolRow(screen, fui::LayoutAnchor::Top, 0);  // content band already spaceLg-inset
}

void ReaderToolbarUi::buildPanel(UiScreen& screen) {
  const auto& tokens = screen.theme();
  const fui::Rect safe = screen.frame().safeRect();
  const int16_t side = tokens.spaceLg;
  const bool textPanel = model_.activeTool == kTextTool;

  fui::SheetProps sheetProps;
  sheetProps.anchor = fui::SheetEdge::Bottom;
  sheetProps.dismissAction = ACTION_DISMISS;  // tap the page above the sheet = back to the toolbar
  sheetProps.grabberMargin = tokens.spaceLg;
  sheetProps.grabberInset = static_cast<int16_t>(tokens.spaceLg + tokens.spaceMd);
  const int16_t grabberBand =
      static_cast<int16_t>(sheetProps.grabberMargin + sheetProps.grabberHeight + sheetProps.grabberInset);

  const bool landscape = safe.width > safe.height;
  const int16_t listRowGap =
      model_.denseRows ? tokens.listRowGap : std::max(tokens.listRowGap, tokens.listTouchRowGap);
  const int16_t listRowH =
      model_.denseRows ? static_cast<int16_t>(uiThemeMetrics(true).listRowHeight) : tokens.rowHeight;
  const int16_t listStride = static_cast<int16_t>(listRowH + listRowGap);

  int16_t sheetH;
  if (textPanel) {
    const int16_t contentH = static_cast<int16_t>(grabberBand + kPanelTabH + tokens.spaceMd + kTextFontRowH +
                                                  tokens.spaceSm + kTextCardH * 2 + kTextCardGap + tokens.spaceMd +
                                                  kTextProgressH + tokens.spaceSm);
    const int16_t cap = static_cast<int16_t>((safe.height * (landscape ? 94 : 78)) / 100);
    sheetH = std::min(contentH, cap);
  } else {
    const int16_t chrome = static_cast<int16_t>(grabberBand + kPanelTabH + tokens.spaceMd + tokens.spaceSm);
    const int16_t target = static_cast<int16_t>((safe.height * (landscape ? 88 : 62)) / 100);
    const int16_t cap = static_cast<int16_t>((safe.height * (landscape ? 94 : 72)) / 100);
    int sheetRows = (target - chrome + listRowGap) / listStride;
    if (static_cast<int16_t>(chrome + (sheetRows + 1) * listStride - listRowGap) <= cap) ++sheetRows;
    if (model_.itemCount > 0 && sheetRows > model_.itemCount) sheetRows = model_.itemCount;
    if (sheetRows < 1) sheetRows = 1;
    sheetH = static_cast<int16_t>(chrome + sheetRows * listStride - listRowGap);
  }
  screen.sheet(sheetProps, sheetH);

  // Design frames 09/10: the sheet carries its own tab strip. It replaces both
  // the old panel title and the bottom icon switcher, so every tab is visible
  // whichever panel is open.
  {
    const fui::Rect row = screen.takeTop(kPanelTabH, tokens.spaceMd).inset(fui::Insets{0, side, 0, side});
    static constexpr StrId kTabLabels[kToolTabs] = {StrId::STR_TOOL_CONTENTS, StrId::STR_TOOL_TYPESETTING,
                                                    StrId::STR_BOOKMARKS, StrId::STR_TOOL_MORE};
    const int16_t tabW = static_cast<int16_t>((row.width - kPanelTabGap * (kToolTabs - 1)) / kToolTabs);
    const uint8_t radius = static_cast<uint8_t>(std::max<int16_t>(8, tokens.controlRadius));
    for (int i = 0; i < kToolTabs; ++i) {
      const fui::Rect tab{static_cast<int16_t>(row.x + i * (tabW + kPanelTabGap)), row.y, tabW, row.height};
      const bool active = model_.activeTool == i;
      fui::TextStyle style = tokens.bodyText;
      style.align = fui::TextAlign::Center;
      if (active) {
        screen.target().fill(tab, fui::Paint::solid(fui::Color::Black), radius);
        style.color = fui::Color::White;
        style.bold = true;
      } else {
        screen.target().stroke(tab, fui::Paint::solid(fui::Color::Black), 2, radius);
      }
      screen.target().text(tab, I18N.get(kTabLabels[i]), style);
      screen.frame().hit(tab, ACTION_TOOL, static_cast<int16_t>(i), fui::InputTouch);
    }
  }

  if (textPanel) {
    // Font row (design .srow): label left, current face + picker mark right.
    const fui::Rect fontRow = screen.takeTop(kTextFontRowH, tokens.spaceSm).inset(fui::Insets{0, side, 0, side});
    fui::TextStyle fontLabelStyle = tokens.bodyText;
    fontLabelStyle.bold = true;
    fui::TextStyle fontValueStyle = tokens.smallText;
    fontValueStyle.align = fui::TextAlign::Right;
    const std::string fontLabel = model_.rowText ? model_.rowText(0) : std::string();
    const std::string fontValue = model_.rowValue ? model_.rowValue(0) : std::string();
    const std::string shownFont = fontValue.empty() ? std::string() : fontValue + " >";
    screen.target().text(fontRow, fontLabel.c_str(), fontLabelStyle);
    if (!shownFont.empty()) screen.target().text(fontRow, shownFont.c_str(), fontValueStyle);
    screen.frame().hit(fontRow, ACTION_ROW, 0, fui::InputTouch);

    // Grid: the stepper rows CrossMux exposes (size / line spacing / alignment
    // / first-line indent), two cards per row.
    const fui::Rect body = screen.body();
    const int16_t gridBottom = static_cast<int16_t>(body.bottom() - kTextProgressH - tokens.spaceSm);
    const int16_t gridH = static_cast<int16_t>(gridBottom - body.y);
    const int16_t cardW = static_cast<int16_t>((body.width - kTextCardGap - side * 2) / 2);
    const int16_t cardH =
        std::max<int16_t>(60, std::min<int16_t>(kTextCardH, static_cast<int16_t>((gridH - kTextCardGap) / 2)));
    const int cardCount = std::max(0, std::min(model_.itemCount - 1, 4));
    const uint8_t radius = static_cast<uint8_t>(std::max<int16_t>(8, tokens.controlRadius));
    for (int i = 0; i < cardCount; ++i) {
      const int cardRow = i / 2;
      const int column = i % 2;
      const fui::Rect card{static_cast<int16_t>(body.x + side + column * (cardW + kTextCardGap)),
                           static_cast<int16_t>(body.y + cardRow * (cardH + kTextCardGap)), cardW, cardH};
      screen.target().stroke(card, fui::Paint::solid(fui::Color::Black), 2, radius);

      const int index = i + 1;
      const std::string label = model_.rowText ? model_.rowText(index) : std::string();
      fui::TextStyle labelStyle = tokens.smallText;
      labelStyle.bold = true;
      screen.target().text(fui::Rect{static_cast<int16_t>(card.x + kTextCardPad),
                                     static_cast<int16_t>(card.y + kTextCardPad),
                                     static_cast<int16_t>(card.width - kTextCardPad * 2),
                                     screen.target().lineHeight(labelStyle.font)},
                           label.c_str(), labelStyle);

      const int16_t stepY = static_cast<int16_t>(card.bottom() - kTextCardPad - kTextStepSize);
      const fui::Rect minus{static_cast<int16_t>(card.x + kTextCardPad), stepY, kTextStepSize, kTextStepSize};
      const fui::Rect plus{static_cast<int16_t>(card.right() - kTextCardPad - kTextStepSize), stepY, kTextStepSize,
                           kTextStepSize};
      const uint8_t stepRadius = static_cast<uint8_t>(std::max<int16_t>(6, tokens.controlRadius / 2));
      for (const fui::Rect& button : {minus, plus}) {
        screen.target().stroke(button, fui::Paint::solid(fui::Color::Black), 2, stepRadius);
      }
      fui::TextStyle stepStyle = tokens.bodyText;
      stepStyle.align = fui::TextAlign::Center;
      stepStyle.bold = true;
      screen.target().text(minus, "-", stepStyle);
      screen.target().text(plus, "+", stepStyle);

      const std::string value = model_.rowValue ? stepValueText(model_.rowValue(index).c_str()) : std::string();
      fui::TextStyle valueStyle = tokens.bodyText;
      valueStyle.align = fui::TextAlign::Center;
      const fui::Rect valueRect{static_cast<int16_t>(minus.right()), stepY,
                                static_cast<int16_t>(plus.x - minus.right()), kTextStepSize};
      screen.target().text(valueRect, value.c_str(), valueStyle);

      screen.frame().hit(minus, ACTION_STEP_MINUS, static_cast<int16_t>(index), fui::InputTouch);
      screen.frame().hit(plus, ACTION_STEP_PLUS, static_cast<int16_t>(index), fui::InputTouch);
      screen.frame().hit(valueRect, ACTION_ROW, static_cast<int16_t>(index), fui::InputTouch);
    }

    // Full-book progress (design .thin): the fill edge is the handle; dragging
    // jumps along the book through the existing scrub action.
    const fui::Rect progressArea{body.x, static_cast<int16_t>(body.bottom() - kTextProgressH), body.width,
                                 kTextProgressH};
    {
      const fui::TextStyle labelStyle = tokens.smallText;
      const int16_t percent = static_cast<int16_t>((std::clamp(model_.progressPermille, 0, 1000) + 5) / 10);
      char percentText[8];
      std::snprintf(percentText, sizeof(percentText), "%d%%", percent);
      const fui::Rect line{static_cast<int16_t>(progressArea.x + side), progressArea.y,
                           static_cast<int16_t>(progressArea.width - side * 2),
                           screen.target().lineHeight(labelStyle.font)};
      screen.target().text(line, tr(STR_BOOK_PROGRESS), labelStyle);
      fui::TextStyle percentStyle = labelStyle;
      percentStyle.align = fui::TextAlign::Right;
      screen.target().text(line, percentText, percentStyle);
      const int16_t trackY = static_cast<int16_t>(progressArea.bottom() - kTextKnob - tokens.spaceSm);
      const int16_t trackX = static_cast<int16_t>(progressArea.x + side);
      const int16_t trackW = static_cast<int16_t>(progressArea.width - side * 2);
      screen.target().fill(fui::Rect{trackX, trackY, trackW, 2}, fui::Paint::solid(fui::Color::Black));
      const int permille = std::clamp(model_.progressPermille, 0, 1000);
      const int16_t knobX = static_cast<int16_t>(trackX + (static_cast<int32_t>(trackW - 1) * permille) / 1000);
      screen.target().fill(fui::Rect{static_cast<int16_t>(knobX - kTextKnob / 2),
                                     static_cast<int16_t>(trackY - kTextKnob / 2 + 1), kTextKnob, kTextKnob},
                           fui::Paint::solid(fui::Color::Black), static_cast<uint8_t>(kTextKnob / 2));
      screen.frame().hit(fui::Rect{trackX, static_cast<int16_t>(trackY - kTextKnob / 2), trackW, kTextKnob},
                         ACTION_SCRUB, 0, fui::InputTouch | fui::InputDrag);
    }
    return;
  }

  // Contents / Bookmarks / More: the same list as before, now under the tab
  // strip instead of a title + bottom switcher.
  listProps_.count = static_cast<uint16_t>(std::max(0, model_.itemCount));
  listProps_.action = ACTION_ROW;
  listProps_.inputMask = fui::InputTouch;  // physical buttons stay with the reader
  listProps_.rowHeight = listRowH;
  listProps_.rowGap = listRowGap;
  listProps_.toggleCheckbox = true;
  listProps_.toggleWidth = UiHighDpiProfile::enabled ? 48 : 28;
  listProps_.toggleHeight = UiHighDpiProfile::enabled ? 48 : 28;
  listProps_.labelText = tokens.bodyText;
  listProps_.sidePadding = 0;
  listProps_.rowInset = tokens.spaceLg;
  if (UITheme::getInstance().usesCpyLayout()) {
    fui::StyleSet rowStyles = fui::defaultListRowStyles();
    rowStyles.selected = rowStyles.normal;
    listProps_.rowStyles = rowStyles;
    listProps_.selectionMarker = fui::SelectionMarker::Bitmap;
    listProps_.markerBitmap = kCpyFocusBar;
    listProps_.markerInset = 6;
  }
  const fui::Rect listRect = screen.body();
  const int count = std::max(0, model_.itemCount);
  nav_.selected = std::clamp(model_.selectedIndex, -1, count - 1);
  nav_.followOnBuild = nav_.selected >= 0;
  nav_.followPending = false;
  nav_.syncToProps(listRect, listProps_.rowHeight, listRowGap, count, listProps_);

  const int windowCount = std::min({nav_.visibleRows, count - nav_.top, kMaxWindow});
  for (int i = 0; i < windowCount; ++i) {
    const int index = nav_.top + i;
    windowLabels_[i] = model_.rowText ? model_.rowText(index) : std::string();
    windowValues_[i] = model_.rowValue ? model_.rowValue(index) : std::string();
    fui::ListItem item;
    item.label = windowLabels_[i].c_str();
    item.value = windowValues_[i].empty() ? nullptr : windowValues_[i].c_str();
    if (model_.rowCheckbox) model_.rowCheckbox(model_.rowCheckboxContext, index, item);
    item.actionValue = static_cast<int16_t>(index);
    windowItems_[i] = item;
  }
  listProps_.items = windowItems_;
  listProps_.itemsWindowFirst = static_cast<uint16_t>(nav_.top);
  listProps_.itemsWindowCount = static_cast<uint16_t>(std::max(0, windowCount));
  listProps_.valueText = tokens.bodyText;
  listProps_.valueText.bold = true;
  if (count > 0) {
    screen.list(listProps_);
  }
}
