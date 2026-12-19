#pragma once
#include <FreeInkApp.h>
#include <FreeInkUIGfxRenderer.h>
#include <FreeInkUIIcon.h>
#include <I18n.h>

#include <algorithm>
#include <atomic>

#include "MappedInputManager.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "components/UIThemeTokens.h"
#include "components/icons/customListIcons.h"
#include "components/icons/inx_apps.h"
#include "components/icons/listIcons.h"
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
#include "components/icons/listIcons48.h"
#include "components/icons/uiChromeIcons.h"
#endif

// Shared glue for activities hosting a FreeInkApp: the font-bound render
// target and the touch snapshot FreeInkApp routing consumes.

// One app-wide ThemeTokens instance shared by every FreeInkApp via
// setThemeRef, so per-app copies (~1.5KB each, and one per stacked activity)
// aren't pure heap waste. Refreshed on every screen entry, so theme or font
// changes between activities re-derive it; live theme changes (Settings)
// refresh it and every referencing app repaints in the new look.
//
// Backed by a small pool + an atomic cell (FreeInkApp::setThemeRef() takes a
// pointer to the cell, not to a ThemeTokens instance directly) rather than a
// single instance overwritten in place: refreshSharedUiThemeTokens() below
// always builds the new tokens into whichever pool slot the cell does NOT
// currently reference, then does one atomic store. Every app sharing the
// cell picks up the change on its next theme() call, and nothing ever
// dereferences an instance mid-overwrite — unlike a plain
// `sharedTokens = uiThemeTokens(target);` in-place assignment, which a
// render task reading theme().rowHeight/etc. field-by-field on another task
// could observe as a torn mix of old and new fields.
inline std::atomic<const freeink::ui::ThemeTokens*>& sharedUiThemeCell() {
  static std::atomic<const freeink::ui::ThemeTokens*> cell{nullptr};
  return cell;
}

// Rebuilds the shared tokens for `target` and atomically publishes them via
// sharedUiThemeCell(). Returns the freshly-published instance for callers
// that also want to read it back immediately (e.g. BaseTheme::drawHeader(),
// which derives the same tokens as a render-path scratch value instead of
// stack-allocating its own copy).
inline const freeink::ui::ThemeTokens& refreshSharedUiThemeTokens(const freeink::ui::GfxRendererTarget& target,
                                                                  bool upstreamStyle = false) {
  static freeink::ui::ThemeTokens pool[2];
  auto& cell = sharedUiThemeCell();
  const auto* current = cell.load(std::memory_order_relaxed);
  freeink::ui::ThemeTokens* next = (current == &pool[0]) ? &pool[1] : &pool[0];
  *next = uiThemeTokens(target, upstreamStyle);
  cell.store(next, std::memory_order_release);
  return *next;
}

// Refresh the shared tokens from the active UITheme + this target's fonts and
// point the app at them. Replaces the old per-app `app.setTheme(...)` copies.
template <typename App>
inline void applySharedUiTheme(App& app, const freeink::ui::GfxRendererTarget& target, bool upstreamStyle = false) {
  refreshSharedUiThemeTokens(target, upstreamStyle);
  app.setThemeRef(&sharedUiThemeCell());
}

// Bind the uiScale fonts before FreeInkApp's constructor derives its theme
// metrics from the body font's line height.
inline freeink::ui::GfxRendererTarget makeUiTarget(const GfxRenderer& renderer, bool upstreamStyle = false) {
  freeink::ui::GfxRendererTarget target(renderer, BoardConfig::hasTouch());
  applyUiTextAlignment(target, upstreamStyle);
  const auto spec = uiScaleSpec(upstreamStyle);
  target.setFont(freeink::ui::GfxRendererTarget::FONT_SMALL,
                 !upstreamStyle && UITheme::getInstance().hasMainTabs() ? SMALL_FONT_ID : spec.smallFontId);
  target.setFont(freeink::ui::GfxRendererTarget::FONT_BODY, spec.bodyFontId);
  target.setFont(freeink::ui::GfxRendererTarget::FONT_TITLE, spec.titleFontId);
  // Status chrome (header battery percent, clock) stays at the fixed small
  // font; the uiScale FONT_SMALL is for list subtitles.
  target.setFont(freeink::ui::GfxRendererTarget::FONT_LABEL, SMALL_FONT_ID);
  return target;
}

