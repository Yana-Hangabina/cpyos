#include "FrontlightPanelActivity.h"

#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>
#include <iterator>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "components/UIThemeTokens.h"
#include "components/UiAppHelpers.h"
#include "components/icons/customListIcons.h"
#include "components/icons/listIcons.h"

namespace fui = freeink::ui;

namespace {
constexpr fui::ActionId ACTION_BRIGHTNESS = 1;
constexpr fui::ActionId ACTION_WARMTH = 2;
constexpr fui::ActionId ACTION_TOGGLE = 3;
constexpr fui::ActionId ACTION_BRIGHTNESS_STEP = 4;
constexpr fui::ActionId ACTION_WARMTH_STEP = 5;
constexpr fui::ActionId ACTION_TILE = 6;  // value = tile index

// Editorial v2 sheet geometry, matching the reader's bottom sheets: a dithered
// light-grey grabber, 26 px side padding, and quick-setting rows drawn as one
// ringed card with pill switches. computePanelBottom() mirrors these bands.
constexpr int16_t kPanelSideMargin = 26;
constexpr int16_t kSheetRadius = 26;
constexpr int16_t kGrabberWidth = 66;
constexpr int16_t kGrabberHeight = 7;
constexpr int16_t kGrabberInset = 26;
constexpr int16_t kGrabberMargin = 22;
constexpr int16_t kSheetBand = kGrabberInset + kGrabberHeight + kGrabberMargin;
constexpr int16_t kSliderRowHeight = 56;  // the pill itself (finger-sized)
constexpr int16_t kTileRowHeight = 80;    // 24 px row padding around a 38 px switch
constexpr int16_t kQuickCardRadius = 20;
constexpr int16_t kQuickCardBorder = 2;
// One percent per press, on the -/+ buttons and on the physical Left/Right keys
// alike (both repeat while held), so a level can be set exactly.
constexpr int BRIGHTNESS_STEP = 1;
// The dimmest setting is 1%, not 0: turning the light off is what the lamp
// button next to the slider is for, so a 0% "on" level would only be a second,
// worse way to reach the same place.
constexpr uint8_t MIN_BRIGHTNESS = 1;

uint8_t percentFromPermille(const int16_t permille) {
  int value = (static_cast<int>(permille) * 100 + 500) / 1000;
  if (value < 0) value = 0;
  if (value > 100) value = 100;
  return static_cast<uint8_t>(value);
}
}  // namespace

FrontlightPanelActivity::FrontlightPanelActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : Activity("FrontlightPanel", renderer, mappedInput), UiAppHost(renderer, true) {}

void FrontlightPanelActivity::onEnter() {
  Activity::onEnter();

  // A stored 0% predates the 1% floor (or came from the web settings): show it
  // as the floor rather than a level the slider can no longer produce. onExit
  // persists that, which is the intent — 0 is not a brightness any more.
  brightness = std::max(MIN_BRIGHTNESS, Frontlight.brightness());
  warmth = Frontlight.warmth();
  lightOn = Frontlight.isOn();
  lightOnChanged = false;
#if FREEINK_DEVICE_EEGO_A4
  // The first frame draws over the reader's gray AA page; a HALF refresh keeps
  // the overlay clean instead of ghosting. Other boards keep the standard
  // FAST_REFRESH first frame (X4 Pro reference behavior).
  renderer.requestNextRefresh(HalDisplay::HALF_REFRESH);
#endif

  // Seed the touch tile's restore mode from the live setting, so toggling off
  // and back on within this session returns to the mode the user had.
  if (SETTINGS.touchReaderControls != CrossPointSettings::TOUCH_READER_OFF) {
    touchModeRestore = SETTINGS.touchReaderControls;
  }

  resetUi();
  app.on(ACTION_BRIGHTNESS, &FrontlightPanelActivity::onBrightnessEvent, this);
  app.on(ACTION_WARMTH, &FrontlightPanelActivity::onWarmthEvent, this);
  app.on(ACTION_TOGGLE, &FrontlightPanelActivity::onToggleEvent, this);
  app.on(ACTION_BRIGHTNESS_STEP, &FrontlightPanelActivity::onBrightnessStepEvent, this);
  app.on(ACTION_WARMTH_STEP, &FrontlightPanelActivity::onWarmthStepEvent, this);
  app.on(ACTION_TILE, &FrontlightPanelActivity::onTileEvent, this);
  app.setScreen(&FrontlightPanelActivity::panelScreen, this);
  requestUpdate();
}

