#include "WifiSelectionActivity.h"

#include <GfxRenderer.h>
#include <HalClock.h>
#include <I18n.h>
#include <Logging.h>
#include <TrustedTime.h>
#include <Utf8.h>
#include <WiFi.h>
#if CROSSPOINT_EMULATED == 0
#include <esp_mac.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>

#if defined(CROSSPOINT_PLUS_PORT)
// 4G transport (Metalio E-INK4 Plus only). See the helper block below for why
// the bring-up never runs on the UI task.
#include <PlusCellular.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <cstdint>
#endif

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "NetworkStartup.h"
#include "WifiAttempt.h"
#include "WifiCredentialStore.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "fontIds.h"
#include "util/PluginEvents.h"

namespace fui = freeink::ui;

namespace {
// The failure text the sheet shows. Every branch used to say 「错误:通用故障」,
// which told the user (and us) nothing; the classification below is computed
// from data the screen already has.
StrId failureText(const wifi_attempt::FailureKind kind, const bool lowMemory) {
  if (lowMemory) return StrId::STR_DICT_LOW_MEMORY;
  switch (kind) {
    case wifi_attempt::FailureKind::NetworkNotFound:
      return StrId::STR_ERROR_NETWORK_NOT_FOUND;
    case wifi_attempt::FailureKind::Timeout:
      return StrId::STR_ERROR_CONNECTION_TIMEOUT;
    case wifi_attempt::FailureKind::Auth:
      return StrId::STR_WIFI_AUTH_FAILED;
    case wifi_attempt::FailureKind::Refused:
    case wifi_attempt::FailureKind::General:
    default:
      return StrId::STR_WIFI_CONN_FAILED;
  }
}
}  // namespace


namespace {
constexpr fui::ActionId ACTION_ROW = 1;
constexpr fui::ActionId ACTION_SCAN = 2;
constexpr fui::ActionId ACTION_PROMPT = 3;
constexpr fui::ActionId ACTION_CANCEL = 4;
constexpr fui::ActionId ACTION_RETURN = 5;

// --- Editorial v2 Wi-Fi sheet -------------------------------------------------
// Units are device px on the 684-wide UI frame: 26 top radius, 2 px free-edge
// rule, 66x7 dithered grabber, 54 header, 88 rows, 90 footer. The heights are
// state properties, not animations: each change is one FULL paint.
constexpr int kSheetRadius = 26;
constexpr int kSheetSidePad = 26;
constexpr int kSheetGrabberBand = 55;
constexpr int kSheetGrabberW = 66;
constexpr int kSheetGrabberH = 7;
constexpr int kSheetGrabberTop = 26;
constexpr int kSheetHeaderH = 54;
constexpr int kSheetLegendH = 24;
constexpr int kSheetRowH = 88;
constexpr int kSheetFooterH = 90;
constexpr int kSheetButtonH = 56;
// The list sheet is sized by the rows it actually shows, capped here. Reserving
// a fixed five rows for a four-entry list left a phantom empty row above the
// footer and pushed the whole sheet past the body on a 125% viewport.
constexpr int kSheetMaxRows = 5;
// The join acknowledgement is a state change on the existing connecting sheet,
// not a second success layout. It lasts just long enough to be seen after the
// band refresh (~440 ms on Read Pico); the old 2 s hold plus a full-sheet
// repaint was pure latency. The next screen (comment panel, app busy page)
// already tells the user what is happening.
constexpr unsigned long kConnectedAckMs = 800;

#if defined(CROSSPOINT_PLUS_PORT)
// --- 4G transport -----------------------------------------------------------
// The official firmware has no Wi-Fi picker on the cellular board: the modem
// link *is* the connection. Attaching is not free, though. plus_cellular_start()
// holds its internal mutex for the whole attach (rail settle + UART-Ethernet
// handshake + SIM registration + DHCP, up to ~45 s) and the vendor driver is not
// re-entrant, so a second start only queues behind that mutex. Two rules follow:
//   * the bring-up always runs on a worker -- a blocking start on the UI task
//     froze the sheet and the whole device;
//   * a cancelled sheet only detaches from the result -- stopping the modem from
//     here would block on the same mutex for as long as the attach takes.
constexpr int kCellularStartTimeoutMs = 45000;
// UI-side safety net. The worker answers first with its own timeout; this only
// fires if the worker itself wedged (e.g. the modem never answers a frame).
constexpr unsigned long kCellularUiDeadlineMs = 55000;

enum : int { kCellJobIdle = 0, kCellJobRunning = 1, kCellJobReady = 2, kCellJobFailed = 3 };
std::atomic<int> sCellJob{kCellJobIdle};
// Bumped by cancel/exit so a late completion cannot reopen a closed sheet.
std::atomic<uint32_t> sCellJobGeneration{0};

bool cellularNetworkActive() {
  return SETTINGS.networkType == CrossPointSettings::NETWORK_CELLULAR && SETTINGS.cellularPresent != 0;
}

// Starts (or joins) the modem bring-up. Never blocks. Returns the job state as
// of this call: kCellJobRunning means "poll again", the other two are final.
int kickCellularBringUp() {
  if (plus_cellular_ready()) {
    sCellJob.store(kCellJobReady);
    return kCellJobReady;
  }
  if (sCellJob.load() == kCellJobRunning) return kCellJobRunning;  // one attach at a time

  const uint32_t generation = sCellJobGeneration.fetch_add(1) + 1;
  sCellJob.store(kCellJobRunning);
  const bool spawned = xTaskCreate(
      [](void* arg) {
        const auto attempt = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg));
        const bool ready = plus_cellular_start(kCellularStartTimeoutMs);
        LOG_INF("WIFI", "4G bring-up %s", ready ? "ready" : "failed");
        if (sCellJobGeneration.load() == attempt) sCellJob.store(ready ? kCellJobReady : kCellJobFailed);
        vTaskDelete(nullptr);
      },
      "cell-sheet", 8192, reinterpret_cast<void*>(static_cast<uintptr_t>(generation)), 3, nullptr);
  if (!spawned) {
    LOG_ERR("WIFI", "4G bring-up worker could not start");
    sCellJob.store(kCellJobFailed);
    return kCellJobFailed;
  }
  return kCellJobRunning;
}

// Leaves an in-flight attach alone and makes its verdict land on the floor. The
// worker frees itself when its own timeout expires; a success that arrives after
// the user cancelled still leaves the modem up, which is what the boot path
// wants anyway (4G is the configured transport).
void abandonCellularBringUp() {
  sCellJobGeneration.fetch_add(1);
  if (plus_cellular_ready()) {
    sCellJob.store(kCellJobReady);
  } else if (sCellJob.load() == kCellJobRunning) {
    sCellJob.store(kCellJobIdle);
  }
}
#endif  // CROSSPOINT_PLUS_PORT

// The STA disconnect-event clock lives in NetworkStartup with the rest of the
// radio's global state (see the block comment there): the join that has to be
// dated is often not this screen's -- the standby silent reconnect and the
// background queue both read a status they did not write -- so a screen is not
// allowed to be the only place the driver's history is kept. These two are this
// file's shorthands for it, and wifi_attempt::classifyBegin()/polledFailureIsLive()
// are the rules that consume it.
wifi_attempt::Snapshot readAttemptSnapshot() { return NetworkStartup::radioSnapshot(); }

uint8_t lastDisconnectReason() { return NetworkStartup::lastDisconnectReason(); }

int signalBarsForRssi(const int32_t rssi) {
  if (rssi >= -55) return 4;
  if (rssi >= -65) return 3;
  if (rssi >= -75) return 2;
  return 1;
}

// 27x22 four-bar indicator: outlined bars, filled up to `bars`.
void drawSheetSignalBars(const GfxRenderer& renderer, const int x, const int y, const int bars) {
  constexpr int kWidth = 32;
  constexpr int kHeight = 26;
  constexpr int kGap = 3;
  constexpr int kBarHeights[4] = {7, 12, 18, 25};
  const int barW = std::max(4, (kWidth - kGap * 3) / 4);
  for (int i = 0; i < 4; ++i) {
    const int barH = kBarHeights[i];
    const int bx = x + i * (barW + kGap);
    const int by = y + kHeight - barH;
    renderer.drawRect(bx, by, barW, barH, true);
    if (i < bars) renderer.fillRect(bx + 1, by + 1, std::max(1, barW - 2), std::max(1, barH - 2), true);
  }
}

// Small padlock for encrypted networks (the SDK icon set has no lock at 48 px).
// Kept visually matched to the 26 px signal bars beside it.
void drawSheetLock(const GfxRenderer& renderer, const int x, const int y) {
  constexpr int kH = 26;
  constexpr int kW = 19;
  const int bodyY = y + kH - 15;
  renderer.drawRect(x, bodyY, kW, 15, true);
  renderer.drawLine(x + kW / 4, bodyY, x + kW / 4, bodyY - 6, 2, true);
  renderer.drawLine(x + kW - 1 - kW / 4, bodyY, x + kW - 1 - kW / 4, bodyY - 6, 2, true);
  renderer.drawLine(x + kW / 4, bodyY - 6, x + kW - 1 - kW / 4, bodyY - 6, 2, true);
}

// Chevron drawn as strokes so it keeps its weight at this row height (the
// ">" glyph from the caption face is only a few pixels wide and looks lost).
void drawSheetChevron(const GfxRenderer& renderer, const int x, const int y) {
  constexpr int kW = 14;
  constexpr int kH = 26;
  renderer.drawLine(x, y + 5, x + kW - 1, y + kH / 2, 2, true);
  renderer.drawLine(x + kW - 1, y + kH / 2, x, y + kH - 5, 2, true);
}

// Radar: dashed ring plus three upward arcs and a dot (static, never rotated).
void drawSheetRadar(const GfxRenderer& renderer, const int x, const int y, const int size) {
  const int cx = x + size / 2;
  const int cy = y + size / 2;
  const int radius = size / 2 - 2;
  constexpr float kTau = 6.2831853f;
  for (int i = 0; i < 36; i += 3) {
    const float angle = static_cast<float>(i) * kTau / 36.0f;
    const int px = cx + static_cast<int>(std::lround(static_cast<float>(radius) * std::cos(angle)));
    const int py = cy + static_cast<int>(std::lround(static_cast<float>(radius) * std::sin(angle)));
    renderer.fillRect(px - 1, py - 1, 2, 2, true);
  }
  const int dotY = cy + size * 18 / 100;
  for (int i = 0; i < 3; ++i) {
    const int r = radius * (4 + i * 3) / 10;
    renderer.drawArc(r, cx, dotY, 1, -1, 3, true);
    renderer.drawArc(r, cx, dotY, -1, -1, 3, true);
  }
  renderer.fillRect(cx - 3, dotY - 3, 6, 6, true);
}

// Filled circle with a white check (connected badge).
void drawSheetCheckBadge(const GfxRenderer& renderer, const int cx, const int cy, const int radius) {
  renderer.fillRoundedRect(cx - radius, cy - radius, radius * 2, radius * 2, radius, Color::Black);
  renderer.drawLine(cx - radius * 38 / 100, cy, cx - radius * 8 / 100, cy + radius * 32 / 100, 3, false);
  renderer.drawLine(cx - radius * 8 / 100, cy + radius * 32 / 100, cx + radius * 44 / 100, cy - radius * 28 / 100, 3,
                    false);
}

void drawSheetButton(const GfxRenderer& renderer, const Rect& rect, const char* label, const bool primary) {
  if (label == nullptr || *label == '\0' || rect.width <= 0) return;
  const int radius = rect.height / 2;
  if (primary) {
    renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, radius, Color::Black);
  } else {
    renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, radius, Color::White);
    renderer.drawRoundedRect(rect.x, rect.y, rect.width, rect.height, 2, radius, true);
  }
  int font = UI_10_FONT_ID;
  int width = renderer.getTextWidth(font, label);
  if (width > rect.width - 24) {
    font = SMALL_FONT_ID;
    width = renderer.getTextWidth(font, label);
  }
  const std::string clipped =
      width > rect.width - 24 ? renderer.truncatedText(font, label, rect.width - 24) : std::string(label);
  width = renderer.getTextWidth(font, clipped.c_str());
  const int textY = rect.y + (rect.height - renderer.getLineHeight(font)) / 2;
  renderer.drawText(font, rect.x + (rect.width - width) / 2, textY, clipped.c_str(), !primary, EpdFontFamily::BOLD);
}

bool readStationMac(uint8_t (&mac)[6]) {
#if CROSSPOINT_EMULATED
  return WiFi.macAddress(mac);
#else
  return esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK;
#endif
}
}  // namespace

WifiSelectionActivity::WifiSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                             const bool autoConnect, const bool keepRadioOnExit)
    : Activity("WifiSelection", renderer, mappedInput),
      UiAppHost(renderer),
      allowAutoConnect(autoConnect),
      keepRadioOnExit_(keepRadioOnExit),
      // Claimed before this screen can be pushed, so no caller has to remember to
      // guard the window between deciding it needs the network and the sheet existing.
      stationClaim_(std::in_place) {}

void WifiSelectionActivity::onRowEvent(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<WifiSelectionActivity*>(user);
  if (self->state != WifiSelectionState::NETWORK_LIST) return;
  if (event.value < 0 || event.value >= static_cast<int16_t>(self->networks.size())) return;
  self->selectedNetworkIndex = static_cast<size_t>(event.value);
  // Long-press a saved network to forget it (mirrors the Left-button hold in loop()).
  if (event.longPress) {
    if (self->networks[self->selectedNetworkIndex].hasSavedPassword) {
      self->selectedSSID = self->networks[self->selectedNetworkIndex].ssid;
      self->state = WifiSelectionState::FORGET_PROMPT;
      self->forgetPromptSelection = 0;  // Default to "Cancel"
      self->app.clearTapFlash();
      self->requestUpdate();
    }
    return;
  }
  // Selection leaves this screen (password entry / connecting); a lingering
  // flash would gray an unrelated row.
  self->app.clearTapFlash();
  self->selectNetwork(static_cast<int>(self->selectedNetworkIndex));
}

void WifiSelectionActivity::onScanEvent(const fui::ActionEvent&, void* user) {
  auto* self = static_cast<WifiSelectionActivity*>(user);
  if (self->state != WifiSelectionState::NETWORK_LIST && self->state != WifiSelectionState::CONNECTION_FAILED &&
      self->state != WifiSelectionState::NETWORK_ERROR)
    return;
  self->app.clearTapFlash();
  self->closeRouting();
  self->startWifiScan();
}

void WifiSelectionActivity::onCancelEvent(const fui::ActionEvent&, void* user) {
  auto* self = static_cast<WifiSelectionActivity*>(user);
  self->closeRouting();
  self->app.clearTapFlash();
  if (self->state == WifiSelectionState::SCANNING) WiFi.scanDelete();
  if (self->state == WifiSelectionState::CONNECTING || self->state == WifiSelectionState::AUTO_CONNECTING) {
    NetworkStartup::dropAssociation();
  }
  self->onComplete(false);
}

void WifiSelectionActivity::returnFromFailure() {
  closeRouting();
  app.clearTapFlash();
  if (autoConnecting || usedSavedPassword) {
    autoConnecting = false;
    state = WifiSelectionState::FORGET_PROMPT;
    forgetPromptSelection = 0;
  } else {
    // The failed join released the row caches; rebuild before the list is drawn.
    rebuildNetworkRowItems();
    state = WifiSelectionState::NETWORK_LIST;
  }
  requestUpdate();
}

void WifiSelectionActivity::onReturnEvent(const fui::ActionEvent&, void* user) {
  auto* self = static_cast<WifiSelectionActivity*>(user);
  self->closeRouting();
  self->app.clearTapFlash();
  switch (self->state) {
    case WifiSelectionState::SCANNING:
      self->autoConnecting = false;
      self->manualNetworkListRequested = true;
      self->requestUpdate();
      break;
    case WifiSelectionState::AUTO_CONNECTING:
      self->showNetworkListFromAutoConnect();
      break;
    case WifiSelectionState::CONNECTION_FAILED:
      self->returnFromFailure();
      break;
    default:
      break;
  }
}

