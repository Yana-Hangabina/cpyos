#pragma once
#include <I18n.h>
#include <InvokeCallback.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "GfxRenderer.h"
#include "InxItemLayout.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "components/UiAppHelpers.h"

// Modal option picker drawn over the current screen (no clear) via
// fui::optionDialog. Touch hit-testing is the SDK's InteractionBuffer: each
// render registers the option buttons (plus a chrome guard rect) on the render
// task, and handleInput routes touch snapshots against that table on the loop
// task, gated by the uiReady handshake (same pattern as UiListActivity).
// render() builds into InteractionBuffer's non-published generation
// (beginPublishCycle()) and publishes it only once every hit() call for the
// frame is done (publish()), so handleInput()'s routePublished()/
// publishedData() reads on the loop task always see a complete table, never
// one render is mid-rebuilding. uiReady closes when show() replaces the
// popup's data, then stays open across ordinary repaints after the first
// publication so a release cannot be dropped during a highlight repaint.
class OptionPopup {
 public:
  // The `upstreamStyle` argument is kept only so existing call sites compile:
  // INX is retired, so every dialog is painted by the theme's own dialog
  // (CpyTheme::drawOptionPopup) — same 608 px panel, same black selection,
  // same scrim — whether it opens over a list page or over the reader.
  explicit OptionPopup(bool /*upstreamStyle*/ = false) {}

  void show(StrId titleId, const StrId* optionIds, int optionCount, int currentIndex,
            std::function<void(int)> onSelect, bool confirmStyle = false) {
    title = I18N.get(titleId);
    headline.clear();
    ownedStrings.resize(optionCount);
    for (int i = 0; i < optionCount; i++) {
      ownedStrings[i] = I18N.get(optionIds[i]);
    }
    finishShow(currentIndex, std::move(onSelect));
    confirmStyle_ = confirmStyle;
  }

  void show(const char* titleStr, const char* const* options, int optionCount, int currentIndex,
            std::function<void(int)> onSelect, bool confirmStyle = false) {
    title = titleStr;
    headline.clear();
    ownedStrings.resize(optionCount);
    for (int i = 0; i < optionCount; i++) {
      ownedStrings[i] = options[i];
    }
    finishShow(currentIndex, std::move(onSelect));
    confirmStyle_ = confirmStyle;
  }

  // As above, plus a subject line inside the dialog (a book or event title).
  // It wraps to several lines under the caption; the dialog grows to fit.
  void show(const char* titleStr, const char* headlineStr, const char* const* options, int optionCount,
            int currentIndex, std::function<void(int)> onSelect, bool confirmStyle = false) {
    show(titleStr, options, optionCount, currentIndex, std::move(onSelect), confirmStyle);
    headline = headlineStr ? headlineStr : "";
  }

  // Message dialog: a wrapped body under the (optional) title, like the
  // Wi-Fi forget-network prompt. Pass an empty title for a message-only look.
  void showMessage(const char* titleStr, const char* messageStr, const char* const* options, int optionCount,
                   int currentIndex, std::function<void(int)> onSelect, bool confirmStyle = false) {
    show(titleStr, options, optionCount, currentIndex, std::move(onSelect), confirmStyle);
    message = messageStr ? messageStr : "";
  }

  void show(StrId titleId, const std::vector<std::string>& options, int currentIndex,
            std::function<void(int)> onSelect, bool confirmStyle = false) {
    title = I18N.get(titleId);
    headline.clear();
    ownedStrings = options;
    finishShow(currentIndex, std::move(onSelect));
    confirmStyle_ = confirmStyle;
  }

  // Optional checkbox presentation for specific option rows. Bit i in
  // checkMask marks option i as a checkbox; bit i in checkedMask marks it
  // checked. Call after show(); reset automatically on the next show().
  void setOptionChecks(const uint32_t checkMask, const uint32_t checkedMask) {
    optionCheckMask = checkMask;
    optionCheckedMask = checkedMask;
  }

