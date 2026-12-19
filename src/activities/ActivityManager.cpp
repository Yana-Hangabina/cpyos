#include "ActivityManager.h"
#include <FaultLog.h>

#include "HalSystem.h"  // crash-context stamps

#include <BoardConfig.h>
#include <FontCacheManager.h>
#include <FsHelpers.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Memory.h>
#include <VectorFontSupport.h>

#include <algorithm>
#include <cstring>

#include "Activity.h"
#include "BleInput.h"
#include "BootTimings.h"
#include "CrossPointSettings.h"
#include "FontHealth.h"
#include "OpdsServerStore.h"
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS) && !defined(CROSSPOINT_PLUGIN_RUNTIME)
#include "apps/2048/Game2048Activity.h"
#endif
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS)
#include "apps/airpage/AirPageActivity.h"
#endif
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS)
#include "apps/avatar/UglyAvatarActivity.h"
#endif
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS)
#include "apps/buddy/BuddyActivity.h"
#endif
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS)
#include "apps/calculator/CalculatorActivity.h"
#endif
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS) && !defined(CROSSPOINT_PLUGIN_RUNTIME)
#include "apps/sokoban/SokobanGameActivity.h"
#endif
#include "components/SubpageLayout.h"
#ifdef ENABLE_CHINESE_VERSION
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS) && !defined(CROSSPOINT_PLUGIN_RUNTIME)
#include "apps/chinese-chess/ChineseChessMenuActivity.h"
#endif
#endif
#ifdef ENABLE_CHINESE_VERSION
#ifdef BOARD_HAS_PSRAM
#include "booksource/BookSource.h"
#if !defined(SIMULATOR)
#include "apps/webbrowser/WebBrowserActivity.h"
#endif
#endif
#include "apps/weread/WeReadActivity.h"
#endif
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS) && !defined(CROSSPOINT_PLUGIN_RUNTIME)
#include "apps/gomoku/GomokuMenuActivity.h"
#endif
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS) && !defined(CROSSPOINT_PLUGIN_RUNTIME)
#include "apps/minesweeper/MinesweeperMenuActivity.h"
#endif
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS)
#include "apps/pixel-switch/PixelSwitchActivity.h"
#endif
#include "apps/reading-stats/ReadingStatsActivity.h"
#include "apps/reading-stats/ReadingStatsMenuActivity.h"
#include "apps/standby/StandbyActivity.h"
#if defined(CROSSPOINT_PLUGIN_RUNTIME)
#include "apps/plugins/PluginActivity.h"
#include "apps/plugins/PluginsActivity.h"
#include "plugins/PluginManager.h"
#endif
#if defined(CROSSPOINT_PLUS_PORT)
// Port-local page: the file lives in the Plus component (cpyos_app), which is
// also what compiles this translation unit.
#include "apps/audio/PlusAudioPlayerActivity.h"
#include "plus_camera_activity.h"
#include "plus_voice_activity.h"
#include "plus_voice_memo_activity.h"
#endif
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS) && !defined(CROSSPOINT_PLUGIN_RUNTIME)
#include "apps/sudoku/SudokuMenuActivity.h"
#endif
#if !defined(CROSSPOINT_PORT_MINIMAL_APPS)
#include "apps/woodfish/WoodfishActivity.h"
#endif
#include "boot_sleep/BootActivity.h"
#include "boot_sleep/SleepActivity.h"
#include "browser/OpdsBookBrowserActivity.h"
#include "components/HeaderBackTapTarget.h"
#include "home/CrashActivity.h"
#include "home/FileBrowserActivity.h"
#include "home/FindBooksActivity.h"
#include "home/MyActivity.h"
#include "home/HomeActivity.h"
#include "home/InxRecentActivity.h"
#include "home/RecentBooksActivity.h"
#include "library/LibraryListActivity.h"
#if !defined(CROSSPOINT_PORT_NO_NETWORK_SHELL)
#include "network/CrossPointWebServerActivity.h"
#else
#include "plus_transfer_activity.h"
#endif
#include "network/UsbDriveActivity.h"
#include "plugins/PluginCatalogActivity.h"
#include "reader/ReaderActivity.h"
#include "settings/OpdsServerListActivity.h"
#include "settings/SettingsActivity.h"
#include "util/FrontlightPanelActivity.h"
#include "util/FullScreenMessageActivity.h"
#include "util/ImageViewerActivity.h"
#include "util/UserGuide.h"

static portMUX_TYPE activityManagerSpinlock = portMUX_INITIALIZER_UNLOCKED;