// Tap release with coords, plus the raw release the tap classifier never
// reports (swipe end, drag-off) delivered off-target: nothing dispatches,
// but routing drops its pressed-element state instead of ghosting it onto
// the next render.
// Firmware UIIcon -> FreeInkUI bitmap for list rows (SDK-format icons only;
// the legacy drawIcon assets use a different bit layout). Two crisp sizes:
// 24 for single-line rows, 32 for label+subtitle rows.
inline freeink::ui::BitmapRef listIconFor(const UIIcon icon, const int size = 24) {
#ifdef CROSSMUX_UI_PROFILE_HIGH_DPI
  if (size >= 48 || UiHighDpiProfile::enabled) {
    switch (icon) {
      case UIIcon::Settings:
        return freeink::ui::bitmapFromIcon(icon_settings_2_48);
      case UIIcon::Folder:
        return freeink::ui::bitmapFromIcon(icon_folder_48);
      case UIIcon::Text:
        return freeink::ui::bitmapFromIcon(icon_file_text_48);
      case UIIcon::Image:
        return freeink::ui::bitmapFromIcon(icon_image_48);
      case UIIcon::Book:
#ifdef ENABLE_CHINESE_VERSION
      case UIIcon::Jjwxc:
#endif
        return freeink::ui::bitmapFromIcon(icon_book_48);
      case UIIcon::File:
        return freeink::ui::bitmapFromIcon(icon_file_48);
      case UIIcon::Wifi:
        return freeink::ui::bitmapFromIcon(icon_wifi_48);
      case UIIcon::Library:
        return freeink::ui::bitmapFromIcon(icon_library_48);
      case UIIcon::Hotspot:
        return freeink::ui::bitmapFromIcon(icon_radio_tower_48);
      case UIIcon::Usb:
        return freeink::ui::bitmapFromIcon(icon_usb_48);
      case UIIcon::Bookmark:
        return freeink::ui::bitmapFromIcon(icon_bookmark_48);
      case UIIcon::Blocks:
        return freeink::ui::bitmapFromIcon(icon_blocks_48);
      default:
        break;
    }
  }
#endif
  if (size >= 32) {
    switch (icon) {
      case UIIcon::Folder:
        return freeink::ui::bitmapFromIcon(icon_folder_32);
      case UIIcon::Text:
        return freeink::ui::bitmapFromIcon(icon_file_text_32);
      case UIIcon::Image:
        return freeink::ui::bitmapFromIcon(icon_image_32);
      case UIIcon::Book:
#ifdef ENABLE_CHINESE_VERSION
      case UIIcon::Jjwxc:
#endif
        return freeink::ui::bitmapFromIcon(icon_book_32);
      case UIIcon::File:
        return freeink::ui::bitmapFromIcon(icon_file_32);
      case UIIcon::Wifi:
        return freeink::ui::bitmapFromIcon(icon_wifi_32);
      case UIIcon::Library:
        return freeink::ui::bitmapFromIcon(icon_library_32);
      case UIIcon::Plugins:
        return freeink::ui::bitmapFromIcon(icon_blocks_32);
      case UIIcon::Hotspot:
        return freeink::ui::bitmapFromIcon(icon_radio_tower_32);
      case UIIcon::Usb:
        return freeink::ui::bitmapFromIcon(icon_usb_32);
      case UIIcon::Bookmark:
        return freeink::ui::bitmapFromIcon(icon_bookmark_32);
      case UIIcon::Blocks:
        return freeink::ui::bitmapFromIcon(icon_blocks_32);
      default:
        // App-specific icons (Transfer, AirPage, ...) have no Lucide asset;
        // reuse the Inx grid artwork instead. It is the same 32x32 MSB-first
        // 0-is-ink layout freeink::Icon expects, so wrap it directly.
        if (const uint8_t* bits = InxAppIcons::get(icon)) {
          const freeink::Icon appIcon{32, 32, 16, bits};
          return freeink::ui::bitmapFromIcon(appIcon);
        }
        return {};
    }
  }
  switch (icon) {
    case UIIcon::Folder:
      return freeink::ui::bitmapFromIcon(icon_folder_24);
    case UIIcon::Text:
      return freeink::ui::bitmapFromIcon(icon_file_text_24);
    case UIIcon::Image:
      return freeink::ui::bitmapFromIcon(icon_image_24);
    case UIIcon::Book:
      return freeink::ui::bitmapFromIcon(icon_book_24);
    case UIIcon::File:
      return freeink::ui::bitmapFromIcon(icon_file_24);
    case UIIcon::Wifi:
      return freeink::ui::bitmapFromIcon(icon_wifi_24);
    case UIIcon::Library:
      return freeink::ui::bitmapFromIcon(icon_library_24);
    case UIIcon::Plugins:
      return freeink::ui::bitmapFromIcon(icon_blocks_24);
    case UIIcon::Hotspot:
      return freeink::ui::bitmapFromIcon(icon_radio_tower_24);
    case UIIcon::Usb:
      return freeink::ui::bitmapFromIcon(icon_usb_24);
    case UIIcon::Bookmark:
      return freeink::ui::bitmapFromIcon(icon_bookmark_24);
    case UIIcon::Blocks:
      return freeink::ui::bitmapFromIcon(icon_blocks_24);
    default:
      return {};
  }
}