void WifiSelectionActivity::onPromptEvent(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<WifiSelectionActivity*>(user);
  if (self->state == WifiSelectionState::SAVE_PROMPT) {
    self->savePromptSelection = event.value;
    self->app.clearTapFlash();  // the action leaves this screen
    if (self->savePromptSelection == 0) {
      RenderLock lock(*self);
      WIFI_STORE.addCredential(self->selectedSSID, self->enteredPassword);
    }
    self->enterConnectedState();
    return;
  }
  if (self->state == WifiSelectionState::FORGET_PROMPT) {
    self->forgetPromptSelection = event.value;
    self->app.clearTapFlash();  // the action leaves this screen
    if (self->forgetPromptSelection == 1) {
      RenderLock lock(*self);
      WIFI_STORE.removeCredential(self->selectedSSID);
      const auto network = find_if(self->networks.begin(), self->networks.end(),
                                   [self](const WifiNetworkInfo& net) { return net.ssid == self->selectedSSID; });
      if (network != self->networks.end()) {
        network->hasSavedPassword = false;
      }
    }
    self->startWifiScan();
  }
}

void WifiSelectionActivity::onEnter() {
  Activity::onEnter();
  // The station was claimed in the constructor (see stationClaim_): this screen is
  // about to issue mode, scan and join commands, and a background queue doing the
  // same at the same time is what the driver answers with ESP_ERR_WIFI_STATE.
  // Snapshot the page that launched us before we paint anything: it is the
  // real context the sheet floats over (the design's "page stays visible").
  captureBackdrop();
  NetworkStartup::logMemory("WifiSelectionActivity enter");
  NetworkStartup::prepare(renderer);
  NetworkStartup::hold();
  // Load saved WiFi credentials - SD card operations need lock as we use SPI
  // for both
  {
    RenderLock lock(*this);
    WIFI_STORE.loadFromFile();
  }

  // Reset state
  selectedNetworkIndex = 0;
  networks.clear();
  networkStatuses.clear();
  networkRowItems.clear();
  realNetworkCount = 0;
  state = WifiSelectionState::SCANNING;
  selectedSSID.clear();
  connectedIP.clear();
  connectionError.clear();
  enteredPassword.clear();
  usedSavedPassword = false;
  savePromptSelection = 0;
  forgetPromptSelection = 0;
  autoConnecting = false;
  manualNetworkListRequested = false;
  autoAttemptedSsids.clear();
  connectedAtMs_ = 0;
  completed_ = false;
  lastWifiStatus_ = 0;
  attemptStart_ = wifi_attempt::Snapshot{};
  beginRefused_ = false;
  scanRetryUsed_ = false;
  hadFailure_ = false;
  failureCause_.clear();
  waitingForAddress_ = false;
  addressWaitStartMs_ = 0;
  coreReconnectSuspended_ = false;
  scanStartedAtMs_ = millis();
  const size_t savedCredentialCount = WIFI_STORE.getCredentialCount();
  autoAttemptedSsids.reserve(savedCredentialCount);

  // Read the hardware-derived station MAC directly. WiFi.macAddress() depends
  // on the STA netif already existing, but this screen is entered while WiFi
  // is often still off (notably after an X4 Pro WiFi session).
  uint8_t mac[6] = {};
  char macStr[64];
  if (readStationMac(mac)) {
    snprintf(macStr, sizeof(macStr), "%s %02x-%02x-%02x-%02x-%02x-%02x", tr(STR_MAC_ADDRESS), mac[0], mac[1], mac[2],
             mac[3], mac[4], mac[5]);
  } else {
    LOG_ERR("WIFI", "Failed to read station MAC");
    snprintf(macStr, sizeof(macStr), "%s --", tr(STR_MAC_ADDRESS));
  }
  cachedMacAddress = std::string(macStr);

  listNav.reset();
  resetUi();
  app.on(ACTION_ROW, &WifiSelectionActivity::onRowEvent, this);
  app.on(ACTION_SCAN, &WifiSelectionActivity::onScanEvent, this);
  app.on(ACTION_PROMPT, &WifiSelectionActivity::onPromptEvent, this);
  app.on(ACTION_CANCEL, &WifiSelectionActivity::onCancelEvent, this);
  app.on(ACTION_RETURN, &WifiSelectionActivity::onReturnEvent, this);
  app.setScreen(&WifiSelectionActivity::listScreen, this);

  // Trigger first update to show scanning message
  requestUpdate();

  // A link the user already had is the answer this screen exists to produce, so it is
  // taken before anything is asked of the driver. Re-joining on top of a working
  // association costs that association's stability for nothing, and the callers reach
  // this screen through a `networkReady()` that reads a status field the core may not
  // have updated yet -- which is how a device the access point was already carrying
  // ended up on a Wi-Fi sheet at all.
  if (noticeLinkIfUp()) return;

#if defined(CROSSPOINT_PLUS_PORT)
  // 4G: nothing to scan and nothing to pick, so saved-credential auto-connect
  // and the scan fallback below are both meaningless. The modem link is the
  // connection; show the same connecting sheet so every caller keeps one
  // contract (WifiResult{connected, "4G", <ip>}).
  if (cellularNetworkActive()) {
    selectedSSID = tr(STR_NETWORK_4G);
    selectedRequiresPassword = false;
    usedSavedPassword = true;  // there is no password to offer to save
    autoConnecting = false;    // single Cancel button, no "show networks"
    attemptConnection();
    return;
  }
#endif

  // Attempt to auto-connect to known networks. Try the last successful
  // network first for speed, then scan and try any visible saved networks by
  // signal strength. The user can interrupt this and show the scan result.
  if (allowAutoConnect && savedCredentialCount != 0) {
    const std::string lastSsid = WIFI_STORE.getLastConnectedSsid();
    if (!lastSsid.empty()) {
      const auto cred = WIFI_STORE.findCredential(lastSsid);
      if (cred && tryAutoConnectCredential(*cred)) {
        return;
      }
    }

    startWifiScan(true);
    return;
  }

  // Fallback to scanning
  startWifiScan();
}

void WifiSelectionActivity::onExit() {
  Activity::onExit();
  NetworkStartup::logMemory("WifiSelectionActivity exit begin");

  // The backdrop is the previous page, useful only for this session.
  backdrop_.reset();
  backdropValid_ = false;
  backdropBytes_ = 0;

  LOG_DBG("WIFI", "Free heap at onExit start: %d bytes", ESP.getFreeHeap());

#if defined(CROSSPOINT_PLUS_PORT)
  // 4G: never stop or join the modem here (see abandonCellularBringUp). This
  // only makes sure a late attach verdict does not reopen the next sheet.
  if (cellularNetworkActive()) abandonCellularBringUp();
#endif

  // Stop any ongoing WiFi scan
  LOG_DBG("WIFI", "Deleting WiFi scan...");
  WiFi.scanDelete();
  LOG_DBG("WIFI", "Free heap after scanDelete: %d bytes", ESP.getFreeHeap());

  // Release the sheet's own hold first; the idle timer then starts at this
  // point. Normal screens (keepRadioOnExit=true) let it expire after the
  // configured quiet period. Sleep/standby/debug screens request the immediate
  // teardown instead.
  NetworkStartup::releaseHold();
  // The scan path suspended the core's association retry so the driver would be
  // quiet; whoever has the station next should not inherit a permanently passive
  // one, and a link that comes up on its own is now taken by noticeLinkIfUp().
  if (coreReconnectSuspended_) {
    coreReconnectSuspended_ = false;
    NetworkStartup::resumeCoreReconnect();
  }
  // A cancelled/failed sheet has no link worth keeping; only a successful
  // association gets the idle grace period.
  if (!keepRadioOnExit_ || WiFi.status() != WL_CONNECTED) NetworkStartup::releaseRadio();

  // The station comes back to whoever wants it next only after this screen's
  // own teardown has run, so a queue never resumes into a radio we are still
  // holding down. stationClaim_ is RAII and goes with the object, which the
  // activity manager destroys immediately after onExit() returns.
  NetworkStartup::logMemory("WiFi selection exit end");
  LOG_DBG("WIFI", "Free heap at onExit end: %d bytes", ESP.getFreeHeap());
}

void WifiSelectionActivity::recordFailure(const wifi_attempt::FailureKind kind, const char* cause) {
  lastFailure_ = failureText(kind, !NetworkStartup::canAffiliate(false));
  hadFailure_ = true;
  connectionError = I18N.get(lastFailure_);
  failureCause_ = cause != nullptr ? cause : "?";
  // Keep a password the user typed for this attempt. The only other save point is the
  // post-success SAVE_PROMPT, so a failed attempt used to leave nothing behind: the user
  // retyped it, it failed again, and the next boot no longer listed the network at all.
  // That is exactly what this investigation hit -- the store went from two credentials to
  // one while the same access point was being retried, so the bench could no longer test
  // it. Typing a network's password is the user adding that network; a refusal by the AP
  // does not make the typing not have happened.
  if (!usedSavedPassword && !enteredPassword.empty() && !manualPasswordPersisted_) {
    manualPasswordPersisted_ = true;
    RenderLock lock(*this);
    if (WIFI_STORE.addCredential(selectedSSID, enteredPassword)) {
      LOG_INF("WIFI", "kept the typed password in the store after a failed join");
    }
  }
}

void WifiSelectionActivity::showNetworkError(const char* cause) {
  // "错误:通用故障" is what the user can do nothing about; the line below is what
  // a report needs. This state is reachable only when the radio itself refused to
  // come up or a scan was refused, so name the refusal, the driver state, the
  // last 802.11 reason and the heap the driver was asked to work in.
  const wifi_attempt::Snapshot snap = readAttemptSnapshot();
  LOG_ERR("WIFI", "radio bring-up refused: cause=%s mode=%d status=%d reason=%u events=%u", cause ? cause : "?",
          static_cast<int>(WiFi.getMode()), snap.status, static_cast<unsigned>(lastDisconnectReason()),
          static_cast<unsigned>(snap.disconnectEvents));
  // The heap numbers belong to the same event; logMemory already splits them into
  // internal / DMA / PSRAM, which is what decides whether esp_wifi_init can work.
  NetworkStartup::logMemory("network error sheet");
  closeRouting();
  app.clearTapFlash();
  autoConnecting = false;
  realNetworkCount = 0;
  // Every failure site records its cause. This one used to be the exception, and it
  // was the site the shelf tap fell into: with `hadFailure_` clear, onComplete()
  // reported the refusal as a user cancellation, the caller logged nothing, and the
  // screen kept the constructor's default 「错误:通用故障」 -- the exact string the
  // 0.8.0 field reports contained and the reason none of them could be told apart.
  //
  // A bring-up the driver could not roll back is called out by name: the honest advice
  // then is a reboot, not this screen's Retry, which cannot succeed.
  const char* namedCause = cause != nullptr ? cause : "?";
  char causeBuf[72];
  if (NetworkStartup::bringUpNeedsReboot()) {
    snprintf(causeBuf, sizeof(causeBuf), "%s; reboot needed", namedCause);
    namedCause = causeBuf;
  }
  recordFailure(wifi_attempt::FailureKind::Refused, namedCause);
  state = WifiSelectionState::NETWORK_ERROR;
  requestUpdate();
}

void WifiSelectionActivity::startWifiScan(const bool autoScan) {
#if defined(CROSSPOINT_PLUS_PORT)
  // 4G has no scan: WiFi.scanNetworks() returns 0 on the modem path, and
  // NetworkStartup::setMode()/WiFi.disconnect() below would either block the UI
  // for the whole attach or tear the modem down. "Retry" from the error sheet
  // is a fresh bring-up, which attemptConnection() already orders correctly.
  if (cellularNetworkActive()) {
    closeRouting();
    app.clearTapFlash();
    autoConnecting = false;
    manualNetworkListRequested = false;
    listNav.reset();
    selectedNetworkIndex = 0;
    networks.clear();
    networkStatuses.clear();
    networkRowItems.clear();
    realNetworkCount = 0;
    attemptConnection();
    return;
  }
#endif
  closeRouting();
  app.clearTapFlash();
  autoConnecting = autoScan;
  manualNetworkListRequested = false;
  listNav.reset();
  state = WifiSelectionState::SCANNING;
  networks.clear();
  // The cached rows point into the cleared networks' strings; drop them too.
  networkStatuses.clear();
  networkRowItems.clear();
  requestUpdate();

  // Set WiFi mode to station
  if (!NetworkStartup::setMode(renderer, WIFI_STA)) {
    showNetworkError("station init");
    return;
  }
  // A scan wants the driver to itself, and two things keep taking it: a half-open
  // association, and the Arduino core's own retry loop, which re-issues the join from
  // the event task after any reconnectable failure. The retry is suspended for as long
  // as this screen is asking, and the association is only dropped when there is
  // nothing to lose by doing so. Dropping a working link to prove that it can be
  // re-acquired is what turned "the network is fine" into this screen's most
  // expensive failure: the scan then races the reconnect, gets refused, and the user
  // is left on an error sheet for a connection they already had.
  coreReconnectSuspended_ = NetworkStartup::suspendCoreReconnect();
  if (!NetworkStartup::stationAssociated()) NetworkStartup::dropAssociation();

  scanStartedAtMs_ = millis();
  // Start async scan. A refusal to start one is transient in kind -- the driver
  // answers that way while it is still inside some other operation, and the sheet has
  // no way to tell which. Ask around a short quiet window rather than twice inside
  // 300 ms, because a scan that only needs a moment more is not worth a screen the
  // user can only dismiss.
  for (int ask = 0; ask < 3; ++ask) {
    if (NetworkStartup::scanStationAsync()) return;
    LOG_INF("WIFI", "scan start refused (ask %d); waiting for a quiet driver", ask + 1);
    NetworkStartup::waitForRadioQuiet(500);
    delay(350);
  }
  showNetworkError("scan start refused");
}

void WifiSelectionActivity::processWifiScanResults() {
  // A join that completed on its own while the sheet was listing networks is a
  // better answer than any scan result.
  if (noticeLinkIfUp()) return;

  const int16_t scanResult = WiFi.scanComplete();

  if (scanResult == WIFI_SCAN_RUNNING) {
    // "Still running" is also what a scan the driver abandoned reads as, and with no
    // deadline here that state was permanent -- the sheet sat on 「扫描中」 until the
    // user left it (device log 2026-10-26, recorded in the comment on the high-DPI
    // poll). Bound the wait, and name which of the two cases ended it.
    if (static_cast<int32_t>(millis() - scanStartedAtMs_) > static_cast<int32_t>(kScanBudgetMs)) {
      LOG_ERR("WIFI", "scan never reported back");
      WiFi.scanDelete();
      showNetworkError("scan never reported");
    }
    return;
  }

  if (scanResult == WIFI_SCAN_FAILED) {
    // "Failed" from scanComplete() means there is neither a result nor a scan in
    // progress: the request never took. Retrying once is bounded by
    // scanRetryUsed_, and it is cheaper than blaming the network for a driver
    // that was simply busy a moment ago.
    WiFi.scanDelete();
    if (!scanRetryUsed_) {
      scanRetryUsed_ = true;
      LOG_INF("WIFI", "scan did not complete; retrying once");
      startWifiScan(autoConnecting);
      return;
    }
    LOG_ERR("WIFI", "Scan failed");
    showNetworkError("scan never completed");
    return;
  }

  // Scan complete, process results — deduplicate in-place, keeping strongest signal
  networks.clear();
  networks.reserve(scanResult);

  for (int i = 0; i < scanResult; i++) {
    char ssid[33];
    strlcpy(ssid, WiFi.SSID(i).c_str(), sizeof(ssid));
    const int32_t rssi = WiFi.RSSI(i);

    // Skip hidden networks (empty SSID)
    if (ssid[0] == '\0') {
      continue;
    }

    auto it =
        std::find_if(networks.begin(), networks.end(), [&ssid](const WifiNetworkInfo& n) { return n.ssid == ssid; });
    if (it == networks.end()) {
      WifiNetworkInfo network;
      network.ssid = ssid;
      network.rssi = rssi;
      network.isEncrypted = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
      network.auth = static_cast<int8_t>(WiFi.encryptionType(i));
      network.hasSavedPassword = WIFI_STORE.hasSavedCredential(network.ssid);
      // ★ Only for saved networks, so this stays a handful of lines: "the password is
      // right but the AP says no" (802.11 reason 2/202) is a security-suite mismatch, and
      // the one number that separates that from a bad credential is what the AP actually
      // advertises. Without it a field report cannot tell WPA2, WPA3-SAE and a transition
      // network apart, which is how the same access point ended up working on e4plus and
      // not here (the Plus compat layer sets the WPA3 parameters the Arduino core leaves
      // at memset() defaults -- NetworkStartup::joinStation).
      if (network.hasSavedPassword) {
        char net[24];
        wifi_attempt::describeSsid(network.ssid.c_str(), net, sizeof(net));
        LOG_INF("WIFI", "saved network visible: network=%s rssi=%d auth=%d", net,
                static_cast<int>(rssi), static_cast<int>(WiFi.encryptionType(i)));
      }
      networks.push_back(std::move(network));
    } else if (rssi > it->rssi) {
      it->rssi = rssi;
      it->isEncrypted = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
      it->auth = static_cast<int8_t>(WiFi.encryptionType(i));
    }
  }

  // Sort: saved-password networks first, then by signal strength (strongest first)
  std::sort(networks.begin(), networks.end(), [](const WifiNetworkInfo& a, const WifiNetworkInfo& b) {
    if (a.hasSavedPassword != b.hasSavedPassword) {
      return a.hasSavedPassword;
    }
    return a.rssi > b.rssi;
  });

  realNetworkCount = networks.size();
  appendHiddenNetworkEntry();
  rebuildNetworkRowItems();

  WiFi.scanDelete();

  if (autoConnecting && !manualNetworkListRequested && tryNextSavedCredential()) {
    return;
  }

  autoConnecting = false;
  state = WifiSelectionState::NETWORK_LIST;
  selectedNetworkIndex = 0;
  requestUpdate();
}

