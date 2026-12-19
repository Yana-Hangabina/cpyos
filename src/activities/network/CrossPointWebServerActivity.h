#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "NetworkModeSelectionActivity.h"
#include "activities/Activity.h"
#include "network/CrossPointWebServer.h"

// Web server activity states
enum class WebServerActivityState {
  TRANSFER_PAGE,     // Pond v5 frame 14: current network + web transfer + rows
  MODE_SELECTION,    // Showing NetworkModeSelectionActivity (Join / Calibre / Hotspot)
  WIFI_SELECTION,    // WifiSelectionActivity is active
  AP_STARTING,       // Starting Access Point mode
  SERVER_RUNNING,    // Web server is running and handling requests
  SHUTTING_DOWN      // Shutting down server and WiFi
};

/**
 * CrossPointWebServerActivity owns the device-side flow for bringing up the
 * built-in file-transfer web server.
 *
 * Shared lifecycle:
 *  - Show the transfer page: the current network (only when really connected),
 *    the web URL/QR (only while the server runs), and rows for network mode,
 *    saved networks and Bluetooth.
 *  - Connect WiFi (STA or AP), with mDNS for crosspoint.local resolution.
 *  - Construct CrossPointWebServer and run handleClient() from loop().
 *  - On Back, shut down WiFi and reboot via silentRestart() to release the
 *    networking stack cleanly.
 */
class CrossPointWebServerActivity final : public Activity {
  WebServerActivityState state = WebServerActivityState::TRANSFER_PAGE;

  // Network mode
  NetworkMode networkMode = NetworkMode::JOIN_NETWORK;
  bool isApMode = false;
  // Set when re-entered after the heap-defrag reboot: skip mode selection, go
  // straight to Join Network, and don't reboot again.
  bool startInJoinNetwork = false;
  // Find's 设备热点传输 button: enter straight into AP mode, skipping the
  // mode picker.
  bool startInHotspot = false;

  // Web server - owned by this activity
  std::unique_ptr<CrossPointWebServer> webServer;

  // Server status
  std::string connectedIP;
  std::string connectedSSID;  // For STA mode: network name, For AP mode: AP name

  // Performance monitoring
  unsigned long lastHandleClientTime = 0;

  // Set when Back or Home is seen while an upload holds handleClient().
  bool leaveRequested = false;

  // Sustained WiFi-loss tracking; abandon only after WIFI_ABANDON_MS.
  int consecutiveDisconnects = 0;
  unsigned long firstDisconnectAt = 0;
  static constexpr unsigned long WIFI_ABANDON_MS = 5UL * 60UL * 1000UL;

  // Cached signal-strength bracket (0..4) for the WiFi indicator.
  int lastWifiBars = 0;

  // Saved credentials shown as "N" on the saved-networks row. Loaded on enter.
  size_t savedNetworkCount = 0;

  // Frame 14 geometry, written by renderTransferPage() and read by the
  // loop-task hit test (same source of truth for drawing and touch).
  Rect modeRow_{};
  Rect savedRow_{};
  Rect bluetoothRow_{};
  bool bluetoothRowVisible_ = false;

  void renderTransferPage();
  void renderStartingHotspot() const;
  void openModeSelection();
  void openSavedNetworks();
  void openBluetooth();
  // Leaving the page for a destination that changes the network: stop the
  // server/WiFi first so two network owners never run at once.
  void stopNetworkingForNavigation();
  void handleTransferPageInput();

  const char* headerTitle() const;

  void onNetworkModeSelected(NetworkMode mode);
  void onWifiSelectionComplete(bool connected);
  void startAccessPoint();
  void startWebServer();

 public:
  explicit CrossPointWebServerActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                       bool startInJoinNetwork = false, bool startInHotspot = false)
      : Activity("CrossPointWebServer", renderer, mappedInput),
        startInJoinNetwork(startInJoinNetwork),
        startInHotspot(startInHotspot) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool skipLoopDelay() override { return webServer && webServer->isRunning(); }
  bool preventAutoSleep() override { return webServer && webServer->isRunning(); }
};