// Design slider atom (reader sheet / dialogs / control center): a thin light
// dither track, a thin ink read fill, and a paper knob with a 2 px ink ring.
// Unlike the SDK's full-height capsule this never lays a large solid-ink slab
// over the panel -- sliders repaint on every drag, and a solid dark band turns
// that into visible ghosting. The hit rect stays the full caller band so drag
// routing (InputTouch | InputDrag -> ActionEvent::dragPermille) is unchanged.
namespace CpySlider {
template <typename Screen>
inline freeink::ui::Rect draw(Screen& screen, const freeink::ui::Rect band, const int value,
                              const int max, const freeink::ui::ActionId action,
                              const uint16_t inputMask =
                                  freeink::ui::InputTouch | freeink::ui::InputDrag) {
  namespace fui = freeink::ui;
  const fui::Paint ink = fui::Paint::solid(fui::Color::Black);
  const fui::Paint paper = fui::Paint::solid(fui::Color::White);
  const bool large = band.height >= 48;
  const int16_t trackH = large ? 6 : 3;
  const int16_t knobD = large ? 22 : 14;
  const int16_t midY = static_cast<int16_t>(band.y + band.height / 2);
  const int16_t trackY = static_cast<int16_t>(midY - trackH / 2);
  const uint8_t trackR = static_cast<uint8_t>(trackH / 2);
  screen.target().fill(fui::Rect{band.x, trackY, band.width, trackH},
                       fui::Paint::dither(fui::Color::LightGray), trackR);
  const int span = std::max(1, max);
  const int clamped = std::clamp(value, 0, span);
  const int16_t fillW = static_cast<int16_t>((static_cast<int32_t>(band.width) * clamped) / span);
  if (fillW > 0) screen.target().fill(fui::Rect{band.x, trackY, fillW, trackH}, ink, trackR);
  const int16_t knobX = std::clamp<int16_t>(static_cast<int16_t>(band.x + fillW - knobD / 2),
                                            static_cast<int16_t>(band.x - knobD / 2),
                                            static_cast<int16_t>(band.x + band.width - knobD / 2));
  const fui::Rect knob{knobX, static_cast<int16_t>(midY - knobD / 2), knobD, knobD};
  screen.target().fill(knob, paper, static_cast<uint8_t>(knobD / 2));
  screen.target().stroke(knob, ink, 2, static_cast<uint8_t>(knobD / 2));
  if (action != fui::NO_ACTION) screen.frame().hit(band, action, 0, inputMask);
  return knob;
}
}  // namespace CpySlider