ActivityManager::ActivityManager(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : renderer(renderer), mappedInput(mappedInput), renderingMutex(xSemaphoreCreateMutex()) {
  assert(renderingMutex != nullptr && "Failed to create rendering mutex");
  stackActivities.reserve(10);
}

// Out of line so unique_ptr<Activity>'s deleter is instantiated where Activity
// is complete; main holds the single instance for the firmware's lifetime.
ActivityManager::~ActivityManager() { assert(false); /* should never be called */ }

extern HalGPIO gpio;

void ActivityManager::begin() {
#if defined(configNUM_CORES) && configNUM_CORES > 1
  constexpr BaseType_t renderTaskCore = 1;
#else
  constexpr BaseType_t renderTaskCore = 0;
#endif
#if CROSSPOINT_VECTOR_FONTS || FREEINK_DEVICE_EEGO_A4
  // FreeType rasterization runs on this task, and the deepest observed chain
  // is a glyph fault DURING LAYOUT: expat + parser + line-layout frames
  // (~3.5KB on Xtensa) with the scan converter's FT_RENDER_POOL_SIZE (4KB)
  // stack-resident band pool on top — a measured ~8KB peak that trips the
  // canary on an 8KB stack. Vector-font boards all have PSRAM-class RAM.
  //
  // 32K is required for .otf (CFF) faces: the Adobe Type 2 interpreter's
  // cf2_interpT2CharString reserves a SINGLE 16,128-byte stack frame (measured
  // via `entry a1, 0x3f00` in the linked image; it is dominated by the three
  // CF2_HintMapRecs embedded in CF2_GlyphPathRec, edge[CF2_MAX_HINT_EDGES] =
  // 192 hint recs each). That frame alone is larger than the old 16K stack, so
  // any CFF glyph faulted during a section build overflowed — observed on
  // device as "Stack canary watchpoint triggered (ActivityManager)" (name
  // truncated from ActivityManagerRender) right after [ERS] section build.
  // The on-device watermark after real reading measured 9,740 B free
  // (~23 KB peak). The TT bytecode interpreter has no such frame, which is
  // why TTF never hit this. Do not shrink before re-measuring with a CFF face.
  //
  // The stack lives in PSRAM, not internal RAM: reserving 32 KB internally
  // starved the network — with an internal 32K stack the file-transfer web
  // server came up with internal free=6,700 B and DMA largest=36 B and could
  // not serve a client. The render task is safe for a PSRAM stack (internal
  // flash must never be written from a PSRAM stack: writing it disables the
  // cache the stack lives in): its chains touch SD only — settings, reading
  // stats and reader progress all live under /.crosspoint/ on SD, while every
  // internal-flash writer is boot-time, a settings-screen flow on the loop
  // task (OTA, SD firmware flash), the loop-task font flash-preload (which
  // vector families skip anyway), or the SNTP callback. The task is never
  // deleted, so no vTaskDeleteWithCaps pairing is needed. Same discipline as
  // the JJWXC job task (see its comments).
  // NOTE: xTaskCreatePinnedToCoreWithCaps's usStackDepth is in WORDS on this
  // core despite the header saying bytes (measured on the JJWXC task: 12*1024
  // words -> 48 KB); divide by sizeof(StackType_t) so 32 KB stays 32 KB.
  // PDF's MuPDF image/zlib path is deeper than the EPUB CFF path; 32 KB was
  // enough for CFF but crashed in fz_new_pixmap_from_page.  64 KB costs 32 KB of
  // PSRAM and covers both.
  constexpr uint32_t renderTaskStackBytes = 64 * 1024;
  const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
      &renderTaskTrampoline, "ActivityManagerRender", renderTaskStackBytes / sizeof(StackType_t), this, 1,
      &renderTaskHandle, renderTaskCore, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (created != pdPASS) {
    // Practically unreachable (PSRAM boards have MBs free) but never silent:
    // fall back to an internal stack so the panel still gets a render thread.
    LOG_ERR("ACT", "PSRAM render stack refused (%d); falling back to internal RAM", static_cast<int>(created));
    // This fallback is not cosmetic: with the render stack in internal RAM the
    // network has that much less to work with, and AGENTS 7 records a handshake
    // dying at free=3015. It has to be visible in a photograph.
    fault::raise(fault::Code::RenderStackFallback, static_cast<uint32_t>(renderTaskStackBytes));
    xTaskCreatePinnedToCore(&renderTaskTrampoline, "ActivityManagerRender", renderTaskStackBytes, this, 1,
                            &renderTaskHandle, renderTaskCore);
  } else {
    LOG_INF("ACT", "render task stack in PSRAM (%u bytes)", static_cast<unsigned>(renderTaskStackBytes));
  }
  assert(renderTaskHandle != nullptr && "Failed to create render task");
#else
  xTaskCreatePinnedToCore(&renderTaskTrampoline, "ActivityManagerRender",
                          8192,                  // Stack size
                          this,                  // Parameters
                          1,                     // Priority
                          &renderTaskHandle,     // Task handle
                          renderTaskCore  // Keep long renders/cover decodes off CPU 0's idle watchdog when available
  );
  assert(renderTaskHandle != nullptr && "Failed to create render task");
#endif
}

uint32_t ActivityManager::renderStackMinFreeBytes() const {
  return renderTaskHandle ? static_cast<uint32_t>(uxTaskGetStackHighWaterMark(renderTaskHandle)) : 0;
}

void ActivityManager::renderTaskTrampoline(void* param) {
  auto* self = static_cast<ActivityManager*>(param);
  self->renderTaskLoop();
}

void ActivityManager::noteActivitySwitch() {
  activitySwitchMs_ = millis();
  awaitingFirstFrame_ = true;
  renderer.noteContentSwitch();
}


namespace {
// Which screen is executing which lifecycle step. The crash screen shows this:
// a panic on the render task otherwise reports only a PC, and "it died in
// Settings while rendering" is the difference between a guess and a cause.
// RAII so a step that never returns is still attributed.
class StageStamp {
 public:
  StageStamp(const Activity* activity, const char* stage) {
    if (activity != nullptr) HalSystem::noteActivityStage(activity->debugName(), stage);
  }
};
}  // namespace

static GfxRenderer::CoordSpace coordSpaceFor(const Activity* activity) {
  return activity && activity->uiLayoutMode() == Activity::UiLayoutMode::Native ? GfxRenderer::CoordSpace::Native
                                                                                : GfxRenderer::CoordSpace::Ui;
}

void ActivityManager::renderTaskLoop() {
  auto waitTicks = portMAX_DELAY;
  uint32_t idleGeneration = 0;
  while (true) {
    const bool foreground = ulTaskNotifyTake(pdTRUE, waitTicks) != 0;
    // ponytail: one idle attempt per render, including cancellations and I/O
    // failures; re-arm after quiet input only if measured cache hit rate needs it.
    waitTicks = portMAX_DELAY;
    RenderLock lock;
    if (currentActivity && pendingAction.load() == PendingAction::None) {
      HalPowerManager::Lock powerLock;
      if (foreground) {
        // Some renderers release the lock, so read activity-owned metadata
        // before calling them. Input during the render also cancels its idle pass.
        const auto delayMs = currentActivity->idleRenderDelayMs();
        idleGeneration = idleRenderGeneration.load(std::memory_order_relaxed);
        display.setInverted(SETTINGS.screenInverted != 0);
        const uint32_t renderStart = millis();
        {
          // A UI-scale change invalidates the retained frame (and the retained
          // 4bpp canvas): start the first frame at the new viewport from white
          // instead of compositing over the previous layout.
          if (renderer.takeFullRedrawRequest()) {
            renderer.clearScreen();
            renderer.noteContentSwitch();
          }
          const GfxRenderer::ScopedCoordSpace renderSpace(renderer, coordSpaceFor(currentActivity.get()));
          const StageStamp stamp(currentActivity.get(), "render");
          currentActivity->render(std::move(lock));
        }
        if (awaitingFirstFrame_) {
          awaitingFirstFrame_ = false;
          LOG_INF("PERF", "%s first frame: render=%ums since switch=%ums",
                  currentActivity ? currentActivity->debugName() : "(none)",
                  static_cast<unsigned>(millis() - renderStart),
                  static_cast<unsigned>(millis() - activitySwitchMs_));
        }
        // Freezes the boot-stage record the first time a frame lands on the panel
        // (docs/07 D2). Every later frame costs one flag test.
        boottimings::markFirstPaint();
        if (delayMs != 0) waitTicks = pdMS_TO_TICKS(delayMs);
      } else if (!idleRenderCancelled(idleGeneration)) {
        const GfxRenderer::ScopedCoordSpace renderSpace(renderer, coordSpaceFor(currentActivity.get()));
        currentActivity->renderIdle(idleGeneration);
      }
    }
    // An idle timeout must never acknowledge requestUpdateAndWait(): its
    // notification may have arrived while the idle callback was cancelling.
    if (!foreground) continue;
    TaskHandle_t waiter = nullptr;
    taskENTER_CRITICAL(&activityManagerSpinlock);
    waiter = waitingTaskHandle;
    waitingTaskHandle = nullptr;
    taskEXIT_CRITICAL(&activityManagerSpinlock);
    if (waiter) {
      xTaskNotify(waiter, 1, eIncrement);
    }
  }
}

void ActivityManager::loop() {
  const GfxRenderer::ScopedCoordSpace activitySpace(renderer, coordSpaceFor(currentActivity.get()));
  // One source of truth for the band-update mode: whatever activity is on top
  // decides. pushActivity/popActivity only queue the switch, so this runs before
  // any pending transition too -- the new activity's first render then already
  // has the right mode (the reader, for example, must not inherit the library's).
  renderer.setBandUpdates(currentActivity && currentActivity->wantsBandUpdates());
  if (mappedInput.consumeSuppressedRelease()) {
    resetHomeStandbyInput();
    return;
  }

  if (currentActivity && currentActivity->requiresExclusiveStorageLoop()) {
    const StageStamp stamp(currentActivity.get(), "loop-exclusive");
    currentActivity->loop();
    // An exclusive-storage activity must restart rather than navigate away:
    // processing a pending action here could re-enable filesystem users while
    // the USB host still owns the raw SD card.
    if (requestedUpdate.exchange(false) && renderTaskHandle) {
      xTaskNotify(renderTaskHandle, 1, eIncrement);
    }
    return;
  }

  if (currentActivity && pendingAction.load() == PendingAction::None) {
    if (handleMainTabInput()) {
      resetHomeStandbyInput();
      return;
    }
    if (!currentActivity->isHomeActivity() && mappedInput.wasHomeGesture()) {
      resetHomeStandbyInput();
      if (currentActivity->handleHomeGesture()) {
        return;
      }
      goHome();
      return;
    }

    // Touch users can also open the global control center from the status bar.
    bool statusBarTap = false;
    if (mappedInput.hasTouch()) {
      int tx = 0;
      int ty = 0;
      if (currentActivity->usesMainTabBar()) {
        const Rect status = currentActivity->mainTabLayout().statusBar;
        statusBarTap = mappedInput.wasScreenTapped(tx, ty) && tx >= status.x && tx < status.x + status.width &&
                       ty >= status.y && ty < status.y + status.height;
      } else if (currentActivity->name == "Home" || currentActivity->name == "FileBrowser" ||
                 currentActivity->name == "Settings" || currentActivity->name == "NetworkModeSelection") {
        statusBarTap =
            mappedInput.wasScreenTapped(tx, ty) && ty >= 0 && ty < 44 && !HeaderBackTapTarget::contains(tx, ty);
      }
    }
    if (currentActivity->name != "FrontlightPanel" && (statusBarTap || mappedInput.wasLightPanelGesture())) {
      resetHomeStandbyInput();
      auto panel = makeUniqueNoThrow<FrontlightPanelActivity>(renderer, mappedInput);
      if (!panel) {
        LOG_ERR("ACT", "OOM: frontlight panel (%u bytes)", static_cast<unsigned>(sizeof(FrontlightPanelActivity)));
        return;
      }
      pushActivity(std::move(panel));
      return;
    }

    // Note: do not hold a lock here, the loop() method must be responsible for acquire one if needed
    if (!handleHomeStandbyInput()) {
      const StageStamp stamp(currentActivity.get(), "loop");
      currentActivity->loop();
    }
  }

  while (pendingAction.load() != PendingAction::None || deferredPush) {
    if (pendingAction.load() == PendingAction::None) {
      // deferredPush is the only reason this iteration exists: a push requested
      // while another transition was queued. Apply it now, in order.
      if (RenderLock::peek()) break;
      pendingActivity = std::move(deferredPush);
      pendingAction.store(PendingAction::Push);
    }
    if (pendingAction.load() == PendingAction::Pop) {
      if (RenderLock::peek()) break;
      RenderLock lock;

      if (!currentActivity) {
        // Should never happen in practice
        LOG_ERR("ACT", "Pop set but currentActivity is null; ignoring pop request");
        pendingAction.store(PendingAction::None);
        continue;
      }

      ActivityResult pendingResult = std::move(currentActivity->result);

      // Destroy the current activity
      exitActivity(lock);
      pendingAction.store(PendingAction::None);

      if (stackActivities.empty()) {
        LOG_DBG("ACT", "No more activities on stack, going home");
        lock.unlock();  // goHome may acquire its own lock
        goHome();
        continue;  // Will launch goHome immediately

      } else if (!stackActivities.back() || stackActivities.back()->name == "Boot") {
        // BootActivity's splash paints nothing outside the Post-Ota mode
        // (render() returns immediately) and it has no loop(), so resuming it
        // would leave the panel on whatever frame was last presented and swallow
        // every key press. It has no business being a parent; anything that pops
        // back to it is a bug, so recover to Home instead of stranding the UI.
        // A null entry is the same kind of invalid parent.
        LOG_ERR("ACT", "Popped to an invalid parent; going home instead");
        while (!stackActivities.empty()) {
          if (stackActivities.back()) {
            const GfxRenderer::ScopedCoordSpace exitSpace(renderer, coordSpaceFor(stackActivities.back().get()));
            stackActivities.back()->onExit();
          }
          stackActivities.pop_back();
        }
        lock.unlock();  // goHome may acquire its own lock
        goHome();
        continue;

      } else {
        currentActivity = std::move(stackActivities.back());
        stackActivities.pop_back();
        noteActivitySwitch();
        resetHomeStandbyInput();
        LOG_DBG("ACT", "Popped from activity stack, new size = %zu", stackActivities.size());
        // A child that ran the Wi-Fi bring-up may have released the render fonts
        // (NetworkStartup::prepare arms the restore), and the parent paints in
        // this pass -- font_health::tick() only runs at the top of a later one.
        // Give the faces back first, with or without a result handler: the Wi-Fi
        // sheet opened from Home carries none, and gating the restore on the
        // handler is what left that parent one repaint short of its CJK. The same
        // gate as the tick decides whether the network still needs the room.
        lock.unlock();  // restore and the handler may acquire their own lock
        font_health::restoreNow(renderer);
        if (currentActivity->resultHandler) {
          LOG_DBG("ACT", "Handling result for popped activity");

          // Move it here to avoid the case where handler calling another startActivityForResult()
          auto handler = std::move(currentActivity->resultHandler);
          currentActivity->resultHandler = nullptr;
          handler(pendingResult);
        }

        // Request an update to ensure the popped activity gets re-rendered
        if (pendingAction.load() == PendingAction::None) {
          requestUpdate();
        }

        // Handler may request another pending action, we will handle it in the next loop iteration
        continue;
      }

    } else if (pendingActivity) {
      // Current activity has requested a new activity to be launched
      if (RenderLock::peek()) {
        // Deferred until the render task releases the lock; log the wait so a
        // "the tab did nothing" report can be tied to it (rate-limited).
        static uint32_t lastDeferLog = 0;
        const uint32_t now = millis();
        if (now - lastDeferLog > 800) {
          LOG_INF("ACT", "switch deferred: render busy");
          lastDeferLog = now;
        }
        break;
      }
      // The incoming screen is about to allocate for real (Home cover scan, library
      // index, page build). A page that does not keep Bluetooth alive gets the radio's
      // tens of KB back first: end() is idempotent and bounded, and stopping here is
      // the only point that runs before onEnter() allocates (upstream fecee610).
      if (!pendingActivity->keepsBluetoothAlive()) bleinput::stop();
      RenderLock lock;

      if (pendingAction.load() == PendingAction::Replace) {
        // Destroy the current activity
        exitActivity(lock);
        // Clear the stack
        while (!stackActivities.empty()) {
          if (stackActivities.back()) {
            const GfxRenderer::ScopedCoordSpace exitSpace(renderer, coordSpaceFor(stackActivities.back().get()));
            stackActivities.back()->onExit();
          }
          stackActivities.pop_back();
        }
      } else if (pendingAction.load() == PendingAction::Push) {
        // Move current activity to stack. A null current means the push was
        // requested before any activity existed (failed boot routing); never
        // store a null parent, because popping it would dereference it.
        if (currentActivity) {
          stackActivities.push_back(std::move(currentActivity));
          LOG_DBG("ACT", "Pushed to activity stack, new size = %zu", stackActivities.size());
        }
        // The parent's header back rect must not route taps on the pushed
        // screen (which may draw no header of its own).
        HeaderBackTapTarget::clear();
      }
      pendingAction.store(PendingAction::None);
      currentActivity = std::move(pendingActivity);
      noteActivitySwitch();
      resetHomeStandbyInput();

      // Drop any one-shot tap/release edge events the outgoing activity already
      // consumed this frame. The SDK's InputManager clears these in update(),
      // but a pushActivity runs mid-frame; without this, the incoming activity
      // re-reads the same tap and double-activates (observed crash with WeRead:
      // the second activation hit WiFi/render-lock interleaving and tripped
      // FreeRTOS xTaskPriorityDisinherit on the rendering mutex).
#if !defined(SIMULATOR)
      gpio.clearTouchTapEvent();
#endif

      lock.unlock();  // onEnter may acquire its own lock
      {
        const GfxRenderer::ScopedCoordSpace enterSpace(renderer, coordSpaceFor(currentActivity.get()));
        const StageStamp stamp(currentActivity.get(), "enter");
        currentActivity->onEnter();
      }

      // onEnter may request another pending action, we will handle it in the next loop iteration
      continue;
    }
  }

  if (pendingAction.load() == PendingAction::None && requestedUpdate.exchange(false)) {
    // Using direct notification to signal the render task to update
    // Increment counter so multiple rapid calls won't be lost
    if (renderTaskHandle) {
      xTaskNotify(renderTaskHandle, 1, eIncrement);
    }
  }
}

void ActivityManager::resetHomeStandbyInput() {
  standbyBackState = mappedInput.isPressed(MappedInputManager::Button::Back) ? StandbyBackState::WaitingForRelease
                                                                             : StandbyBackState::Idle;
}

bool ActivityManager::handleHomeStandbyInput() {
  const bool eligible =
      currentActivity && (currentActivity->isHomeActivity() ||
                          (currentActivity->usesMainTabBar() && currentActivity->mainTab() == MainTab::Recent &&
                           mainTabFocus == MainTabFocus::Tabs));
  if (!eligible || !SETTINGS.standbyShortcutEnabled) {
    resetHomeStandbyInput();
    return false;
  }

  const bool pressed = mappedInput.wasPressed(MappedInputManager::Button::Back);
  const bool released = mappedInput.wasReleased(MappedInputManager::Button::Back);
  // Touch Back gestures publish a complete pair in one frame, independent of
  // an inherited physical hold. They remain usable through the release barrier.
  if (pressed && released) {
    standbyBackState = StandbyBackState::Idle;
    goToStandby();
    return true;
  }

  switch (standbyBackState) {
    case StandbyBackState::Idle:
      if (pressed) standbyBackState = StandbyBackState::Pressed;
      break;
    case StandbyBackState::Pressed:
      if (released) {
        standbyBackState = StandbyBackState::Idle;
        goToStandby();
        return true;
      }
      if (!mappedInput.isPressed(MappedInputManager::Button::Back)) standbyBackState = StandbyBackState::Idle;
      break;
    case StandbyBackState::WaitingForRelease:
      if (!mappedInput.isPressed(MappedInputManager::Button::Back)) standbyBackState = StandbyBackState::Idle;
      break;
  }
  // Home Activities no longer handle Back themselves; ignored releases must
  // still allow independent touch input, including on the release frame.
  return false;
}

bool ActivityManager::handleMainTabInput() {
  if (!currentActivity || !currentActivity->usesMainTabBar()) return false;

  const MainTab currentTab = currentActivity->mainTab();
  const Rect tabBar = currentActivity->mainTabLayout().tabBar;
  const auto insideTabs = [&tabBar](const int x, const int y) {
    return x >= tabBar.x && x < tabBar.x + tabBar.width && y >= tabBar.y && y < tabBar.y + tabBar.height;
  };

  int x = 0;
  int y = 0;
  if (mappedInput.wasScreenTapped(x, y)) {
    if (insideTabs(x, y)) {
      const MainTab target = MainTabs::fromX(x - tabBar.x, tabBar.width);
      if (target != MainTab::None) {
        mainTabFocus = MainTabFocus::Content;
        LOG_INF("ACT", "tab tap x=%d target=%d current=%d", x, static_cast<int>(target),
                static_cast<int>(currentTab));
        if (target != currentTab) {
          goToMainTab(target);
        } else {
          // Self-healing for a stale glass, but rate-limited: an unthrottled
          // repaint makes repeated taps on the current tab queue a full render
          // each (this panel pays ~0.5 s per push).
          static uint32_t lastSameTabRepaint = 0;
          const uint32_t nowMs = millis();
          if (nowMs - lastSameTabRepaint > 2000) {
            lastSameTabRepaint = nowMs;
            requestUpdate();
          }
        }
      }
      return true;
    }
    if (mainTabFocus == MainTabFocus::Tabs) {
      mainTabFocus = MainTabFocus::Content;
      requestUpdate();
    }
    return false;
  }

  if (mainTabFocus == MainTabFocus::Tabs && mappedInput.wasScreenTouchDown(x, y) && !insideTabs(x, y)) {
    mainTabFocus = MainTabFocus::Content;
    requestUpdate();
    return false;
  }

  if (mainTabEntryReleasePending) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Up) ||
        mappedInput.wasReleased(MappedInputManager::Button::Down))
      mainTabEntryReleasePending = false;
    return true;
  }

  switch (mainTabFocus) {
    case MainTabFocus::Tabs:
      if (mappedInput.wasReleased(MappedInputManager::Button::Left)) {
        goToMainTab(MainTabs::adjacent(currentTab, -1));
        return true;
      }
      if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
        goToMainTab(MainTabs::adjacent(currentTab, 1));
        return true;
      }
      if (mappedInput.isPressed(MappedInputManager::Button::Left) ||
          mappedInput.isPressed(MappedInputManager::Button::Right)) {
        return true;
      }

      if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
        mainTabFocus = MainTabFocus::Content;
        requestUpdate();
        return true;
      }
      if (mappedInput.isPressed(MappedInputManager::Button::Confirm)) return true;

      if (mappedInput.wasPressed(MappedInputManager::Button::Down)) {
        mainTabFocus = MainTabFocus::Content;
        mainTabEntryReleasePending = true;
        currentActivity->selectMainTabContentEdge(MainTabContentEdge::First);
        requestUpdate();
        return true;
      }
      if (mappedInput.wasPressed(MappedInputManager::Button::Up)) {
        mainTabFocus = MainTabFocus::Content;
        mainTabEntryReleasePending = true;
        currentActivity->selectMainTabContentEdge(MainTabContentEdge::Last);
        requestUpdate();
        return true;
      }

      // Recent's Back is owned by the shared home Standby handler.
      if (currentTab == MainTab::Recent) return false;
      if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
        goToMainTab(MainTabs::backTarget(currentTab));
        return true;
      }
      return mappedInput.isPressed(MappedInputManager::Button::Back);

    case MainTabFocus::Content:
      if (!currentActivity->mainTabBackReturnsToTabs()) return false;
      if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
        mainTabFocus = MainTabFocus::Tabs;
        requestUpdate();
        return true;
      }
      return mappedInput.isPressed(MappedInputManager::Button::Back);
  }
  return false;
}