void FrontlightPanelActivity::persistLightSettings() {
  // brightness/warmth are always restored unconditionally on boot (see
  // main.cpp), so they never diverge from SETTINGS at onEnter() — comparing
  // against SETTINGS here only fires on a genuine user change. lightOn has
  // no such guarantee (see lightOnChanged's declaration), so it's gated on
  // the user actually having touched it this session instead.
  const bool changed = SETTINGS.frontlightBrightness != brightness || SETTINGS.frontlightWarmth != warmth ||
                       (lightOnChanged && SETTINGS.frontlightOn != (lightOn ? 1 : 0));
  if (changed) {
    SETTINGS.frontlightBrightness = brightness;
    SETTINGS.frontlightWarmth = warmth;
    if (lightOnChanged) SETTINGS.frontlightOn = lightOn ? 1 : 0;
    SETTINGS.saveToFile();
  }
}

void FrontlightPanelActivity::onExit() {
  persistLightSettings();
  Activity::onExit();
#if FREEINK_DEVICE_EEGO_A4
  // The overlay pops back to the reader's gray AA page; force a clean first
  // frame so the panel's white region does not ghost over the text.
  renderer.requestNextFullRefresh();
#endif
}

void FrontlightPanelActivity::onBrightnessEvent(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<FrontlightPanelActivity*>(user);
  if (event.dragPermille < 0) return;
  self->brightness = std::max(MIN_BRIGHTNESS, percentFromPermille(event.dragPermille));
  Frontlight.setBrightness(self->brightness);
  if (!self->lightOn) {
    self->lightOn = true;
    self->lightOnChanged = true;
    Frontlight.setOn(true);
  }
}

void FrontlightPanelActivity::onWarmthEvent(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<FrontlightPanelActivity*>(user);
  if (event.dragPermille < 0) return;
  self->warmth = percentFromPermille(event.dragPermille);
  Frontlight.setWarmth(self->warmth);
}

void FrontlightPanelActivity::onToggleEvent(const fui::ActionEvent&, void* user) {
  static_cast<FrontlightPanelActivity*>(user)->toggleLight();
}

void FrontlightPanelActivity::onBrightnessStepEvent(const fui::ActionEvent& event, void* user) {
  static_cast<FrontlightPanelActivity*>(user)->adjustBrightness(event.value);
}

void FrontlightPanelActivity::onWarmthStepEvent(const fui::ActionEvent& event, void* user) {
  static_cast<FrontlightPanelActivity*>(user)->adjustWarmth(event.value);
}

void FrontlightPanelActivity::onTileEvent(const fui::ActionEvent& event, void* user) {
  static_cast<FrontlightPanelActivity*>(user)->runTile(event.value);
}

void FrontlightPanelActivity::runTile(const int idx) {
  switch (idx) {
    case 0:  // Night mode (inverted output polarity, applied to the whole UI)
      SETTINGS.screenInverted = SETTINGS.screenInverted ? 0 : 1;
      SETTINGS.saveToFile();
      // Inversion rewrites every pixel; take the clean waveform so the panel
      // does not keep a ghost of the old polarity.
      cleanRefreshPending = true;
      requestUpdate();
      break;
    case 1:  // Ghost-cleanup refresh of the whole frame
      // Refreshing with the panel still up would clean a frame the user is
      // about to dismiss anyway: drop the panel first and let the repaint of
      // the screen underneath carry the clean waveform instead.
      renderer.promoteNextRefresh(HalDisplay::FULL_REFRESH);
      close();
      break;
    case 2:  // Cycle the reading orientation
      SETTINGS.orientation = static_cast<uint8_t>((SETTINGS.orientation + 1) % 4);
      SETTINGS.saveToFile();
      // Only the setting changes: turning the renderer cropped the portrait-only
      // screens the panel opens over. The reader reflows on its next loop().
      requestUpdate();
      break;
    case 3:  // Touch reader controls (for reading with the palm on the glass)
      // Toggles the existing Settings -> Controls option, nothing lower-level:
      // that setting only governs the reader's tap/swipe handling, so the
      // panel's own gestures (including the swipe that reopens it) keep
      // working while it is off. Off remembers the mode (Tap/Swipe/Inverted
      // Tap) so toggling back does not stomp the user's choice.
      if (SETTINGS.touchReaderControls != CrossPointSettings::TOUCH_READER_OFF) {
        touchModeRestore = SETTINGS.touchReaderControls;
        SETTINGS.touchReaderControls = CrossPointSettings::TOUCH_READER_OFF;
      } else {
        SETTINGS.touchReaderControls = touchModeRestore;
      }
      SETTINGS.saveToFile();
      requestUpdate();
      break;
    default:
      break;
  }
}

