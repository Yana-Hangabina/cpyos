#pragma once

#include <FaultLog.h>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <cassert>
#include <memory>
#include <string>
#include <vector>

#include "GfxRenderer.h"
#include "Logging.h"
#include "MappedInputManager.h"
#include "Memory.h"
#include "activities/MainTab.h"
#include "util/ScreenshotInfo.h"

class Activity;    // forward declaration
class RenderLock;  // forward declaration

enum class HomeMenuItem { NONE, FILE_BROWSER, RECENTS, LIBRARY, OPDS_BROWSER, FILE_TRANSFER, SETTINGS_MENU, APPS };

/**
 * ActivityManager
 *
 * This mirrors the same concept of Activity in Android, where an activity represents a single screen of the UI. The
 * manager is responsible for launching activities, and ensuring that only one activity is active at a time.
 *
 * It also provides a stack mechanism to allow activities to launch sub-activities and get back the results when the
 * sub-activity is done. For example, the WebServer activity can launch a WifiSelect activity to let the user choose a
 * wifi network, and get back the selected network when the user is done.
 *
 * Main differences from Android's ActivityManager:
 * - No onPause/onResume, since we don't have a concept of background activities
 * - onActivityResult is implemented via a callback instead of a separate method, for simplicity
 */
class ActivityManager {
  friend class RenderLock;

 protected:
  GfxRenderer& renderer;
  MappedInputManager& mappedInput;
  std::vector<std::unique_ptr<Activity>> stackActivities;
  std::unique_ptr<Activity> currentActivity;
  MainTabFocus mainTabFocus = MainTabFocus::Tabs;
  bool mainTabEntryReleasePending = false;
  // Per-switch latency trace: when the activity became current and whether its
  // first frame has landed. Consumed by the render task, so the answer includes
  // the queue delay the owner actually waits through, not just render time.
  uint32_t activitySwitchMs_ = 0;
  bool awaitingFirstFrame_ = false;
  void noteActivitySwitch();

 private:
  enum class StandbyBackState : uint8_t { Idle, Pressed, WaitingForRelease };
  StandbyBackState standbyBackState = StandbyBackState::Idle;
  bool handleHomeStandbyInput();
  void resetHomeStandbyInput();

 protected:
  void exitActivity(const RenderLock& lock);
  bool handleMainTabInput();

  // Pending activity to be launched on next loop iteration
  std::unique_ptr<Activity> pendingActivity;
  // Push requested while another transition was still queued (pushActivity):
  // applied right after that transition, so a push can never discard a pending
  // navigation. Only one push waits; a newer one replaces the older.
  std::unique_ptr<Activity> deferredPush;
  enum class PendingAction { None, Push, Pop, Replace };
  // Shared between the main task (core 0) and the render task (core 1), so it
  // must be atomic rather than a plain/volatile enum (FreeRTOS SMP data race).
  std::atomic<PendingAction> pendingAction{PendingAction::None};

  // Task to render and display the activity
  TaskHandle_t renderTaskHandle = nullptr;
  static void renderTaskTrampoline(void* param);
  [[noreturn]] virtual void renderTaskLoop();

  // Set by requestUpdateAndWait(); read and cleared by the render task after render completes.
  // Note: only one waiting task is supported at a time
  TaskHandle_t waitingTaskHandle = nullptr;

  // Lock to serialize rendering operations. Must only be used via RenderLock.
  SemaphoreHandle_t renderingMutex = nullptr;

  // Cross-task render request flag. requestUpdate() may set it from any task;
  // loop() consumes and clears it with exchange(false).
  std::atomic<bool> requestedUpdate{false};
  std::atomic<uint32_t> idleRenderGeneration{0};

 public:
  // Defined in the .cpp: the destructor instantiates unique_ptr<Activity>, which
  // needs a complete Activity type, and Activity.h cannot be included here
  // (Activity depends on GfxRenderer/MappedInputManager, not the reverse).
  explicit ActivityManager(GfxRenderer& renderer, MappedInputManager& mappedInput);
  ~ActivityManager();