void ActivityManager::exitActivity(const RenderLock& lock) {
  // Note: lock must be held by the caller
  if (currentActivity) {
    {
      const GfxRenderer::ScopedCoordSpace exitSpace(renderer, coordSpaceFor(currentActivity.get()));
      const StageStamp stamp(currentActivity.get(), "exit");
      currentActivity->onExit();
    }
    currentActivity.reset();
  }
  // The outgoing screen's header back button must not eat taps on the next
  // screen; the next header draw re-records it.
  HeaderBackTapTarget::clear();
}

void ActivityManager::replaceActivity(std::unique_ptr<Activity>&& newActivity) {
  cancelIdleRender();
  mappedInput.resetHomeButtonInput();
#if !defined(SIMULATOR)
  // Same one-gesture-one-action rule as push: the finger that activated the
  // previous screen must not also tap the incoming one (popup Cancel, panel
  // Back, library -> reader).
  gpio.clearTouchTapEvent();
  mappedInput.suppressScreenTouch();
#endif
  standbyBackState = StandbyBackState::Idle;
  standbyBackState = StandbyBackState::Idle;
  if (deferredPush) {
    // A root replacement is the newer intent; do not let an older queued push
    // reappear on top of the screen the user just navigated to.
    LOG_DBG("ACT", "Replace drops a deferred push");
    deferredPush.reset();
  }
  // Note: no lock here, this is usually called by loop() and we may run into deadlock
  if (currentActivity) {
    // Defer launch if we're currently in an activity, to avoid deleting the current activity
    // leading to the "delete this" problem
    pendingActivity = std::move(newActivity);
    pendingAction = PendingAction::Replace;
  } else {
    // No current activity, safe to launch immediately
    currentActivity = std::move(newActivity);
    noteActivitySwitch();
    resetHomeStandbyInput();
    {
      const GfxRenderer::ScopedCoordSpace enterSpace(renderer, coordSpaceFor(currentActivity.get()));
      const StageStamp stamp(currentActivity.get(), "enter-immediate");
      currentActivity->onEnter();
    }
  }
}