void FrontlightPanelActivity::adjustBrightness(const int delta) {
  int next = static_cast<int>(brightness) + delta;
  if (next < MIN_BRIGHTNESS) next = MIN_BRIGHTNESS;
  if (next > 100) next = 100;
  if (next == brightness) return;
  brightness = static_cast<uint8_t>(next);
  Frontlight.setBrightness(brightness);
  if (!lightOn) {
    lightOn = true;
    lightOnChanged = true;
    Frontlight.setOn(true);
  }
  requestUpdate();
}

void FrontlightPanelActivity::adjustWarmth(const int delta) {
  int next = static_cast<int>(warmth) + delta;
  if (next < 0) next = 0;
  if (next > 100) next = 100;
  if (next == warmth) return;
  warmth = static_cast<uint8_t>(next);
  Frontlight.setWarmth(warmth);
  requestUpdate();
}

void FrontlightPanelActivity::toggleLight() {
  lightOn = !lightOn;
  lightOnChanged = true;
  Frontlight.setOn(lightOn);
  requestUpdate();
}

void FrontlightPanelActivity::close() { finish(); }

bool FrontlightPanelActivity::handleHomeGesture() {
  close();
  return true;
}

void FrontlightPanelActivity::loop() {
  const auto touch = routeTouch(mappedInput, false, /*routeHeld=*/true);
  if (touch.routed) {
    if (app.invalidated()) requestUpdate();
    if (touch) {
      if (touch.event.dragPermille >= 0) draggingSlider = true;
      return;
    }
    // Swipe up dismisses the sheet, the way it was pulled down from the top
    // edge. draggingSlider keeps a fast slider flick from closing it.
    if (!draggingSlider && mappedInput.wasSwipe() == MappedInputManager::SwipeDir::Up) {
      close();
      return;
    }
    // panelBottom > 0 guards the frame the sheet opens in: the release that
    // opened it (a status-bar tap) is still in the input snapshot when the panel
    // runs its first loop(), and panelBottom is only known once render() has
    // measured the layout — so at 0 that release read as "tapped below the
    // sheet" and closed it again before it was ever drawn.
    if (touch.snap.touchReleased && !draggingSlider && panelBottom > 0 && touch.snap.touchY >= panelBottom) {
      close();
      return;
    }
  }
  if (draggingSlider) {
    if (!touch.snap.touchHeld) draggingSlider = false;
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    close();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    toggleLight();
    return;
  }

  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Left},
                                       [this] { adjustBrightness(-BRIGHTNESS_STEP); });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Right},
                                       [this] { adjustBrightness(BRIGHTNESS_STEP); });
}

int FrontlightPanelActivity::computePanelBottom() const {
  const auto tokens = uiThemeTokens(uiTarget, true);
  const auto& metrics = uiThemeMetrics(true);
  const int16_t lineHeight = uiTarget.lineHeight(tokens.smallText.font);
  // Slim battery band + the air around it (mirrors buildPanelScreen).
  const int y0 = std::max<int>(metrics.batteryHeight, lineHeight);
  int y = tokens.spaceMd + y0 + tokens.spaceMd;
  if (Frontlight.present()) {
    // Screen::sliderRow reserves caption + spaceMd + control band, then a
    // spaceMd gap; addSliderRow() adds one more spaceMd of air after each row.
    y += lineHeight + tokens.spaceMd + kSliderRowHeight + 2 * tokens.spaceMd;  // brightness
    if (Frontlight.hasColorTemperature()) {
      y += lineHeight + tokens.spaceMd + kSliderRowHeight + 2 * tokens.spaceMd;  // warmth
    }
    y += tokens.spaceSm;
  }
  // Rows are touch targets, so a buttons-only board gets no list and the
  // sheet is exactly the frontlight controls.
  const int tileCount = mappedInput.hasTouch() ? kTileCount : 0;
  // The control-center rows render through the theme's list rhythm: the base
  // row height plus the touch row padding the list adds on top (the resolved
  // rows come out taller than the bare minimum, and an under-reserved sheet
  // clipped the last row). CPY draws the v2 card rows instead.
  const int rowBand = UITheme::getInstance().usesCpyLayout()
                          ? kTileRowHeight
                          : static_cast<int>(tokens.listMinRowHeight + tokens.listTouchRowPaddingY + 1);
  y += static_cast<int>(tileCount) * rowBand;
  // The sheet's grabber band: air + grabber + air to the free edge.
  // buildPanelScreen() feeds the same values into SheetProps.
  y += kSheetBand;
  return y;
}