  bool handleInput(MappedInputManager& input, const std::function<void()>& requestUpdate) {
    if (!active) return false;

    const int total = static_cast<int>(ownedStrings.size());
    const int count = total;
    const freeink::ui::InputSnapshot snap = touchSnapshotFrom(input);
    if (ignoreInitialTouchContact) {
      if (snap.touchPressed || snap.touchHeld || snap.touchReleased) {
        // A popup can be opened while the activating finger is still down.
        // Own that contact through release so it cannot select or dismiss the
        // new popup; a normal entry clears the barrier on the first idle pass.
        if (snap.touchReleased) ignoreInitialTouchContact = false;
        return true;
      }
      ignoreInitialTouchContact = false;
    }
    {
      const auto swipe = input.wasSwipe();
      if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
        freeink::ui::InputSnapshot release{};
        release.touchReleased = true;
        release.touchX = release.touchY = -1;
        interactions.routePublished(release);
        const int step = std::max(1, visibleOptionRows.load());
        selectedIndex =
            std::clamp(selectedIndex + (swipe == MappedInputManager::SwipeDir::Up ? step : -step), 0, total - 1);
        callbacks::call("popup.requestUpdate", requestUpdate);
        return true;
      }
    }
    if (snap.touchPressed || snap.touchReleased || snap.touchHeld) {
      // Interactions are registered on the render task; only route once the
      // first render after show() has populated the table (uiReady handshake).
      if (uiReady) {
        const freeink::ui::ActionEvent event = interactions.routePublished(snap);
        if (event && event.action == ACTION_OPTION) {
          // Tap released on an option: select it, fire, dismiss.
          selectedIndex = event.value;
          active = false;
          if (onSelectCallback) onSelectCallback(selectedIndex);
          callbacks::call("popup.requestUpdate", requestUpdate);
          return true;
        }
        if (event && event.action == ACTION_CHROME) {
          // Taps on the dialog chrome (title, padding) keep the popup open.
          return true;
        }
        if (snap.touchReleased && snap.touchX >= 0) {
          // Tap released outside the dialog: dismiss without firing. Swipe-end
          // releases arrive with -1,-1 coords and fall through (no dismiss).
          active = false;
          callbacks::call("popup.requestUpdate", requestUpdate);
          return true;
        }
        if (snap.touchPressed) {
          // Touch-down on an option moves the highlight (route() latched the
          // hit as the active interaction; read it back, no re-hit-testing).
          const int16_t idx = interactions.activeIndex();
          if (idx >= 0) {
            const freeink::ui::Interaction& hit = interactions.publishedData()[idx];
            if (hit.action == ACTION_OPTION && selectedIndex != hit.value) {
              selectedIndex = hit.value;
              callbacks::call("popup.requestUpdate", requestUpdate);
            }
          }
        }
      }
      return true;
    }

    if (input.wasPressed(MappedInputManager::Button::NavPrevious)) {
      selectedIndex = (selectedIndex - 1 + count) % count;
      callbacks::call("popup.requestUpdate", requestUpdate);
      return true;
    } else if (input.wasPressed(MappedInputManager::Button::NavNext)) {
      selectedIndex = (selectedIndex + 1) % count;
      callbacks::call("popup.requestUpdate", requestUpdate);
      return true;
    }

    const auto confirm = MappedInputManager::Button::Confirm;
    const bool confirmReleased = input.wasReleased(confirm);
    if (confirmBarrierPending) {
      // The popup was just opened and cannot know, by itself, whether Confirm
      // belongs to it or to whatever opened it. Decide from the first input pass
      // that sees the button at all:
      //   - a press edge is the user pressing it for this popup: honour it,
      //     unless the same pass also carries the release (a logical Confirm
      //     mapped from a home-button action or a short power press arrives
      //     pressed and released at once and must reach the selection below);
      //   - held with no edge is the opening gesture's own contact: own it until
      //     it is released, so it can neither select nor dismiss;
      //   - a bare release is that contact already finishing — consume it and
      //     own nothing further, since the button is up again.
      // The release-only case is the one the render handoff can produce: the
      // popup opens and the first pass it ever sees already carries the
      // inherited release, with wasPressed() and isPressed() both false. Without
      // this branch it fell through as a confirmation.
      confirmBarrierPending = false;
      ignoreInitialConfirmRelease = false;
      if (input.wasPressed(confirm)) {
        if (!confirmReleased) return true;
      } else if (input.isPressed(confirm)) {
        ignoreInitialConfirmRelease = true;
        return true;
      } else if (confirmReleased) {
        return true;
      }
    }
    if (ignoreInitialConfirmRelease) {
      if (confirmReleased) {
        ignoreInitialConfirmRelease = false;
        // Only a release without a press edge in the same pass is the inherited
        // contact finishing. MappedInputManager reports a logical Confirm, one
        // mapped from a home-button action or a short power press, as pressed
        // and released at once, so a fresh click of that kind has to reach the
        // selection below instead of being swallowed here.
        if (!input.wasPressed(confirm)) return true;
      } else if (!input.isPressed(confirm)) {
        ignoreInitialConfirmRelease = false;
      }
    }