void ActivityManager::goToFileTransfer() {
#if defined(CROSSPOINT_PORT_NO_NETWORK_SHELL)
  replaceActivityWith<PlusTransferActivity>();
#else
  replaceActivityWith<CrossPointWebServerActivity>();
#endif
}

void ActivityManager::goToJoinNetwork() {
  // Post heap-defrag reboot: enter the web-server activity straight in Join
  // Network mode (skips mode selection, does not reboot again).
#if defined(CROSSPOINT_PORT_NO_NETWORK_SHELL)
  replaceActivityWith<PlusTransferActivity>();
#else
  replaceActivityWith<CrossPointWebServerActivity>(/*startInJoinNetwork=*/true);
#endif
}

void ActivityManager::goToTransferHotspot() {
  // Find's 设备热点传输: enter the web-server activity straight in AP mode.
  // The Plus port's shell has no mode picker; it lands on its transfer page.
#if defined(CROSSPOINT_PORT_NO_NETWORK_SHELL)
  replaceActivityWith<PlusTransferActivity>();
#else
  replaceActivityWith<CrossPointWebServerActivity>(/*startInJoinNetwork=*/false, /*startInHotspot=*/true);
#endif
}

void ActivityManager::goToUsbDrive() {
#if FREEINK_CAP_USB_MSC
  auto activity = makeUniqueNoThrow<UsbDriveActivity>(renderer, mappedInput);
  if (!activity) {
    LOG_ERR("ACT", "OOM: USB Drive activity");
    return;
  }
  replaceActivity(std::move(activity));
#else
  LOG_ERR("ACT", "USB Drive requested in a build without USB Drive capability");
#endif
}