void WifiSelectionActivity::appendHiddenNetworkEntry() {
  // Synthetic list entry that lets the user type an SSID that is not broadcast.
  // ESP32 can join hidden APs as long as the SSID is supplied to WiFi.begin().
  WifiNetworkInfo placeholder;
  placeholder.rssi = 0;
  placeholder.isEncrypted = true;  // Treated as encrypted; an empty password still connects open APs
  placeholder.hasSavedPassword = false;
  placeholder.isHiddenPlaceholder = true;
  networks.push_back(std::move(placeholder));
}

void WifiSelectionActivity::debugWifiDemo() {
  // Covered emoji (in the bundled subset) and missing ones side by side, so a
  // single screenshot shows whether the Wi-Fi row path reaches the emoji face
  // and where its coverage ends. Serial-only; never connects anything.
  static const char* const kNames[] = {
      "开心😀",      // U+1F600, bundled
      "苹果🍎",      // U+1F34E, bundled
      "家🏠",        // U+1F3E0, not bundled -> hollow box before the fix
      "信号📶",      // U+1F4F6, not bundled
      "猫猫🐱",      // U+1F431, not bundled
  };
  constexpr size_t kCount = sizeof(kNames) / sizeof(kNames[0]);
  for (size_t i = kCount; i-- > 0;) {
    WifiNetworkInfo demo;
    demo.ssid = kNames[i];
    demo.rssi = -52 - static_cast<int32_t>(i * 4);
    demo.isEncrypted = true;
    demo.hasSavedPassword = false;
    networks.insert(networks.begin(), std::move(demo));
  }
  realNetworkCount += kCount;
  selectedNetworkIndex = 0;
  listNav.selected = 0;
  listNav.top = 0;
  rebuildNetworkRowItems();
  state = WifiSelectionState::NETWORK_LIST;
  requestUpdate();
}

// Derives networkStatuses/networkRowItems from `networks`. Called whenever
// `networks` changes (both branches of processWifiScanResults()) so
// buildListScreen() reuses the cached rows on every repaint instead of
// re-deriving a "+ * ||||" status string per network each time.
void WifiSelectionActivity::rebuildNetworkRowItems() {
  networkStatuses.assign(networks.size(), std::string());
  networkRowItems.clear();
  networkRowItems.reserve(networks.size());
  for (size_t i = 0; i < networks.size(); i++) {
    const auto& network = networks[i];
    if (!network.isHiddenPlaceholder) {
      networkStatuses[i] = std::string(network.hasSavedPassword ? "+ " : "") + (network.isEncrypted ? "* " : "") +
                           getSignalStrengthIndicator(network.rssi);
    }
    fui::ListItem item;
    item.label = network.isHiddenPlaceholder ? tr(STR_ADD_HIDDEN_NETWORK) : network.ssid.c_str();
    if (!networkStatuses[i].empty()) item.value = networkStatuses[i].c_str();
    item.actionValue = static_cast<int16_t>(i);
    networkRowItems.push_back(item);
  }
}

// Order matters: every ListItem.label/value points into a network.ssid or a
// networkStatuses element, so the items go first. clear() alone would leave the
// vector's capacity behind, which is the internal-heap block this exists to free
// for the Wi-Fi driver.
void WifiSelectionActivity::releaseNetworkRowCache() {
  networkRowItems.clear();
  networkRowItems.shrink_to_fit();
  networkStatuses.clear();
  networkStatuses.shrink_to_fit();
}

void WifiSelectionActivity::selectNetwork(const int index) {
  if (index < 0 || index >= static_cast<int>(networks.size())) {
    return;
  }

  const auto& network = networks[index];

  // Synthetic "Add hidden network..." entry: prompt the user to type the SSID first
  if (network.isHiddenPlaceholder) {
    promptHiddenSsid();
    return;
  }

  selectedSSID = network.ssid;
  selectedRequiresPassword = network.isEncrypted;
  usedSavedPassword = false;
  enteredPassword.clear();
  autoConnecting = false;

  // Check if we have saved credentials for this network
  const auto savedCred = WIFI_STORE.findCredential(selectedSSID);
  if (savedCred && !savedCred->password.empty()) {
    // Use saved password - connect directly
    enteredPassword = savedCred->password;
    usedSavedPassword = true;
    LOG_DBG("WiFi", "Using saved password for %s, length: %zu", selectedSSID.c_str(), enteredPassword.size());
    attemptConnection();
    return;
  }

  if (selectedRequiresPassword) {
    promptPasswordEntry();
  } else {
    // Connect directly for open networks
    attemptConnection();
  }
}

void WifiSelectionActivity::promptPasswordEntry() {
  // Show password entry
  state = WifiSelectionState::PASSWORD_ENTRY;
  // Don't allow screen updates while changing activity
  startActivityForResultWith<KeyboardEntryActivity>(
      [this](const ActivityResult& result) {
        if (result.isCancelled) {
          state = WifiSelectionState::NETWORK_LIST;
        } else {
          enteredPassword = std::get<KeyboardResult>(result.data).text;
          manualPasswordPersisted_ = false;  // a new entry is a new password to keep
          // state will be updated in next loop iteration
        }
      },
      // Ascii, not Text: Text turns on the Chinese IME and routes letters through
      // composition (KeyboardEntryActivity.cpp:194), and its starting layout is the UI
      // language's -- so a passphrase can be committed as something other than the
      // characters shown. Every other credential prompt in this tree (KOReader user/
      // password, OPDS, PDF page) already asks for Ascii; this one was the outlier, and
      // it is the readpico-only difference in an "e4p connects, readpico is rejected with
      // reason 202" report. A passphrase is bytes, not prose.
      tr(STR_ENTER_WIFI_PASSWORD), "", 64, InputType::Ascii);
}

void WifiSelectionActivity::promptHiddenSsid() {
  selectedSSID.clear();
  selectedRequiresPassword = true;  // Hidden networks are usually encrypted; empty password still joins open APs
  usedSavedPassword = false;
  enteredPassword.clear();
  autoConnecting = false;

  // Suppress rendering during the activity transition (see render()).
  state = WifiSelectionState::HIDDEN_SSID_ENTRY;
  startActivityForResultWith<KeyboardEntryActivity>(
      [this](const ActivityResult& result) {
        if (result.isCancelled) {
          state = WifiSelectionState::NETWORK_LIST;
          return;
        }
        selectedSSID = std::get<KeyboardResult>(result.data).text;
        if (selectedSSID.empty()) {
          state = WifiSelectionState::NETWORK_LIST;
        }
        // Otherwise stay in HIDDEN_SSID_ENTRY; loop() continues the flow.
      },
      tr(STR_ENTER_WIFI_SSID), "", 32, InputType::Text);
}

bool WifiSelectionActivity::hasAttemptedAutoSsid(const std::string& ssid) const {
  return std::find(autoAttemptedSsids.begin(), autoAttemptedSsids.end(), ssid) != autoAttemptedSsids.end();
}

bool WifiSelectionActivity::tryAutoConnectCredential(const WifiCredential& cred) {
  if (hasAttemptedAutoSsid(cred.ssid)) {
    return false;
  }

  char attempting[24];
  wifi_attempt::describeSsid(cred.ssid.c_str(), attempting, sizeof(attempting));
  LOG_DBG("WIFI", "Attempting saved network: %s", attempting);
  autoAttemptedSsids.push_back(cred.ssid);
  selectedSSID = cred.ssid;
  enteredPassword = cred.password;
  selectedRequiresPassword = !cred.password.empty();
  usedSavedPassword = true;
  autoConnecting = true;
  manualNetworkListRequested = false;
  attemptConnection();
  requestUpdate();
  return true;
}

bool WifiSelectionActivity::tryNextSavedCredential() {
  // Visible saved networks first, in the signal order the scan left them in, then
  // any remaining credential on the card. The candidate list used to come only from
  // scan results -- which is exactly what a driver busy with a failed join will not
  // deliver -- so a device with three saved networks gave up after the first.
  for (const auto& network : networks) {
    if (!network.hasSavedPassword || hasAttemptedAutoSsid(network.ssid)) continue;
    const auto cred = WIFI_STORE.findCredential(network.ssid);
    if (cred && tryAutoConnectCredential(*cred)) return true;
  }
  const size_t count = WIFI_STORE.getCredentialCount();
  for (size_t i = 0; i < count; i++) {
    const auto cred = WIFI_STORE.getCredentialAt(i);
    if (!cred || hasAttemptedAutoSsid(cred->ssid)) continue;
    if (tryAutoConnectCredential(*cred)) return true;
  }
  return false;
}

void WifiSelectionActivity::endAttemptAndAdvance(const char* cause) {
  // This attempt is over; a failure caused by the core's own retry churn must not follow
  // the next attempt into its measurement.
  if (coreReconnectSuspended_) {
    coreReconnectSuspended_ = false;
    NetworkStartup::resumeCoreReconnect();
  }
  char net[24];
  wifi_attempt::describeSsid(selectedSSID.c_str(), net, sizeof(net));
  LOG_DBG("WIFI", "attempt ended: cause=%s network=%s", cause ? cause : "?", net);
  // Bounded rotation: a candidate list long enough to be honest about every saved
  // network is also long enough to hold the sheet open for minutes.
  const bool outOfBudget =
      autoConnecting && autoConnectStartedAtMs_ != 0 &&
      static_cast<int32_t>(millis() - autoConnectStartedAtMs_) > static_cast<int32_t>(kAutoConnectTotalBudgetMs);
  if (outOfBudget) {
    LOG_INF("WIFI", "auto-connect rotation stopped at its ceiling (%u ms)",
            static_cast<unsigned>(millis() - autoConnectStartedAtMs_));
  } else if (autoConnecting && tryNextSavedCredential()) {
    return;
  }

  // Only the auto-connect rotation falls back to the list. A network the user picked
  // themselves must be told why it failed: returning to the list silently is
  // indistinguishable from a tap that did nothing, and it hid a reason-202 rejection
  // behind "no message at all" in the field.
  if (autoConnecting && !networks.empty()) {
    // The list is already in hand, so show it rather than re-driving the radio.
    // attemptConnection() released the row caches for the join, so they are
    // rebuilt here -- on the loop task, before the state that renders them.
    rebuildNetworkRowItems();
    autoConnecting = false;
    state = WifiSelectionState::NETWORK_LIST;
    selectedNetworkIndex = 0;
    requestUpdate();
    return;
  }

  if (autoConnecting && allowAutoConnect && !scanRetryUsed_) {
    // Out of saved networks without ever having seen one: ask the air once. The scan
    // path suspends the core's retry loop first, which is what used to make this the
    // branch that could not succeed.
    scanRetryUsed_ = true;
    startWifiScan(false);
    return;
  }

  autoConnecting = false;
  state = WifiSelectionState::CONNECTION_FAILED;
  requestUpdate();
}

void WifiSelectionActivity::showNetworkListFromAutoConnect() {
  LOG_DBG("WIFI", "User requested manual network list");
  autoConnecting = false;
  manualNetworkListRequested = true;

  if (networks.empty()) {
    // No drop here: startWifiScan() breaks a link only when there is no link to
    // break, and the user asking for the list is not a reason to disconnect them.
    startWifiScan(false);
    manualNetworkListRequested = true;
    return;
  }

  // The join released the row caches; the list is about to be drawn again.
  rebuildNetworkRowItems();
  state = WifiSelectionState::NETWORK_LIST;
  selectedNetworkIndex = 0;
  requestUpdate();
}