  void begin();
  void loop();
  // Smallest free stack (bytes) the render task has ever had. The vector-font
  // layout/rasterization chain is the deepest stack user in the firmware
  // (CFF's cf2_interpT2CharString frame alone is ~16 KB); the periodic memory
  // log prints this so a creeping regression is visible before it canaries.
  uint32_t renderStackMinFreeBytes() const;
  // Serial-only diagnostics: dumps every task's state plus who holds the render
  // mutex and who is waiting for it. Used to tell "UI blocked on renderingMutex"
  // apart from "render task stuck inside render()" without a debugger.
  void debugDumpTaskStates();
  void cancelIdleRender() { idleRenderGeneration.fetch_add(1, std::memory_order_relaxed); }
  bool idleRenderCancelled(uint32_t generation) const {
    return generation != idleRenderGeneration.load(std::memory_order_relaxed) || isSwitchPending() ||
           requestedUpdate.load();
  }
  // Snapshot for work started inside render(): a later input cancels it through
  // the same generation/requestedUpdate checks as the idle pass.
  uint32_t idleRenderGenerationNow() const { return idleRenderGeneration.load(std::memory_order_relaxed); }

  // Will replace currentActivity and drop all activities on stack
  void replaceActivity(std::unique_ptr<Activity>&& newActivity);

  // Activities must outlive the caller, so they cannot use stack storage. This
  // keeps the single required heap allocation fallible under -fno-exceptions.
  template <typename T, typename... Args>
  bool replaceActivityWith(Args&&... args) {
    auto activity = makeUniqueNoThrow<T>(renderer, mappedInput, std::forward<Args>(args)...);
    if (!activity) {
      LOG_ERR("ACT", "OOM: activity (%u bytes)", static_cast<unsigned>(sizeof(T)));
      return false;
    }
    replaceActivity(std::move(activity));
    return true;
  }

  // Push counterpart of replaceActivityWith(): the tappable product paths used to
  // call pushActivity(std::make_unique<...>) directly, and under
  // -fno-exceptions a failed `new` aborts (0.8.4's PNC-04 class). Every push of a
  // product activity goes through here; nullptr means the caller stays put.
  // Unlike replaceActivityWith(), the arguments are forwarded verbatim (the
  // existing call sites already spell `renderer, mappedInput`), so this is a
  // drop-in for the std::make_unique spelling.
  template <typename T, typename... Args>
  T* pushActivityWith(Args&&... args) {
    auto activity = makeUniqueNoThrow<T>(std::forward<Args>(args)...);
    if (!activity) {
      LOG_ERR("ACT", "OOM: pushed activity (%u bytes)", static_cast<unsigned>(sizeof(T)));
      fault::raise(fault::Code::ActivityCreateFailed, static_cast<uint32_t>(sizeof(T)));
      return nullptr;
    }
    T* raw = activity.get();
    pushActivity(std::move(activity));
    return raw;
  }

  // goTo... functions are convenient wrapper for replaceActivity()
  void goToFileTransfer();
  void goToJoinNetwork();  // File Transfer straight into Join Network (post heap-defrag reboot)
  void goToTransferHotspot();  // File Transfer straight into Create Hotspot (Find's button)
  void goToUsbDrive();
  void goToSettings();
  // `initialTab` opens 我的 on a specific chip (0 = 记录); the default keeps
  // the activity's own landing tab.
  void goToMy(int initialTab = -1);
  void goToUglyAvatar();
  void goToReadingStatsMenu();
  void goToReadingStats();
  void goToInxRecent();
  void goToMainTab(MainTab tab);
  void goToFileBrowser(std::string path = {});
  void goToLibrary();
  void goToRecentBooks();
  void goToBrowser();
  void goToPlugins(bool showOpds);
#if defined(CROSSPOINT_PLUGIN_RUNTIME)
  // SD-installed native ELF plugin picker. Only linked when the target builds
  // the plugin host (Plus port and the readpico_plugins bench environment).
  void goToNativePlugins();
  // Launch one installed package by id (tool-drawer plugin tiles).
  void goToNativePlugin(const std::string& id);
#endif
  void goToReader(std::string path, bool allowFastInitialRefresh = false);
  void goToSleep(bool fromTimeout = false);
  void goToBoot();
  bool goToPostOtaBoot(bool allowAutoPreload);
  void goToFullScreenMessage(std::string message, EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                             std::string detail = {}, bool retryable = false);
  void goToCrashReport();
  // Opens the tool drawer of the My tab: the only app launcher.
  void goToApps();
  void goToFindBooks();
  void goToSudoku();
  void goToSokoban();
  void goToGomoku();
  void goToMinesweeper();
  void goToPixelSwitch();
  void goToCalculator();
  void goToWoodfish();
  void goToAirPage();
  void goToBuddy();
  void goToGame2048();
#ifdef ENABLE_CHINESE_VERSION
  void goToChineseChess();
#endif
#ifdef ENABLE_CHINESE_VERSION
  void goToWeRead();
#ifdef BOARD_HAS_PSRAM
  void goToJjwxc();
  void goToWebBrowser();
#endif
#endif
#ifdef CROSSPOINT_PLUS_PORT
  // Metalio E-INK4 Plus still camera (GC2145 DVP stills). Declaration and call
  // site are both gated on the port macro because the activity itself lives in
  // the Plus component; other targets never see the tile.
  void goToCamera();
  // Metalio E-INK4 Plus voice memo (BH1098 mic capture + WAV playback). Same
  // gating: the page lives in the Plus component.
  void goToVoiceMemo();
  // Metalio E-INK4 Plus AI voice client (push-to-talk over a xiaozhi
  // WebSocket). Same gating; the page and its worker live in the Plus
  // component, so no other target links the Opus/WebSocket stack.
  void goToVoiceClient();
  // Local audio player (/music: WAV, MP3, OGG-Opus). Same port gating as the
  // other BH1098 pages.
  void goToMusic(const std::string& path = {});
#endif
  void goHome(HomeMenuItem initialMenuItem = HomeMenuItem::NONE);
  MainTabFocus getMainTabFocus() const { return mainTabFocus; }