void FrontlightPanelActivity::panelScreen(UiScreen& screen, void* user) {
  static_cast<FrontlightPanelActivity*>(user)->buildPanelScreen(screen);
}

void FrontlightPanelActivity::addSliderRow(UiScreen& screen, const char* label, const uint8_t value,
                                           const fui::ActionId sliderAction, const fui::ActionId stepAction,
                                           const bool showToggle) {
  const auto& theme = screen.theme();
  char pct[8];
  snprintf(pct, sizeof(pct), "%u%%", static_cast<unsigned>(value));

  // Same reservation as the SDK's Screen::sliderRow: caption + captionGap +
  // control band, then the wrapper gap. computePanelBottom() mirrors this
  // exact sum; addSliderRow's trailing spaceMd spacer stays at the end.
  const int16_t lineH = screen.target().lineHeight(theme.smallText.font);
  const fui::Rect row = screen.takeTop(static_cast<int16_t>(lineH + theme.spaceMd + kSliderRowHeight), theme.spaceMd);
  const fui::Rect caption{row.x, row.y, row.width, lineH};
  fui::TextStyle labelStyle = theme.smallText;
  labelStyle.bold = true;
  fui::TextStyle valueStyle = theme.smallText;
  valueStyle.align = fui::TextAlign::Right;
  if (label) screen.target().text(caption, label, labelStyle);
  screen.target().text(caption, pct, valueStyle);

  const fui::Rect band{row.x, static_cast<int16_t>(row.y + lineH + theme.spaceMd), row.width, kSliderRowHeight};
  if (band.height <= 0) return;

  // v2 step buttons: circular paper outlines that wash to a light dither while
  // pressed, never the SDK sliderRow's solid-ink active fill (these repaint on
  // every repeat press and a 56 px black disc ghosts visibly).
  const int16_t stepW = band.height;
  const int16_t gap = theme.spaceMd;
  const uint8_t radius = static_cast<uint8_t>(stepW / 2);
  auto styles = fui::defaultButtonStyles();
  styles.normal.background = fui::Paint::solid(fui::Color::White);
  styles.normal.foreground = fui::Paint::solid(fui::Color::Black);
  styles.normal.border = fui::Paint::solid(fui::Color::Black);
  styles.normal.borderWidth = 2;
  styles.normal.radius = radius;
  styles.focused = styles.normal;
  styles.focused.background = fui::Paint::dither(fui::Color::LightGray);
  styles.selected = styles.focused;
  styles.active = styles.focused;
  styles.disabled = styles.normal;

  stepButtonProps = fui::ButtonProps{};
  stepButtonProps.text = theme.titleText;
  stepButtonProps.text.bold = true;
  stepButtonProps.styles = styles;
  stepButtonProps.inputMask = fui::InputTouch;
  stepButtonProps.minTouchSize = stepW;

  int16_t bandRight = band.right();
  if (showToggle) {
    // Lamp on/off after the +: the sliders set the level, this kills the light
    // outright. Filled glyph = on, outline = off.
    stepButtonProps.label = nullptr;
    stepButtonProps.icon = fui::bitmapFromIcon(lightOn ? icon_sun_filled_32 : icon_sun_32);
    stepButtonProps.iconSize = 32;
    stepButtonProps.action = ACTION_TOGGLE;
    stepButtonProps.value = 0;
    fui::button(screen.frame(),
                fui::Rect{static_cast<int16_t>(bandRight - stepW), band.y, stepW, band.height}, stepButtonProps);
    bandRight = static_cast<int16_t>(bandRight - stepW - gap);
  }

  const fui::Rect minusRect{band.x, band.y, stepW, band.height};
  stepButtonProps.label = nullptr;
  stepButtonProps.icon = fui::BitmapRef{};
  stepButtonProps.iconSize = 0;
  stepButtonProps.action = stepAction;
  stepButtonProps.value = -BRIGHTNESS_STEP;
  fui::button(screen.frame(), minusRect, stepButtonProps);

  const int16_t plusX = static_cast<int16_t>(bandRight - stepW);
  const fui::Rect plusRect{plusX, band.y, stepW, band.height};
  stepButtonProps.action = stepAction;
  stepButtonProps.value = BRIGHTNESS_STEP;
  fui::button(screen.frame(), plusRect, stepButtonProps);

  // Drawn as 20x2 strokes instead of the "-"/"+" glyphs: the hyphen sat on the
  // text baseline and the two signs had different optical centres.
  const fui::Paint stroke = fui::Paint::solid(fui::Color::Black);
  const int16_t minusCx = static_cast<int16_t>(minusRect.x + minusRect.width / 2);
  const int16_t plusCx = static_cast<int16_t>(plusRect.x + plusRect.width / 2);
  const int16_t strokeY = static_cast<int16_t>(band.y + (band.height - 2) / 2);
  const int16_t vertY = static_cast<int16_t>(band.y + (band.height - 20) / 2);
  screen.target().fill(fui::Rect{static_cast<int16_t>(minusCx - 10), strokeY, 20, 2}, stroke);
  screen.target().fill(fui::Rect{static_cast<int16_t>(plusCx - 10), strokeY, 20, 2}, stroke);
  screen.target().fill(fui::Rect{static_cast<int16_t>(plusCx - 1), vertY, 2, 20}, stroke);

  const int16_t trackX = static_cast<int16_t>(band.x + stepW + gap);
  const int16_t trackW = static_cast<int16_t>(plusX - gap - trackX);
  if (trackW > 0) {
    CpySlider::draw(screen, fui::Rect{trackX, band.y, trackW, band.height}, value, 100, sliderAction);
  }
  // The wrapper's own trailing gap is one spaceMd; double it so the rows
  // breathe — a control band this tall reads cramped at the list cadence.
  screen.spacer(theme.spaceMd);
}