void WifiSelectionActivity::attemptConnection() {
#if defined(CROSSPOINT_PLUS_PORT)
  // 4G: there is no SSID/password to submit. NetworkStartup::setMode() and
  // WiFi.begin() both end up in plus_cellular_start(), which blocks the caller
  // until the modem attaches; WiFi.disconnect(true, true) would instead stop the
  // modem. So "connect"/"retry" here means "start or join the bring-up worker".
  if (cellularNetworkActive()) {
    state = WifiSelectionState::CONNECTING;
    connectionStartTime = millis();
    connectedIP.clear();
    connectionError.clear();
    lastWifiStatus_ = 0;
    requestUpdate();
    if (kickCellularBringUp() == kCellJobFailed) {
      recordFailure(wifi_attempt::FailureKind::General, "4G bring-up refused");
      state = WifiSelectionState::CONNECTION_FAILED;
      requestUpdate();
    }
    return;
  }
#endif

  state = autoConnecting ? WifiSelectionState::AUTO_CONNECTING : WifiSelectionState::CONNECTING;
  connectionStartTime = millis();
  connectedIP.clear();
  connectionError.clear();
  requestUpdate();

  // What the access point's beacon says about its security. The scan kept it on the
  // list row; a saved network the scan did not see stays unknown (-1) and keeps the
  // shipping profile. Two answers are not "connect differently" but "cannot connect on
  // this stack" (enterprise/DPP, WEP/WPA below the driver's floor): refusing here names
  // the cause instead of turning it into a generic failure after the first 202. WPA3-only
  // turns PMF from capable to required; leaving that on for WPA2-only APs would break
  // them, which is why it is per attempt.
  int scannedAuth = -1;
  for (const auto& n : networks) {
    if (!n.isHiddenPlaceholder && n.ssid == selectedSSID) {
      scannedAuth = n.auth;
      break;
    }
  }
  const wifi_attempt::SecurityProfile security =
      wifi_attempt::securityProfileFor(scannedAuth < 0 ? -1 : static_cast<int>(scannedAuth));
  if (security == wifi_attempt::SecurityProfile::Unsupported) {
    const char* cause = wifi_attempt::unsupportedSecurityName(static_cast<int>(scannedAuth));
    char net[24];
    wifi_attempt::describeSsid(selectedSSID.c_str(), net, sizeof(net));
    recordFailure(wifi_attempt::FailureKind::General, cause);
    LOG_ERR("WIFI", "unsupported security: network=%s auth=%d (%s)", net, static_cast<int>(scannedAuth), cause);
    state = WifiSelectionState::CONNECTION_FAILED;
    requestUpdate();
    return;
  }
  NetworkStartup::setJoinPmfRequired(security == wifi_attempt::SecurityProfile::PmfRequired);

  // Last point before the driver asks for its contiguous block: setMode() below is
  // where esp_wifi_init() allocates ~42.8 KB of internal DMA, and the join adds to
  // that. These row caches are internal heap measured alongside a join that could
  // not start (docs/status.md: internal free=4820 largest=1012 while PSRAM had
  // 1.84 MB). `networks` stays -- the failure path falls back to it to show the list
  // again without rescanning -- and selectedSSID/enteredPassword were copied out
  // above. The state is already CONNECTING, so the next frame is the progress frame.
  releaseNetworkRowCache();

  WiFi.persistent(false);  // Credentials are managed by WifiCredentialStore; suppress SDK NVS auto-connect
  waitingForAddress_ = false;
  addressWaitStartMs_ = 0;
  if (!NetworkStartup::setMode(renderer, WIFI_STA)) {
    // Recovery belongs to NetworkStartup (it restarts the driver once and retries
    // there) and so does naming the cause: showNetworkError() asks the affordability
    // gate, which is the one part that can tell a user their heap is the problem.
    showNetworkError("station init (connect)");
    return;
  }
  // The Arduino core keeps its own reconnect loop on the event task: after any
  // reconnectable failure it disconnects and re-issues the join by itself. While this
  // screen is timing an attempt, those retries answer with *our own* AUTH_LEAVE
  // (reason 3 / 36), and the phase machine can read one as the access point's verdict --
  // ending a join that was still being attempted. Measured 2026-12-04: the reported
  // "join rejected" carried reason=36, which only the station itself can produce. The
  // Plus compat layer has no such loop, which is one reason the same AP behaves
  // differently there. Suspend it for the attempt; the screen's own budgets are the
  // retry policy. setMode() above has just re-armed it, so this must come after it.
  if (!coreReconnectSuspended_) {
    coreReconnectSuspended_ = NetworkStartup::suspendCoreReconnect();
  }
  // Do NOT call WiFi.disconnect(true, true) before begin(). This core's
  // signature is disconnect(wifioff, eraseap, timeout): true,true turns the
  // station off and asks to erase the NVS AP. On a fresh WiFi.mode(WIFI_STA)
  // the station is not started yet, so the erase path also returns early with
  // "STA not started! You must call begin first."; the first join can then sit
  // at status 6 until the attempt deadline. persistent(false) already prevents
  // NVS saves, and begin() replaces the config in RAM.
  delay(100);

  // Scan all channels so networks with multiple APs use the strongest matching
  // BSSID instead of the first match found by the framework's default fast scan.
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);

  // Set hostname so routers show "CrossPoint-Reader-AABBCCDDEEFF" instead of "esp32-XXXXXXXXXXXX"
  uint8_t mac[6] = {};
  if (readStationMac(mac)) {
    char hostname[sizeof("CrossPoint-Reader-") + 12];
    snprintf(hostname, sizeof(hostname), "CrossPoint-Reader-%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3],
             mac[4], mac[5]);
    WiFi.setHostname(hostname);
  } else {
    LOG_ERR("WIFI", "Failed to read station MAC for hostname");
  }

  // Arduino returns wl_status_t; the Plus compatibility layer returns int.
  // Keep it int and log it as such so both targets compile.
  const wifi_attempt::Snapshot before = readAttemptSnapshot();
  attemptStart_ = before;
  beginRefused_ = false;
  rejectionSinceMs_ = 0;
  if (autoConnecting && autoConnectStartedAtMs_ == 0) autoConnectStartedAtMs_ = millis();

  const bool useEnteredPassword = selectedRequiresPassword && !enteredPassword.empty();
  const int beginStatus =
      NetworkStartup::joinStation(selectedSSID.c_str(), useEnteredPassword ? enteredPassword.c_str() : nullptr);
  LOG_DBG("WIFI", "begin returned status=%d", beginStatus);

  // begin() answers with the same value for "the driver refused to start this
  // join" and for "an earlier attempt was rejected" (the core keeps the last
  // event's status in one field), so the value is read against the event clock.
  // A real refusal means no join was issued at all, and waiting out the budget for an
  // event that can never arrive is what turned that into "错误:通用故障" for a network
  // that was fine. The next poll takes the existing failure path immediately.
  const wifi_attempt::Snapshot after{beginStatus, readAttemptSnapshot().disconnectEvents};
  if (wifi_attempt::classifyBegin(before, after, NetworkStartup::tracksRadioEvents()) ==
      wifi_attempt::Verdict::DriverRefused) {
    beginRefused_ = true;
    // NetworkStartup::joinStation() already restarted the station and retried once
    // when the driver refused without a radio event; reaching here means even that
    // was refused, so report instead of starting a second recovery policy.
    char net[24];
    wifi_attempt::describeSsid(selectedSSID.c_str(), net, sizeof(net));
    LOG_ERR("WIFI", "join not issued: network=%s status=%d reason=%u", net, beginStatus,
            static_cast<unsigned>(lastDisconnectReason()));
  }
}

// Everything this screen does when a link with an address exists, whether it was the
// join this screen asked for or one that completed while the screen was elsewhere.
void WifiSelectionActivity::handleLinkReady() {
  // The link is ours now, so hand the core its reconnect loop back: from here on a drop
  // is the core's to repair, not this screen's to time.
  if (coreReconnectSuspended_) {
    coreReconnectSuspended_ = false;
    NetworkStartup::resumeCoreReconnect();
  }
  // Successfully connected
  IPAddress ip = WiFi.localIP();
  char ipStr[16];
  snprintf(ipStr, sizeof(ipStr), "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
  connectedIP = ipStr;
  lastWifiStatus_ = wifi_attempt::kStatusConnected;
  // Keep the connecting frame's footer for the acknowledgement frame so the
  // band diff stays confined to the badge and the two status lines.
  ackAutoConnecting_ = autoConnecting;
  autoConnecting = false;
  waitingForAddress_ = false;
  addressWaitStartMs_ = 0;

#if defined(ENABLE_SERIAL_LOG) && LOG_LEVEL >= 2
  uint8_t connectedBssid[6] = {};
  WiFi.BSSID(connectedBssid);
  LOG_DBG("WIFI", "Connected BSSID: %02x:%02x:%02x:%02x:%02x:%02x, channel: %d, RSSI: %d dBm",
          static_cast<unsigned>(connectedBssid[0]), static_cast<unsigned>(connectedBssid[1]),
          static_cast<unsigned>(connectedBssid[2]), static_cast<unsigned>(connectedBssid[3]),
          static_cast<unsigned>(connectedBssid[4]), static_cast<unsigned>(connectedBssid[5]), WiFi.channel(),
          WiFi.RSSI());
#endif

  // Sync RTC from NTP on the first successful WiFi connection only. The DS3231
  // drifts ~2 ppm so one sync is enough; users can force a re-sync from
  // Settings > System > Clock > Sync clock now.
  if (halClock.isAvailable() && !SETTINGS.clockHasBeenSynced) {
    if (halClock.syncFromNTP()) {
      SETTINGS.clockHasBeenSynced = 1;
      SETTINGS.saveToFile();
    }
  }

  // Every station join is a chance to snap the loan-clock floor to real
  // time (non-blocking; see TrustedTime).
  trustedtime::startSync();

  // Save this as the last connected network - SD card operations need lock as
  // we use SPI for both. Only when this screen actually chose a network: a link that
  // arrived on its own has no SSID here, and writing an empty one would erase the
  // credential the next screen auto-connects with.
  if (!selectedSSID.empty()) {
    RenderLock lock(*this);
    WIFI_STORE.setLastConnectedSsid(selectedSSID);
  }

  // Every station join is a window where plugin senders are deliverable, so
  // drain the plugin outboxes here (web server up and sleep entry are the
  // other such moments). Cheap no-op when nothing is queued.
  pluginevents::drain(&renderer);

  // If we entered a new password, ask if user wants to save it
  // Otherwise, immediately complete so parent can start web server
  if (!usedSavedPassword && !enteredPassword.empty()) {
    state = WifiSelectionState::SAVE_PROMPT;
    savePromptSelection = 0;  // Default to "Yes"
    requestUpdate();
  } else {
    // Using saved password or open network - show the connected sheet, then
    // continue the caller's job after the 2 s hold (design frame 17).
    LOG_DBG("WIFI",
            "Connected with saved/open credentials, "
            "showing connected sheet");
    enterConnectedState();
  }
}

bool WifiSelectionActivity::noticeLinkIfUp() {
  // Only the frames that are waiting on, or have given up on, the radio. A network
  // list the user is reading and the password/forget prompts stay untouched: taking
  // a link there would close the sheet under them.
  if (state != WifiSelectionState::SCANNING && state != WifiSelectionState::NETWORK_ERROR &&
      state != WifiSelectionState::CONNECTION_FAILED && state != WifiSelectionState::AUTO_CONNECTING &&
      state != WifiSelectionState::CONNECTING) {
    return false;
  }
  // An address this screen did not wait for is still an address. Without taking it the
  // sheet has no way to be wrong and recover: the failure and scanning frames used to
  // stop looking at the radio entirely, so the device ended up connected behind a page
  // that said it was not -- and the caller read that page as the user pressing Back.
  if (readAttemptSnapshot().status != wifi_attempt::kStatusConnected) return false;
  LOG_INF("WIFI", "taking a link that came up while the sheet was not waiting for one (state=%d)",
          static_cast<int>(state));
  handleLinkReady();
  return true;
}

void WifiSelectionActivity::checkConnectionStatus() {
  if (state != WifiSelectionState::CONNECTING && state != WifiSelectionState::AUTO_CONNECTING) {
    return;
  }
  // Logged as a digest: an SSID is user data (this project's account handle has been used
  // as one), and these lines exist to correlate attempts, not to name networks.
  char net[24];
  wifi_attempt::describeSsid(selectedSSID.c_str(), net, sizeof(net));

#if defined(CROSSPOINT_PLUS_PORT)
  // 4G: the worker owns the attach, this poll only reads its verdict. "Ready"
  // also needs a lease (plus_cellular_ready() flips on the modem event, DHCP
  // may land a moment later), otherwise the callers would get an empty IP.
  if (cellularNetworkActive()) {
    const int job = sCellJob.load();
    if ((job == kCellJobReady || plus_cellular_ready()) && connectedIP.empty()) {
      const char* modemIp = plus_cellular_ip();
      if (modemIp != nullptr && modemIp[0] != '\0') {
        connectedIP = modemIp;
      } else {
        const IPAddress ip = WiFi.localIP();
        if (ip[0] != 0) {
          char ipStr[16];
          snprintf(ipStr, sizeof(ipStr), "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
          connectedIP = ipStr;
        }
      }
    }
    if (!connectedIP.empty()) {
      // Work the Wi-Fi path does on a join that also applies here: the ack
      // frame reuses the connecting footer, and the loan-clock floor snaps to
      // real time. NTP itself is left to the clock's own task so the sheet is
      // never held by a DNS lookup (the station path blocks up to 10 s here).
      lastWifiStatus_ = static_cast<int>(WL_CONNECTED);
      ackAutoConnecting_ = false;
      autoConnecting = false;
      LOG_INF("WIFI", "4G link ready at %s", connectedIP.c_str());
      trustedtime::startSync();
      enterConnectedState();
      return;
    }
    if (job == kCellJobFailed) {
      recordFailure(wifi_attempt::FailureKind::General, "4G attach failed");
      state = WifiSelectionState::CONNECTION_FAILED;
      requestUpdate();
      return;
    }
    if (millis() - connectionStartTime > kCellularUiDeadlineMs) {
      recordFailure(wifi_attempt::FailureKind::Timeout, "4G attach deadline");
      state = WifiSelectionState::CONNECTION_FAILED;
      requestUpdate();
      return;
    }
    return;  // attach still in flight; the frame does not change
  }
#endif

  const wifi_attempt::Snapshot now = readAttemptSnapshot();
  lastWifiStatus_ = now.status;
  // The phase, not the status field, is what decides whether this attempt is worth
  // waiting for: `WiFi.status()` says WL_IDLE_STATUS for the whole stretch between
  // association and an address, and the value it holds when a join is refused is
  // frequently the *previous* attempt's verdict.
  const wifi_attempt::Phase phase = NetworkStartup::stationPhase(attemptStart_);

  if (phase == wifi_attempt::Phase::Ready) {
    handleLinkReady();
    return;
  }
  // The rejection clock measures how long the *current* rejection has stood, not
  // how long the attempt has run: a driver retry moves the phase off Rejected even
  // when the next exchange is rejected again.
  if (phase != wifi_attempt::Phase::Rejected) rejectionSinceMs_ = 0;

  if (beginRefused_) {
    // attemptConnection() found that the driver never took this join. Ending the
    // attempt now is the whole point: waiting for an event that cannot arrive
    // turns a transient refusal into a stall and then a generic error.
    beginRefused_ = false;
    LOG_ERR("WIFI", "join not issued; ending the attempt: network=%s status=%d reason=%u", net,
            now.status, static_cast<unsigned>(lastDisconnectReason()));
    recordFailure(wifi_attempt::FailureKind::Refused, "join not issued");
    endAttemptAndAdvance("join not issued");
    return;
  }

  if (phase == wifi_attempt::Phase::Rejected) {
    // Only a disconnect event belongs to the join that is running. The core
    // stores the last event's status, so after one rejected network every later
    // attempt reads that rejection and used to end itself here -- a healthy
    // association abandoned as 「错误:通用故障」.
    //
    // ★ And the first *auth-class* event is not a verdict either. Measured on the
    // real AP with the radio's heap fixed (same passphrase, and identical for
    // security variants 1/3/5/8): the first join ends in AUTH_FAIL (reason 202),
    // the driver/supplicant re-runs the exchange by itself, and the link is up
    // ~4.4 s later. Ending here is what left the sheet on 「连接失败」 while the
    // access point had already associated the device. Only a rejection that
    // persists kRejectionConfirmMs is reported; a wrong password reports at that
    // bound instead of instantly, which is the price of not lying about the other
    // case. Non-auth reasons (no AP, assoc failure) keep the old immediate exit,
    // so a stale candidate still rotates without a six-second stall.
    const uint8_t reason = lastDisconnectReason();
    const bool authClass = reason == 2 || reason == 202 || reason == 203;
    if (!authClass) {
      recordFailure(wifi_attempt::classifyFailure(now.status, reason, false), "join rejected");
      LOG_ERR("WIFI", "join rejected: network=%s status=%d reason=%u events=%u", net, now.status,
              static_cast<unsigned>(reason), static_cast<unsigned>(now.disconnectEvents));
      endAttemptAndAdvance("join rejected");
      return;
    }
    if (rejectionSinceMs_ == 0) {
      rejectionSinceMs_ = millis() == 0 ? 1 : millis();  // 0 is the "not rejected" sentinel
      LOG_INF("WIFI", "join rejected; waiting for the driver's retry: network=%s status=%d reason=%u events=%u", net,
              now.status, static_cast<unsigned>(reason), static_cast<unsigned>(now.disconnectEvents));
      requestUpdate();
      return;
    }
    if (!wifi_attempt::rejectionIsConclusive(millis() - rejectionSinceMs_)) return;
    recordFailure(wifi_attempt::classifyFailure(now.status, reason, false), "join rejected");
    LOG_ERR("WIFI", "join rejected: network=%s status=%d reason=%u events=%u", net, now.status,
            static_cast<unsigned>(reason), static_cast<unsigned>(now.disconnectEvents));
    endAttemptAndAdvance("join rejected");
    return;
  }

  // The access point is carrying us and only the lease is missing. That is progress
  // worth saying out loud, and it needs its own budget: `WL_CONNECTED` on these
  // targets means "has an address", so a screen that budgets the whole join for the
  // association ends a connection in the middle of DHCP.
  if (phase == wifi_attempt::Phase::Associated && !waitingForAddress_) {
    waitingForAddress_ = true;
    addressWaitStartMs_ = millis() == 0 ? 1 : millis();
    LOG_INF("WIFI", "associated, waiting for an address: network=%s at=%u ms", net,
            static_cast<unsigned>(millis() - connectionStartTime));
    requestUpdate();
  }

  // Check for timeout. The deadline reports, it does not tear anything down: the
  // previous version called dropAssociation() here and then re-planned a scan, which
  // cancelled the very join the screen was waiting for -- the core's own retry then
  // completed it, and the sheet stayed on 「连接失败」 for a device the access point
  // listed as connected.
  //
  // ★ Each phase is timed from its own origin. The address budget used to be counted
  // from begin(), so an AP whose first exchange is rejected (202) and who needs a
  // second one spent 7-10 s of the 10 s lease budget on association and was reported
  // as "no address" while it was associated and waiting.
  const unsigned long budgetMs = waitingForAddress_ ? kAddressBudgetMs : kAssociateBudgetMs;
  const unsigned long budgetStart = waitingForAddress_ ? addressWaitStartMs_ : connectionStartTime;
  if (static_cast<int32_t>(millis() - budgetStart) > static_cast<int32_t>(budgetMs)) {
    recordFailure(phase == wifi_attempt::Phase::DriverDown ? wifi_attempt::FailureKind::Refused
                                                           : wifi_attempt::FailureKind::Timeout,
                  waitingForAddress_ ? "no address after association" : "association deadline");
    LOG_ERR("WIFI", "attempt deadline: network=%s phase=%d status=%d reason=%u waited=%u ms (budget %lu)",
            net, static_cast<int>(phase), now.status, static_cast<unsigned>(lastDisconnectReason()),
            static_cast<unsigned>(millis() - budgetStart), budgetMs);
    endAttemptAndAdvance(waitingForAddress_ ? "no address after association" : "association deadline");
    return;
  }
}

void WifiSelectionActivity::loop() {
  // The join acknowledgement is in-place and short: the connecting sheet keeps
  // its geometry, only the badge and status lines change. No input is accepted
  // during the acknowledgement, so a stray tap cannot cancel a completed join.
  if (state == WifiSelectionState::CONNECTED) {
    if (millis() - connectedAtMs_ >= kConnectedAckMs) {
      leaveConnectedState(true);
    }
    return;
  }

  // The v5 sheet owns input on touch + the high-DPI frame. Everything below is
  // the legacy full-screen path (C3 and non-touch boards).
  if (UiHighDpiProfile::enabled && mappedInput.hasTouch() && isSheetState()) {
    sheetMode_ = true;
    handleSheetInput();
    return;
  }
  sheetMode_ = false;

  switch (state) {
    case WifiSelectionState::NETWORK_ERROR:
    case WifiSelectionState::SCANNING:
    case WifiSelectionState::AUTO_CONNECTING:
    case WifiSelectionState::CONNECTING:
    case WifiSelectionState::CONNECTION_FAILED: {
      const auto touch = routeTouch(mappedInput);
      if (touch.routed && app.invalidated()) requestUpdate();
      if (touch) return;
      break;
    }
    default:
      break;
  }
  if (state == WifiSelectionState::NETWORK_ERROR) {
    if (noticeLinkIfUp()) return;
    if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      closeRouting();
      onComplete(false);
    } else if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      startWifiScan();
    }
    return;
  }

  // Check scan progress
  if (state == WifiSelectionState::SCANNING) {
    if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      WiFi.scanDelete();
      onComplete(false);
      return;
    }
    if (autoConnecting && mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      autoConnecting = false;
      manualNetworkListRequested = true;
      requestUpdate();
    }
    processWifiScanResults();
    return;
  }

  // Check connection progress
  if (state == WifiSelectionState::CONNECTING || state == WifiSelectionState::AUTO_CONNECTING) {
    if (state == WifiSelectionState::AUTO_CONNECTING) {
      if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
        NetworkStartup::dropAssociation();
        onComplete(false);
        return;
      }
      if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
        showNetworkListFromAutoConnect();
        return;
      }
    }
    checkConnectionStatus();
    return;
  }

  // Reached once the hidden-network SSID has been entered (and was non-empty).
  if (state == WifiSelectionState::HIDDEN_SSID_ENTRY) {
    const auto savedCred = WIFI_STORE.findCredential(selectedSSID);
    if (savedCred && !savedCred->password.empty()) {
      // We already know this hidden network - connect with the saved password
      enteredPassword = savedCred->password;
      usedSavedPassword = true;
      LOG_DBG("WiFi", "Using saved password for hidden network %s", selectedSSID.c_str());
      attemptConnection();
    } else {
      // Prompt for the password (empty password connects to open hidden APs)
      promptPasswordEntry();
    }
    return;
  }

  if (state == WifiSelectionState::PASSWORD_ENTRY) {
    // Reach here once password entry finished in subactivity
    attemptConnection();
    return;
  }

  // Handle save prompt state
  if (state == WifiSelectionState::SAVE_PROMPT) {
    // Touch goes through the FreeInkApp: render() registered the dialog
    // button hit rects; route the snapshot and let onPromptEvent dispatch.
    const auto route = routeTouch(mappedInput);
    if (route.routed && app.invalidated()) requestUpdate();
    if (route) return;  // dispatched to onPromptEvent

    if (mappedInput.wasPressed(MappedInputManager::Button::Up) ||
        mappedInput.wasPressed(MappedInputManager::Button::Left)) {
      if (savePromptSelection > 0) {
        savePromptSelection--;
        requestUpdate();
      }
    } else if (mappedInput.wasPressed(MappedInputManager::Button::Down) ||
               mappedInput.wasPressed(MappedInputManager::Button::Right)) {
      if (savePromptSelection < 1) {
        savePromptSelection++;
        requestUpdate();
      }
    } else if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      if (savePromptSelection == 0) {
        // User chose "Yes" - save the password
        RenderLock lock(*this);
        WIFI_STORE.addCredential(selectedSSID, enteredPassword);
      }
      // Complete - parent will start web server
      onComplete(true);
    } else if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      // Skip saving, complete anyway
      onComplete(true);
    }
    return;
  }

  // Handle forget prompt state (connection failed with saved credentials)
  if (state == WifiSelectionState::FORGET_PROMPT) {
    // Touch goes through the FreeInkApp: render() registered the dialog
    // button hit rects; route the snapshot and let onPromptEvent dispatch.
    const auto route = routeTouch(mappedInput);
    if (route.routed && app.invalidated()) requestUpdate();
    if (route) return;  // dispatched to onPromptEvent

    if (mappedInput.wasPressed(MappedInputManager::Button::Up) ||
        mappedInput.wasPressed(MappedInputManager::Button::Left)) {
      if (forgetPromptSelection > 0) {
        forgetPromptSelection--;
        requestUpdate();
      }
    } else if (mappedInput.wasPressed(MappedInputManager::Button::Down) ||
               mappedInput.wasPressed(MappedInputManager::Button::Right)) {
      if (forgetPromptSelection < 1) {
        forgetPromptSelection++;
        requestUpdate();
      }
    } else if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      if (forgetPromptSelection == 1) {
        RenderLock lock(*this);
        // User chose "Forget network" - forget the network
        WIFI_STORE.removeCredential(selectedSSID);
        // Update the network list to reflect the change
        const auto network = find_if(networks.begin(), networks.end(),
                                     [this](const WifiNetworkInfo& net) { return net.ssid == selectedSSID; });
        if (network != networks.end()) {
          network->hasSavedPassword = false;
        }
      }
      // Go back to network list (whether Cancel or Forget network was selected)
      startWifiScan();
    } else if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      // Skip forgetting, go back to network list
      startWifiScan();
    }
    return;
  }

  // Handle connected state (should not normally be reached - connection
  // completes immediately)
  if (state == WifiSelectionState::CONNECTED) {
    // Safety fallback - immediately complete
    onComplete(true);
    return;
  }

  // Handle connection failed state
  if (state == WifiSelectionState::CONNECTION_FAILED) {
    if (mappedInput.wasPressed(MappedInputManager::Button::Back) ||
        mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      returnFromFailure();
      return;
    }
  }

  // Handle network list state
  if (state == WifiSelectionState::NETWORK_LIST) {
    if (manualNetworkListRequested) {
      if (!mappedInput.isPressed(MappedInputManager::Button::Confirm)) {
        manualNetworkListRequested = false;
      }
      return;
    }

    // Check for Back button to exit (cancel)
    if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
      onComplete(false);
      return;
    }

    // Check for Confirm button to select network or rescan
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      if (!networks.empty()) {
        selectNetwork(selectedNetworkIndex);
      } else {
        startWifiScan();
      }
      return;
    }

    if (mappedInput.wasPressed(MappedInputManager::Button::Right)) {
      startWifiScan();
      return;
    }

    const bool leftPressed = mappedInput.wasPressed(MappedInputManager::Button::Left);
    if (leftPressed) {
      const bool hasSavedPassword = !networks.empty() && networks[selectedNetworkIndex].hasSavedPassword;
      if (hasSavedPassword) {
        selectedSSID = networks[selectedNetworkIndex].ssid;
        state = WifiSelectionState::FORGET_PROMPT;
        forgetPromptSelection = 0;  // Default to "Cancel"
        requestUpdate();
        return;
      }
    }

    // Touch goes through the FreeInkApp: render() registered the row hit
    // rects; route the snapshot and let onRowEvent dispatch. Long-press on a
    // network row fires "forget" while the finger is down.
    const auto route = routeTouch(mappedInput, /*withLongPress=*/true);
    if (route.routed && app.invalidated()) requestUpdate();
    if (route) return;  // dispatched to onRowEvent

    if (!networks.empty()) {
      // Swipes scroll the viewport; the selection stays put and button
      // navigation pulls the view back to it.
      const auto swipe = mappedInput.wasSwipe();
      if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
        const int delta = swipe == MappedInputManager::SwipeDir::Up ? listNav.visibleRows : -listNav.visibleRows;
        if (listNav.scrollBy(delta, static_cast<int>(networks.size()))) requestUpdate();
        return;
      }
    }

    const auto moveSelection = [this](const int index) {
      selectedNetworkIndex = static_cast<size_t>(index);
      listNav.selected = index;
      listNav.follow(static_cast<int>(networks.size()));
      requestUpdate();
    };
    buttonNavigator.onNext(
        [this, &moveSelection] { moveSelection(ButtonNavigator::nextIndex(selectedNetworkIndex, networks.size())); });
    buttonNavigator.onPrevious([this, &moveSelection] {
      moveSelection(ButtonNavigator::previousIndex(selectedNetworkIndex, networks.size()));
    });
  }
}

