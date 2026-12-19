#include "UiListActivity.h"

#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "components/UIThemeTokens.h"
#include "components/UiAppHelpers.h"
#include "components/icons/listIcons.h"
#include "fontIds.h"

namespace fui = freeink::ui;

UiListActivity::UiListActivity(const char* name, GfxRenderer& renderer, MappedInputManager& mappedInput,
                               const bool wantsTouchLongPress, const bool upstreamStyle)
    : Activity(name, renderer, mappedInput),
      UiAppHost(renderer, upstreamStyle),
      wantsTouchLongPress(wantsTouchLongPress) {}

void UiListActivity::debugMoveRing(const int delta) {
  const int count = listCount();
  if (count <= 0) return;
  const int next = ((activeNav().selected.load() + delta) % count + count) % count;
  activeNav().requestSelection(next);
  requestUpdate();
}

void UiListActivity::debugSelect(const int index) {
  const int count = listCount();
  if (count <= 0) return;
  activeNav().requestSelection(std::clamp(index, 0, count - 1));
  requestUpdate();
}

void UiListActivity::debugConfirm() {
  const int selected = activeNav().selected;
  if (selected >= 0 && selected < listCount()) activateIndex(selected);
}

void UiListActivity::onEnter() {
  Activity::onEnter();
  activeNav().reset();
  resetUi();
  revealedIndex.store(-1);
  app.on(ACTION_ROW, &UiListActivity::rowActionTrampoline, this);
  app.setScreen(&UiListActivity::screenTrampoline, this);
  requestUpdate();
}

void UiListActivity::screenTrampoline(UiScreen& screen, void* user) {
  static_cast<UiListActivity*>(user)->buildScreen(screen);
}

void UiListActivity::rowActionTrampoline(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<UiListActivity*>(user);
  if (event.value < 0 || event.value >= self->listCount()) return;
  self->onRowAction(event);
}

void UiListActivity::onRowAction(const fui::ActionEvent& event) {
  activeNav().selected = event.value;
  if (event.longPress) {
    onRowLongPress(event.value);
    return;
  }
  activateIndex(event.value);
}

bool UiListActivity::handleButtons() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    onBackButton();
    return true;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    const int selected = activeNav().selected;
    if (selected >= 0 && selected < listCount()) activateIndex(selected);
    return true;
  }
  return false;
}

bool UiListActivity::routeListTouch() {
  // Touch goes through the FreeInkApp: render() registered the row hit rects;
  // route the snapshot and let the action trampoline dispatch.
  const auto route = UiAppHost::routeTouch(mappedInput, wantsTouchLongPress);
  // No pressed-state repaint: the render it triggers would drop a slow tap's
  // release inside the uiReady window (tap-to-activate needed two taps), and
  // it costs a second e-ink refresh per tap.
  if (route.routed && app.invalidated()) requestUpdate();
  return static_cast<bool>(route);  // dispatched to the action handler
}

void UiListActivity::moveSelectionTo(const int index) {
  closeSwipeDelete();
  activeNav().requestSelection(index);
  requestUpdate();
}

bool UiListActivity::handleSwipeDeleteInput() {
  if (!mappedInput.hasTouch()) return false;
  const int openRow = revealedIndex.load();
  int x = 0;
  int y = 0;
  if (openRow >= 0) {
    // Back/Confirm dismiss the open row first; the row must never outlive the
    // gesture that opened it.
    if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      closeSwipeDelete();
      return true;
    }
    if (mappedInput.wasScreenTapped(x, y)) {
      fui::Interaction hit;
      bool onDelete = false;
      {
        RenderLock lock(*this);
        onDelete = routingReady() && app.hitPublished(x, y, ACTION_SWIPE_DELETE, hit) && hit.value == openRow;
        // A tap anywhere else is "never mind": deliver the release off-target so
        // the pressed-row state is dropped, then repaint without the button.
        if (!onDelete && routingReady()) {
          app.route(fui::InputSnapshot{.touchReleased = true, .touchX = -1, .touchY = -1});
        }
      }
      if (!onDelete) {
        closeSwipeDelete();
        return true;
      }
      // The press frame was routed to the row (the reveal is only checked on
      // release), so drop any pending tap flash before the confirmation opens.
      app.clearTapFlash();
      closeSwipeDelete();
      swipeDelete(openRow);
      return true;
    }
  }

  // Swipe queries are non-consuming, so falling through keeps the vertical
  // scroll (base loop) and the library's swipe paging intact.
  const auto swipe = mappedInput.wasSwipe();
  if (swipe != MappedInputManager::SwipeDir::Left) {
    if (openRow >= 0 && swipe != MappedInputManager::SwipeDir::None) {
      // Right (back/cancel), Up/Down (scroll): any other gesture closes the row
      // and is then handled by its normal owner.
      closeSwipeDelete();
    }
    return false;
  }

  // Left swipe: reveal on the row it started on. The start point matters — a
  // swipe that ends on the neighbouring row must not arm that one.
  int sx = 0;
  int sy = 0;
  int ex = 0;
  int ey = 0;
  if (!mappedInput.wasSwipeGeometry(sx, sy, ex, ey)) return false;
  fui::Interaction hit;
  {
    RenderLock lock(*this);
    if (!routingReady() || !app.hitPublished(sx, sy, ACTION_ROW, hit) || !canSwipeDelete(hit.value)) return false;
  }
  revealedIndex.store(hit.value);
  requestUpdate();
  return true;
}