void FrontlightPanelActivity::buildPanelScreen(UiScreen& screen) {
  const auto& theme = screen.theme();

  // Sheet chrome first: the card body, the 2px rule along its bottom edge, and
  // the grabber on the edge the sheet is dragged from. Screen::sheet() also
  // clamps the content area to the sheet, so every band below lays out inside
  // it. (No header: the panel is a floating card, and its own grabber says
  // what it is.)
  fui::SheetProps sheetProps;
  sheetProps.radius = static_cast<uint8_t>(kSheetRadius);
  sheetProps.grabber = fui::Paint::dither(fui::Color::LightGray);
  sheetProps.grabberWidth = kGrabberWidth;
  sheetProps.grabberHeight = kGrabberHeight;
  sheetProps.grabberInset = kGrabberInset;
  sheetProps.grabberMargin = kGrabberMargin;
  screen.sheet(sheetProps, static_cast<int16_t>(panelBottom));
  screen.insetContent(fui::Insets{0, kPanelSideMargin, 0, kPanelSideMargin});

  // Reuse the exact battery renderer and header rectangle used by Home. Call
  // the base implementation directly because RoundedRaff suppresses its
  // untitled Home header.
  {
    const auto& metrics = uiThemeMetrics(true);
    screen.spacer(theme.spaceMd);
    const int16_t bandH = std::max<int16_t>(static_cast<int16_t>(metrics.batteryHeight),
                                            screen.target().lineHeight(theme.smallText.font));
    screen.takeTop(bandH, theme.spaceMd);
    GUI.drawHeaderWithStyle(
        renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.homeTopPadding - metrics.topPadding},
        nullptr, nullptr, true, true);
  }

  if (Frontlight.present()) {
    addSliderRow(screen, tr(STR_BRIGHTNESS), brightness, ACTION_BRIGHTNESS, ACTION_BRIGHTNESS_STEP,
                 /*showToggle=*/true);
    if (Frontlight.hasColorTemperature()) {
      addSliderRow(screen, tr(STR_WARMTH), warmth, ACTION_WARMTH, ACTION_WARMTH_STEP, /*showToggle=*/false);
    }
    screen.spacer(theme.spaceSm);
  }

  // Quick-setting rows. Touch boards only — the rows are touch targets.
  if (mappedInput.hasTouch()) {
    static constexpr StrId kOrientNames[4] = {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW,
                                              StrId::STR_ORIENTATION_INVERTED, StrId::STR_LANDSCAPE_CCW};
    // The orientation row is labelled with just the current mode ("Portrait"):
    // the mode names say what the row is about on their own.
    const char* orientLabel = I18N.get(kOrientNames[SETTINGS.orientation % 4]);
    const bool touchOn = SETTINGS.touchReaderControls != CrossPointSettings::TOUCH_READER_OFF;

    listItems[0].label = tr(STR_NIGHT_MODE);
    listItems[0].toggle = true;
    listItems[0].toggleChecked = SETTINGS.screenInverted != 0;
    listItems[1].label = tr(STR_FORCE_REFRESH);
    listItems[1].toggle = false;
    listItems[2].label = orientLabel;
    listItems[2].toggle = false;
    listItems[3].label = tr(STR_TOUCH_TOGGLE);
    listItems[3].toggle = true;
    listItems[3].toggleChecked = touchOn;
    for (int id = 0; id < kTileCount; ++id) {
      listItems[id].actionValue = static_cast<int16_t>(id);
    }
    listProps.items = listItems;
    listProps.count = static_cast<uint16_t>(kTileCount);
    listProps.action = ACTION_TILE;
    // Pin the row height to the same band the sheet reservation uses
    // (computePanelBottom); letting the list resolve it from content made
    // rows taller than reserved and clipped the last one. CPY draws the v2
    // ringed card: 80 px rows, pill switches, inset hairlines.
    if (UITheme::getInstance().usesCpyLayout()) {
      listProps.rowHeight = kTileRowHeight;
      listProps.rowGap = 0;
      listProps.rowInset = kQuickCardBorder;
      listProps.sidePadding = 24;
      listProps.valueInset = 0;
      listProps.textGap = 18;
      listProps.separator = fui::SeparatorStyle::None;
      listProps.separatorPaint = fui::Paint::solid(fui::Color::Black);
      listProps.separatorInset = kQuickCardBorder;
      listProps.scrollIndicator = false;
      listProps.toggleCheckbox = false;
      listProps.toggleWidth = 68;
      listProps.toggleHeight = 38;
      listProps.toggleRadius = 19;
      listProps.toggleKnobRadius = 15;
      listProps.toggleKnobInset = 4;
      listProps.toggleBorderWidth = 2;
    } else {
      listProps.rowHeight = uiThemeTokens(uiTarget, true).listMinRowHeight;
    }
    quickListRect = screen.contentRect();
    screen.list(listProps);
  }
}