std::string WifiSelectionActivity::getSignalStrengthIndicator(const int32_t rssi) {
  // Convert RSSI to signal bars representation
  if (rssi >= -50) {
    return "||||";  // Excellent
  }
  if (rssi >= -60) {
    return " |||";  // Good
  }
  if (rssi >= -70) {
    return "  ||";  // Fair
  }
  return "   |";  // Very weak
}

void WifiSelectionActivity::render(RenderLock&&) {
  // Don't render if we're in a keyboard-entry state - we're just transitioning
  // from the keyboard subactivity back to the main activity
  if (state == WifiSelectionState::PASSWORD_ENTRY || state == WifiSelectionState::HIDDEN_SSID_ENTRY) {
    return;
  }

  // v5 sheet: touch + the high-DPI frame draw the whole state machine as a
  // bottom panel over the captured previous page.
  sheetMode_ = UiHighDpiProfile::enabled && mappedInput.hasTouch() && isSheetState();
  if (sheetMode_) {
    renderSheet();
    return;
  }

  renderer.clearScreen();
  listCardFlags_ = 0;

  auto& theme = UITheme::getInstance();
  auto metrics = theme.getMetrics();
  Rect screen = theme.getScreenSafeArea(renderer, true, false);

  // Draw header (full-screen states only; the sheet draws its own header)
  {
    // STR_NETWORKS_FOUND is ~37 bytes once the Arabic translation is
    // substituted, so 32 truncated it (see ClockSyncActivity).
    char countStr[64];
    snprintf(countStr, sizeof(countStr), tr(STR_NETWORKS_FOUND), realNetworkCount);
    GUI.drawHeader(renderer, Rect{screen.x, screen.y + metrics.topPadding, screen.width, metrics.headerHeight},
                   tr(STR_WIFI_NETWORKS), UITheme::getInstance().hasMainTabs() ? nullptr : countStr);
    const int subHeight = subtitleHeight();
    const Rect subtitle{screen.x, screen.y + metrics.topPadding + metrics.headerHeight, screen.width, subHeight};
    if (subHeight > metrics.tabBarHeight) {
      // The same measured band is reserved by buildListScreen, keeping rows
      // and their hit regions clear of translated MAC/count text.
      GUI.drawSubHeader(renderer, subtitle, nullptr, nullptr);
      const int padding = UiHighDpiProfile::enabled ? UiHighDpiProfile::contentPadding : 20;
      const int width = std::max(1, subtitle.width - 2 * padding);
      fui::TextStyle text;
      text.font = fui::GfxRendererTarget::FONT_BODY;
      text.maxLines = 4;
      text.bold = true;
      const int macHeight = fui::measureWrappedText(uiTarget, cachedMacAddress.c_str(), text, width).height;
      uiTarget.text(fui::Rect{static_cast<int16_t>(subtitle.x + padding), static_cast<int16_t>(subtitle.y),
                              static_cast<int16_t>(width), static_cast<int16_t>(macHeight)},
                    cachedMacAddress.c_str(), text);
      text.bold = false;
      text.align = fui::TextAlign::Right;
      const int countY = subtitle.y + macHeight + std::max(6, metrics.verticalSpacing);
      uiTarget.text(fui::Rect{static_cast<int16_t>(subtitle.x + padding), static_cast<int16_t>(countY),
                              static_cast<int16_t>(width), static_cast<int16_t>(subtitle.y + subHeight - countY)},
                    countStr, text);
    } else {
      GUI.drawSubHeader(renderer, subtitle, cachedMacAddress.c_str(),
                        UITheme::getInstance().hasMainTabs() ? countStr : nullptr);
    }
  }

  switch (state) {
    case WifiSelectionState::NETWORK_ERROR: {
      renderUi();
      const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_RETRY), "", "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
      break;
    }
    case WifiSelectionState::AUTO_CONNECTING:
      renderConnecting(&screen, &metrics);
      break;
    case WifiSelectionState::SCANNING:
      renderConnecting(&screen, &metrics);  // Reuse connecting screen with different message
      break;
    case WifiSelectionState::NETWORK_LIST:
      renderNetworkList(&screen, &metrics);
      break;
    case WifiSelectionState::HIDDEN_SSID_ENTRY:
      // Transitioning to/from the SSID keyboard subactivity - nothing to draw
      break;
    case WifiSelectionState::CONNECTING:
      renderConnecting(&screen, &metrics);
      break;
    case WifiSelectionState::CONNECTED:
      // Same layout as "connecting", with the badge and the status lines
      // changed in place. This is what keeps the success frame a band update.
      renderConnecting(&screen, &metrics);
      break;
    case WifiSelectionState::SAVE_PROMPT:
    case WifiSelectionState::FORGET_PROMPT: {
      // The app's screen builder draws the option dialog panel itself.
      renderUi();
      const auto labels =
          mappedInput.mapLabels(state == WifiSelectionState::SAVE_PROMPT ? tr(STR_CANCEL) : tr(STR_BACK),
                                tr(STR_SELECT), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
      break;
    }
    case WifiSelectionState::CONNECTION_FAILED:
      renderConnectionFailed(&screen, &metrics);
      break;
  }

  renderer.displayBuffer();
}

void WifiSelectionActivity::listScreen(UiScreen& screen, void* user) {
  static_cast<WifiSelectionActivity*>(user)->buildListScreen(screen);
}

int WifiSelectionActivity::subtitleHeight() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  if (!UITheme::getInstance().hasMainTabs()) return metrics.tabBarHeight;
  char count[64];
  snprintf(count, sizeof(count), tr(STR_NETWORKS_FOUND), realNetworkCount);
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int padding = UiHighDpiProfile::enabled ? UiHighDpiProfile::contentPadding : 20;
  const int width = std::max(1, safe.width - 2 * padding);
  fui::TextStyle text;
  text.font = fui::GfxRendererTarget::FONT_BODY;
  text.maxLines = 4;
  const int countWidth = uiTarget.measureText(text.font, count, text).width;
  text.bold = true;
  if (uiTarget.measureText(text.font, cachedMacAddress.c_str(), text).width + countWidth + 10 <= width) {
    return metrics.tabBarHeight;
  }
  const int macHeight = fui::measureWrappedText(uiTarget, cachedMacAddress.c_str(), text, width).height;
  text.bold = false;
  const int countHeight = fui::measureWrappedText(uiTarget, count, text, width).height;
  return std::max(metrics.tabBarHeight + 1, macHeight + countHeight + std::max(6, metrics.verticalSpacing));
}