    if (confirmReleased) {
      active = false;
      if (onSelectCallback) onSelectCallback(selectedIndex);
      callbacks::call("popup.requestUpdate", requestUpdate);
      return true;
    } else if (input.wasReleased(MappedInputManager::Button::Back)) {
      active = false;
      callbacks::call("popup.requestUpdate", requestUpdate);
      return true;
    }
    return true;
  }

  bool processRender(GfxRenderer& renderer, const MappedInputManager& input) const {
    if (!active) return false;
    const auto popupLabels = input.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, popupLabels.btn1, popupLabels.btn2, popupLabels.btn3, popupLabels.btn4);
    render(renderer);
    // A popup is a transient overlay over a stable page: keep it out of the
    // periodic UI GC16 sweep. The underlying screen's next Normal push resumes
    // the sweep and clears any faint GL16 residue.
    // presentOverlay() commits the open 16-level front (so a dialog over a
    // grayscale page keeps its AA and no GC16 flashes underneath) or does a
    // TransientUi 1-bit push that is never promoted to GC16.
    renderer.presentOverlay();
    return true;
  }

  void render(const GfxRenderer& renderer) const {
    if (!active) return;
    namespace fui = freeink::ui;

    // Per-render target: a GfxRendererTarget is a renderer reference plus
    // three font ids, so rebuilding it here is trivially cheap and always
    // tracks the live orientation and uiScale fonts; a target held across
    // show() would stale-bind both after a rotation or scale change.
    fui::GfxRendererTarget target = makeUiTarget(renderer);
    // Frame stores a const DeviceContext&; keep it in a local that outlives
    // the frame (a deviceContext() temporary would dangle).
    const fui::DeviceContext device = target.deviceContext();
    // Routing happens on the loop task against the member buffer; the frame
    // itself never dispatches, so it gets an empty snapshot.
    const fui::InputSnapshot noInput{};

    // Builds into the generation handleInput()'s routePublished()/
    // publishedData() aren't currently reading, so the loop task never sees
    // this table mid-rebuild — see publish() below and
    // InteractionBuffer::beginPublishCycle().
    interactions.beginPublishCycle();
    fui::Frame<INTERACTION_CAPACITY> frame(target, device, noInput, interactions);

    {
      const int optionCount = static_cast<int>(ownedStrings.size());
      const Rect bounds = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
      // Measure the wrapped body band once, with the same font / width / line cap
      // CpyTheme::drawOptionPopup draws with (the shared InxOptionGeometry::headline*
      // constants), then hand the SAME height to both the layout below (option hit
      // rects) and drawOptionPopup (panel + rows), so the two can never disagree. A
      // plain menu has no body: headlineBand is 0 and the geometry is byte-identical
      // to before.
      // showMessage() dialogs carry their body in `message`, not `headline`, and the
      // CPY panel draws only one wrapped body band, so fold the two into a single
      // effective body. They are mutually exclusive: show() clears `message` (via
      // finishShow) and showMessage() clears `headline` (via show). Without this fold
      // a message dialog (reader load-failure, JJWXC save-scope hint) renders no
      // explanatory text on CPY at all -- only its title and options.
      const std::string& bodyStr = !headline.empty() ? headline : message;
      const char* headlineStr = bodyStr.empty() ? nullptr : bodyStr.c_str();
      int headlineBand = 0;
      if (headlineStr != nullptr) {
        const int bodyWidth = InxOptionGeometry::panelWidth(bounds) - InxOptionGeometry::headlineInnerPad * 2;
        const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
        const auto lines = renderer.wrappedText(UI_10_FONT_ID, headlineStr, bodyWidth,
                                                InxOptionGeometry::headlineMaxLines, EpdFontFamily::REGULAR);
        if (!lines.empty() && lineH > 0) {
          headlineBand = static_cast<int>(lines.size()) * lineH + InxOptionGeometry::headlineGap;
        }
      }
      const auto layout = InxOptionGeometry::layout(bounds, optionCount, selectedIndex, headlineBand);
      visibleOptionRows = layout.rows;
      const auto& panel = layout.panel;
      frame.hit(fui::Rect{static_cast<int16_t>(panel.x), static_cast<int16_t>(panel.y),
                          static_cast<int16_t>(panel.width), static_cast<int16_t>(panel.height)},
                ACTION_CHROME, 0, fui::InputTouch);
      for (int slot = 0; slot < layout.rows; ++slot) {
        const Rect row = layout.optionRect(slot);
        frame.hit(fui::Rect{static_cast<int16_t>(row.x), static_cast<int16_t>(row.y), static_cast<int16_t>(row.width),
                            static_cast<int16_t>(row.height)},
                  ACTION_OPTION, static_cast<int16_t>(layout.first + slot), fui::InputTouch);
      }
      GUI.drawOptionPopup(renderer, title.c_str(), headlineStr, headlineBand, ownedStrings, selectedIndex,
                          confirmStyle_, optionCheckMask, optionCheckedMask);
      interactions.publish();
      uiReady = true;
      return;
    }

  }

  bool isActive() const { return active; }

  // Close without firing the callback (the surface under the popup is going
  // away, e.g. its host screen closes from outside the popup's own input).
  void dismiss() {
    active = false;
    onSelectCallback = nullptr;
    confirmBarrierPending = false;
    ignoreInitialConfirmRelease = false;
    ignoreInitialTouchContact = false;
  }

 private:
  void finishShow(const int currentIndex, std::function<void(int)> onSelect) {
    message.clear();
    const int count = static_cast<int>(ownedStrings.size());
    if (count <= 0) {
      selectedIndex = 0;
      onSelectCallback = nullptr;
      active = false;
      return;
    }
    selectedIndex = std::clamp(currentIndex, 0, count - 1);
    confirmStyle_ = false;
    optionCheckMask = 0;
    optionCheckedMask = 0;
    onSelectCallback = std::move(onSelect);
    // Deferred, not armed: handleInput() decides from the first input pass
    // whether Confirm was inherited from the opening gesture or freshly
    // pressed. See the Confirm branch there.
    confirmBarrierPending = true;
    ignoreInitialConfirmRelease = false;
    ignoreInitialTouchContact = true;
    uiReady = false;
    active = true;
  }

  // The dialog has no scrolling, so options past MAX_OPTIONS would render off
  // screen anyway; a fixed cap keeps the DialogOption array on the stack and
  // the interaction table small. +1 slot for the chrome guard rect.
  static constexpr int MAX_OPTIONS = 16;
  static constexpr size_t INTERACTION_CAPACITY = MAX_OPTIONS + 1;
  static constexpr freeink::ui::ActionId ACTION_OPTION = 1;
  static constexpr freeink::ui::ActionId ACTION_CHROME = 2;

  void activate(int currentIndex, std::function<void(int)> onSelect) {
    const int count = std::min<int>(ownedStrings.size(), MAX_OPTIONS);
    selectedIndex = currentIndex >= 0 && currentIndex < count ? currentIndex : 0;
    onSelectCallback = std::move(onSelect);
    confirmStyle_ = false;
    message.clear();
    uiReady = false;
    active = count > 0;
  }

  bool active = false;
  std::string title;
  std::string headline;
  std::string message;
  std::vector<std::string> ownedStrings;
  int selectedIndex = 0;
  std::function<void(int)> onSelectCallback;
  bool confirmStyle_ = false;
  uint32_t optionCheckMask = 0;
  uint32_t optionCheckedMask = 0;
  bool ignoreInitialConfirmRelease = false;
  // Set by finishShow() and cleared by the first input pass that reaches the
  // Confirm decision; see handleInput().
  bool confirmBarrierPending = false;
  bool ignoreInitialTouchContact = false;
  // Written by the render task (frame registration), routed by the loop task;
  // uiReady closes the rebuild window exactly like UiListActivity::uiReady.
  mutable freeink::ui::InteractionBuffer<INTERACTION_CAPACITY> interactions;
  mutable std::atomic<int> visibleOptionRows{1};
  mutable std::atomic<bool> uiReady{false};
};