// Bottom-anchored Cancel / OK pair for slider dialogs on touch devices, where
// the physical Back/Confirm buttons (and their auto-hidden hints) may not
// exist. Callers gate on hasTouch(): button boards keep the hint chrome and
// need no on-screen pair. Consumes the bottom of the screen's content band.
template <typename Screen>
inline void addDialogCancelOk(Screen& screen, const freeink::ui::ActionId cancelAction,
                              const freeink::ui::ActionId okAction) {
  const auto& theme = screen.theme();
  const int16_t sideInset = static_cast<int16_t>(theme.spaceLg * 2);
  const int16_t buttonHeight =
      UITheme::getInstance().usesCpyLayout() ? static_cast<int16_t>(56) : theme.rowHeight;
  const freeink::ui::Rect band =
      screen.takeBottom(buttonHeight, theme.spaceLg).inset(freeink::ui::Insets{0, sideInset, 0, sideInset});
  const int16_t gap = theme.spaceLg;
  const int16_t buttonWidth = static_cast<int16_t>((band.width - gap) / 2);

  freeink::ui::ButtonProps cancel;
  cancel.label = tr(STR_CANCEL);
  cancel.action = cancelAction;
  cancel.inputMask = freeink::ui::InputTouch;
  cancel.text = theme.bodyText;
  freeink::ui::ButtonProps ok = cancel;
  ok.label = tr(STR_OK_BUTTON);
  ok.action = okAction;
  freeink::ui::button(screen.frame(), freeink::ui::Rect{band.x, band.y, buttonWidth, band.height}, cancel);
  freeink::ui::button(
      screen.frame(),
      freeink::ui::Rect{static_cast<int16_t>(band.x + band.width - buttonWidth), band.y, buttonWidth, band.height}, ok);
}

// withLongPress: the SDK touch classifier fires the long-press WHILE the
// finger is still down (matching the physical-button hold-to-act feel) and
// suppresses the remainder of the contact, so the finger lift can't also
// tap-dismiss the popup the long-press opens. Delivered as a touchReleased +
// longPress snapshot at the contact point; only rows masked InputLongPress
// receive it. Mirrors the SDK's long-press-aware fui::snapshotFrom, but maps
// coordinates through the renderer's LIVE orientation (the reader rotates at
// runtime), which the DeviceContext-based SDK adapter does not track.
inline freeink::ui::InputSnapshot touchSnapshotFrom(const MappedInputManager& mappedInput,
                                                    const bool withLongPress = false) {
  int tx = 0;
  int ty = 0;
  if (withLongPress && mappedInput.wasScreenLongPress(tx, ty)) {
    freeink::ui::InputSnapshot snap{};
    snap.touchReleased = true;
    snap.longPress = true;
    snap.touchX = static_cast<int16_t>(tx);
    snap.touchY = static_cast<int16_t>(ty);
    return snap;
  }

  freeink::ui::InputSnapshot snap{};
  // Live contact position: only InputDrag-masked elements (sliders) react, so
  // carrying it in every snapshot is free for ordinary screens.
  if (mappedInput.isScreenTouchHeld(tx, ty)) {
    snap.touchHeld = true;
    snap.touchX = static_cast<int16_t>(tx);
    snap.touchY = static_cast<int16_t>(ty);
  }
  if (mappedInput.wasScreenTouchDown(tx, ty)) {
    snap.touchPressed = true;
    snap.touchX = static_cast<int16_t>(tx);
    snap.touchY = static_cast<int16_t>(ty);
  }
  if (mappedInput.wasScreenTapped(tx, ty)) {
    snap.touchReleased = true;
    snap.touchX = static_cast<int16_t>(tx);
    snap.touchY = static_cast<int16_t>(ty);
  } else if (mappedInput.wasScreenTouchReleased()) {
    snap.touchReleased = true;
    snap.touchX = -1;
    snap.touchY = -1;
  }
  return snap;
}