void WifiSelectionActivity::buildListScreen(UiScreen& screen) {
  listCardFlags_ = 0;
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  {
    // Content below the header + MAC sub-band, above the legend line.
    screen.setContentMarginFromScreen(
        fui::Insets{static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight + subtitleHeight() +
                                         metrics.verticalSpacing),
                    static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
                    static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height) +
                                         renderer.getLineHeight(SMALL_FONT_ID) + metrics.verticalSpacing * 2),
                    static_cast<int16_t>(safe.x)});
  }

  if (state == WifiSelectionState::SAVE_PROMPT || state == WifiSelectionState::FORGET_PROMPT) {
    buildPromptDialog(screen);
    return;
  }

  if (state == WifiSelectionState::NETWORK_ERROR) {
    if (mappedInput.hasTouch()) addTouchControls(screen, tr(STR_RETRY), ACTION_SCAN);
    // Same rule as the sheet: say the cause this screen knows. This layout used to
    // draw 「错误:通用故障」 unconditionally, so every non-touch target kept shipping
    // the undiagnosable string even after the sheet learned better.
    screen.centeredText(connectionError.empty() ? tr(STR_ERROR_GENERAL_FAILURE) : connectionError.c_str(),
                        screen.theme().bodyText);
    return;
  }

  if (mappedInput.hasTouch()) {
    switch (state) {
      case WifiSelectionState::SCANNING:
      case WifiSelectionState::AUTO_CONNECTING:
      case WifiSelectionState::CONNECTING: {
        addTouchControls(screen, autoConnecting ? tr(STR_SHOW_NETWORKS) : nullptr, ACTION_RETURN);
        const auto body = screen.contentRect();
        const Rect bounds{body.x, body.y, body.width, body.height};
        renderConnecting(&bounds, &metrics);
        return;
      }
      case WifiSelectionState::CONNECTION_FAILED: {
        addTouchControls(screen, tr(STR_RETRY), ACTION_SCAN);
        auto text = screen.theme().bodyText;
        text.maxLines = 3;
        fui::TextAreaProps heading;
        heading.text = tr(STR_CONNECTION_FAILED);
        heading.style = text;
        heading.showCaret = false;
        heading.style.maxLines = 2;
        screen.textArea(heading, screen.target().lineHeight(text.font) * 2);
        text.align = fui::TextAlign::Center;
        text.maxLines = std::max(1, std::min(3, screen.contentRect().height / screen.target().lineHeight(text.font)));
        screen.target().text(screen.contentRect(), connectionError.c_str(), text);
        return;
      }
      case WifiSelectionState::NETWORK_LIST:
        addTouchControls(screen, tr(STR_RETRY), ACTION_SCAN);
        break;
      default:
        break;
    }
  }

  if (networks.empty()) {
    screen.centeredText(tr(STR_NO_NETWORKS), screen.theme().bodyText);
    return;
  }

  // A join releases both row caches (releaseNetworkRowCache); every path back to
  // NETWORK_LIST rebuilds them on the loop task. If a transition ever missed that,
  // do not hand the list a null item array while `networks` still has entries.
  if (networkRowItems.size() != networks.size()) {
    screen.centeredText(tr(STR_NO_NETWORKS), screen.theme().bodyText);
    return;
  }

  // networkStatuses/networkRowItems are built once per processWifiScanResults()
  // call (see rebuildNetworkRowItems()) and reused here on every repaint.
  fui::ListProps props;
  props.items = networkRowItems.data();
  props.count = static_cast<uint16_t>(networkRowItems.size());
  props.action = ACTION_ROW;
  // Tap opens; long-press a saved network forgets it (physical buttons stay in loop()).
  props.inputMask = fui::InputTouch | fui::InputLongPress;
  props.valueInset = 8;  // air between the signal bars and the row edge
  // Long SSIDs grow their row to a second line; the trailing value is
  // just the short status glyphs, so skip the balanced 60%-band wrap cap.
  props.labelText = screen.theme().bodyText;
  props.labelText.maxLines = 2;
  props.balanceWrappedLabelWithValue = false;
  listNav.selected = static_cast<int>(selectedNetworkIndex);
  props.partialTrailingRow = true;
  const bool cpyCard = UITheme::getInstance().usesCpyLayout();
  if (cpyCard) CpyListCard::applyProps(props);
  screen.syncListViewport(listNav, props, static_cast<int>(networks.size()));
  if (cpyCard) {
    const auto frame = CpyListCard::measure(screen, props, listNav.top);
    listCardBand_ = frame.band;
    listCardHeight_ = frame.height;
    listCardFlags_ = frame.flags;
  }
  screen.list(props);
}

void WifiSelectionActivity::addTouchControls(UiScreen& screen, const char* label, const fui::ActionId action) {
  const auto& theme = screen.theme();
  const int gap = std::max(6, UiHighDpiProfile::enabled ? UiHighDpiProfile::controlGap : theme.spaceLg);
  const int height =
      UiHighDpiProfile::enabled ? UiHighDpiProfile::buttonHeight : std::max(theme.rowHeight, theme.minTouchSize);
  const fui::Rect band = screen.takeBottom(height, gap);
  const int width = label ? (band.width - gap) / 2 : band.width;
  fui::ButtonProps cancel;
  cancel.label = state == WifiSelectionState::NETWORK_ERROR ? tr(STR_BACK) : tr(STR_CANCEL);
  cancel.action = ACTION_CANCEL;
  cancel.inputMask = fui::InputTouch;
  cancel.minTouchSize = static_cast<int16_t>(height);
  cancel.text = theme.bodyText;
  fui::button(screen.frame(), fui::Rect{band.x, band.y, static_cast<int16_t>(width), band.height}, cancel);
  if (label) {
    fui::ButtonProps confirm = cancel;
    confirm.label = label;
    confirm.action = action;
    fui::button(screen.frame(),
                fui::Rect{static_cast<int16_t>(band.x + width + gap), band.y, static_cast<int16_t>(width), band.height},
                confirm);
  }
}

void WifiSelectionActivity::buildPromptDialog(UiScreen& screen) {
  const bool isForget = state == WifiSelectionState::FORGET_PROMPT;

  // Owned for the duration of the draw; the dialog wraps long SSIDs itself.
  const std::string ssidInfo = std::string(tr(STR_NETWORK_PREFIX)) + selectedSSID;

  const int selection = isForget ? forgetPromptSelection : savePromptSelection;
  fui::DialogOption options[2];
  options[0].label = isForget ? tr(STR_CANCEL) : tr(STR_YES);
  options[1].label = isForget ? tr(STR_FORGET_NETWORK) : tr(STR_NO);
  for (int i = 0; i < 2; i++) {
    options[i].action = ACTION_PROMPT;
    options[i].value = static_cast<int16_t>(i);
    options[i].state = selection == i ? fui::StateFocused : fui::StateNormal;
  }

  fui::OptionDialogProps props;
  props.title = isForget ? tr(STR_FORGET_NETWORK) : tr(STR_CONNECTED);
  props.headline = ssidInfo.c_str();
  props.message = isForget ? tr(STR_FORGET_AND_REMOVE) : tr(STR_SAVE_PASSWORD);
  props.options = options;
  props.optionCount = 2;
  // Stacked full-width options (matching OptionPopup): side-by-side halves
  // truncate the long "Forget network" label.
  props.verticalOptions = true;
  props.titleText = screen.theme().smallText;
  props.titleText.bold = true;
  // TextStyle defaults to maxLines=1 (ellipsis truncation); let the SSID
  // headline and the question wrap. optionDialogHeight measures with the same
  // styles, so the dialog grows to fit the wrapped lines.
  props.headlineText = screen.theme().bodyText;
  props.headlineText.maxLines = 2;
  props.messageText = screen.theme().smallText;
  props.messageText.maxLines = 3;
  props.buttonText = screen.theme().smallText;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  // defaultPopupStyles() (fui::optionDialog's fallback when styles is left
  // unset) has no border; opt one in explicitly using the theme's popup frame
  // metrics, matching OptionPopup::render().
  const auto& metrics = UITheme::getInstance().getMetrics();
  props.styles = fui::defaultPopupStyles();
  props.styles.normal.border = fui::Paint::solid(fui::Color::Black);
  props.styles.normal.borderWidth = static_cast<uint8_t>(metrics.popupFrameThickness);
  props.styles.normal.radius = static_cast<uint8_t>(metrics.popupCornerRadius);
  props.styles.selected = props.styles.normal;
  props.styles.focused = props.styles.normal;
  props.styles.active = props.styles.normal;
  props.styles.disabled = props.styles.normal;

  // Editorial v2 dialog rows: paper outline rows, focused row gets the
  // selected-row dither wash (kept in ink text), 9 CSS px = 16 px corners.
  props.buttonStyles = fui::defaultButtonStyles();
  const uint8_t rowRadius = static_cast<uint8_t>(metrics.optionPopupSelectionRadius);
  props.buttonStyles.normal.background = fui::Paint::solid(fui::Color::White);
  props.buttonStyles.normal.foreground = fui::Paint::solid(fui::Color::Black);
  props.buttonStyles.normal.border = fui::Paint::solid(fui::Color::Black);
  props.buttonStyles.normal.borderWidth = 2;
  props.buttonStyles.normal.radius = rowRadius;
  props.buttonStyles.focused = props.buttonStyles.normal;
  props.buttonStyles.focused.background = fui::Paint::dither(fui::Color::LightGray);
  props.buttonStyles.selected = props.buttonStyles.focused;
  props.buttonStyles.active = props.buttonStyles.focused;
  props.buttonStyles.disabled = props.buttonStyles.normal;
  props.buttonStyles.disabled.foreground = fui::Paint::dither(fui::Color::LightGray);

  const fui::Rect body = screen.body();
  int16_t width = static_cast<int16_t>(renderer.getScreenWidth() * 3 / 4);
  if (width > body.width) width = body.width;
  const int16_t height = fui::optionDialogHeight(screen.target(), props, width);
  const fui::Rect dialog = fui::centeredRect(body, fui::Size{width, height});
  if (UITheme::getInstance().usesCpyLayout()) {
    constexpr int kShadowOffset = 7;
    screen.target().fill(
        fui::Rect{static_cast<int16_t>(dialog.x + kShadowOffset), static_cast<int16_t>(dialog.y + kShadowOffset),
                  dialog.width, dialog.height},
        fui::Paint::solid(fui::Color::Black), props.styles.normal.radius);
  }
  fui::optionDialog(screen.frame(), dialog, props);
}

bool WifiSelectionActivity::isSheetState() const {
  switch (state) {
    case WifiSelectionState::NETWORK_LIST:
    case WifiSelectionState::SCANNING:
    case WifiSelectionState::AUTO_CONNECTING:
    case WifiSelectionState::CONNECTING:
    case WifiSelectionState::CONNECTED:
    case WifiSelectionState::CONNECTION_FAILED:
    case WifiSelectionState::NETWORK_ERROR:
      return true;
    default:
      return false;
  }
}

void WifiSelectionActivity::captureBackdrop() {
  backdrop_.reset();
  backdropBytes_ = 0;
  backdropValid_ = false;
  if (!UiHighDpiProfile::enabled || !mappedInput.hasTouch() || !renderer.hasFrameBuffer()) return;
  const size_t bytes = renderer.getBufferSize();
  if (bytes == 0) return;
  backdrop_ = memory::makePsramByteBufferUninitializedNoThrow(bytes);
  if (!backdrop_) return;
  backdropBytes_ = renderer.readFramebufferRegion(0, 0, renderer.getScreenWidth(), renderer.getScreenHeight(),
                                                  backdrop_.get(), bytes);
  backdropValid_ = backdropBytes_ > 0;
}

WifiSelectionActivity::SheetGeom WifiSelectionActivity::sheetGeom() const {
  SheetGeom g;
  if (!isSheetState()) return g;

  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();

  int sheetHeight = 0;
  switch (state) {
    case WifiSelectionState::NETWORK_LIST: {
      // grabber + header + legend + one 88 px row per entry + footer. The height
      // follows the list, so a four-entry list no longer reserves a fifth row.
      const int rows = std::clamp<int>(static_cast<int>(networks.size()), 1, kSheetMaxRows);
      sheetHeight = kSheetGrabberBand + kSheetHeaderH + kSheetLegendH + rows * kSheetRowH + kSheetFooterH;
      break;
    }
    case WifiSelectionState::CONNECTION_FAILED:
    case WifiSelectionState::NETWORK_ERROR:
      sheetHeight = 340;
      break;
    default:
      sheetHeight = 320;
      break;
  }
  // Always leave real context above the panel.
  sheetHeight = std::min(sheetHeight, height - std::max(96, height / 5));
  sheetHeight = std::max(sheetHeight, 240);

  g.sheet = Rect{0, static_cast<int16_t>(height - sheetHeight), static_cast<int16_t>(width),
                 static_cast<int16_t>(sheetHeight)};
  g.rowHeight = kSheetRowH;
  g.header = Rect{kSheetSidePad, static_cast<int16_t>(g.sheet.y + kSheetGrabberBand),
                  static_cast<int16_t>(width - 2 * kSheetSidePad), kSheetHeaderH};
  g.legend = Rect{kSheetSidePad, static_cast<int16_t>(g.header.y + kSheetHeaderH),
                  static_cast<int16_t>(width - 2 * kSheetSidePad), kSheetLegendH};
  g.footer = Rect{0, static_cast<int16_t>(g.sheet.y + g.sheet.height - kSheetFooterH), static_cast<int16_t>(width),
                  kSheetFooterH};
  g.rows = Rect{0, (g.legend.y + g.legend.height), static_cast<int16_t>(width),
                static_cast<int16_t>(std::max(0, g.footer.y - (g.legend.y + g.legend.height)))};
  // Never claim more rows than the list has: the scroll math and the paint loop
  // both read this, and an over-claim is what drew an empty slot.
  const int rowCapacity = std::max(1, g.rows.height / kSheetRowH);
  const int rowCount = std::max(1, static_cast<int>(networks.size()));
  g.visibleRows = static_cast<int16_t>(std::min(rowCapacity, rowCount));

  const int innerLeft = kSheetSidePad;
  const int innerWidth = width - 2 * kSheetSidePad;
  constexpr int kBtnGap = 12;
  const int btnH = kSheetButtonH;
  const int top = g.footer.y + (kSheetFooterH - btnH) / 2;

  switch (state) {
    case WifiSelectionState::NETWORK_LIST: {
      // Refresh / hidden network / cancel: outline capsules inset from the
      // sheet edges, with the long middle label getting half the width.
      const int avail = innerWidth - 2 * kBtnGap;
      const int w1 = avail * 25 / 100;
      const int w2 = avail * 50 / 100;
      const int w3 = avail - w1 - w2;
      g.btn1 = Rect{static_cast<int16_t>(innerLeft), static_cast<int16_t>(top), static_cast<int16_t>(w1), btnH};
      g.btn2 = Rect{static_cast<int16_t>(innerLeft + w1 + kBtnGap), static_cast<int16_t>(top),
                    static_cast<int16_t>(w2), btnH};
      g.btn3 = Rect{static_cast<int16_t>(innerLeft + w1 + w2 + 2 * kBtnGap), static_cast<int16_t>(top),
                    static_cast<int16_t>(w3), btnH};
      break;
    }
    case WifiSelectionState::CONNECTION_FAILED: {
#if defined(CROSSPOINT_PLUS_PORT)
      // 4G has no network list to fall back to, so the failure sheet keeps the
      // NETWORK_ERROR pair (Retry / Cancel) instead of offering a dead button.
      if (cellularNetworkActive()) {
        const int half = (innerWidth - kBtnGap) / 2;
        g.btn1 = Rect{static_cast<int16_t>(innerLeft), static_cast<int16_t>(top), static_cast<int16_t>(half), btnH};
        g.btn3 = Rect{static_cast<int16_t>(innerLeft + half + kBtnGap), static_cast<int16_t>(top),
                      static_cast<int16_t>(half), btnH};
        break;
      }
#endif
      const int avail = innerWidth - 2 * kBtnGap;
      const int w1 = avail * 25 / 100;
      const int w2 = avail * 50 / 100;
      const int w3 = avail - w1 - w2;
      g.btn1 = Rect{static_cast<int16_t>(innerLeft), static_cast<int16_t>(top), static_cast<int16_t>(w1), btnH};
      g.btn2 = Rect{static_cast<int16_t>(innerLeft + w1 + kBtnGap), static_cast<int16_t>(top),
                    static_cast<int16_t>(w2), btnH};
      g.btn3 = Rect{static_cast<int16_t>(innerLeft + w1 + w2 + 2 * kBtnGap), static_cast<int16_t>(top),
                    static_cast<int16_t>(w3), btnH};
      break;
    }
    case WifiSelectionState::NETWORK_ERROR: {
      const int half = (innerWidth - kBtnGap) / 2;
      g.btn1 = Rect{static_cast<int16_t>(innerLeft), static_cast<int16_t>(top), static_cast<int16_t>(half), btnH};
      g.btn3 = Rect{static_cast<int16_t>(innerLeft + half + kBtnGap), static_cast<int16_t>(top),
                    static_cast<int16_t>(half), btnH};
      break;
    }
    case WifiSelectionState::SCANNING:
    case WifiSelectionState::AUTO_CONNECTING:
    case WifiSelectionState::CONNECTING:
    case WifiSelectionState::CONNECTED: {
      // The acknowledgement keeps the connecting frame's footer, so the band
      // diff does not include the bottom of the sheet.
      const bool autoLike = state == WifiSelectionState::CONNECTED ? ackAutoConnecting_ : autoConnecting;
      if (autoLike) {
        const int half = (innerWidth - kBtnGap) / 2;
        g.btn1 = Rect{kSheetSidePad, static_cast<int16_t>(top), static_cast<int16_t>(half), btnH};
        g.btn2 = Rect{static_cast<int16_t>(kSheetSidePad + half + kBtnGap), static_cast<int16_t>(top),
                      static_cast<int16_t>(half), btnH};
      } else {
        g.btn1 = Rect{kSheetSidePad, static_cast<int16_t>(top), static_cast<int16_t>(innerWidth), btnH};
      }
      break;
    }
    default:
      break;
  }
  return g;
}

