#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <Memory.h>

#include "activities/Activity.h"
#include <I18nKeys.h>
#include "NetworkStartup.h"
#include "activities/network/WifiAttempt.h"
#include "components/UiAppHost.h"
#include "util/ButtonNavigator.h"

struct Rect;
struct ThemeMetrics;
struct WifiCredential;

// Structure to hold WiFi network information
struct WifiNetworkInfo {
  std::string ssid;
  int32_t rssi;
  bool isEncrypted;
  bool hasSavedPassword;             // Whether we have saved credentials for this network
  bool isHiddenPlaceholder = false;  // Synthetic "Add hidden network..." list entry
  // wifi_auth_mode_t from the scan; -1 when unknown (hidden/synthetic entries, or a
  // saved network the scan did not see). Drives wifi_attempt::securityProfileFor().
  int8_t auth = -1;
};

// WiFi selection states
enum class WifiSelectionState {
  AUTO_CONNECTING,    // Trying to connect to the last known network
  NETWORK_ERROR,      // WiFi startup or scan failed; explicit retry required
  SCANNING,           // Scanning for networks
  NETWORK_LIST,       // Displaying available networks
  HIDDEN_SSID_ENTRY,  // Entering SSID for a hidden network
  PASSWORD_ENTRY,     // Entering password for selected network
  CONNECTING,         // Attempting to connect
  CONNECTED,          // Successfully connected
  SAVE_PROMPT,        // Asking user if they want to save the password
  CONNECTION_FAILED,  // Connection failed
  FORGET_PROMPT       // Asking user if they want to forget the network
};

/**
 * WifiSelectionActivity is responsible for scanning WiFi APs and connecting to them.
 * It will:
 * - Enter scanning mode on entry
 * - List available WiFi networks
 * - Allow selection and launch KeyboardEntryActivity for password if needed
 * - Save the password if requested
 * - Call onComplete callback when connected or cancelled
 *
 * The onComplete callback receives true if connected successfully, false if cancelled.
 */
class WifiSelectionActivity final : public Activity, private UiAppHost {
  ButtonNavigator buttonNavigator;

  WifiSelectionState state = WifiSelectionState::SCANNING;
  size_t selectedNetworkIndex = 0;
  std::vector<WifiNetworkInfo> networks;
  // Number of real (scanned) networks, excluding the synthetic hidden-network entry
  size_t realNetworkCount = 0;

  // Row buffers derived from `networks`, rebuilt only when it changes
  // (processWifiScanResults()) instead of on every repaint — buildListScreen()
  // used to re-derive a "+ * ||||" status string per network on every render
  // (cursor move, tap flash, ...).
  std::vector<std::string> networkStatuses;
  std::vector<freeink::ui::ListItem> networkRowItems;
  void rebuildNetworkRowItems();
  // Drops the two row caches before a station join. esp_wifi_init()/the join path
  // needs ~42.8 KB of *contiguous* internal DMA, and on Read Pico the panel has been
  // measured at internal free=4820 / largest=1012 while PSRAM still had 1.84 MB:
  // these vectors are internal-heap allocations that must not be held across the
  // driver's big request. Nothing rebuilds them implicitly; every transition back
  // to NETWORK_LIST does it on the loop task.
  void releaseNetworkRowCache();

  // Selected network for connection
  std::string selectedSSID;
  bool selectedRequiresPassword = false;

  // Connection result
  std::string connectedIP;
  std::string connectionError;

  // Password to potentially save (from keyboard or saved credentials)
  std::string enteredPassword;

  // Cached MAC address string for display
  std::string cachedMacAddress;

  // v5 sheet mode: the whole state machine is drawn as a bottom sheet over the
  // screen that launched it. Only touch + the high-DPI profile use it; other
  // targets keep the full-screen layouts below.
  bool sheetMode_ = false;

  // Sheet layout shared by the render task and the loop-task hit tests. Every
  // rect is derived from the renderer size and the current state, so the two
  // tasks always agree on where the rows and buttons are.
  struct SheetGeom {
    Rect sheet{};
    Rect header{};
    Rect legend{};
    Rect rows{};
    Rect footer{};
    Rect btn1{};
    Rect btn2{};
    Rect btn3{};
    int16_t rowHeight = 0;
    int16_t visibleRows = 0;
    bool valid() const { return sheet.height > 0 && rowHeight > 0; }
  };
  SheetGeom sheetGeom() const;
  bool isSheetState() const;
  void renderSheet();
  void renderSheetProgressLike(const SheetGeom& g, bool acknowledged) const;
  void handleSheetInput();
  void cancelSheet();
  void enterConnectedState();
  void leaveConnectedState(bool connected);