void UiListActivity::closeSwipeDelete() {
  if (revealedIndex.exchange(-1) >= 0) requestUpdate();
}

void UiListActivity::configureSwipeDelete(UiScreen& screen, fui::ListProps& props) {
  const int row = revealedIndex.load();
  if (row < 0 || row >= listCount() || !canSwipeDelete(row)) return;
  swipeReveal.index = static_cast<int16_t>(row);
  swipeReveal.action = ACTION_SWIPE_DELETE;
  // 32 px reads better on the two-line shelf rows and stays crisp at both UI
  // densities; the SDK scales with Contain inside the button.
  swipeReveal.icon = fui::bitmapFromIcon(icon_trash_2_32);
  swipeReveal.width = static_cast<int16_t>(screen.theme().rowHeight + screen.theme().spaceSm * 2);
  props.reveal = &swipeReveal;
}

void UiListActivity::loop() {
  if (handleCustomInput()) return;
  if (handleSwipeDeleteInput()) return;
  if (handleButtons()) return;
  if (routeListTouch()) return;

  // Swipes scroll the viewport; the selection stays put (it may scroll
  // off-screen) and button navigation pulls the view back to it.
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
    auto& n = activeNav();
    const int delta = swipe == MappedInputManager::SwipeDir::Up ? n.inputPageRows() : -n.inputPageRows();
    LOG_DBG("LIST", "%s swipe delta=%d count=%d", name.c_str(), delta, listCount());
    n.requestScroll(delta);
    requestUpdate();
    return;
  }

  navigateButtons();
}

void UiListActivity::navigateButtons() {
  // Read the live navigation state and row count when the key fires instead of
  // capturing them: they change as the list grows and the capture would both
  // allocate per button and act on a stale count.
  buttonNavigator.onNextPress(
      [this] { moveSelectionTo(ButtonNavigator::nextIndex(activeNav().selected, listCount())); });
  buttonNavigator.onPreviousPress(
      [this] { moveSelectionTo(ButtonNavigator::previousIndex(activeNav().selected, listCount())); });
  // Use the rows the last build actually drew: wrapped labels can make the
  // fixed-height visibleRows estimate larger than the rendered page.
  buttonNavigator.onNextContinuous([this] {
    const auto& n = activeNav();
    moveSelectionTo(ButtonNavigator::nextPageIndex(n.selected, listCount(), n.inputPageRows()));
  });
  buttonNavigator.onPreviousContinuous([this] {
    const auto& n = activeNav();
    moveSelectionTo(ButtonNavigator::previousPageIndex(n.selected, listCount(), n.inputPageRows()));
  });
}

void UiListActivity::syncListViewport(UiScreen& screen, fui::ListProps& props, const int selectionOffset) {
  // Design §3.3 defines one switch: a capsule proportioned like the 38x21
  // control scaled to the panel (68x38, 30px knob). Sub-pages used a 28x28
  // square checkbox while the settings home drew the capsule, so the same
  // on/off concept changed shape one level down. A caller that asked for a
  // checkbox on purpose (KeyboardLayouts' single-choice list) keeps the
  // 28x28 square; every real boolean row gets the capsule.
  if (props.toggleCheckbox) {
    props.toggleWidth = 28;
    props.toggleHeight = 28;
  } else {
    props.toggleWidth = 68;
    props.toggleHeight = 38;
    props.toggleRadius = 19;
    props.toggleKnobRadius = 15;
    props.toggleKnobInset = 4;
    props.toggleBorderWidth = 2;
  }
  props.partialTrailingRow = true;
  auto& n = activeNav();
  const int prevTop = n.top;
  const bool trusted = n.trusts(listCount());
  const int drawn = n.drawnRows;

  if (usesCpyListCard() && UITheme::getInstance().usesCpyLayout()) CpyListCard::applyProps(props);
  screen.syncListViewport(n, props, listCount(), selectionOffset);
  if (usesCpyListCard() && UITheme::getInstance().usesCpyLayout()) {
    measureCpyListCard(screen, props);
  } else {
    resetCpyListCard();
  }

  // When the selection is already visible in the current viewport (based on
  // the measured drawnRows rather than the unweighted visibleRows estimate),
  // keep selection-follow anchored instead of jumping to top. Explicit swipe
  // scrolling clears followPending and must retain its new viewport.
  if (n.followPending && trusted && drawn > 0) {
    const int sel = props.selectedIndex;
    if (sel >= prevTop && sel < prevTop + drawn) {
      n.top = prevTop;
      props.topIndex = static_cast<uint16_t>(prevTop);
    }
  }
}