void ActivityManager::goToMy(const int initialTab) {
  if (initialTab < 0) {
    replaceActivityWith<MyActivity>();
  } else {
    replaceActivityWith<MyActivity>(initialTab);
  }
}

void ActivityManager::goToSettings() { replaceActivityWith<SettingsActivity>(); }

void ActivityManager::goToUglyAvatar() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<UglyAvatarActivity>();
#endif
}

void ActivityManager::goToFileBrowser(std::string path) { replaceActivityWith<FileBrowserActivity>(std::move(path)); }

void ActivityManager::goToRecentBooks() { replaceActivityWith<RecentBooksActivity>(); }

void ActivityManager::goToInxRecent() { replaceActivityWith<InxRecentActivity>(); }

void ActivityManager::goToMainTab(const MainTab tab) {
  mainTabEntryReleasePending = false;
  switch (tab) {
    case MainTab::Recent:
      goToInxRecent();
      return;
    case MainTab::Library:
      // The unified index shelf took this slot once it grew the main-tab
      // chrome (band/bar/status + band-derived content margins). That chrome
      // is CPY's; INX keeps opening the file browser exactly as before.
      if (UITheme::getInstance().usesCpyLayout()) {
        goToLibrary();
      } else {
        goToFileBrowser();
      }
      return;
    case MainTab::Settings:
      goToMy();
      return;
    case MainTab::Apps:
      goToFindBooks();
      return;
    case MainTab::None:
      return;
  }
}

void ActivityManager::goToLibrary() {
  auto activity = makeUniqueNoThrow<LibraryListActivity>(renderer, mappedInput);
  if (!activity) {
    LOG_ERR("ACT", "OOM: library activity");
    return;
  }
  replaceActivity(std::move(activity));
}