void WifiSelectionActivity::enterConnectedState() {
  state = WifiSelectionState::CONNECTED;
  connectedAtMs_ = millis();
  requestUpdate();
}

void WifiSelectionActivity::leaveConnectedState(const bool connected) {
  if (state != WifiSelectionState::CONNECTED) return;
  onComplete(connected);
}

void WifiSelectionActivity::cancelSheet() {
#if defined(CROSSPOINT_PLUS_PORT)
  // 4G: WiFi.disconnect() would stop the modem, and that call blocks on the
  // bring-up mutex for the rest of the attach (up to ~45 s) when a worker is
  // still inside plus_cellular_start(). Detach from the verdict and leave the
  // link alone: 4G is the configured transport and the boot path starts it too.
  if (cellularNetworkActive()) {
    abandonCellularBringUp();
    onComplete(false);
    return;
  }
#endif
  if (state == WifiSelectionState::SCANNING) WiFi.scanDelete();
  if (state == WifiSelectionState::CONNECTING || state == WifiSelectionState::AUTO_CONNECTING) {
    NetworkStartup::dropAssociation();
  }
  onComplete(false);
}

void WifiSelectionActivity::renderSheetProgressLike(const SheetGeom& g, const bool acknowledged) const {
  const int radarSize = 84;
  if (acknowledged) {
    drawSheetCheckBadge(renderer, g.sheet.x + kSheetSidePad + radarSize / 2,
                        g.sheet.y + kSheetGrabberBand + 8 + radarSize / 2, radarSize / 2 - 10);
  } else {
    drawSheetRadar(renderer, g.sheet.x + kSheetSidePad, g.sheet.y + kSheetGrabberBand + 8, radarSize);
  }

  const char* title = tr(STR_CONNECTED);
  if (!acknowledged) {
    if (state == WifiSelectionState::SCANNING) {
      title = autoConnecting ? tr(STR_FINDING_SAVED_WIFI) : tr(STR_SCANNING);
    } else {
      title = autoConnecting ? tr(STR_CONNECTING_SAVED_WIFI) : tr(STR_CONNECTING);
    }
  }
  const int textX = g.sheet.x + kSheetSidePad + radarSize + 20;
  const int textW = (g.sheet.x + g.sheet.width) - kSheetSidePad - textX;
  const std::string shownTitle = renderer.truncatedText(UI_12_FONT_ID, title, textW);
  renderer.drawText(UI_12_FONT_ID, textX, g.sheet.y + kSheetGrabberBand + 18, shownTitle.c_str(), true,
                    EpdFontFamily::BOLD);

  if (acknowledged || state != WifiSelectionState::SCANNING) {
    std::string detail;
    if (acknowledged) {
      detail = selectedSSID;
      if (!connectedIP.empty()) detail += std::string("  ") + connectedIP;
    } else {
      detail = std::string(tr(STR_TO_PREFIX)) + selectedSSID;
    }
    const std::string shownDetail = renderer.truncatedText(SMALL_FONT_ID, detail.c_str(), textW);
    renderer.drawText(SMALL_FONT_ID, textX,
                      g.sheet.y + kSheetGrabberBand + 18 + renderer.getLineHeight(UI_12_FONT_ID) + 6,
                      shownDetail.c_str());
  }

  // Same decorative duck-wave bar in both frames: a wait has no true percentage,
  // and the acknowledgement must not change this region (that would widen the
  // band and re-drive more pixels for no information).
  constexpr int kWaitBarH = 40;
  const int barW = std::min(static_cast<int>(g.sheet.width) - 2 * kSheetSidePad, 480);
  const int laneY = g.sheet.y + kSheetGrabberBand + 8 + radarSize + 10;
  GUI.drawProgressBar(renderer,
                      Rect{static_cast<int16_t>(g.sheet.x + (g.sheet.width - barW) / 2),
                           static_cast<int16_t>(laneY), static_cast<int16_t>(barW), kWaitBarH},
                      55, 100, false);

  const bool autoLike = acknowledged ? ackAutoConnecting_ : autoConnecting;
  if (autoLike) {
    drawSheetButton(renderer, g.btn1, tr(STR_SHOW_NETWORKS), false);
    drawSheetButton(renderer, g.btn2, tr(STR_CANCEL), false);
  } else {
    drawSheetButton(renderer, g.btn1, tr(STR_CANCEL), false);
  }
}

void WifiSelectionActivity::renderSheet() {
  const SheetGeom g = sheetGeom();
  if (!g.valid()) {
    renderer.clearScreen();
    renderer.displayBuffer();
    return;
  }

  // Context above the panel: the real page captured in onEnter(), untouched
  // (the design rejects a dither scrim: it dirties the page and leaves a band
  // of residue when the sheet closes).
  if (backdropValid_) {
    renderer.writeFramebufferRegion(0, 0, renderer.getScreenWidth(), renderer.getScreenHeight(), backdrop_.get());
  } else {
    renderer.clearScreen();
  }
  // Same sheet chrome as the reader panels and the purchase drawer: white body,
  // only the free (top) corners rounded, one 2 px rule along that free edge and
  // a grabber. The old side borders made this panel read as a floating card.
  renderer.fillRoundedRect(g.sheet.x, g.sheet.y, g.sheet.width, g.sheet.height, kSheetRadius, true, true, false,
                           false, Color::White);
  renderer.fillRect(g.sheet.x, g.sheet.y, g.sheet.width, 2, true);
  renderer.fillRoundedRect(g.sheet.x + g.sheet.width / 2 - kSheetGrabberW / 2, g.sheet.y + kSheetGrabberTop,
                           kSheetGrabberW, kSheetGrabberH, kSheetGrabberH / 2, Color::LightGray);

  switch (state) {
    case WifiSelectionState::NETWORK_LIST: {
      const int titleY = g.header.y + (kSheetHeaderH - renderer.getLineHeight(UI_12_FONT_ID)) / 2;
      renderer.drawText(UI_12_FONT_ID, g.header.x, titleY, tr(STR_WIFI_NETWORKS), true, EpdFontFamily::BOLD);
      char count[64];
      snprintf(count, sizeof(count), tr(STR_NETWORKS_FOUND), realNetworkCount);
      const std::string shownCount = renderer.truncatedText(SMALL_FONT_ID, count, g.header.width / 2);
      renderer.drawText(SMALL_FONT_ID,
                        (g.header.x + g.header.width) - renderer.getTextWidth(SMALL_FONT_ID, shownCount.c_str()),
                        g.header.y + (kSheetHeaderH - renderer.getLineHeight(SMALL_FONT_ID)) / 2, shownCount.c_str());
      renderer.drawLine(g.header.x, (g.header.y + g.header.height) - 1, (g.header.x + g.header.width), (g.header.y + g.header.height) - 1, 1, true);
      renderer.drawText(SMALL_FONT_ID, g.legend.x,
                        g.legend.y + (kSheetLegendH - renderer.getLineHeight(SMALL_FONT_ID)) / 2,
                        tr(STR_NETWORK_LEGEND));

      const int countRows = static_cast<int>(networks.size());
      int top = std::clamp(listNav.top, 0, std::max(0, countRows - g.visibleRows));
      if (static_cast<int>(selectedNetworkIndex) < top) top = static_cast<int>(selectedNetworkIndex);
      const int rowX = kSheetSidePad;
      const int rowW = g.sheet.width - 2 * kSheetSidePad;
      constexpr int kPad = 16;
      for (int i = 0; i < g.visibleRows; ++i) {
        const int index = top + i;
        if (index >= countRows) break;
        const int rowY = g.rows.y + i * kSheetRowH;
        renderer.drawLine(rowX + kPad, rowY + kSheetRowH - 1, rowX + rowW - kPad, rowY + kSheetRowH - 1, 1, true);
        if (index == static_cast<int>(selectedNetworkIndex)) {
          const int selY = rowY + 4;
          const int selH = kSheetRowH - 8;
          constexpr int kSelRadius = 16;
          {
            const GfxRenderer::RoundedClipScope clip(renderer, rowX, selY, rowW, selH, kSelRadius);
            renderer.fillRectDither(rowX, selY, rowW, selH, Color::LightGray);
            renderer.fillRect(rowX, selY + 2, 7, std::max(0, selH - 4), true);
          }
          renderer.drawRoundedRect(rowX, selY, rowW, selH, 2, kSelRadius, true);
        }

        const WifiNetworkInfo& network = networks[index];
        if (network.isHiddenPlaceholder) {
          const int plusY = rowY + (kSheetRowH - renderer.getLineHeight(UI_12_FONT_ID)) / 2;
          renderer.drawText(UI_12_FONT_ID, rowX + kPad, plusY, "+", true, EpdFontFamily::BOLD);
          renderer.drawText(UI_12_FONT_ID, rowX + kPad + 48, plusY, tr(STR_ADD_HIDDEN_NETWORK), true,
                            EpdFontFamily::BOLD);
          continue;
        }

        const int signalY = rowY + (kSheetRowH - 26) / 2;
        drawSheetSignalBars(renderer, rowX + kPad, signalY, signalBarsForRssi(network.rssi));

        // Right cluster: save tag, lock, chevron. Everything stays inside the
        // row's side padding; text keeps clear of it.
        int right = rowX + rowW - kPad;
        constexpr int kChevronW = 14;
        drawSheetChevron(renderer, right - kChevronW, rowY + (kSheetRowH - 26) / 2);
        right -= kChevronW + 14;
        if (network.isEncrypted) {
          drawSheetLock(renderer, right - 19, rowY + (kSheetRowH - 26) / 2);
          right -= 19 + 12;
        }
        if (network.hasSavedPassword) {
          char tag[4] = "+";
          const int tagW = renderer.getTextWidth(SMALL_FONT_ID, tag) + 18;
          const int tagH = 30;
          const int tagY = rowY + (kSheetRowH - tagH) / 2;
          renderer.drawRoundedRect(right - tagW, tagY, tagW, tagH, 1, tagH / 2, true);
          renderer.drawText(SMALL_FONT_ID, right - tagW + (tagW - renderer.getTextWidth(SMALL_FONT_ID, tag)) / 2,
                            tagY + (tagH - renderer.getLineHeight(SMALL_FONT_ID)) / 2, tag);
          right -= tagW + 12;
        }

        const int textX = rowX + kPad + 48;
        const int maxTextW = std::max(1, right - textX);
        const std::string ssid = renderer.truncatedText(UI_12_FONT_ID, network.ssid.c_str(), maxTextW);
        renderer.drawText(UI_12_FONT_ID, textX, rowY + (kSheetRowH - renderer.getLineHeight(UI_12_FONT_ID)) / 2,
                          ssid.c_str(), true, EpdFontFamily::BOLD);
      }

      // Footer actions are the same outline capsules as every other sheet.
      drawSheetButton(renderer, g.btn1, tr(STR_RETRY), false);
      drawSheetButton(renderer, g.btn2, tr(STR_ADD_HIDDEN_NETWORK), false);
      drawSheetButton(renderer, g.btn3, tr(STR_CANCEL), false);
      break;
    }
    case WifiSelectionState::SCANNING:
    case WifiSelectionState::AUTO_CONNECTING:
    case WifiSelectionState::CONNECTING:
      renderSheetProgressLike(g, /*acknowledged=*/false);
      break;
    case WifiSelectionState::CONNECTED:
      renderSheetProgressLike(g, /*acknowledged=*/true);
      break;
    case WifiSelectionState::CONNECTION_FAILED:
    case WifiSelectionState::NETWORK_ERROR: {
      constexpr int kErr = 44;
      const int errX = g.sheet.x + kSheetSidePad;
      const int errY = g.sheet.y + kSheetGrabberBand + 8;
      renderer.drawRoundedRect(errX, errY, kErr, kErr, 2, kErr / 2, true);
      const char bang[] = "!";
      renderer.drawText(UI_12_FONT_ID, errX + (kErr - renderer.getTextWidth(UI_12_FONT_ID, bang)) / 2,
                        errY + (kErr - renderer.getLineHeight(UI_12_FONT_ID)) / 2, bang, true, EpdFontFamily::BOLD);
      const int textX = errX + kErr + 16;
      renderer.drawText(UI_12_FONT_ID, textX, errY + 2, tr(STR_CONNECTION_FAILED), true, EpdFontFamily::BOLD);
      const int subW = (g.sheet.x + g.sheet.width) - kSheetSidePad - textX;
      const std::string sub = renderer.truncatedText(SMALL_FONT_ID, selectedSSID.c_str(), subW);
      renderer.drawText(SMALL_FONT_ID, textX, errY + 2 + renderer.getLineHeight(UI_12_FONT_ID) + 4, sub.c_str());

      const int reasonY = errY + kErr + 14;
      // NETWORK_ERROR keeps the classified cause when one was recorded (memory
      // refusal, driver refusal); the generic string is only the last resort.
      const char* failureLine = connectionError.empty() ? tr(STR_ERROR_GENERAL_FAILURE) : connectionError.c_str();
      renderer.drawText(SMALL_FONT_ID, g.sheet.x + kSheetSidePad, reasonY, failureLine);
      {
        // What the driver said, not what the screen guessed. Every report of this
        // frame was undiagnosable before because the only line here was "status 6";
        // the cause word plus NetworkStartup's own triple separates "the AP rejected
        // us (reason 15)" from "the driver refused to scan" from "no address after
        // association", which are four different user experiences.
        const char* detail = NetworkStartup::lastFailureDetail();
        char raw[96];
        if (failureCause_.empty()) {
          snprintf(raw, sizeof(raw), "%s", detail);
        } else {
          snprintf(raw, sizeof(raw), "%s / %s", failureCause_.c_str(), detail);
        }
        const int detailY = reasonY + renderer.getLineHeight(SMALL_FONT_ID) + 6;
        const int detailWidth = (g.sheet.x + g.sheet.width) - 2 * kSheetSidePad;
        const std::string shown = renderer.truncatedText(SMALL_FONT_ID, raw, detailWidth);
        renderer.drawText(SMALL_FONT_ID, g.sheet.x + kSheetSidePad, detailY, shown.c_str());
      }

      bool twoButtons = state == WifiSelectionState::NETWORK_ERROR;
#if defined(CROSSPOINT_PLUS_PORT)
      // 4G failures keep the same pair (see sheetGeom): no network list exists.
      if (cellularNetworkActive()) twoButtons = true;
#endif
      if (twoButtons) {
        drawSheetButton(renderer, g.btn1, tr(STR_RETRY), true);
        drawSheetButton(renderer, g.btn3, tr(STR_CANCEL), false);
      } else {
        drawSheetButton(renderer, g.btn1, tr(STR_RETRY), true);
        drawSheetButton(renderer, g.btn2, tr(STR_WIFI_NETWORKS), false);
        drawSheetButton(renderer, g.btn3, tr(STR_CANCEL), false);
      }
      break;
    }
    default:
      break;
  }

  renderer.displayBuffer();
}

