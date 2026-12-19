#pragma once

#include <atomic>

#include "activities/Activity.h"
#include "components/UiAppHost.h"
#include "util/ButtonNavigator.h"

// Base for activities hosting a single FreeInkUI list screen. UiAppHost owns
// the app-hosting protocol (render target, FreeInkApp, uiReady handshake);
// this base layers the list protocol on top: the touch-routing / swipe-scroll
// / button-navigation loop (swipes scroll the viewport without moving the
// selection; buttons move the selection and pull the viewport along via
// fui::ListNav), and the render skeleton (chrome, app, footer). Subclasses
// supply the data: item count, screen content, and what activating a row does.
//
// Screens that are not a single list (sliders, tab layouts, state machines)
// should NOT derive from this — they use UiAppHost directly.
class UiListActivity : public Activity, protected UiAppHost {
 public:
  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Every list screen is 1-bit and repaints the whole surface while changing
  // only the viewport/focus rows, so the band path applies to all of them. No
  // list subclass draws a grayscale base (checked across src/activities); a
  // future one must override this to false.
  bool wantsBandUpdates() const override { return true; }
  // Serial soak hook: move the selection like NavNext/NavPrevious would (the tab
  // variant overrides it to walk tabs + rows).
  void debugMoveRing(int delta) override;
  void debugSelect(int index) override;
  // Serial soak hook: activate the current selection (the base had no
  // implementation, so `confirm` was a no-op on every plain list page).
  void debugConfirm() override;

 protected:
  // Base-owned row action; subclass-registered actions start at ACTION_USER.
  static constexpr freeink::ui::ActionId ACTION_ROW = 1;
  static constexpr freeink::ui::ActionId ACTION_USER = 2;
  // Swipe-to-delete reveal button. This id is hit-tested directly by the base
  // (never registered as an FreeInkApp handler), because the shared
  // FreeInkApp<24, 8> handler table is already full on LibraryListActivity:
  // an app.on() here would be dropped silently (see AGENTS.md 23.6b).
  // Deliberately far above the ACTION_USER chain so no subclass can collide.
  static constexpr freeink::ui::ActionId ACTION_SWIPE_DELETE = 0x7F00;

  UiListActivity(const char* name, GfxRenderer& renderer, MappedInputManager& mappedInput,
                 bool wantsTouchLongPress = false, bool upstreamStyle = false);