void ActivityManager::goToBrowser() {
  const auto& servers = OPDS_STORE.getServers();
  // Skip the server picker when there's only one server configured
  if (servers.size() == 1) {
    replaceActivityWith<OpdsBookBrowserActivity>(servers[0]);
  } else {
    replaceActivityWith<OpdsServerListActivity>(true);
  }
}

bool ActivityManager::isReaderForeground() const {
  return currentActivity && currentActivity->isReaderActivity();
}

void ActivityManager::goToReaderStandby() { goToStandby(); }

void ActivityManager::debugWakeStandby() { StandbyActivity::debugWakeNow(); }

void ActivityManager::goToPlugins(bool showOpds) {
  replaceActivityWith<PluginCatalogActivity>(showOpds, /*rootMode=*/true);
}

#if defined(CROSSPOINT_PLUGIN_RUNTIME)
void ActivityManager::goToNativePlugins() { replaceActivityWith<PluginsActivity>(); }

void ActivityManager::goToNativePlugin(const std::string& id) {
  // Resolve by id instead of holding a scanned PluginInfo in the app catalog:
  // the package may have been replaced or removed since the tile was drawn.
  for (auto& info : native_plugins::scan()) {
    if (info.id != id || !info.error.empty()) continue;
    replaceActivityWith<PluginActivity>(std::move(info));
    return;
  }
  goToFullScreenMessage("This plugin is no longer installed.");
}
#endif

void ActivityManager::goToReader(std::string path, const bool allowFastInitialRefresh) {
  if (path.empty()) {
    goToFileBrowser("/");
    return;
  }
  if (FsHelpers::hasImageExtension(path)) {
    replaceActivityWith<ImageViewerActivity>(std::move(path));
    return;
  }
  auto activity = ReaderActivity::create(renderer, mappedInput, std::move(path), allowFastInitialRefresh);
  if (activity) replaceActivity(std::move(activity));
}

void ActivityManager::goToSleep(bool fromTimeout) {
  // The sleep screen allocates before it is queued; drop the BLE host first so its
  // tens of KB are available for that allocation (upstream fecee610's beforeSleep()).
  bleinput::stop();
  if (!replaceActivityWith<SleepActivity>(fromTimeout)) return;
  // replaceActivity() queues the switch; loop() normally applies it in one
  // pass. It can defer while the render task holds the lock (or return early on
  // a suppressed release / exclusive-storage activity), and the caller then
  // powers the device off with the previous page still on the glass -- the
  // "it froze on Home" report. Wait for the switch before letting
  // enterDeepSleep() continue.
  const uint32_t deadline = millis() + 1500;
  for (;;) {
    if (isSleepActivity()) return;
    loop();
    if (isSleepActivity()) return;
    if (static_cast<int32_t>(deadline - millis()) <= 0) break;
    delay(10);
  }
  LOG_ERR("ACT", "sleep activity did not become current; the panel keeps the previous frame");
}

void ActivityManager::goToBoot() { replaceActivityWith<BootActivity>(); }

bool ActivityManager::goToPostOtaBoot(bool allowAutoPreload) {
  return replaceActivityWith<BootActivity>(BootActivity::Mode::PostOta, allowAutoPreload);
}

void ActivityManager::goToFullScreenMessage(std::string message, EpdFontFamily::Style style, std::string detail,
                                            const bool retryable) {
  replaceActivityWith<FullScreenMessageActivity>(std::move(message), style, HalDisplay::FAST_REFRESH,
                                                 std::move(detail), retryable);
}

void ActivityManager::goHome(HomeMenuItem initialMenuItem) {
  if (!CrossPointSettings::requiresOnboarding(SETTINGS.onboardingVersion)) {
    UserGuide::installIfPending(static_cast<Language>(SETTINGS.language) == Language::ZH_CN);
  }
  if (UITheme::getInstance().usesModernLayout()) {
    mainTabFocus = MainTabFocus::Tabs;
    mainTabEntryReleasePending = false;
    goToInxRecent();
    return;
  }
  if (initialMenuItem == HomeMenuItem::NONE && currentActivity) {
    const auto& activityName = currentActivity->name;
    if (activityName == "FileBrowser") {
      initialMenuItem = HomeMenuItem::FILE_BROWSER;
    } else if (activityName == "Library") {
      initialMenuItem = HomeMenuItem::LIBRARY;
    } else if (activityName == "OpdsBookBrowser" || activityName == "PluginCatalog") {
      initialMenuItem = HomeMenuItem::OPDS_BROWSER;
    } else if (activityName == "CrossPointWebServer") {
      initialMenuItem = HomeMenuItem::FILE_TRANSFER;
    } else if (activityName == "Settings") {
      initialMenuItem = HomeMenuItem::SETTINGS_MENU;
    }
  }
  replaceActivityWith<HomeActivity>(initialMenuItem);
}
void ActivityManager::goToCrashReport() { replaceActivityWith<CrashActivity>(); }

void ActivityManager::goToApps() { replaceActivityWith<MyActivity>(1); }

void ActivityManager::goToFindBooks() { replaceActivityWith<FindBooksActivity>(); }

void ActivityManager::goToReadingStatsMenu() { replaceActivityWith<ReadingStatsMenuActivity>(); }

void ActivityManager::goToReadingStats() { replaceActivityWith<ReadingStatsActivity>(); }

#if !defined(CROSSPOINT_PLUGIN_RUNTIME)
void ActivityManager::goToSudoku() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<SudokuMenuActivity>();
#endif
}

void ActivityManager::goToSokoban() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<SokobanGameActivity>();
#endif
}

void ActivityManager::goToGomoku() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<GomokuMenuActivity>();
#endif
}

void ActivityManager::goToMinesweeper() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<MinesweeperMenuActivity>();
#endif
}
#endif  // !CROSSPOINT_PLUGIN_RUNTIME

void ActivityManager::goToPixelSwitch() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<PixelSwitchActivity>();
#endif
}

void ActivityManager::goToCalculator() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<CalculatorActivity>();
#endif
}

#ifdef CROSSPOINT_PLUS_PORT
void ActivityManager::goToCamera() { replaceActivityWith<PlusCameraActivity>(); }
void ActivityManager::goToVoiceMemo() { replaceActivityWith<PlusVoiceMemoActivity>(); }
void ActivityManager::goToVoiceClient() { replaceActivityWith<PlusVoiceActivity>(); }
void ActivityManager::goToMusic(const std::string& path) {
  if (path.empty()) {
    replaceActivityWith<PlusAudioPlayerActivity>();
    return;
  }
  /* Launched from the file browser: push so Back returns to the folder rather
   * than to the Tools music list. pushActivityWith forwards renderer/mappedInput
   * verbatim. */
  (void)pushActivityWith<PlusAudioPlayerActivity>(renderer, mappedInput, path, true);
}
#endif

void ActivityManager::goToWoodfish() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<WoodfishActivity>();
#endif
}

#if !defined(CROSSPOINT_PLUGIN_RUNTIME)
void ActivityManager::goToGame2048() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<Game2048Activity>();
#endif
}
#endif  // !CROSSPOINT_PLUGIN_RUNTIME