  // The page underneath the sheet: a one-shot capture of the framebuffer taken
  // in onEnter(), before this activity paints. It is the real previous screen,
  // never a mocked page; when PSRAM/unavailable the sheet falls back to white.
  memory::ByteBuffer backdrop_;
  size_t backdropBytes_ = 0;
  bool backdropValid_ = false;
  void captureBackdrop();

  // CONNECTED sheet: auto-continue countdown.
  unsigned long connectedAtMs_ = 0;
  // onComplete() must be idempotent: the CONNECTED hold and a Confirm can race.
  bool completed_ = false;
  int lastWifiStatus_ = 0;

  // Whether network was connected using a saved password (skip save prompt)
  bool usedSavedPassword = false;

  // Whether to attempt auto-connect on entry
  const bool allowAutoConnect;
  const bool keepRadioOnExit_;
  // Which footer the connecting frame showed; the acknowledgement frame reuses
  // it so the only changed pixels are the badge and the two status lines.
  bool ackAutoConnecting_ = false;

  // Whether we are attempting to auto-connect or auto-scan saved networks.
  bool autoConnecting = false;

  // True from the Confirm press that stops auto-connect until that button is released.
  bool manualNetworkListRequested = false;

  // Saved SSIDs already attempted during the current auto-connect session.
  std::vector<std::string> autoAttemptedSsids;

  // Save/forget prompt selection (0 = Yes, 1 = No)
  int savePromptSelection = 0;
  int forgetPromptSelection = 0;

  // Two budgets, because the wait has two costs that were previously timed as one.
  // Association can run for seconds on a busy band -- the sheet asks for an
  // all-channel scan (see attemptConnection) so the driver looks for the strongest
  // BSSID first -- and the Arduino core only reports success once DHCP has handed
  // out an address. A single short deadline across both ends links that were about
  // to work, which is what a released device showed as 「连接失败」 while the router
  // listed it. The Plus port cannot hit this shape: its compat begin() blocks until
  // the address is in hand.
  static constexpr unsigned long kAssociateBudgetMs = 15000;
  static constexpr unsigned long kAddressBudgetMs = 10000;
  // Ceiling on the whole auto-connect rotation. Two stages per candidate is
  // honest timing, but three saved networks at 25 s each is a screen nobody waits
  // for; the Plus port's own compat layer names that hazard ("~40 s later").
  static constexpr unsigned long kAutoConnectTotalBudgetMs = 45000;
  unsigned long autoConnectStartedAtMs_ = 0;
  // A scan the driver accepted but never reported back is a wedged driver, not a
  // slow network; without a deadline the sheet sat on "scanning" until the user left.
  static constexpr unsigned long kScanBudgetMs = 20000;
  unsigned long connectionStartTime = 0;
  unsigned long scanStartedAtMs_ = 0;
  // True once this attempt owns a link and only the address is missing, so the
  // longer budget applies and the frame can say what is actually happening.
  bool waitingForAddress_ = false;
  // ★ The address budget starts when the link appears, not when begin() was issued.
  // Measured on the real AP: association took ~3 s, the driver then re-ran the
  // handshake (202, then AUTH_EXPIRE), and the station was associated *waiting for an
  // address* exactly when a 10 s budget counted from begin() expired. Counting the
  // lease against the association is what the budget was documented to mean.
  unsigned long addressWaitStartMs_ = 0;
  // The sheet suspends the core's own association retry while it drives the driver
  // (see NetworkStartup::suspendCoreReconnect) and puts it back on exit, so a screen
  // that needed a quiet driver cannot leave the station permanently passive.
  bool coreReconnectSuspended_ = false;
  // The sheet's own failure line: a short technical cause ("scan refused twice"),
  // shown next to the localised sentence so a photo of the screen is diagnosable.
  std::string failureCause_;
  // One save per typed password: recordFailure() persists it so a failed attempt does
  // not lose it, and every retry of the same attempt must not re-write the file.
  bool manualPasswordPersisted_ = false;

  // What the driver had already reported when this join was issued, and whether
  // the join is actually running. The core stores the *previous* attempt's
  // failure in the same field a new attempt reads (see WifiAttempt.h), so these
  // are what keep a healthy association from being ended by an error it did not
  // cause -- and what keep a genuine refusal from waiting out the timeout.
  wifi_attempt::Snapshot attemptStart_;
  bool beginRefused_ = false;
  // Millis at which the current rejection started (0 = the phase is not Rejected).
  // A first rejection is not a verdict: the driver's own SAE retry has the link up
  // ~4.4 s later on the real AP -- see wifi_attempt::kRejectionConfirmMs.
  unsigned long rejectionSinceMs_ = 0;
  // One re-ask per sheet for a scan the driver refused because it was busy.
  bool scanRetryUsed_ = false;
  // Set when the sheet knows *why* it failed, so onComplete() can report a
  // failure instead of a cancellation (see WifiResult::failed).
  bool hadFailure_ = false;
  StrId lastFailure_ = StrId::STR_ERROR_GENERAL_FAILURE;
  // The station is owned from construction, not from onEnter: every caller reaches
  // this screen through a decision it makes before the screen exists, and the gap in
  // between is where a background queue used to start its own join (the interleaving
  // NetworkStartup's ownership rule exists to prevent). RAII because a screen that is
  // constructed and never entered must still give the station back.
  std::optional<NetworkStartup::StationClaim> stationClaim_;