void FrontlightPanelActivity::render(RenderLock&&) {
  panelBottom = computePanelBottom();

  // fui::sheet draws the card body, its bottom rule, and the grabber during
  // renderUi(); the battery band at the card's top is part of the screen build.
  renderUi();
  // The v2 card ring goes on after the list pass: row backgrounds would cover
  // its side strokes if drawn during the screen build (same reason as
  // SettingsActivity::drawFooter).
  if (UITheme::getInstance().usesCpyLayout() && mappedInput.hasTouch() && quickListRect.height > 0) {
    renderer.drawRoundedRect(quickListRect.x, quickListRect.y, quickListRect.width, quickListRect.height,
                             kQuickCardBorder, kQuickCardRadius, true);
  }

  // A tile that rewrote the whole frame (night mode) re-drives every pixel
  // once; ordinary repaints stay on the fast path. HALF: strong enough to
  // flip the whole frame's polarity without the FULL waveform's blackout
  // flash. Any faint residue clears with the panel's dedicated refresh tile
  // or the next scheduled clean refresh.
  //
  // While a finger holds the slider, every drag frame repaints; routing those
  // pushes as TransientUi keeps them out of the periodic GC16 sweep so a
  // black/white flash cannot land mid-drag. A clean refresh still sweeps, and
  // the release frame goes out Normal so any residue clears right after.
  const auto context = (draggingSlider && !cleanRefreshPending) ? DisplayRefreshContext::TransientUi
                                                                : DisplayRefreshContext::Normal;
#if FREEINK_DEVICE_EEGO_A4
  renderer.displayBuffer(cleanRefreshPending ? HalDisplay::FULL_REFRESH : HalDisplay::FAST_REFRESH, context);
#elif defined(CROSSPOINT_PORT_CLEAN_USES_FULL)
  // The port's FULL path is a non-differential GC16 sweep; its HALF path is a
  // differential GL16 that drives nothing once the back buffer has caught up,
  // which left slider residue untouched. This makes 刷新屏幕 an actual clean.
  renderer.displayBuffer(cleanRefreshPending ? HalDisplay::FULL_REFRESH : HalDisplay::FAST_REFRESH, context);
#else
  renderer.displayBuffer(cleanRefreshPending ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH, context);
#endif
  cleanRefreshPending = false;
}