void ActivityManager::goToAirPage() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<AirPageActivity>();
#endif
}

void ActivityManager::goToBuddy() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<BuddyActivity>();
#endif
}

void ActivityManager::goToStandby() {
  // Standby is an overlay, never a replacement: the activity below keeps its
  // state (reader position, comment cache worker) and Back/power pops to it.
  if (isStandbyActivity()) return;
  // Do not queue a second standby behind a first one: two overlays stack, so
  // the next wake pops to an identical clock face and looks like a dead key.
  if ((pendingActivity && pendingActivity->name == "Standby") ||
      (deferredPush && deferredPush->name == "Standby")) {
    return;
  }
  LOG_INF("ACT", "standby requested from %s (stack=%zu held=%lu)",
          currentActivity ? currentActivity->debugName() : "none", stackActivities.size(),
          static_cast<unsigned long>(gpio.getPowerButtonHeldTime()));
  auto activity = makeUniqueNoThrow<StandbyActivity>(renderer, mappedInput);
  if (!activity) {
    LOG_ERR("ACT", "OOM: standby");
    return;
  }
  pushActivity(std::move(activity));
}

#ifdef ENABLE_CHINESE_VERSION
#if !defined(CROSSPOINT_PLUGIN_RUNTIME)
void ActivityManager::goToChineseChess() {
#if defined(CROSSPOINT_PORT_MINIMAL_APPS)
  goToFullScreenMessage("This app is not ported to this hardware target yet.");
#else
  replaceActivityWith<ChineseChessMenuActivity>();
#endif
}
#endif  // !CROSSPOINT_PLUGIN_RUNTIME
#endif

#ifdef ENABLE_CHINESE_VERSION
void ActivityManager::goToWeRead() { replaceActivityWith<WeReadActivity>(); }
#ifdef BOARD_HAS_PSRAM
void ActivityManager::goToJjwxc() {
  booksource::ISource* source = booksource::active();
  if (source == nullptr) return;
  std::unique_ptr<Activity> activity = source->newAppActivity(renderer, mappedInput);
  if (!activity) {
    LOG_ERR("ACT", "OOM: book source activity");
    return;
  }
  replaceActivity(std::move(activity));
}
void ActivityManager::goToWebBrowser() {
#if defined(SIMULATOR)
  // The browser needs FreeRTOS task and secure-HTTP APIs the host shim lacks.
  LOG_INF("ACT", "web browser is not available in simulator builds");
#else
  replaceActivityWith<WebBrowserActivity>();
#endif
}
#endif
#endif

void ActivityManager::pushActivity(std::unique_ptr<Activity>&& activity) {
  cancelIdleRender();
  mappedInput.resetHomeButtonInput();
  standbyBackState = StandbyBackState::Idle;
  if (pendingAction.load() != PendingAction::None || pendingActivity) {
    // A transition is already queued -- most often the boot routing's Replace
    // (goToBoot then goHome) or a tab switch. Overwriting it would drop that
    // navigation, and the queued Push would capture whatever is still current:
    // at boot that is the splash, whose render() paints nothing and which has no
    // input loop, so the pushed screen's pop would land on a dead activity with
    // a stale frame. Queue the push behind the pending transition instead.
    if (deferredPush) {
      LOG_ERR("ACT", "pushActivity while another push is deferred; keeping the newest");
    }
    deferredPush = std::move(activity);
    LOG_DBG("ACT", "Push deferred behind a pending activity change");
    return;
  }
  pendingActivity = std::move(activity);
  pendingAction = PendingAction::Push;
}

std::vector<std::string> ActivityManager::debugActivityNames() const {
  std::vector<std::string> out;
  if (currentActivity) out.push_back(currentActivity->debugName());
  for (auto it = stackActivities.rbegin(); it != stackActivities.rend(); ++it)
    if (*it) out.push_back((*it)->debugName());
  return out;
}

bool ActivityManager::hasActivityNamed(const char* name) const {
  if (name == nullptr) return false;
  // ★ debugName() returns const char*; comparing it with == compares pointers.
  // That made the old hasStackedActivity() permanently false (it "worked" only
  // for the foreground test, which wraps the pointer in a std::string first).
  if (currentActivity != nullptr && std::strcmp(currentActivity->debugName(), name) == 0) return true;
  return hasStackedActivity(name);
}

bool ActivityManager::hasStackedActivity(const char* name) const {
  if (name == nullptr) return false;
  return std::any_of(stackActivities.begin(), stackActivities.end(),
                     [name](const auto& activity) {
                       return activity != nullptr && std::strcmp(activity->debugName(), name) == 0;
                     });
}

void ActivityManager::popActivity() {
  cancelIdleRender();
  mappedInput.resetHomeButtonInput();
#if !defined(SIMULATOR)
  // Same one-gesture-one-action rule as push: the finger that activated the
  // previous screen must not also tap the incoming one (popup Cancel, panel
  // Back, library -> reader).
  gpio.clearTouchTapEvent();
  mappedInput.suppressScreenTouch();
#endif
  standbyBackState = StandbyBackState::Idle;
  standbyBackState = StandbyBackState::Idle;
  if (pendingAction.load() != PendingAction::None || pendingActivity) {
    // The activity that asked to pop is already being replaced or popped;
    // honouring this stale request would overwrite the queued transition.
    LOG_DBG("ACT", "Pop ignored: another activity change is already queued");
    return;
  }
  pendingAction = PendingAction::Pop;
}

bool ActivityManager::preventAutoSleep() const { return currentActivity && currentActivity->preventAutoSleep(); }

bool ActivityManager::stackPreventAutoSleep() const {
  return std::any_of(stackActivities.begin(), stackActivities.end(),
                     [](const auto& activity) { return activity->preventAutoSleep(); });
}

bool ActivityManager::isStandbyActivity() const { return currentActivity && currentActivity->name == "Standby"; }
bool ActivityManager::isSleepActivity() const { return currentActivity && currentActivity->name == "Sleep"; }

bool ActivityManager::requiresExclusiveStorageLoop() const {
  return currentActivity && currentActivity->requiresExclusiveStorageLoop();
}

bool ActivityManager::isReaderActivity() const {
  return std::any_of(stackActivities.begin(), stackActivities.end(),
                     [](const auto& activity) { return activity->isReaderActivity(); }) ||
         (currentActivity && currentActivity->isReaderActivity());
}

bool ActivityManager::keepsBluetoothAlive() const {
  return std::any_of(stackActivities.begin(), stackActivities.end(),
                     [](const auto& activity) { return activity->keepsBluetoothAlive(); }) ||
         (currentActivity && currentActivity->keepsBluetoothAlive());
}

bool ActivityManager::deferBluetoothStart() const {
  return std::any_of(stackActivities.begin(), stackActivities.end(),
                     [](const auto& activity) { return activity->deferBluetoothStart(); }) ||
         (currentActivity && currentActivity->deferBluetoothStart());
}