void UiListActivity::resetCpyListCard() {
  cpyCardFlags_ = 0;
  cpyCardHeight_ = 0;
  cpyCardBand_ = {};
}

void UiListActivity::measureCpyListCard(UiScreen& screen, const freeink::ui::ListProps& props) {
  if (!usesCpyListCard() || !UITheme::getInstance().usesCpyLayout()) {
    resetCpyListCard();
    return;
  }
  const auto frame = CpyListCard::measure(screen, props, activeNav().top);
  cpyCardBand_ = frame.band;
  cpyCardHeight_ = frame.height;
  cpyCardFlags_ = frame.flags;
}

void UiListActivity::paintCpyListCard() {
  if (!usesCpyListCard() || !UITheme::getInstance().usesCpyLayout()) return;
  CpyListCard::Frame frame;
  frame.band = cpyCardBand_;
  frame.height = cpyCardHeight_;
  frame.flags = cpyCardFlags_;
  CpyListCard::draw(renderer, frame);
}

void UiListActivity::drawChrome() {
  const char* title = headerTitle();
  if (!title) return;
  const auto& metrics = uiThemeMetrics(usesUpstreamStyle());
  if (usesUpstreamStyle()) {
    GUI.drawHeaderWithStyle(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                            title, nullptr, true, true);
  } else {
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight}, title);
  }
}

void UiListActivity::drawFooter() {
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHintsWithStyle(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4, usesUpstreamStyle());
}

void UiListActivity::render(RenderLock&&) {
  // A 16-level canvas clears itself inside beginGrayscale16(); clearing again
  // would wipe the gray buffer's midtones with the B/W proxy.
  const bool gray = presentsGrayscale() && renderer.beginGrayscale16();
  if (!gray) renderer.clearScreen();
  drawChrome();
  resetCpyListCard();
  renderUi();
  // Wrapped labels grow rows, so fewer rows can fit than the fixed-height
  // estimate ListNav plans with. list() reports the real layout back
  // (ListNav::onListRendered); when the selection landed past the drawn rows
  // the nav advanced the viewport and asked for another build. Bounded: top
  // strictly advances toward the selection each pass.
  for (int pass = 0; activeNav().consumeRebuildNeeded() && pass < 8; ++pass) {
    // A rebuild pass repaints the whole page. On the gray canvas there is no
    // clearScreen(): beginGrayscale16() refuses to run twice, so without this
    // the first pass's rows stayed under the second one and CJK labels showed a
    // ghost one row higher (Settings -> Display). Clearing both planes keeps the
    // two passes from stacking.
    if (gray) {
      renderer.restartGrayscale16Canvas();
    } else {
      renderer.clearScreen();
    }
    drawChrome();
    resetCpyListCard();
    renderUi();
  }
  paintCpyListCard();
  drawFooter();
  beforeDisplayHook();
  paintOverlayBeforePresent();
  // Skip a frame whose screen is already on its way out (see InxRecentActivity:
  // the scan, not the draw, is what makes a rapid switch feel stuck).
  if (activityManager.isSwitchPending()) {
    if (gray) renderer.cancelGrayscale16();
    return;
  }
  if (gray) {
    // A gray commit always costs a panel scan, so an identical frame is skipped --
    // but only within the same screen session: the first frame after a switch must
    // always present, or a preempted paint leaves the previous screen up while the
    // tab state already points here ("tapping Library does nothing", 2026-10-29).
    if (renderer.frameUnchangedThisSession()) {
      renderer.cancelGrayscale16();
      return;
    }
    // GL16 commit: covers keep their tones, and because the whole frame goes out
    // with a gray-capable waveform the previous gray page needs no promotion.
    if (!renderer.commitGrayscale16(false)) {
      renderer.displayBuffer();
      return;
    }
    renderer.noteFramePresented();
    return;
  }
  renderer.displayBuffer();
}