  // --- subclass contract -----------------------------------------------------
  // Current number of list rows (re-read every loop pass; may change).
  virtual int listCount() const = 0;
  // Build the screen: content margin, items, ListProps (call syncListViewport
  // right before screen.list). Runs on the render task via the base trampoline.
  virtual void buildScreen(UiScreen& screen) = 0;
  // Activate a row (touch tap or Confirm on the selection). Handlers that
  // leave this screen should call app.clearTapFlash() so a lingering flash
  // can't gray an unrelated element on the next render.
  virtual void activateIndex(int index) = 0;
  // Touch long-press on a row; only fires when the subclass opted in via the
  // wantsTouchLongPress constructor flag (rows must also carry InputLongPress).
  virtual void onRowLongPress(int index) {}
  // Swipe-to-delete: a left swipe on a row reveals a trash button on that row
  // (upstream ba39565c). Nothing is removed without an explicit second tap, and
  // the subclass's swipeDelete() still goes through its normal confirmation.
  // Both are touch-only and off unless canSwipeDelete() opts the row in.
  virtual bool canSwipeDelete(int index) const { return false; }
  virtual void swipeDelete(int index) {}
  // Publishes the open row's trash button onto the list's props. Call from
  // buildScreen right before screen.list(props).
  void configureSwipeDelete(UiScreen& screen, freeink::ui::ListProps& props);
  // Drops the revealed row (no-op when none is open).
  void closeSwipeDelete();
  // The selection/viewport state the loop, sync, and row dispatch operate on.
  // Default is the single `nav` member; UiTabListActivity redirects it to the
  // active tab's per-tab state.
  virtual freeink::ui::ListNav& activeNav() { return nav; }
  // Bounds-checked ACTION_ROW dispatch. Default: selection follows the tapped
  // row, then long-press/activate. UiTabListActivity remaps row -> ring.
  virtual void onRowAction(const freeink::ui::ActionEvent& event);
  // The button-navigation tail of loop(): release steps the selection and a
  // hold moves by the rendered page size. UiTabListActivity uses hold for tab
  // changes instead.
  virtual void navigateButtons();
  // First hook in loop(); return true when the pass is consumed (popups, extra
  // buttons, gestures). Runs before the base button handling.
  virtual bool handleCustomInput() { return false; }
  // Back/Confirm handling; override wholesale for press/release or hold
  // variants. Return true when a button consumed the pass.
  virtual bool handleButtons();
  virtual void onBackButton() { finish(); }
  // Header band, drawn before the app renders. Default paints GUI.drawHeader
  // with headerTitle(); override either for custom chrome.
  virtual const char* headerTitle() const { return nullptr; }
  virtual void drawChrome();
  // Button hints, drawn after the app renders. Default: Back/Select/Up/Down.
  virtual void drawFooter();
  // Editorial v2 list card opt-out: screens that draw their own card frame
  // (Settings group cards, Library shelf) return false.
  virtual bool usesCpyListCard() const { return true; }
  // Recompute the v2 card frame from the current props (call after mutating
  // props post-sync, e.g. a windowed TOC).
  void measureCpyListCard(UiScreen& screen, const freeink::ui::ListProps& props);
  void resetCpyListCard();
  // Paint the v2 card ring; call after renderUi() in custom render overrides.
  void paintCpyListCard();
  // Called after the UI canvas is complete and before displayBuffer(); debug
  // snapshot hooks use it to copy what is about to be shown.
  virtual void beforeDisplayHook() {}
  // Called after the page (and footer) are painted, before the single
  // presentation step. A host that owns a modal paints it here so a 16-level
  // page keeps its mid-tones under the scrim -- presenting the dialog in its
  // own 1-bit push would flatten the whole page for as long as it is open.
  virtual bool paintOverlayBeforePresent() { return false; }

  // --- helpers ---------------------------------------------------------------
  // Measure visibleRows for the screen band, apply follow-on-build, clamp the
  // viewport, and write selection/viewport into props. Call from buildScreen
  // right before screen.list(props).
  // SDK resolves fonts, content padding and touch minimum before measuring.
  // selectionOffset reserves leading ring entries such as the tab bar.
  void syncListViewport(UiScreen& screen, freeink::ui::ListProps& props, int selectionOffset = 0);
  // Move the selection to index and pull the viewport to it.
  void moveSelectionTo(int index);

  // --- shared state ----------------------------------------------------------
  // Selection + viewport (selected/top/visibleRows/followOnBuild). Access via
  // activeNav() in shared code; `nav` is the single-list default storage.
  freeink::ui::ListNav nav;
  ButtonNavigator buttonNavigator;

 private:
  static void screenTrampoline(UiScreen& screen, void* user);
  static void rowActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
  // Named apart from UiAppHost::routeTouch so the host overload stays visible
  // (not name-hidden) to subclasses with extra touch surfaces.
  bool routeListTouch();
  // Open-row input: Back/Confirm/tap-elsewhere close it, a tap on the trash
  // button runs swipeDelete(), a right swipe closes it, and a left swipe on a
  // row opts into it. Runs before button handling so an open row owns Back.
  bool handleSwipeDeleteInput();

  // Index of the row whose trash button is revealed (-1 = none). Read from the
  // render task through configureSwipeDelete, written by the loop task.
  std::atomic<int16_t> revealedIndex{-1};
  // Storage for props.reveal; ListProps only borrows the pointer for one build.
  freeink::ui::ListRevealAction swipeReveal{};

  const bool wantsTouchLongPress;
  uint8_t cpyCardFlags_ = 0;
  int16_t cpyCardHeight_ = 0;
  freeink::ui::Rect cpyCardBand_{};
};