  // The UiAppHost app hosts the network list and the save/forget prompts
  // (themed rows and dialogs, touch routing). Connecting/scanning share the
  // centered-text renderer; touch screens reserve their controls first.
  // Viewport memory (top/visibleRows) for the network list; `selected` is
  // mirrored from selectedNetworkIndex at build/move time.
  freeink::ui::ListNav listNav;
  freeink::ui::Rect listCardBand_{};
  int16_t listCardHeight_ = 0;
  uint8_t listCardFlags_ = 0;

  static void listScreen(UiScreen& screen, void* user);
  static void onRowEvent(const freeink::ui::ActionEvent& event, void* user);
  static void onScanEvent(const freeink::ui::ActionEvent& event, void* user);
  static void onCancelEvent(const freeink::ui::ActionEvent& event, void* user);
  static void onReturnEvent(const freeink::ui::ActionEvent& event, void* user);
  void addTouchControls(UiScreen& screen, const char* label, freeink::ui::ActionId action);
  void returnFromFailure();
  static void onPromptEvent(const freeink::ui::ActionEvent& event, void* user);
  int subtitleHeight() const;
  void buildListScreen(UiScreen& screen);
  void buildPromptDialog(UiScreen& screen);

  void renderNetworkList(const Rect* screen, const ThemeMetrics* metrics);
  void renderPasswordEntry(const Rect* screen, const ThemeMetrics* metrics) const;
  void renderConnecting(const Rect* screen, const ThemeMetrics* metrics) const;
  void renderConnectionFailed(const Rect* screen, const ThemeMetrics* metrics) const;

  void showNetworkError(const char* cause);
  void startWifiScan(bool autoScan = false);
  void processWifiScanResults();
  void appendHiddenNetworkEntry();
  void selectNetwork(int index);
  void promptHiddenSsid();
  void promptPasswordEntry();
  void attemptConnection();
  void checkConnectionStatus();
  // Ends the current attempt with a named cause. Every failure in this screen runs
  // through it so `hadFailure_` and `lastFailure_` are always set: a failure the
  // sheet cannot name reaches the caller as a cancellation, which is how a device
  // that refused the radio ended up reported as "the user pressed Back".
  void recordFailure(wifi_attempt::FailureKind kind, const char* cause);
  // Moves to the failure frame for the attempt in flight, deciding between "try the
  // next saved network" and "stop and say why" -- the two used to be the same funnel
  // into a scan the driver had just refused.
  void endAttemptAndAdvance(const char* cause);
  bool tryAutoConnectCredential(const WifiCredential& cred);
  // A saved credential needs no scan to find it, so the fallback candidate list is
  // read from the credential store instead of from scan results that a busy driver
  // may never deliver.
  bool tryNextSavedCredential();
  // Takes a link that came up while the sheet was showing a progress or failure
  // frame. Without this the screen can only be left, never corrected, and the
  // device ends up connected behind a page that says it is not.
  bool noticeLinkIfUp();
  // The whole "there is a link with an address" response, shared by the join this
  // screen asked for and one that completed on its own.
  void handleLinkReady();
  void showNetworkListFromAutoConnect();
  bool hasAttemptedAutoSsid(const std::string& ssid) const;
  static std::string getSignalStrengthIndicator(int32_t rssi);

  void onComplete(bool connected);

 public:
  // keepRadioOnExit: true is the normal path. The sheet holds the radio while
  // open; on exit the STA stays available for NetworkStartup's idle timeout
  // (SETTINGS.wifiIdleTimeoutSeconds, default 60 s) so a following screen can
  // reuse the connection. false is the immediate path for sleep/standby and
  // debug-only screens that must not leave the radio up.
  explicit WifiSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, bool autoConnect = true,
                                 bool keepRadioOnExit = true);
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  void debugWifiDemo() override;
  bool preventAutoSleep() override { return true; }
  // The connected acknowledgement only changes the badge and two status lines,
  // so push a band instead of repainting (and re-driving) the whole sheet.
  bool wantsBandUpdates() const override { return true; }
};