  // This will move current activity to stack instead of deleting it
  void pushActivity(std::unique_ptr<Activity>&& activity);

  // Debug/serial-test accessor; does not transfer ownership.
  Activity* currentActivityPtr() const { return currentActivity.get(); }

  // True when this activity was pushed as a child. A child's Back must pop to
  // its parent; only a replaced root may fall back to the app grid.
  bool hasParentActivity() const { return !stackActivities.empty(); }

  // Remove the currentActivity, returning the last one on stack
  // Note: if popActivity() on last activity on the stack, we will goHome()
  void popActivity();
  // True when an activity with this debug name is anywhere below the current
  // one.  The serial bench uses it to tell "the reader is not open" (nothing to
  // do) apart from "a keyboard is on top of the reader" (dismiss it and the
  // command becomes reachable), which used to look identical in the log.
  bool hasStackedActivity(const char* name) const;
  /// True when `name` is the root activity or anywhere in the stack.  The PDF
  /// reader opened from Home replaces the root, so hasStackedActivity() is
  /// false there and the serial route used to ignore the command.
  bool hasActivityNamed(const char* name) const;
  /// Every activity on screen or beneath it, top first (diagnostics only).
  std::vector<std::string> debugActivityNames() const;

  bool preventAutoSleep() const;
  // True when an activity below the current one (usually the reader/comment
  // panel under the standby overlay) asked to stay awake.
  bool stackPreventAutoSleep() const;
  bool requiresExclusiveStorageLoop() const;
  bool isReaderActivity() const;
  bool isStandbyActivity() const;
  bool isSleepActivity() const;
  bool keepsBluetoothAlive() const;
  bool deferBluetoothStart() const;
  // True when an activity that owns BLE for its own sake (settings, key mapping)
  // is on the stack, as opposed to a reader that merely keeps it alive.
  bool hasExplicitBluetoothOwner() const;
  bool handleForcedRefresh();
  bool skipLoopDelay() const;
  ScreenshotInfo getScreenshotInfo() const;
  void prepareForSleep();

  // Returns true when a Push/Pop/Replace is waiting for the render lock.
  // The render task can call this to abort a long render early and let the
  // main task proceed with the activity switch.
  bool isSwitchPending() const { return pendingAction.load() != PendingAction::None; }
  // True only when the reader itself is the visible activity (not a menu or a
  // sub-page that sits above it). Used for the power-key standby gesture.
  bool isReaderForeground() const;
  // Push the standby overlay over the current activity; power/Back pops back
  // to the preserved caller. Reader power-key standby uses the same path.
  void goToStandby();
  // Kept as an alias for the reader power-key call sites; identical to
  // goToStandby() now that every standby entry is an overlay.
  void goToReaderStandby();
  // Debug hook for the serial test harness: simulate the standby power press.
  void debugWakeStandby();

  // If immediate is true, the update will be triggered immediately.
  // Otherwise, it will be deferred until the end of the current loop iteration.
  void requestUpdate(bool immediate = false);

  // Trigger a render and block until it completes.
  // Must NOT be called from the render task or while holding a RenderLock.
  void requestUpdateAndWait();
};

extern ActivityManager activityManager;  // singleton, to be defined in main.cpp