void WifiSelectionActivity::handleSheetInput() {
  const SheetGeom g = sheetGeom();
  if (!g.valid()) return;
  listNav.visibleRows = g.visibleRows;

  int tapX = 0;
  int tapY = 0;
  const bool hasTap = mappedInput.wasScreenTapped(tapX, tapY);
  const auto tapped = [&](const Rect& rect) {
    return hasTap && rect.width > 0 && rect.height > 0 && tapX >= rect.x && tapX < rect.x + rect.width &&
           tapY >= rect.y && tapY < rect.y + rect.height;
  };

  switch (state) {
    case WifiSelectionState::NETWORK_LIST: {
      if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
        cancelSheet();
        return;
      }
      if (mappedInput.wasPressed(MappedInputManager::Button::Right)) {
        startWifiScan();
        return;
      }
      if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
        if (!networks.empty()) {
          selectNetwork(selectedNetworkIndex);
        } else {
          startWifiScan();
        }
        return;
      }
      if (mappedInput.wasPressed(MappedInputManager::Button::Left)) {
        if (!networks.empty() && networks[selectedNetworkIndex].hasSavedPassword) {
          selectedSSID = networks[selectedNetworkIndex].ssid;
          state = WifiSelectionState::FORGET_PROMPT;
          forgetPromptSelection = 0;
          requestUpdate();
          return;
        }
      }

      const int countRows = static_cast<int>(networks.size());
      int top = std::clamp(listNav.top, 0, std::max(0, countRows - g.visibleRows));

      // Long-press a saved row to forget it, matching the full-screen list.
      int lx = 0;
      int ly = 0;
      if (mappedInput.wasScreenLongPress(lx, ly) && ly >= g.rows.y) {
        const int row = (ly - g.rows.y) / kSheetRowH;
        const int index = top + row;
        if (row >= 0 && row < g.visibleRows && index < countRows && networks[index].hasSavedPassword) {
          selectedNetworkIndex = static_cast<size_t>(index);
          selectedSSID = networks[index].ssid;
          state = WifiSelectionState::FORGET_PROMPT;
          forgetPromptSelection = 0;
          requestUpdate();
        }
        return;
      }

      int row = 0;
      const auto touch = mappedInput.rowTouch(row, g.rows.y, kSheetRowH, g.visibleRows, 0, g.sheet.width, kSheetRowH);
      if (touch != MappedInputManager::RowTouch::None) {
        const int index = top + row;
        if (index >= 0 && index < countRows) {
          selectedNetworkIndex = static_cast<size_t>(index);
          listNav.selected = index;
          if (touch == MappedInputManager::RowTouch::Tap) {
            selectNetwork(index);
            return;
          }
          requestUpdate();
          return;
        }
      }

      if (tapped(g.btn1)) {
        startWifiScan();
        return;
      }
      if (tapped(g.btn2)) {
        promptHiddenSsid();
        return;
      }
      if (tapped(g.btn3)) {
        cancelSheet();
        return;
      }

      const auto swipe = mappedInput.wasSwipe();
      if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
        const int delta = swipe == MappedInputManager::SwipeDir::Up ? g.visibleRows : -g.visibleRows;
        if (listNav.scrollBy(delta, countRows)) requestUpdate();
        return;
      }

      const auto moveSelection = [this, countRows](const int index) {
        selectedNetworkIndex = static_cast<size_t>(index);
        listNav.selected = index;
        listNav.follow(countRows);
        requestUpdate();
      };
      buttonNavigator.onNext(
          [this, &moveSelection] { moveSelection(ButtonNavigator::nextIndex(selectedNetworkIndex, networks.size())); });
      buttonNavigator.onPrevious([this, &moveSelection] {
        moveSelection(ButtonNavigator::previousIndex(selectedNetworkIndex, networks.size()));
      });
      return;
    }
    case WifiSelectionState::SCANNING:
    case WifiSelectionState::AUTO_CONNECTING:
    case WifiSelectionState::CONNECTING: {
      if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
        cancelSheet();
        return;
      }
      if (state == WifiSelectionState::AUTO_CONNECTING &&
          mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
        showNetworkListFromAutoConnect();
        return;
      }
      if (autoConnecting) {
        if (tapped(g.btn1)) {
          showNetworkListFromAutoConnect();
          return;
        }
        if (tapped(g.btn2)) {
          cancelSheet();
          return;
        }
      } else if (tapped(g.btn1)) {
        cancelSheet();
        return;
      }
      // The high-DPI sheet path returns before the legacy polling below, so it
      // must advance the scan/connection itself. Without this the panel sat on
      // "scanning" forever (device log 2026-10-26: no scanComplete, then exit).
      if (state == WifiSelectionState::SCANNING) {
        processWifiScanResults();
      } else {
        checkConnectionStatus();
      }
      return;
    }
    case WifiSelectionState::CONNECTED: {
      if (tapped(g.btn1)) {
        leaveConnectedState(true);
        return;
      }
      // Unreachable while the acknowledgement block at the top of loop() owns
      // CONNECTED; kept consistent with the same short deadline.
      if (millis() - connectedAtMs_ >= kConnectedAckMs) {
        leaveConnectedState(true);
      }
      return;
    }
    case WifiSelectionState::CONNECTION_FAILED: {
      if (noticeLinkIfUp()) return;
      // Design frame 17: Back on the failure sheet cancels the whole flow
      // (the row's Left-hold still offers "forget saved network").
      if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
        cancelSheet();
        return;
      }
      if (mappedInput.wasPressed(MappedInputManager::Button::Confirm) || tapped(g.btn1)) {
        selectedRequiresPassword = !enteredPassword.empty();
        attemptConnection();
        return;
      }
#if defined(CROSSPOINT_PLUS_PORT)
      // In 4G mode sheetGeom() leaves btn2 unset; WiFi.disconnect() here would
      // stop the modem (and block on the attach mutex), so the "Wi-Fi networks"
      // tap must not exist at all.
      if (cellularNetworkActive()) return;
#endif
      if (tapped(g.btn2)) {
        // No drop here either: startWifiScan() breaks a link only when there is no
        // link to break.
        startWifiScan();
        return;
      }
      if (tapped(g.btn3)) {
        cancelSheet();
        return;
      }
      return;
    }
    case WifiSelectionState::NETWORK_ERROR: {
      // The frame is a dead end unless it can be corrected: a link that came up after
      // the sheet gave up used to stay invisible forever.
      if (noticeLinkIfUp()) return;
      if (mappedInput.wasPressed(MappedInputManager::Button::Back) || tapped(g.btn3)) {
        onComplete(false);
        return;
      }
      if (mappedInput.wasPressed(MappedInputManager::Button::Confirm) || tapped(g.btn1)) {
        startWifiScan();
        return;
      }
      return;
    }
    default:
      return;
  }
}

void WifiSelectionActivity::renderNetworkList(const Rect* screen, const ThemeMetrics* metrics) {
  listCardFlags_ = 0;
  renderUi();
  if (UITheme::getInstance().usesCpyLayout() && listCardFlags_ != 0) {
    CpyListCard::Frame frame;
    frame.band = listCardBand_;
    frame.height = listCardHeight_;
    frame.flags = listCardFlags_;
    CpyListCard::draw(renderer, frame);
  }

  if (networks.empty() && !mappedInput.hasTouch()) {
    // Below the centered "no networks" line the app drew. Touch boards get an
    // on-screen Retry button from the screen builder instead of this hint.
    const auto height = renderer.getLineHeight(UI_10_FONT_ID);
    const auto top = screen->y + (screen->height - height) / 2;
    UITheme::drawCenteredText(renderer, *screen, SMALL_FONT_ID, top + height + 10, tr(STR_PRESS_OK_SCAN));
  }

  GUI.drawHelpText(renderer,
                   Rect{screen->x, screen->y + screen->height - renderer.getLineHeight(SMALL_FONT_ID), screen->width,
                        renderer.getLineHeight(SMALL_FONT_ID)},
                   tr(STR_NETWORK_LEGEND));

  const bool hasSavedPassword = !networks.empty() && networks[selectedNetworkIndex].hasSavedPassword;
  const char* forgetLabel = hasSavedPassword ? tr(STR_FORGET_BUTTON) : "";

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_CONNECT), forgetLabel, tr(STR_RETRY));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void WifiSelectionActivity::renderConnecting(const Rect* screen, const ThemeMetrics* metrics) const {
  constexpr int MAX_STATUS_LINES = 2;
  const auto height = renderer.getLineHeight(UI_10_FONT_ID);
  const auto top = screen->y + (screen->height - height) / 2;
  const int statusX = screen->x + metrics->contentSidePadding;
  const int statusWidth = screen->width - metrics->contentSidePadding * 2;
  if (statusWidth <= 0 || screen->height < height) return;

  if (UITheme::getInstance().usesCpyLayout()) {
    // Design frame 20: the wave bar with the duck, a bold title, and the
    // detail line, as one centred column. The bar is decorative here (an
    // unknown-duration wait has no true progress), so the duck parks at the
    // mockup's own 55% mark and no percentage is printed.
    const bool acknowledged = state == WifiSelectionState::CONNECTED;
    const char* title = nullptr;
    if (acknowledged) {
      title = tr(STR_CONNECTED);
    } else if (state == WifiSelectionState::SCANNING) {
      title = autoConnecting ? tr(STR_FINDING_SAVED_WIFI) : tr(STR_SCANNING);
    } else {
      title = autoConnecting ? tr(STR_CONNECTING_SAVED_WIFI) : tr(STR_CONNECTING);
    }
    constexpr int kBarHeight = 40;
    constexpr int kColumnMax = 420;
    const int columnWidth = std::min(statusWidth, kColumnMax);
    const int columnX = screen->x + (screen->width - columnWidth) / 2;
    const int titleLine = renderer.getLineHeight(UI_12_FONT_ID);
    const int titleLines = static_cast<int>(renderer.wrappedText(UI_12_FONT_ID, title, columnWidth, 2).size());
    const bool showSsid = acknowledged || state != WifiSelectionState::SCANNING;
    // Truncate by rendered width, not by bytes: a byte budget cut CJK SSIDs far
    // earlier than the line could hold and left a third of the column empty.
    // The acknowledgement gets its own wider line for SSID + IP.
    char ssidInfo[128] = {};
    std::string ssidLine;
    char ackInfo[64] = {};
    if (showSsid && !acknowledged) {
      snprintf(ssidInfo, sizeof(ssidInfo), "%s%s", tr(STR_TO_PREFIX), selectedSSID.c_str());
      ssidLine = renderer.truncatedText(UI_10_FONT_ID, ssidInfo, columnWidth);
    } else if (acknowledged) {
      snprintf(ackInfo, sizeof(ackInfo), "%s  %s", selectedSSID.c_str(), connectedIP.c_str());
      const int length = utf8SafeTruncateBuffer(ackInfo, sizeof(ackInfo) - 1);
      ackInfo[length] = '\0';
    }
    const int detailLine = showSsid ? renderer.getLineHeight(UI_10_FONT_ID) : 0;
    const int blockHeight = kBarHeight + 20 + titleLines * titleLine + (showSsid ? 10 + detailLine : 0);
    int y = screen->y + (screen->height - blockHeight) / 2;
    GUI.drawProgressBar(renderer, Rect{columnX, y, columnWidth, kBarHeight}, 55, 100, false);
    y += kBarHeight + 20;
    UITheme::drawCenteredText(renderer, Rect{screen->x, y, screen->width, titleLine}, UI_12_FONT_ID, y, title, true,
                              EpdFontFamily::BOLD);
    y += titleLines * titleLine;
    if (showSsid) {
      y += 10;
      UITheme::drawCenteredText(renderer, Rect{screen->x, y, screen->width, detailLine}, UI_10_FONT_ID, y,
                                acknowledged ? ackInfo : ssidLine.c_str());
    }
    if (!acknowledged && autoConnecting && !mappedInput.hasTouch()) {
      const auto labels = mappedInput.mapLabels(tr(STR_CANCEL), tr(STR_SHOW_NETWORKS), "", "");
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    }
    return;
  }

  if (state == WifiSelectionState::SCANNING) {
    const char* statusText = autoConnecting ? tr(STR_FINDING_SAVED_WIFI) : tr(STR_SCANNING);
    const Rect statusBounds{statusX, screen->y, statusWidth, screen->height};
    UITheme::drawCenteredWrappedText(renderer, statusBounds, UI_10_FONT_ID, statusText, MAX_STATUS_LINES);
  } else {
    const bool acknowledged = state == WifiSelectionState::CONNECTED;
    const char* statusText =
        acknowledged ? tr(STR_CONNECTED)
                     : (autoConnecting ? tr(STR_CONNECTING_SAVED_WIFI) : tr(STR_CONNECTING));
    const Rect statusBounds{statusX, screen->y, statusWidth, top - metrics->verticalSpacing - screen->y};
    UITheme::drawCenteredWrappedText(renderer, statusBounds, UI_12_FONT_ID, statusText, MAX_STATUS_LINES, true,
                                     EpdFontFamily::BOLD, UITheme::TextVerticalAlignment::BOTTOM);

    char ssidInfo[128] = {};
    std::string ssidLine;
    char ackInfo[64] = {};
    if (acknowledged) {
      snprintf(ackInfo, sizeof(ackInfo), "%s  %s", selectedSSID.c_str(), connectedIP.c_str());
      const int length = utf8SafeTruncateBuffer(ackInfo, sizeof(ackInfo) - 1);
      ackInfo[length] = '\0';
    } else {
      snprintf(ssidInfo, sizeof(ssidInfo), "%s%s", tr(STR_TO_PREFIX), selectedSSID.c_str());
      // Width, not bytes: the line is clipped to the content column, so a byte
      // budget both cut CJK early and needed the ClipScope below.
      ssidLine = renderer.truncatedText(UI_10_FONT_ID, ssidInfo, statusWidth);
    }
    const Rect ssidBounds{statusX, top, statusWidth, height};
    {
      const GfxRenderer::ClipScope clip(renderer, ssidBounds.x, ssidBounds.y, ssidBounds.width, ssidBounds.height);
      UITheme::drawCenteredText(renderer, ssidBounds, UI_10_FONT_ID, top, acknowledged ? ackInfo : ssidLine.c_str());
    }
  }
  if (state != WifiSelectionState::CONNECTED && autoConnecting && !mappedInput.hasTouch()) {
    const auto labels = mappedInput.mapLabels(tr(STR_CANCEL), tr(STR_SHOW_NETWORKS), "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
}

void WifiSelectionActivity::renderConnectionFailed(const Rect* screen, const ThemeMetrics* metrics) const {
  const auto height = renderer.getLineHeight(UI_10_FONT_ID);
  const auto top = screen->y + (screen->height - height * 2) / 2;

  UITheme::drawCenteredText(renderer, *screen, UI_12_FONT_ID, top - 20, tr(STR_CONNECTION_FAILED), true,
                            EpdFontFamily::BOLD);
  UITheme::drawCenteredText(renderer, *screen, UI_10_FONT_ID, top + 20, connectionError.c_str());

  // Use centralized button hints
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_DONE), "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void WifiSelectionActivity::onComplete(const bool connected) {
  if (completed_) return;
  completed_ = true;
  ActivityResult result;
  // `isCancelled` stays the user's intent (Back). A failure that the sheet can
  // name is reported through WifiResult so a caller driving a job does not have
  // to guess between "the user changed their mind" and "the radio said no".
  result.isCancelled = !connected && !hadFailure_;
  WifiResult outcome;
  outcome.connected = connected;
  outcome.ssid = selectedSSID;
  outcome.ip = connected ? connectedIP : std::string();
  if (!connected && hadFailure_) {
    outcome.failed = true;
    outcome.failure = static_cast<int>(lastFailure_);
  }
  result.data = std::move(outcome);
  setResult(std::move(result));
  finish();
}