bool ActivityManager::hasExplicitBluetoothOwner() const {
  // "Explicit" = an activity that keeps BLE up for its own sake (Bluetooth
  // settings, key mapping) rather than because a reader sits under it.
  const auto explicitOwner = [](const auto& activity) {
    return activity->keepsBluetoothAlive() && !activity->isReaderActivity();
  };
  return std::any_of(stackActivities.begin(), stackActivities.end(), explicitOwner) ||
         (currentActivity && explicitOwner(currentActivity));
}

bool ActivityManager::handleForcedRefresh() {
  cancelIdleRender();
  return currentActivity && currentActivity->handleForcedRefresh();
}

bool ActivityManager::skipLoopDelay() const { return currentActivity && currentActivity->skipLoopDelay(); }

ScreenshotInfo ActivityManager::getScreenshotInfo() const {
  if (currentActivity) {
    return currentActivity->getScreenshotInfo();
  }
  return {};
}

void ActivityManager::prepareForSleep() {
  RenderLock lock;
  for (const auto& activity : stackActivities) activity->prepareForSleep();
  if (currentActivity) currentActivity->prepareForSleep();
}

void ActivityManager::requestUpdate(bool immediate) {
  cancelIdleRender();
  if (immediate) {
    if (renderTaskHandle) {
      xTaskNotify(renderTaskHandle, 1, eIncrement);
    }
  } else {
    // Deferring the update until current loop is finished
    // This is to avoid multiple updates being requested in the same loop
    requestedUpdate = true;
  }
}
void ActivityManager::requestUpdateAndWait() {
  cancelIdleRender();
  if (!renderTaskHandle) {
    return;
  }

  // Atomic section to perform checks
  taskENTER_CRITICAL(&activityManagerSpinlock);
  auto currTaskHandler = xTaskGetCurrentTaskHandle();
  bool holdingRenderLock = (xSemaphoreGetMutexHolder(renderingMutex) == currTaskHandler);
  bool isRenderTask = (currTaskHandler == renderTaskHandle);
  bool alreadyWaiting = (waitingTaskHandle != nullptr);
  if (!alreadyWaiting && !isRenderTask && !holdingRenderLock) {
    waitingTaskHandle = currTaskHandler;
  }
  taskEXIT_CRITICAL(&activityManagerSpinlock);

  // Render task cannot call requestUpdateAndWait() or it will cause a deadlock
  assert(!isRenderTask && "Render task cannot call requestUpdateAndWait()");

  // There should never be the case where 2 tasks are waiting for a render at the same time
  assert(!alreadyWaiting && "Already waiting for a render to complete");

  // Cannot call while holding RenderLock or it will cause a deadlock
  assert(!holdingRenderLock && "Cannot call requestUpdateAndWait() while holding RenderLock");

  xTaskNotify(renderTaskHandle, 1, eIncrement);
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

void ActivityManager::debugDumpTaskStates() {
#if defined(SIMULATOR)
  // The native shim has no FreeRTOS task table or HAL mutex diagnostics.
  logSerial.printf("TASKS unavailable in simulator builds\n");
  return;
#else
  static const char* kStateNames[] = {"run", "ready", "block", "susp", "del", "invalid"};
  TaskHandle_t holder = xSemaphoreGetMutexHolder(renderingMutex);
  // The task table needs FreeRTOS' trace facility. Read Pico's Arduino core has
  // it on; the Plus sdkconfig did not, so an unconditional call made the shared
  // file unlinkable there (first time this function was ever referenced from the
  // port). The holders below need no such config, so they always print; the
  // table itself is reported as unavailable instead of failing the link.
#if defined(configUSE_TRACE_FACILITY) && (configUSE_TRACE_FACILITY == 1)
  TaskStatus_t tasks[24];
  const UBaseType_t count = uxTaskGetSystemState(tasks, 24, nullptr);
  logSerial.printf("TASKS count=%u renderHolder=%s waiter=%s storageHolder=%s powerHolder=%s\n", (unsigned)count,
                   holder ? pcTaskGetName(holder) : "(none)",
                   waitingTaskHandle ? pcTaskGetName(waitingTaskHandle) : "(none)",
                   HalStorage::getInstance().debugMutexHolderName(), powerManager.debugModeMutexHolderName());
  for (UBaseType_t i = 0; i < count; i++) {
    const char* state = tasks[i].eCurrentState < 6 ? kStateNames[tasks[i].eCurrentState] : "?";
    logSerial.printf("TASK %-20s st=%s prio=%u stackFree=%u\n", tasks[i].pcTaskName, state,
                     (unsigned)tasks[i].uxCurrentPriority, (unsigned)tasks[i].usStackHighWaterMark);
  }
#else
  logSerial.printf("TASKS count=-1 renderHolder=%s waiter=%s storageHolder=%s powerHolder=%s\n",
                   holder ? pcTaskGetName(holder) : "(none)",
                   waitingTaskHandle ? pcTaskGetName(waitingTaskHandle) : "(none)",
                   HalStorage::getInstance().debugMutexHolderName(), powerManager.debugModeMutexHolderName());
  logSerial.printf("TASK table unavailable: FreeRTOS trace facility is off (CONFIG_FREERTOS_USE_TRACE_FACILITY)\n");
#endif
#endif
}

// RenderLock

RenderLock::RenderLock(Mode mode) {
  // ★ Recursive acquisition by the same task is always a bug -- the mutex is not
  // recursive, so the take would block forever and freeze the whole UI (no assert
  // can fire: the take never returns). This happened for real: TextSettingsActivity
  // took the lock in onExit(), which ActivityManager calls while already holding it.
  // The task already has exclusive access, so a nested lock is a no-op that logs;
  // the outer lock still releases on its own scope exit.
  if (mode == Mode::Blocking &&
      xSemaphoreGetMutexHolder(activityManager.renderingMutex) == xTaskGetCurrentTaskHandle()) {
    LOG_ERR("RLCK", "recursive RenderLock on '%s' ignored (the task already holds it)",
            pcTaskGetName(xTaskGetCurrentTaskHandle()));
    isLocked = false;
    return;
  }
  isLocked = xSemaphoreTake(activityManager.renderingMutex, mode == Mode::Try ? 0 : portMAX_DELAY) == pdTRUE;
  assert((mode == Mode::Try || isLocked) && "Blocking render lock acquisition failed");
}

RenderLock::RenderLock(Activity&) : RenderLock(Mode::Blocking) {}

RenderLock::~RenderLock() {
  if (isLocked) {
    xSemaphoreGive(activityManager.renderingMutex);
    isLocked = false;
  }
}

void RenderLock::unlock() {
  if (isLocked) {
    xSemaphoreGive(activityManager.renderingMutex);
    isLocked = false;
  }
}

/**
 *
 * Checks if renderingMutex is busy.
 *
 * @return true if renderingMutex is busy, otherwise false.
 *
 */
bool RenderLock::peek() { return xQueuePeek(activityManager.renderingMutex, NULL, 0) != pdTRUE; };