// Editorial Paper & Ink v2 list cards (design frames 06/07): one rounded ink
// card frames each list band, rows inset inside it, hairlines between rows.
// Generic list hosts apply the shared props and paint the ring after the list
// pass (row backgrounds would otherwise cover the side strokes).
namespace CpyListCard {
constexpr int16_t kSideMargin = 32;
constexpr int16_t kRadius = 20;
constexpr int16_t kBorder = 2;
constexpr int16_t kRowInset = 34;

inline void applyProps(freeink::ui::ListProps& props) {
  props.rowInset = kRowInset;
  props.sidePadding = 24;
  props.valueInset = 0;
  props.iconSize = 40;
  props.textGap = 18;
  props.rowGap = 0;
  props.separator = freeink::ui::SeparatorStyle::None;
  props.separatorPaint = freeink::ui::Paint::solid(freeink::ui::Color::Black);
  props.separatorInset = 2;
  props.selectionCoversScrollReservation = 0;
  props.scrollIndicatorInset = 6;
  props.partialTrailingRow = true;
  props.partialTrailingMinHeight = 24;
}

struct Frame {
  freeink::ui::Rect band{};
  int16_t height = 0;
  uint8_t flags = 0;  // 1 = active, 2 = roundTop, 4 = roundBottom
  bool active() const { return (flags & 1) != 0; }
  bool roundTop() const { return (flags & 2) != 0; }
  bool roundBottom() const { return (flags & 4) != 0; }
};

template <typename Screen>
inline Frame measure(Screen& screen, const freeink::ui::ListProps& props, const int topIndex) {
  Frame frame;
  frame.band = screen.body();
  if (frame.band.width <= 0 || frame.band.height <= 0 || props.count == 0) return frame;

  freeink::ui::ListProps resolved = screen.resolveListProps(props);
  const int offset = std::max(0, topIndex);
  if (offset >= resolved.count) return frame;

  struct OffsetCtx {
    void (*fn)(void*, uint16_t, freeink::ui::ListItem&);
    void* original;
    uint16_t offset;
  };
  OffsetCtx ctx{resolved.rowProvider, resolved.rowProviderCtx, static_cast<uint16_t>(offset)};

  if (resolved.rowProvider) {
    if (offset > 0) {
      resolved.rowProvider = [](void* c, uint16_t index, freeink::ui::ListItem& item) {
        auto* o = static_cast<OffsetCtx*>(c);
        o->fn(o->original, static_cast<uint16_t>(index + o->offset), item);
      };
      resolved.rowProviderCtx = &ctx;
    }
    resolved.count = static_cast<uint16_t>(resolved.count - offset);
  } else if (resolved.items) {
    if (resolved.itemsWindowCount > 0) {
      const int rel = offset - resolved.itemsWindowFirst;
      if (rel < 0 || rel >= resolved.itemsWindowCount) return frame;
      resolved.items += rel;
      resolved.itemsWindowFirst = 0;
      resolved.itemsWindowCount = static_cast<uint16_t>(resolved.itemsWindowCount - rel);
    } else {
      resolved.items += offset;
    }
    resolved.count = static_cast<uint16_t>(resolved.count - offset);
  } else {
    return frame;
  }

  const int contentHeight =
      freeink::ui::listContentHeight(screen.target(), screen.frame().assets(), frame.band, resolved);
  frame.height = static_cast<int16_t>(std::min(contentHeight, static_cast<int>(frame.band.height)));
  frame.flags = 1 | (offset == 0 ? 2 : 0) | (contentHeight < frame.band.height ? 4 : 0);
  return frame;
}

inline void draw(const GfxRenderer& renderer, const Frame& frame) {
  if (!frame.active() || !UITheme::getInstance().usesCpyLayout()) return;
  const freeink::ui::Rect& band = frame.band;
  const int rx = band.x + kSideMargin;
  const int rw = band.width - kSideMargin * 2;
  const int clipTop = band.y;
  const int clipBottom = band.y + band.height;
  if (rw <= kBorder || clipBottom - clipTop < 4) return;

  const int y0 = clipTop;
  int y1 = frame.roundBottom() ? std::min(clipTop + frame.height, clipBottom - kBorder) : clipBottom;
  if (y1 - y0 < 4) return;

  const GfxRenderer::ClipScope clip(renderer, band.x, clipTop, band.width, clipBottom - clipTop);
  constexpr int kEndExtend = 24;
  const int drawTop = frame.roundTop() ? y0 : y0 - kEndExtend;
  const int drawBottom = frame.roundBottom() ? y1 : y1 + kEndExtend;
  renderer.drawRoundedRect(rx, drawTop, rw, drawBottom - drawTop, kBorder, kRadius, true);
  const int sideTop = y0 + (frame.roundTop() ? 18 : 0);
  const int sideBottom = y1 - (frame.roundBottom() ? 18 : 0);
  if (sideBottom > sideTop) {
    renderer.fillRect(rx, sideTop, kBorder, sideBottom - sideTop, true);
    renderer.fillRect(rx + rw - kBorder, sideTop, kBorder, sideBottom - sideTop, true);
  }
}
}  // namespace CpyListCard
