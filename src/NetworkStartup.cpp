#include "NetworkStartup.h"
#include "system/SystemExecutor.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalMemory.h>
#include <Logging.h>
#include <NetworkReclaim.h>
#include <StackSafety.h>
#include <WiFi.h>

#if !defined(SIMULATOR)
#include <Arduino.h>  // delay(), used by the gate's bounded waits and the teardown
#include <esp_heap_caps.h>
#include <esp_sntp.h>
#include <esp_memory_utils.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <sdkconfig.h>
#endif

// Only the Arduino target asks the Bluetooth controller for its memory back; the Plus
// port has its own radio stack and does not link these symbols.
#if !defined(SIMULATOR) && !defined(CROSSPOINT_PLUS_PORT)
#include <esp_bt.h>
#endif

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>  // strstr(), used by the bring-up heap dump

#include "BackgroundWork.h"

#include "BleInput.h"
#include "CrossPointSettings.h"
#include "SdCardFontSystem.h"
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
#include "SystemFontPack.h"
#endif
#include "activities/RenderLock.h"

#if defined(CROSSPOINT_PLUS_PORT)
// Port-only: the cellular link aliases WIFI_STA in the Arduino compat layer, so
// releaseRadio() must be able to tell the modem apart from a real station.
#include <PlusCellular.h>
// Port-only: sound feedback warms the BH1098 I2S path at boot, whose DMA
// descriptors sit in the same internal pool esp_wifi_init needs.
#include <plus_audio.h>
#endif

namespace {

// The decision itself lives in lib/Memory/NetworkReclaim.h: a pure header with the
// four thresholds as named constants, host-tested in test/network_reclaim, and
// includable by both ports (it needs no Arduino header on the host). What matters
// here is only *where* the numbers come from.
memory::reclaim::Snapshot readMemorySnapshot() {
#if defined(SIMULATOR)
  // No esp heap caps on the host. Report the boundary of "healthy" rather than
  // zeros, so the simulator takes the same branch as a device with room to spare
  // (test/network_reclaim asserts this tuple stays healthy).
  return memory::reclaim::kHealthySnapshot;
#elif defined(BOARD_HAS_PSRAM) && defined(CONFIG_SPIRAM_USE_MALLOC) && CONFIG_SPIRAM_USE_MALLOC
  constexpr uint32_t INTERNAL_CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  return {heap_caps_get_free_size(MALLOC_CAP_SPIRAM),           // total room for TLS + scratch
          heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),  // the ask fragmentation actually breaks
          heap_caps_get_free_size(INTERNAL_CAPS), heap_caps_get_largest_free_block(INTERNAL_CAPS)};
#else
  return {};
#endif
}

}  // namespace

namespace NetworkStartup {

void logMemory(const char* stage) {
  const auto internal = HalMemory::getInternalHeap();
#if defined(SIMULATOR)
  const HalMemory::HeapStats dma{};  // No hardware DMA heap in the desktop simulator.
#else
  const auto dma = HalMemory::getInternalDmaHeap();
#endif
  const auto psram = HalMemory::getPsramHeap();
  LOG_INF("NET", "%s: internal free=%u largest=%u, DMA free=%u largest=%u, PSRAM free=%u", stage,
          static_cast<unsigned>(internal.freeBytes), static_cast<unsigned>(internal.largestBlockBytes),
          static_cast<unsigned>(dma.freeBytes), static_cast<unsigned>(dma.largestBlockBytes),
          static_cast<unsigned>(psram.freeBytes));
#if !defined(SIMULATOR) && defined(ENABLE_SERIAL_LOG) && LOG_LEVEL >= 2
  // ★ The per-region map, not the aggregate, is what decides whether esp_wifi_init can
  // run. Measured on device: the driver's own error was
  //     wifi:Expected to init 4 rx buffer, actual is 2
  // at an aggregate `DMA free=38615 largest=31732` -- the aggregate said "room to
  // spare" while the driver could place two of its four RX buffers. Any threshold built
  // on the aggregate is therefore measuring the wrong quantity, which is what this file
  // has kept doing. Same call CMD:HEAPINFO uses, restricted to the caps Wi-Fi asks for.
  // Only around a bring-up decision, so the dump stays rare.
  if (stage != nullptr && (strstr(stage, "BLE stop") != nullptr || strstr(stage, "radio") != nullptr ||
                           strstr(stage, "mode failed") != nullptr)) {
    heap_caps_print_heap_info(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  }
#endif
}

// Set when prepare() actually released render memory, cleared once the main loop
// has reloaded it. Kept here rather than in main.cpp because this module is the
// one that took the memory away, and a flag the releaser cannot set is a pairing
// that gets forgotten -- which is exactly how 0.8.2 shipped tofu in every list
// drawn after a network entry.
std::atomic<bool> g_renderMemoryPending{false};
std::atomic<uint32_t> g_renderMemoryArmedAtMs{0};
// Set by releaseRadioDeep(), cleared by a successful bring-up. The two cold-init asks are
// different sizes: the boot init also creates the lwIP/netif side (~42.8 KB total), while a
// re-init after a deep release only pays the driver's own buffers again (measured: the deep
// release returned 24,872 B and the same image then initialised and associated at 38.6 KB
// free, leaving 12.7 KB). The PDF reader deep-releases on entry, so a Wi-Fi entry from it
// lands in this state -- with the boot number in the gate it would be refused although the
// init fits. The Arduino core would then init it anyway (ungated), which is the shape the
// single-owner rule exists to prevent.
std::atomic<bool> g_driverDeepReleased{false};

// The bring-up log must not assume Arduino's API: the Plus port has no
// getCpuFrequencyMhz(), and it never scales down anyway (fixed 240 MHz), so the
// answer there is a constant. readpico's power manager does scale, which is the
// case this line exists to catch.
unsigned cpuFrequencyMhz() {
#if defined(SIMULATOR)
  return 0;
#elif defined(CROSSPOINT_PLUS_PORT)
  return 240;
#else
  return static_cast<unsigned>(getCpuFrequencyMhz());
#endif
}

// Defined further down; prepare() reads it to decide how much of the radio's pool a
// bring-up still has to pay for.
bool stationDriverResident();

void prepare(GfxRenderer& renderer, const PrepareScope scope) {
#if defined(CROSSPOINT_PLUS_PORT)
  // The S31 panel feeder queues and the audio I2S DMA pool share internal RAM;
  // with the full shell the Wi-Fi driver cannot allocate unless the audio
  // channels are gone. A later cue re-creates them on demand. Only a bring-up
  // pays this: an in-app handshake must not cut playback.
  if (scope == PrepareScope::BringUp) plus_audio_release_i2s();
#else
  (void)scope;
#endif
  logMemory("before font reclaim");
  const memory::reclaim::Snapshot before = readMemorySnapshot();
  // ★ The radio's own pool, not PSRAM. Measured on the same AP, same passphrase, same
  // join code: 0.8.7 released the UI faces before the bring-up, left 10.5 KB of
  // DMA-capable internal free after esp_wifi_init, and connected (one 202, then the
  // core's retry succeeded). 0.8.8 kept the faces, left 2.8 KB, and every attempt ended
  // in AUTH_FAIL (202) with no association ever completing. Initialising the driver
  // needs ~42.8 KB; completing SAE / the 4-way exchange needs headroom *on top*, and the
  // fonts are the ~7.5 KB that decides it. Releasing them only when PSRAM is short (the
  // old, PSRAM-only rule) is what changed that outcome; the paired restore already exists.
  const auto radioPool = HalMemory::getInternalDmaHeap();
  constexpr size_t kRadioHandshakeHeadroom = 12 * 1024;
  // A cold bring-up still has to pay esp_wifi_init's ask out of this same pool, so the
  // pool must cover that plus the handshake headroom; a resident driver has already paid
  // it and only needs the headroom. The ask is smaller after a deep release: that path
  // kept the lwIP side and returned only the driver's own ~25 KB (see
  // g_driverDeepReleased).
  constexpr size_t kRadioInitCost = 43 * 1024;
  constexpr size_t kRadioInitCostDeepReleased = 26 * 1024;
  const size_t radioNeed = kRadioHandshakeHeadroom + (stationDriverResident()
                                                          ? 0
                                                          : (g_driverDeepReleased.load(std::memory_order_relaxed)
                                                                 ? kRadioInitCostDeepReleased
                                                                 : kRadioInitCost));
  const bool radioStarved = radioPool.freeBytes < radioNeed;
  if (radioStarved) {
    LOG_INF("NET", "releasing render memory for the radio: DMA-capable internal free=%u B (want %u B)",
            static_cast<unsigned>(radioPool.freeBytes), static_cast<unsigned>(radioNeed));
  }
  if (!radioStarved && !memory::reclaim::shouldReleaseRenderMemory(before)) {
    if (memory::reclaim::internalLooksShort(before)) {
      // DEBUG, once per bring-up: the 0.8.x policy released every UI CJK face here
      // and the trace above shows it could not move this number. The internal
      // shortfall is answered by bleinput::stop() (already run), the one-shot
      // esp_bt_controller_mem_release() and the DMA-pool gate (both in setModeInternal),
      // and, on the Plus port, plus_audio_release_i2s(). Naming it is
      // cheaper than the next reader re-adding it to the release condition.
      LOG_DBG("NET", "internal RAM short (free=%u largest=%u) but PSRAM is healthy; fonts stay loaded",
              static_cast<unsigned>(before.freeInternal),
              static_cast<unsigned>(before.largestInternalBlock));
    }
    return;
  }

  {
    RenderLock lock;
    sdFontSystem.releaseLoadedFont(renderer);
    if (auto* fontCache = renderer.getFontCacheManager()) {
      // clearCache() only drops glyph references; the SD font arenas and the
      // decompressor's resident buffers stay allocated. Those are PSRAM, which is
      // the pool this reclaim is decided on -- not the driver's internal pool (it
      // is released because PSRAM is short, never to feed esp_wifi_init). Same
      // pair the browser makes before its first handshake.
      fontCache->clearCache();
      fontCache->releaseSdFontCaches();
    }
#if defined(CROSSPOINT_SYSTEM_FONT_PACK)
    // Tiered, because the pack faces no longer cost the pool this reclaim is
    // decided on. The fonts' bookkeeping (TtfEpdFont objects) and every glyph
    // arena live in PSRAM now, so tearing the UI faces down returns almost no
    // internal DMA -- it only costs CJK coverage until the restore runs (the
    // tofu windows 0.8.8 showed on every join). Release them only when the
    // internal pool is still below the radio's own need after the SD fonts and
    // caches are gone: a PSRAM-driven reclaim never needs them, and a radio
    // join pays this only when the scan/list has genuinely eaten the reserve.
    const bool tier2Needed =
        radioStarved && HalMemory::getInternalDmaHeap().freeBytes < radioNeed;
    if (tier2Needed && system_font_pack::ready()) {
      LOG_INF("NET", "still short after SD-font reclaim (%u < %u B); releasing UI faces",
              static_cast<unsigned>(HalMemory::getInternalDmaHeap().freeBytes),
              static_cast<unsigned>(radioNeed));
      system_font_pack::releaseFaces(renderer);
    }
#endif
  }
  // Something the UI needs to draw CJK is now gone. Arm the restore; the main
  // loop performs it when the network no longer needs the room (see
  // font_restore::due()). Arming even when the reload later proves impossible is
  // deliberate: the flag is the honest statement that the state is missing.
  g_renderMemoryArmedAtMs.store(static_cast<uint32_t>(millis()), std::memory_order_relaxed);
  g_renderMemoryPending.store(true, std::memory_order_relaxed);
  logMemory("after font reclaim");
  // The reclaim can be complete and still leave the handshake short (the sheet's own
  // scan/list is the measured case). Say so once per bring-up: a field report that
  // carries this line can be read without a second reproduction.
  const auto afterReclaim = HalMemory::getInternalDmaHeap();
  if (afterReclaim.freeBytes < radioNeed) {
    // Below the target is not the same as below the gate: the target carries the full
    // 12 KB handshake budget, the floor is what the bring-up was measured to survive.
    // Only the second one is an error; the first is the number the next field report
    // needs to explain a marginal join.
    const size_t floor = g_driverDeepReleased.load(std::memory_order_relaxed) ? 30 * 1024 : 44 * 1024;
    if (afterReclaim.freeBytes < floor) {
      LOG_ERR("NET", "join headroom below the bring-up floor after reclaim: avail=%u floor=%u target=%u",
              static_cast<unsigned>(afterReclaim.freeBytes), static_cast<unsigned>(floor),
              static_cast<unsigned>(radioNeed));
    } else {
      LOG_INF("NET", "join headroom below target after reclaim: avail=%u target=%u",
              static_cast<unsigned>(afterReclaim.freeBytes), static_cast<unsigned>(radioNeed));
    }
  }
}

namespace {
int g_timeSyncPauseDepth = 0;

// Diagnostic knob, default 0 = the shipping behaviour. It exists because the same
// access point connects from the Plus port and not from here, and the two differ in
// exactly one station-config field (threshold: Arduino's WPA2_PSK floor vs the compat
// layer's WIFI_AUTH_OPEN). Testing that one build per hypothesis costs a flash cycle
// each; a variant index costs one flash in total and is then measurable against the
// real AP with CMD:WIFIJOIN. Never set outside bench commands.
std::atomic<int> g_joinSecurityVariant{0};
// Per-attempt, from the scanned access point's security type (the sheet sets it before
// a join). WPA3-only requires PMF; leaving it required globally would break WPA2-only
// APs, which is why this is a profile and not a constant.
std::atomic<bool> g_joinPmfRequired{false};
std::atomic<int> g_networkHolds{0};
std::atomic<uint32_t> g_lastNetworkActivityMs{0};
std::atomic<bool> g_idleReleaseEnabled{false};
std::atomic<uint32_t> g_psCheckMs{0};
std::atomic<bool> g_psVerified{false};
// Registered at boot by the app entry point so non-Activity callers can reach
// setMode() with the render-memory reclaim intact. May legitimately stay null
// (simulator, ports without the shared boot path).
GfxRenderer* g_registeredRenderer = nullptr;

// Modem sleep is a policy, not a one-shot request.
//
// With PS on, IDF gates PHY power on/off around beacon sleep and that path calls
// `phy_track_pll_init()`, whose `esp_timer_create()` goes through
// `ESP_ERROR_CHECK` -- it aborts the machine when the internal heap cannot satisfy
// the allocation (measured on device: largest free block 820 B, `phy_common.c:118`,
// `ESP_ERR_NO_MEM`).  The timer is created at a moment chosen by the power manager,
// so no call site can guard it.
//
// Asking once at `WiFi.mode()` is not enough and the device proved it:
// `esp_wifi_set_ps()` is rejected before the driver is started, and Arduino's own
// connect path plus `WifiPowerSaveGuard`'s restore both write MIN_MODEM back later.
// So re-assert here, on the idle path that already owns radio policy, and treat "I
// asked for it once" as unverified.
void enforceNoModemSleep(const uint32_t nowMs) {
#if !defined(SIMULATOR)
  const uint32_t last = g_psCheckMs.load(std::memory_order_relaxed);
  if (static_cast<int32_t>(nowMs - last) < 1000) return;  // one driver call per second
  g_psCheckMs.store(nowMs, std::memory_order_relaxed);
  if (WiFi.getMode() == WIFI_MODE_NULL) return;
  wifi_ps_type_t ps = WIFI_PS_MIN_MODEM;
  if (esp_wifi_get_ps(&ps) != ESP_OK) return;  // driver not up yet; try again next tick
  if (ps == WIFI_PS_NONE) {
    // Say it once per radio session: "no error line" is not evidence that a
    // mitigation is in force, and this one had already failed silently once.
    if (!g_psVerified.exchange(true, std::memory_order_relaxed))
      LOG_INF("NET", "modem sleep is off (verified on the idle path)");
    return;
  }
  g_psVerified.store(false, std::memory_order_relaxed);
  if (esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK) {
    LOG_INF("NET", "modem sleep forced off (was %d)", static_cast<int>(ps));
  } else if (WiFi.status() == WL_CONNECTED) {
    LOG_ERR("NET", "cannot disable modem sleep; the PHY PLL timer abort stays possible");
  }
#endif
}
}  // namespace

// Declared below the anonymous namespace that owns these atomics: the accessors
// were first written above it, where `g_renderMemory*`/`g_networkHolds` do not
// exist yet, and the translation unit would not compile.
bool renderMemoryRestorePending() { return g_renderMemoryPending.load(std::memory_order_relaxed); }

uint32_t renderMemoryArmedAtMs() { return g_renderMemoryArmedAtMs.load(std::memory_order_relaxed); }

void rearmRenderMemoryRestore() {
  g_renderMemoryArmedAtMs.store(static_cast<uint32_t>(millis()), std::memory_order_relaxed);
  g_renderMemoryPending.store(true, std::memory_order_relaxed);
}

void clearRenderMemoryRestore() { g_renderMemoryPending.store(false, std::memory_order_relaxed); }

bool networkHeld() { return g_networkHolds.load(std::memory_order_relaxed) > 0; }

void noteActivity() {
  g_lastNetworkActivityMs.store(millis(), std::memory_order_relaxed);
  // Idle auto-release stays off: every teardown variant tried so far panics.
  // g_idleReleaseEnabled.store(true, std::memory_order_relaxed);
}

void hold() {
  g_networkHolds.fetch_add(1, std::memory_order_relaxed);
  noteActivity();
}

void releaseHold() {
  int count = g_networkHolds.load(std::memory_order_relaxed);
  while (count > 0 && !g_networkHolds.compare_exchange_weak(count, count - 1, std::memory_order_relaxed)) {
  }
  // Start the quiet period at the end of the operation, not at its start.
  noteActivity();
}

void pollIdle(const uint32_t nowMs) {
  enforceNoModemSleep(nowMs);
  if (!g_idleReleaseEnabled.load(std::memory_order_relaxed)) return;
  if (WiFi.getMode() == WIFI_MODE_NULL) {
    g_idleReleaseEnabled.store(false, std::memory_order_relaxed);
    return;
  }
  // A web server / AP session owns the radio; never idle it out from under it.
  if ((WiFi.getMode() & WIFI_MODE_AP) != 0) return;
  if (g_networkHolds.load(std::memory_order_relaxed) > 0 || background_work::active()) return;
  const uint8_t timeoutSeconds = SETTINGS.wifiIdleTimeoutSeconds;
  if (timeoutSeconds == 0) return;  // 0 = never auto-release
  const uint32_t last = g_lastNetworkActivityMs.load(std::memory_order_relaxed);
  const int32_t elapsed = static_cast<int32_t>(nowMs - last);
  if (elapsed < static_cast<int32_t>(timeoutSeconds) * 1000) return;
  LOG_INF("NET", "WiFi idle %u s; releasing radio", static_cast<unsigned>(timeoutSeconds));
  releaseRadio();
}

void suspendTimeSync() {
  if (g_timeSyncPauseDepth++ != 0) return;
  halClock.setAutoSyncEnabled(false);
#if !defined(SIMULATOR)
  if (esp_sntp_enabled()) esp_sntp_stop();
#endif
}

void resumeTimeSync() {
  if (g_timeSyncPauseDepth == 0) return;
  if (--g_timeSyncPauseDepth != 0) return;
  halClock.setAutoSyncEnabled(SETTINGS.clockAutoSync != 0);
}

// ---------------------------------------------------------------------------
// Radio ownership -- see the block comment in NetworkStartup.h.
//
// The mutex is created at static-init time the way HalStorage creates its own,
// so no path can reach a radio command before it exists and nothing has to
// remember to initialise it.
// ---------------------------------------------------------------------------
namespace {

constexpr uint32_t kRadioCommandWaitMs = 1500;

struct RadioGate {
#if !defined(SIMULATOR)
  SemaphoreHandle_t mutex = nullptr;
#endif
  // Counted inside the mutex and read without it: the question is "is a command
  // executing right now", and a stale yes only costs one extra poll.
  std::atomic<int> commandDepth{0};
  std::atomic<int> stationClaims{0};
  RadioGate() {
#if !defined(SIMULATOR)
    mutex = xSemaphoreCreateRecursiveMutex();
    assert(mutex != nullptr);
#endif
  }
};

RadioGate g_gate;

// One driver command. Held far shorter than any wait a caller could mistake for
// a hang, and never across prepare()/RenderLock -- that ordering is what would
// make this lock deadlocked instead of merely contended.
class CommandLock {
 public:
  explicit CommandLock(const uint32_t timeoutMs = kRadioCommandWaitMs) {
#if !defined(SIMULATOR)
    if (g_gate.mutex == nullptr) return;
    taken_ = xSemaphoreTakeRecursive(g_gate.mutex, pdMS_TO_TICKS(timeoutMs)) == pdTRUE;
    if (!taken_) {
      // A command holding the gate this long did not return. That is not slow
      // networking and must not be reported as it; proceeding anyway is the
      // lesser evil, because refusing here would turn one wedged caller into a
      // device that can never touch the radio again.
      LOG_ERR("NET", "radio command gate held over %lu ms; proceeding anyway",
              static_cast<unsigned long>(timeoutMs));
      return;
    }
    ++g_gate.commandDepth;
#else
    (void)timeoutMs;
#endif
  }
  CommandLock(const CommandLock&) = delete;
  CommandLock& operator=(const CommandLock&) = delete;
  ~CommandLock() {
#if !defined(SIMULATOR)
    if (!taken_) return;
    --g_gate.commandDepth;
    xSemaphoreGiveRecursive(g_gate.mutex);
#endif
  }

 private:
#if !defined(SIMULATOR)
  bool taken_ = false;
#endif
};

}  // namespace

// ---------------------------------------------------------------------------
// The radio teardown owner
//
// Four public entry points used to spell out their own teardown, and only one of
// them knew that the Plus compat layer maps the cellular modem onto WIFI_STA
// (ports/metalio_plus/components/cpyos_ui/compat/WiFi.cpp:297-309, where
// WIFI_OFF reaches plus_cellular_stop()). So releaseRadio() kept the modem while
// shutdownStation() and powerDownRadio() took it down: leaving WeRead,
// PixelSwitch or AirPage on a 4G unit silently killed the always-on data path.
//
// This is the same shape as the 0.8.0 Wi-Fi closure -- one rule enforced at one
// of N call sites -- so the rule now has one owner. Every level below performs
// the cellular decision exactly once, then runs the level's sequence. The
// sequences themselves were moved here verbatim: their order, their gate and
// their logging are unchanged for the Wi-Fi transport, because this extraction is
// about where the decision lives, not about improving any teardown.
// ---------------------------------------------------------------------------
namespace {

enum class TeardownLevel : uint8_t {
  DropAssociation,     // dropAssociation(): association only
  ReleaseAssociation,  // releaseRadio(): auto-reconnect off, association only
  PowerDown,           // powerDownRadio(): mode off
  ShutdownStation,     // shutdownStation(): disconnect, mode off, driver deinit
  DeepRelease,         // releaseRadioDeep(): storage swap + full teardown
};

// Only the modem branch logs the level name, so this is unused on readpico/the
// simulator; [[maybe_unused]] keeps that explicit instead of relying on how a
// given compiler treats an unused constexpr in an anonymous namespace.
[[maybe_unused]] constexpr const char* teardownLevelName(const TeardownLevel level) {
  switch (level) {
    case TeardownLevel::DropAssociation:
      return "drop-association";
    case TeardownLevel::ReleaseAssociation:
      return "release-association";
    case TeardownLevel::PowerDown:
      return "power-down";
    case TeardownLevel::ShutdownStation:
      return "shutdown-station";
    case TeardownLevel::DeepRelease:
      return "deep-release";
  }
  return "unknown";
}

#if !defined(SIMULATOR)
// One level's driver sequence. Each body is what its public function used to run
// inline, in the same order and behind the same CommandLock.
void runTeardown(const TeardownLevel level) {
  switch (level) {
    case TeardownLevel::DropAssociation: {
      CommandLock lock;
      WiFi.disconnect(false);
      return;
    }
    case TeardownLevel::ReleaseAssociation: {
      if (WiFi.getMode() == WIFI_MODE_NULL) return;
      LOG_INF("NET", "releasing radio (mode=%d)", static_cast<int>(WiFi.getMode()));
      // Drop the association only.  Both esp_wifi_deinit() and WiFi.mode(WIFI_OFF)
      // can tear down state that lwIP still references, and the failure is a panic
      // inside tcpip_thread (`assert xQueueSemaphoreTake ((pxQueue))`, frames
      // sys_mutex_lock <- tcpip_thread, reproduced 2026-11-20 with each variant).
      // Staying associated-but-idle costs power; a dead network stack costs the
      // session, so this stays conservative until a real drain condition exists.
      // Without this the station re-associates within a second (Arduino's
      // auto-reconnect), so the "release" measured status=6 forever.  setMode()
      // turns it back on for the next feature that needs the network.
      {
        CommandLock lock;
        WiFi.setAutoReconnect(false);
#if defined(CROSSPOINT_PLUS_PORT)
        // The S31 driver keeps a *started* station retrying the last SSID every
        // ~500 ms while its scan list is empty. Measured 2026-12-08: after every
        // font install the log filled with "Haven't to connect to a suitable AP
        // now!" for minutes, with no app-level join in between (no "connecting
        // to" line), because the station was still started with a stored SSID.
        // radioOff=true stops the station -- the same guarantee stopStation()
        // gives -- and the compat layer records it, so the next begin() restarts
        // the driver instead of connecting on a stopped one.
        WiFi.disconnect(/*radioOff=*/true);
#else
        WiFi.disconnect(false);
#endif
      }
      LOG_INF("NET", "radio released (association dropped, stack intact), mode=%d",
              static_cast<int>(WiFi.getMode()));
      return;
    }
    case TeardownLevel::PowerDown: {
      CommandLock lock;
      WiFi.mode(WIFI_OFF);
      return;
    }
    case TeardownLevel::ShutdownStation: {
      CommandLock lock;
      // The three calls the screens used to write out by hand, in the same order:
      // the association first (sockets and DHCP close on top of it), then the mode
      // off, then the deinit that Arduino's mode() short-circuits past when it
      // already believes itself off.
      WiFi.disconnect(false);
      delay(100);
      WiFi.mode(WIFI_OFF);
      esp_wifi_deinit();
      return;
    }
    case TeardownLevel::DeepRelease: {
      // Order matters: disconnect drops sockets/DHCP first, mode(WIFI_OFF) stops
      // and deinits the driver and releases the netif, and the explicit
      // esp_wifi_deinit() covers the case where mode() short-circuits because it
      // already believed off.
      // ★ The storage pin (WIFI_STORAGE_RAM before, FLASH after) is the *caller's*
      // prologue, not part of this level: it exists because this path used to run
      // from the render task (PSRAM stack), where an NVS write trips IDF's
      // cache-disabled stack guard. releaseRadioDeep() keeps it, and
      // scripts/tests/test_render_path_no_flash.py checks that ordering.
      // ★ This is a diagnostic/bench path now: the PDF reader stopped using it
      // after a reproducible `Cache error` panic (2026-11-22) and went back to
      // releaseRadio().  CMD:WIFIDEINIT still runs it from the main loop.
      WiFi.disconnect(false, false);  // association only; wifioff=true would re-enter mode()
      WiFi.mode(WIFI_OFF);
      esp_wifi_deinit();
      return;
    }
  }
}
#endif  // !SIMULATOR

// The one place that decides whether a teardown may touch the modem, and the one
// place that runs it. Returns false when the teardown was refused: the caller
// then keeps the link (and, for releaseRadio(), must not claim it was released).
bool teardownRadio(const TeardownLevel level) {
#if defined(CROSSPOINT_PLUS_PORT) && !defined(SIMULATOR)
  // 4G: the compat layer reports the modem link as WIFI_STA (so the Arduino API
  // behaves), which means WIFI_OFF and disconnect(radioOff=true) reach
  // plus_cellular_stop(). The modem is the configured transport and the boot path
  // started it, so no teardown level may take it down. Guarded by the port macro:
  // readpico has no modem and this whole block compiles out.
  if (plus_cellular_active()) {
    LOG_INF("NET", "radio teardown (%s): cellular link active, keeping the modem", teardownLevelName(level));
    return false;
  }
#else
  (void)level;
#endif
#if defined(SIMULATOR)
  return true;  // no driver under the native stub; every level is a no-op there
#else
  runTeardown(level);
  return true;
#endif
}

}  // namespace

// ---------------------------------------------------------------------------
// Radio event clock -- see the block comment in NetworkStartup.h.
//
// Two implementations, one interface. On the Arduino targets this module counts
// the disconnect events itself; on the Plus port the compat layer already receives
// the 802.11 reason and counts them, and latches both (it used to log the reason
// and drop it, which is why a failed association there could only say "connect
// failed"). The port's values are returned through WiFi.disconnectEvents() /
// WiFi.lastDisconnectReason(); nothing is duplicated on this side.
// ---------------------------------------------------------------------------
namespace {

#if !defined(SIMULATOR) && !defined(CROSSPOINT_PLUS_PORT)
std::atomic<uint32_t> g_staDisconnectEvents{0};
std::atomic<uint8_t> g_lastDisconnectReason{0};

void ensureRadioEventClock() {
  static bool installed = false;
  if (installed) return;
  installed = true;
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
      const uint8_t reason = static_cast<uint8_t>(info.wifi_sta_disconnected.reason);
      g_lastDisconnectReason.store(reason, std::memory_order_relaxed);
      g_staDisconnectEvents.fetch_add(1, std::memory_order_relaxed);
      LOG_DBG("NET", "station disconnected reason=%u events=%u", static_cast<unsigned>(reason),
              static_cast<unsigned>(g_staDisconnectEvents.load(std::memory_order_relaxed)));
    }
  });
}
#else
// Simulator: no radio at all. Plus: the compat layer owns the handler and latches
// the reason and the count in its own WiFi.cpp, so there is nothing to install
// here -- installing a second Arduino-style handler on that port would count the
// same event twice.
void ensureRadioEventClock() {}
#endif

}  // namespace

bool tracksRadioEvents() {
#if defined(SIMULATOR)
  // No radio, so no event can ever date an attempt; wifi_attempt keeps its old
  // "never fail early" behaviour on a count that would always read zero.
  return false;
#else
  return true;
#endif
}

wifi_attempt::Snapshot radioSnapshot() {
  ensureRadioEventClock();
  wifi_attempt::Snapshot snap;
#if defined(SIMULATOR)
  snap.status = wifi_attempt::kStatusDisconnected;
#else
  snap.status = static_cast<int>(WiFi.status());
#if defined(CROSSPOINT_PLUS_PORT)
  snap.disconnectEvents = WiFi.disconnectEvents();
#else
  snap.disconnectEvents = g_staDisconnectEvents.load(std::memory_order_relaxed);
#endif
#endif
  return snap;
}

uint8_t lastDisconnectReason() {
#if defined(SIMULATOR)
  return 0;
#elif defined(CROSSPOINT_PLUS_PORT)
  // The port latches it; clamping into uint8_t is intentional because every
  // consumer compares against 802.11 reason codes.
  return static_cast<uint8_t>(WiFi.lastDisconnectReason());
#else
  return g_lastDisconnectReason.load(std::memory_order_relaxed);
#endif
}

namespace {
// The last join's verdict, recorded by joinStation(). Three scalars rather than a
// struct so the reader can never see a half-updated tuple that mixes two attempts.
std::atomic<int> g_lastJoinStatus{wifi_attempt::kStatusDisconnected};
std::atomic<uint8_t> g_lastJoinReason{0};
std::atomic<uint32_t> g_lastJoinEvents{0};

// Whether the Arduino core is currently allowed to re-issue a join by itself
// (libraries/WiFi/src/STA.cpp:159-170). True from the first join onward, because
// setMode() turns the flag on for every session; false while a caller has asked
// for a quiet driver. The Plus compat layer has no such loop (its
// setAutoReconnect() is a no-op), so this stays false there and both helpers
// compile out to nothing.
#if !defined(SIMULATOR) && !defined(CROSSPOINT_PLUS_PORT)
std::atomic<bool> g_coreReconnectLive{false};
#endif
}  // namespace

bool stationDriverResident() {
#if defined(SIMULATOR)
  return false;
#else
  // Asked of the driver rather than tracked in a flag of our own: the core deinits on
  // paths this module does not own, and a stale "resident" answer would silence the
  // only gate that protects esp_wifi_init.
  //
  // ★ Two probes OR-ed, because the question is "has esp_wifi_init been paid", and
  // started-ness is not that question. parkRadioForLightSleep() calls esp_wifi_stop()
  // -- deliberately, since it keeps the driver initialised while dropping the RF -- so a
  // probe that also answers NOT_STARTED would report "no driver" on a device whose
  // ~40 KB is very much still spent. On that reading the cold bring-up gate below would
  // refuse every join after the first light sleep, which is the 0.8.x bug this file keeps
  // re-discovering wearing a different hat. `esp_wifi_get_channel()`'s documented
  // contract names only ESP_ERR_WIFI_NOT_INIT, and `esp_wifi_get_config()` does the same,
  // but only the second is unambiguous about a stopped station, so both are asked and
  // either answer settles it.
  //
  // Both take plain IDF types: the Plus compat layer renames IDF's wifi_mode_t
  // (compat/WiFi.h:8), so an API whose argument is that enum would not compile on that
  // port -- the wl_status_t trap of 0.8.8 all over again, buildable on readpico and
  // broken on the other target.
  // Read-only queries, so no CommandLock (this is called from the UI task to classify a
  // failure, and the lock has a bounded wait).
  uint8_t primary = 0;
  wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
  if (esp_wifi_get_channel(&primary, &second) == ESP_OK) return true;
  wifi_config_t conf{};
  return esp_wifi_get_config(WIFI_IF_STA, &conf) == ESP_OK;
#endif
}

bool stationAssociated() {
#if defined(SIMULATOR)
  return false;
#else
  // Read-only driver query, so no CommandLock (see stationDriverResident).
  // ESP_ERR_WIFI_CONN means the station interface is not initialised and
  // ESP_ERR_WIFI_NOT_CONNECT that it is down -- anything but ESP_OK is "no link".
  wifi_ap_record_t ap{};
  return esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
#endif
}

wifi_attempt::Phase stationPhase(const wifi_attempt::Snapshot& attemptStart) {
  const wifi_attempt::Snapshot now = radioSnapshot();
#if defined(SIMULATOR) || defined(CROSSPOINT_PLUS_PORT)
  // On the simulator nothing is ever live; on the Plus port the compat layer
  // counts its own events and returns a live status, so a stored failure there is
  // this attempt's by construction.
  constexpr bool kAnyFailureIsLive = true;
#else
  const bool kAnyFailureIsLive =
      wifi_attempt::polledFailureIsLive(attemptStart, now, tracksRadioEvents());
#endif
  return wifi_attempt::phaseFrom(now.status, stationAssociated(), kAnyFailureIsLive);
}

bool suspendCoreReconnect() {
#if defined(SIMULATOR) || defined(CROSSPOINT_PLUS_PORT)
  return true;
#else
  if (!g_coreReconnectLive.exchange(false, std::memory_order_relaxed)) return true;  // already quiet
  CommandLock lock;
  WiFi.setAutoReconnect(false);
  return true;
#endif
}

void resumeCoreReconnect() {
#if defined(SIMULATOR) || defined(CROSSPOINT_PLUS_PORT)
  return;
#else
  if (g_coreReconnectLive.exchange(true, std::memory_order_relaxed)) return;  // nothing was suspended
  // The driver may have gone down in the meantime; setMode() re-asserts
  // setAutoReconnect(true) for the next session, so there is nothing to restore.
  if (WiFi.getMode() == WIFI_MODE_NULL) return;
  CommandLock lock;
  WiFi.setAutoReconnect(true);
#endif
}

const char* lastFailureDetail() {
  // Fixed buffer, no allocation, no lock. It is written on the network worker once
  // per association and read from the UI task; a torn value would cost one
  // misleading log line, never state. Cheap enough to call on every redraw.
  //
  // `dma=` is the pool the SAE / 4-way exchange needs headroom in. Measured: the same
  // AP connects at 7.9-11 KB and fails with AUTH_FAIL (202) at 4.4-5.4 KB, so a
  // field report that carries this number can be told apart from an AP rejection
  // without a reproduction.
  static char detail[80];
  snprintf(detail, sizeof(detail), "wifi=%d reason=%u events=%u dma=%u",
           g_lastJoinStatus.load(std::memory_order_relaxed),
           static_cast<unsigned>(g_lastJoinReason.load(std::memory_order_relaxed)),
           static_cast<unsigned>(g_lastJoinEvents.load(std::memory_order_relaxed)),
           static_cast<unsigned>(HalMemory::getInternalDmaHeap().freeBytes));
  return detail;
}

// Restart the station in place. Lives in this module because every join goes
// through it -- the sheet, the standby silent reconnect and the background cache
// queue. 0.8.x keeps the driver resident between sessions (releaseRadio() only
// drops the association; mode(OFF)/deinit panicked inside tcpip_thread on
// 2026-11-20), so WiFi.mode(WIFI_STA) short-circuits and one driver-level refusal
// is inherited byte-for-byte by every later attempt. A recovery that only the
// sheet runs leaves the other two paths -- which is how "re-cache silently
// returns home" survived. stop()/start() rebuild the driver without touching the
// lwIP-referenced mode.
bool recoverStationInternal() {
#if defined(SIMULATOR) || defined(CROSSPOINT_PLUS_PORT)
  return false;  // the compat layer owns the link; nothing to restart here
#else
  CommandLock lock;
  const bool autoReconnectWas = WiFi.getAutoReconnect();
  WiFi.setAutoReconnect(false);
  const esp_err_t disconnectErr = esp_wifi_disconnect();
  const esp_err_t stopErr = esp_wifi_stop();
  delay(150);
  const esp_err_t startErr = esp_wifi_start();
  const uint32_t freeInternal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  LOG_INF("NET", "station reset: disconnect=%d stop=%d start=%d mode=%d free=%u", static_cast<int>(disconnectErr),
          static_cast<int>(stopErr), static_cast<int>(startErr), static_cast<int>(WiFi.getMode()),
          static_cast<unsigned>(freeInternal));
  if (startErr == ESP_OK) {
    noteActivity();
    return true;
  }
  // A failed reset must not leave the session with auto-reconnect disabled: every
  // later candidate would then depend on an explicit begin() in that same screen.
  WiFi.setAutoReconnect(autoReconnectWas);
  LOG_ERR("NET", "station reset failed: start=%d", static_cast<int>(startErr));
  return false;
#endif
}


bool radioCommandActive() { return g_gate.commandDepth.load(std::memory_order_relaxed) > 0; }

bool stationClaimed() { return g_gate.stationClaims.load(std::memory_order_relaxed) > 0; }

// Deliberately only the command test, not the claim: pollIdle() re-asserts
// "modem sleep off" once a second, and a screen may hold a claim for minutes
// while a user reads a network list. Gating it on the claim would silently stop
// re-asserting the policy -- the failure mode AGENTS section 85.2 already caught
// once ("no error line" is not evidence a mitigation is in force). An
// interleaved esp_wifi_set_ps() at worst returns ESP_ERR_WIFI_STATE and the next
// second's pass asks again, which is recoverable.
bool radioIdle() { return !radioCommandActive(); }

bool waitForRadioQuiet(const uint32_t timeoutMs) {
#if defined(SIMULATOR)
  (void)timeoutMs;
  return true;
#else
  const uint32_t start = millis();
  while (radioCommandActive()) {
    if (static_cast<uint32_t>(millis() - start) >= timeoutMs) return false;
    delay(10);
  }
  return true;
#endif
}

void claimStation(const uint32_t quietTimeoutMs) {
  // Wait for an in-flight command before claiming so the sequence starts on a
  // quiet driver; the claim itself is never refused, because a screen must not
  // lose the station to a queue.
  if (!waitForRadioQuiet(quietTimeoutMs)) {
    LOG_INF("NET", "station claimed while a radio command was still executing");
  }
  ++g_gate.stationClaims;
}

void releaseStation() {
  // Clamped, and the imbalance is reported: releasing a station nobody holds
  // would leave background work believing a screen still owns it, which is the
  // silent direction of this bug -- a queue parked for the rest of the session
  // looks exactly like a network problem.
  if (g_gate.stationClaims.load(std::memory_order_relaxed) <= 0) {
    LOG_ERR("NET", "station release with no claim held; ignoring");
    return;
  }
  --g_gate.stationClaims;
}

StationClaim::StationClaim(const uint32_t quietTimeoutMs) { claimStation(quietTimeoutMs); }

StationClaim::~StationClaim() { releaseStation(); }

#if !defined(SIMULATOR) && !defined(CROSSPOINT_PLUS_PORT)
namespace {

// The Arduino core writes a memset()ed `wifi_config_t`, which leaves
// `sae_pwe_h2e` at WPA3_SAE_PWE_UNSPECIFIED (0) even though the driver documents its
// own default as BOTH (esp_wifi_types_generic.h:576 -- and note that comment says
// "Default value :2", while the enum at :506-509 counts UNSPECIFIED=0, HUNT_AND_PECK=1,
// HASH_TO_ELEMENT=2, BOTH=3, so Espressif's number is off by one; read back on device
// this field comes back as 3). Against an access point that only accepts
// hash-to-element, SAE then fails and the AP answers with an
// authentication rejection -- a correct passphrase rejected as if it were wrong, which
// is the single most confusing failure this target produces. Restoring the documented
// default is not a security relaxation: it is the value the driver would have used had
// the core not overwritten it. The Plus port has set these fields explicitly since it
// was written (ports/metalio_plus/components/cpyos_ui/compat/WiFi.cpp:285-292), which
// is one reason the same access point works there and not here.
//
// ★ Measured 2026-12-04: this restore does take effect (`read back: sae_pwe=3
// pmf_capable=1 pmf_required=0 threshold=3`), and the AP still answered reason 202
// after a successful association. So the WPA3 parameter is *not* what was rejecting
// this network -- the field is worth having (it is the documented default and the Plus
// sets it) but it must not be sold as the fix for a 202.
//
// The threshold is deliberately left as the core set it (WPA2_PSK): that is a security
// floor, not a default the core clobbered, and lowering it is a decision this file does
// not make silently.
void restoreStationSecurityDefaults(const char* ssid, const char* password) {
  wifi_config_t conf{};
  const esp_err_t getErr = esp_wifi_get_config(WIFI_IF_STA, &conf);
  if (getErr != ESP_OK) {
    LOG_ERR("NET", "cannot read back the station config, leaving it as the core wrote it: %d",
            static_cast<int>(getErr));
    return;
  }
  // Re-assert the credentials after the read. This function is a read-modify-write of
  // the whole wifi_config_t, so anything the read does NOT hand back is silently erased
  // by the write. A passphrase is exactly the field a driver may refuse to disclose, and
  // erasing it turns a correct password into `reason=202` on every join -- a failure that
  // looks identical to a wrong passphrase and that the Plus port (which writes its
  // config once, never read-modify-write) cannot have. Cheap insurance: copy the two
  // fields the caller already knows.
  const size_t pwBefore = strlen(reinterpret_cast<const char*>(conf.sta.password));
  memset(conf.sta.ssid, 0, sizeof(conf.sta.ssid));
  memset(conf.sta.password, 0, sizeof(conf.sta.password));
  if (ssid != nullptr) {
    strncpy(reinterpret_cast<char*>(conf.sta.ssid), ssid, sizeof(conf.sta.ssid) - 1);
  }
  if (password != nullptr) {
    strncpy(reinterpret_cast<char*>(conf.sta.password), password, sizeof(conf.sta.password) - 1);
  }
  conf.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
  conf.sta.pmf_cfg.capable = true;
  conf.sta.pmf_cfg.required = g_joinPmfRequired.load(std::memory_order_relaxed);
  // Bench-only variants (CMD:WIFIJOIN); 0 is the shipping configuration above. They
  // answer one question the code cannot: which field the AP actually rejects. The Plus
  // port runs threshold=OPEN and connects to this same access point, so variant 1 is the
  // direct A/B rather than a guess.
  const int variant = g_joinSecurityVariant.load(std::memory_order_relaxed);
  switch (variant) {
    case 1: conf.sta.threshold.authmode = WIFI_AUTH_OPEN; break;
    case 2: conf.sta.pmf_cfg.required = true; break;
    case 3: conf.sta.sae_pwe_h2e = WPA3_SAE_PWE_HASH_TO_ELEMENT; break;
    case 4: conf.sta.sae_pwe_h2e = WPA3_SAE_PWE_HUNT_AND_PECK; break;
    case 5: conf.sta.sae_pwe_h2e = WPA3_SAE_PWE_UNSPECIFIED; break;
    case 6:
      conf.sta.threshold.authmode = WIFI_AUTH_OPEN;
      conf.sta.sae_pwe_h2e = WPA3_SAE_PWE_HASH_TO_ELEMENT;
      break;
    case 8:
      // No PMF at all, the way a WPA2-only stack behaves. If an AP requires PMF this
      // must fail with a different reason than capable-but-not-required (variant 0),
      // which is how to tell "AP wants 802.11w" from "AP dislikes our RSN capabilities".
      conf.sta.pmf_cfg.capable = false;
      conf.sta.pmf_cfg.required = false;
      break;
    case 9:
      // The combination a WPA3-transition AP with PMF *enforced* needs, and the one the
      // single-field sweep could not reach: SAE hashing fixed at H2E and PMF required.
      conf.sta.pmf_cfg.required = true;
      conf.sta.sae_pwe_h2e = WPA3_SAE_PWE_HASH_TO_ELEMENT;
      break;
    case 15:
      // Force SAE: the station's threshold is a floor, and the driver refuses anything
      // below WPA2_PSK (measured: writing OPEN reads back as 3). Raising it is the one
      // direction that is left -- if this AP is really WPA3 for the BSS and its WPA2
      // compatibility side is what is rejecting, this is what makes the station ask for
      // SAE instead of PSK.
      conf.sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
      break;
    case 16:
      // Exactly the mode the beacon advertises (auth 7 = WPA2_WPA3_PSK).
      conf.sta.threshold.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
      break;
    case 17:
      // SAE requires PMF by the standard; ask for both together.
      conf.sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
      conf.sta.pmf_cfg.required = true;
      break;
    case 13:
      // The sheet sets WiFi.setScanMethod(ALL_CHANNEL_SCAN) + sort by signal before a join.
      // With several BSSIDs under one SSID that selection can land on a different one than
      // the fast scan used to, so this variant restores the framework's default selection
      // and leaves everything else alone.
      conf.sta.scan_method = WIFI_FAST_SCAN;
      conf.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
      break;
    default: break;
  }
  const esp_err_t setErr = esp_wifi_set_config(WIFI_IF_STA, &conf);
  // 802.11ax is deliberately NOT among the variants: this SoC has no HE at all
  // (CONFIG_SOC_WIFI_HE_SUPPORT is not even defined for esp32s3, while the *working*
  // Plus port has it =y). HE therefore cannot be what differs, and writing an
  // unsupported bit into the protocol mask on every join would be a guess with a
  // side effect. Checked before it was shipped, not after.
  // Read the answer back rather than printing what was handed in: this line is the only
  // evidence of what the station will actually offer, and `set=0` plus a driver that
  // ignored the field would otherwise be indistinguishable from success.
  wifi_config_t check{};
  const esp_err_t readErr = esp_wifi_get_config(WIFI_IF_STA, &check);
  if (readErr == ESP_OK) {
    // pwlen-* is length only: it proves whether the driver disclosed the passphrase on
    // the read (before) and how long the value we wrote back is (after). A zero `after`
    // with a non-zero `before` would be this function eating the password.
    const size_t pwAfter = strlen(reinterpret_cast<const char*>(check.sta.password));
    LOG_INF("NET",
            "station security (read back): sae_pwe=%d pmf_capable=%d pmf_required=%d threshold=%d set=%d "
            "variant=%d pwlen-before=%zu pwlen-after=%zu",
            static_cast<int>(check.sta.sae_pwe_h2e), static_cast<int>(check.sta.pmf_cfg.capable),
            static_cast<int>(check.sta.pmf_cfg.required), static_cast<int>(check.sta.threshold.authmode),
            static_cast<int>(setErr), variant, pwBefore, pwAfter);
  } else {
    LOG_INF("NET", "station security parameters written (sae_pwe=BOTH pmf_capable=1) but unreadable: set=%d get=%d",
            static_cast<int>(setErr), static_cast<int>(readErr));
  }
}

// One join, issued the same way for every caller (sheet, standby candidate loop,
// background cache queue) and always under the caller's CommandLock.
int issueJoin(const char* ssid, const char* password, const bool connect) {
  // Configure first, connect second: esp_wifi_connect() reads the config when it builds
  // the SAE exchange, so the parameters above have to be in place before it runs.
  // int, not wl_status_t: the Plus compatibility layer's begin() returns int and an int
  // does not convert implicitly to an unscoped enum, so naming the enum type here would
  // break that target while compiling fine on Arduino.
  const int configured = WiFi.begin(ssid, (password != nullptr && password[0] != '\0') ? password : nullptr,
                                    /*channel=*/0, /*bssid=*/nullptr, /*connect=*/false);
  if (configured == static_cast<int>(WL_CONNECT_FAILED)) return configured;
  // Bisect 10 leaves the station exactly as the Arduino core wrote it: our restore is a
  // read-modify-write added to fix WPA3, and the report that "this AP used to work" makes
  // it the prime suspect in a regression.
  if (g_joinSecurityVariant.load(std::memory_order_relaxed) == 10) {
    LOG_INF("NET", "bisect 10: leaving the core's station config untouched");
  } else {
    restoreStationSecurityDefaults(ssid, password);
  }
  if (!connect) return configured;
  const esp_err_t err = esp_wifi_connect();
  if (err != ESP_OK) {
    // A refusal here is the driver saying it is mid-something-else; the caller reads
    // WL_CONNECT_FAILED with no new event as "never put on the air" and recovers.
    LOG_ERR("NET", "station connect refused: %d", static_cast<int>(err));
    return static_cast<int>(WL_CONNECT_FAILED);
  }
  return configured;
}

}  // namespace
#endif  // !SIMULATOR && !CROSSPOINT_PLUS_PORT

int joinStation(const char* ssid, const char* password, const bool connect) {
#if defined(SIMULATOR)
  (void)ssid;
  (void)password;
  (void)connect;
  return static_cast<int>(WL_DISCONNECTED);
#else
  if (ssid == nullptr || ssid[0] == '\0') return static_cast<int>(WL_DISCONNECTED);
  // Bisect 14: the join exactly as the Arduino core does it, with none of this module's
  // additions -- no pre-join start, no security rewrite, no manual esp_wifi_connect. This
  // is the shape the firmware had before the radio-owner rewrite; if it associates while
  // the wrapped path does not, the regression is here and not in the air.
  if (g_joinSecurityVariant.load(std::memory_order_relaxed) == 14) {
    LOG_INF("NET", "bisect 14: joining through WiFi.begin() with no added steps");
    CommandLock lock;
    return WiFi.begin(ssid, password);
  }
  ensureRadioEventClock();
  const wifi_attempt::Snapshot before = radioSnapshot();
  int status;
  {
    CommandLock lock;
#if !defined(CROSSPOINT_PLUS_PORT)
    // `STAClass::connect()` opens with `if (connected()) disconnect(true, 1000)`, and
    // that first argument is wifioff -- it takes the *mode* down. The next bring-up then
    // has to re-pay esp_wifi_init's ~43 KB, which a reader's internal heap cannot: the
    // measured state on this target was 6.4 KB free with the panel asking the same pool
    // for 45 KB of DMA. That refusal is what the sheet prints as 「station init」, and it
    // is self-inflicted: dropping the association with wifioff=false keeps the driver
    // allocated and removes the destructive branch entirely.
    const int bisectVariant = g_joinSecurityVariant.load(std::memory_order_relaxed);
    if (bisectVariant == 12) {
      LOG_INF("NET", "bisect 12: not dropping a live association before the join");
    } else if (WiFi.status() == WL_CONNECTED) {
      LOG_INF("NET", "a link was live before the join; dropping the association, not the radio");
      WiFi.disconnect(false);
    }
    // Prevention, not repair: whatever stopped the driver earlier, a join cannot
    // be issued on a stopped station if every join starts it first. The call is
    // idempotent -- ESP_OK when already started -- so it only costs a driver call.
    // Bisect 11 skips this: it is one of ours (added with the teardown-class work) and a
    // regression hunt has to be able to remove it without a rebuild.
    esp_err_t startErr = ESP_OK;
    if (bisectVariant == 11) {
      LOG_INF("NET", "bisect 11: not starting the station before the join");
    } else {
      startErr = esp_wifi_start();
    }
    if (startErr != ESP_OK) {
      LOG_ERR("NET", "station start before join failed: %d", static_cast<int>(startErr));
    }
    status = issueJoin(ssid, password, connect);
#else
    // The compat layer owns this sequence: its begin() blocks until it has an address,
    // sets its own WPA3 parameters, and treats connect=false as "start the attach" --
    // routing it through the helper above would change what that port does.
    status = WiFi.begin(ssid, (password != nullptr && password[0] != '\0') ? password : nullptr,
                        /*channel=*/0, /*bssid=*/nullptr, connect);
#endif
  }
  if (connect) {
    // From this point the core owns a retry loop we did not ask for: a join that
    // ends on a reconnectable reason makes it call disconnect()+connect() again
    // from the event task. Callers that need a quiet driver (the sheet's scan)
    // suspend it through suspendCoreReconnect() instead of discovering it busy.
#if !defined(SIMULATOR) && !defined(CROSSPOINT_PLUS_PORT)
    g_coreReconnectLive.store(true, std::memory_order_relaxed);
#endif
  }
  if (connect && tracksRadioEvents() && status == static_cast<int>(WL_CONNECT_FAILED)) {
    // A join that failed without a single radio event was never put on the air:
    // the driver refused to start it. That refusal is sticky while the driver
    // stays up, so restart the station and issue the join again -- once, here,
    // for every caller (sheet, silent connect, cache queue). Nothing else in the
    // tree has to know this rule.
    const wifi_attempt::Snapshot after = radioSnapshot();
    if (after.disconnectEvents == before.disconnectEvents) {
      LOG_ERR("NET", "join refused without a radio event; restarting the station and retrying once");
      if (recoverStationInternal()) {
        CommandLock lock;
        WiFi.setAutoReconnect(true);
        WiFi.setSleep(false);
#if defined(CROSSPOINT_PLUS_PORT)
        status = WiFi.begin(ssid, (password != nullptr && password[0] != '\0') ? password : nullptr,
                            /*channel=*/0, /*bssid=*/nullptr, connect);
#else
        status = issueJoin(ssid, password, connect);
#endif
      }
      LOG_INF("NET", "join retry after a station reset: status=%d", status);
    }
  }
  // Record the verdict for lastFailureDetail(): one write per join, on every path,
  // so the accessor can say "the last attempt ended with status X because of
  // reason Y after N disconnect events" without the caller reconstructing it.
  g_lastJoinStatus.store(status, std::memory_order_relaxed);
  g_lastJoinReason.store(lastDisconnectReason(), std::memory_order_relaxed);
  g_lastJoinEvents.store(radioSnapshot().disconnectEvents, std::memory_order_relaxed);
  return status;
#endif
}

bool scanStationAsync() {
#if defined(SIMULATOR)
  return true;
#else
  CommandLock lock;
  return WiFi.scanNetworks(true) != WIFI_SCAN_FAILED;
#endif
}

void dropAssociation() {
#if !defined(SIMULATOR)
  teardownRadio(TeardownLevel::DropAssociation);
#endif
}

void requestNoModemSleep() {
#if !defined(SIMULATOR)
  CommandLock lock;
  // WiFi.setSleep(false) is esp_wifi_set_ps(): a driver command. Rejected while
  // the driver is down, which is why this is a request and not a guarantee --
  // enforceNoModemSleep() on the idle path is the guarantee.
  WiFi.setSleep(false);
#endif
}

void stopStation() {
#if !defined(SIMULATOR)
  CommandLock lock;
  // The station stops, the driver stays allocated: this is the level a screen uses
  // when it wants the radio quiet without paying a cold esp_wifi_init to start
  // again. Reaching for esp_wifi_stop() here from a screen put this command outside
  // the gate, which is the class of interleaving the gate exists for.
  const esp_err_t err = esp_wifi_stop();
  if (err != ESP_OK) LOG_ERR("NET", "station stop failed: %d", static_cast<int>(err));
#endif
}

namespace {

std::atomic<int> gSystemJobOutcome{0};

void shutdownStationInline() {
#if !defined(SIMULATOR)
  // Sequence, gate and logging live in runTeardown(); the cellular decision is
  // made once, there, for every level (see the owner block above).
  teardownRadio(TeardownLevel::ShutdownStation);
  // The session ends here, so the SNTP hold setMode() took must go with it: the
  // hold is owned by the *session*, not by the mode value a caller happens to see.
#endif
  resumeTimeSync();
}

void powerDownRadioInline() {
#if !defined(SIMULATOR)
  teardownRadio(TeardownLevel::PowerDown);
#endif
  resumeTimeSync();
}

void shutdownStationWork(void*) {
  shutdownStationInline();
  gSystemJobOutcome.store(1, std::memory_order_release);
}

void powerDownRadioWork(void*) {
  powerDownRadioInline();
  gSystemJobOutcome.store(1, std::memory_order_release);
}

void releaseRadioDeepWork(void*);

}  // namespace

bool releaseRadioDeepInline();

void shutdownStation() {
  if (system_executor::onExecutorTask()) {
    shutdownStationInline();
    return;
  }
  gSystemJobOutcome.store(0, std::memory_order_release);
  const contracts::Result result = system_executor::run(shutdownStationWork, nullptr, 5000);
  if (!result.ok()) {
    LOG_ERR("NET", "shutdownStation submitted off the system executor: %s", result.detail ? result.detail : "");
  }
}

void powerDownRadio() {
  if (system_executor::onExecutorTask()) {
    powerDownRadioInline();
    return;
  }
  gSystemJobOutcome.store(0, std::memory_order_release);
  const contracts::Result result = system_executor::run(powerDownRadioWork, nullptr, 5000);
  if (!result.ok()) {
    LOG_ERR("NET", "powerDownRadio submitted off the system executor: %s", result.detail ? result.detail : "");
  }
}

void releaseRadio() {
  g_idleReleaseEnabled.store(false, std::memory_order_relaxed);
  // New radio session: the next verified tick has to say so again.
  g_psVerified.store(false, std::memory_order_relaxed);
  g_psCheckMs.store(0, std::memory_order_relaxed);
  g_lastNetworkActivityMs.store(millis(), std::memory_order_relaxed);
#if !defined(SIMULATOR)
  // A background worker or the standby loop is using the station. Dropping the
  // association here would tear the join out from under it (its next request
  // fails and the queue parks as NeedsWifi with no message). Defer to the idle
  // path, which re-checks the claim before releasing.
  if (stationClaimed() || networkHeld() || background_work::active()) {
    LOG_INF("NET", "releaseRadio: a station claim is live; keeping the association");
    g_idleReleaseEnabled.store(SETTINGS.wifiIdleTimeoutSeconds != 0, std::memory_order_relaxed);
    return;
  }
  // Session-scoped SNTP hold: release ends the session on every path below,
  // including the cellular early return and the already-NULL mode.
  resumeTimeSync();
  if (WiFi.getMode() == WIFI_MODE_NULL) return;
  // Was an inline cellular check plus an inline disconnect. Both now live in the
  // teardown owner, so a 4G unit keeps its modem here for the same single reason
  // it does in shutdownStation()/powerDownRadio().
  teardownRadio(TeardownLevel::ReleaseAssociation);
#endif
}

static bool gDeepReleasePending = false;

// Light-sleep parking state. The driver is stopped, not deinitialised: the
// station object (and its netifs) survive, so nothing lwIP still references is
// torn down. Only park() sets the flag, so resume() cannot start a driver a
// screen deliberately left off.
static bool g_radioParkedForLightSleep = false;
static bool g_autoReconnectBeforePark = true;

bool radioInUse() {
#if defined(SIMULATOR)
  return false;
#else
  if (stationClaimed() || networkHeld() || background_work::active() || radioCommandActive()) return true;
#if defined(CROSSPOINT_PLUS_PORT)
  // The cellular transport aliases the station; stopping it would cut the data
  // path the device is configured to use.
  if (plus_cellular_active()) return true;
#endif
  return WiFi.status() == WL_CONNECTED;
#endif
}

bool parkRadioForLightSleep() {
#if defined(SIMULATOR)
  return true;
#else
  if (WiFi.getMode() == WIFI_MODE_NULL) return true;
  if (radioInUse()) return false;
  CommandLock lock;
#if !defined(CROSSPOINT_PLUS_PORT)
  // The Plus compat layer has no saved auto-reconnect state of its own (its
  // setAutoReconnect is a no-op), and its station is never re-armed by Arduino
  // behind the app's back.
  g_autoReconnectBeforePark = WiFi.getAutoReconnect();
#endif
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false);
  // stop() keeps the driver initialised; mode-off/deinit are the calls that
  // panic inside tcpip_thread (see releaseRadio).
  const esp_err_t err = esp_wifi_stop();
  // ★ "Already stopped" is success here, not failure. StandbyActivity skips light sleep
  // outright when park returns false, so treating ESP_ERR_WIFI_NOT_STARTED as a refusal
  // would quietly disable the standby face's timed wakes -- a battery regression in the
  // name of saving battery. The goal of park is "the MAC is off while the CPU sleeps",
  // and a station that is already stopped has met it.
  if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED) {
    WiFi.setAutoReconnect(g_autoReconnectBeforePark);
    LOG_ERR("NET", "light-sleep park failed: stop=%d", static_cast<int>(err));
    return false;
  }
  g_radioParkedForLightSleep = true;
  // DEBUG: with a resident driver this would print once per light-sleep cycle
  // (every minute). The wake.log "timer" line and the blocker log are the
  // field evidence; this is bring-up detail.
  LOG_DBG("NET", "radio parked for light sleep (association dropped, driver resident)");
  return true;
#endif
}

void resumeRadioAfterLightSleep() {
#if !defined(SIMULATOR)
  if (!g_radioParkedForLightSleep) return;
  g_radioParkedForLightSleep = false;
  CommandLock lock;
  const esp_err_t err = esp_wifi_start();
  WiFi.setAutoReconnect(g_autoReconnectBeforePark);
  if (err != ESP_OK) {
    LOG_ERR("NET", "light-sleep resume failed: start=%d", static_cast<int>(err));
  }
  noteActivity();
#endif
}

void requestDeepRelease() { gDeepReleasePending = true; }

bool flushDeepRelease() {
#if defined(SIMULATOR)
  gDeepReleasePending = false;
  return false;
#else
  if (!gDeepReleasePending) return false;
  if (!memory::internalFlashAllowed(fault::Code::RadioDeepReleaseRefused)) return false;
  gDeepReleasePending = false;
  return releaseRadioDeep();
#endif
}

bool releaseRadioDeep() {
#if defined(SIMULATOR)
  return false;
#else
  if (system_executor::onExecutorTask()) {
    return releaseRadioDeepInline();
  }
  gSystemJobOutcome.store(0, std::memory_order_release);
  const contracts::Result result = system_executor::run(releaseRadioDeepWork, nullptr, 5000);
  if (!result.ok()) {
    LOG_ERR("NET", "releaseRadioDeep submitted off the system executor: %s", result.detail ? result.detail : "");
    return false;
  }
  return gSystemJobOutcome.load(std::memory_order_acquire) == 1;
#endif
}

bool releaseRadioDeepInline() {
#if defined(SIMULATOR)
  return false;
#else
  const uint32_t beforeFree =
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const uint32_t beforeLargest =
      heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  // Session-scoped hold, same rule as releaseRadio(): resume even when the mode is
  // already NULL, or the hold leaks for the rest of the boot.
  resumeTimeSync();
  if (WiFi.getMode() == WIFI_MODE_NULL) return true;
  g_idleReleaseEnabled.store(false, std::memory_order_relaxed);
  g_psVerified.store(false, std::memory_order_relaxed);
  g_psCheckMs.store(0, std::memory_order_relaxed);
  // One gate for the entire teardown: a half-applied one -- driver deinit'd while
  // another task still believes the station is up, or storage left on RAM because
  // a second caller interleaved -- is worse than a slow one.
  CommandLock teardownLock;
  // Keep the driver off internal flash for the whole sequence (see the note in
  // runTeardown(DeepRelease)): this path is reachable from a PSRAM stack, and
  // Arduino's WiFi.mode() persists the mode to NVS.  Restored below, because RAM
  // storage applies to EVERY later config write and leaving it on would silently
  // stop new credentials from being saved for the rest of the session.
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  if (!teardownRadio(TeardownLevel::DeepRelease)) {
    esp_wifi_set_storage(WIFI_STORAGE_FLASH);
    return false;
  }
  g_driverDeepReleased.store(true, std::memory_order_relaxed);
  esp_wifi_set_storage(WIFI_STORAGE_FLASH);
  if (!memory::internalFlashAllowed(fault::Code::RadioStorageSwitchRefused)) {
    LOG_INF("NET", "deep radio release ran on a PSRAM stack; storage was RAM, no flash write");
  }
  resumeTimeSync();
  const uint32_t afterFree =
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const uint32_t afterLargest =
      heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  LOG_INF("NET", "deep radio release: mode=%d free %u->%u largest %u->%u",
          static_cast<int>(WiFi.getMode()), static_cast<unsigned>(beforeFree),
          static_cast<unsigned>(afterFree), static_cast<unsigned>(beforeLargest),
          static_cast<unsigned>(afterLargest));
  return true;
#endif
}

namespace {
void releaseRadioDeepWork(void*) {
  const bool ok = releaseRadioDeepInline();
  gSystemJobOutcome.store(ok ? 1 : 0, std::memory_order_release);
}
}  // namespace

bool canAffiliate(const bool verbose) {
#if defined(SIMULATOR)
  (void)verbose;
  return true;  // no esp heap caps under the native stub
#else
  // ★ A measurement for *reporting*, not the bring-up gate. setModeInternal() has its own
  // gate now, and the two must not be confused: this one asks "is there any room at all"
  // against total internal free (12 KiB), the gate asks "can this boot pay for a cold
  // esp_wifi_init" against DMA-capable internal (44 KiB, measured). A caller that reads
  // this as permission will grant a bring-up the gate then refuses.
  //
  // The history that produced the 12 KiB figure: setMode() used to refuse on this number,
  // because the ask being judged (esp_wifi_init, measured at 42.8 KB of internal RAM in
  // 94 ms) is larger than what this target's internal heap
  // ever holds while the panel, the fonts and lwIP are resident. That argument was right
  // about the arithmetic and wrong about the consequence: it justified *asking anyway*,
  // and a refused cold init costs 22 KB that esp_wifi_deinit() will not give back. So the
  // refusal moved to setModeInternal(), where the quantity compared is the one the driver
  // actually allocates from. What this function answers is only "when a bring-up failed,
  // is the heap a plausible cause?", which is the one thing the failure line can tell the
  // user, and it has to be honest about which ask is being paid for:
  //   * a resident driver has already spent the ~43 KB, so a low free number says
  //     nothing about a re-join -- that misreading is the "refused a download whose
  //     radio was already connected" bug, recorded twice in this file;
  //   * largest-free-block predicts nothing at all: the same measurement granted an
  //     association at largest=7,156 and failed esp_wifi_init at largest=7,668.
  // So: total internal room, and 12 KiB is an interpolation, not a boundary.
  constexpr size_t kMinInternalFree = 12 * 1024;
  const size_t freeInternal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (freeInternal >= kMinInternalFree) return true;
  // The driver is already allocated, so nothing here is asking for esp_wifi_init's
  // ~43 KB: a later join costs kilobytes. Refusing work whose radio was already up
  // is the failure this comment used to describe as a past mistake and then repeat,
  // because the number was measured against a cold bring-up.
  if (stationDriverResident()) {
    if (verbose) {
      LOG_DBG("NET", "radio bring-up allowed on a resident driver: free=%u B (cold ask is %u B)",
              static_cast<unsigned>(freeInternal), static_cast<unsigned>(kMinInternalFree));
    }
    return true;
  }
  if (verbose) {
    LOG_ERR("NET", "too little internal RAM for the radio: free=%u B (want %u B), largest=%u B, "
                   "DMA largest=%u B",
            static_cast<unsigned>(freeInternal), static_cast<unsigned>(kMinInternalFree),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_DMA)));
  }
  return false;
#endif
}

namespace {

// The one bring-up sequence. A null renderer means the caller is a background
// worker that never registered one: every rule below still applies, and only the
// render-memory reclaim is skipped, because that is the step needing the object.
//
// A failed esp_wifi_init is not necessarily clean. Measured on device:
//     wifi:Expected to init 4 rx buffer, actual is 2
//     wifi_init: Failed to deinit Wi-Fi driver (0x3001)
//     esp_wifi_init 0x101: ESP_ERR_NO_MEM
// and the internal heap afterwards was 26 KB smaller than before (the 32 KB region
// went 32,019 -> 13,095 free, the main one 10,504 -> 3,280) with the mode left at
// NULL. Every later bring-up in that boot then failed the same way and only a reboot
// helped -- which is the shape of the "Wi-Fi 反复坏，重启才好" reports. So the rollback
// is attempted once, measured, and its verdict remembered: the sheet can then say a
// reboot is needed instead of offering a Retry that cannot possibly work.
std::atomic<bool> gBringUpNeedsReboot{false};

bool rollbackFailedBringUp() {
#if defined(SIMULATOR)
  return true;
#else
  const size_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  CommandLock lock;
  const esp_err_t err = esp_wifi_deinit();
  const size_t after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  LOG_INF("NET", "post-failure driver rollback: deinit=%d DMA-capable internal %u->%u B",
          static_cast<int>(err), static_cast<unsigned>(before), static_cast<unsigned>(after));
  // ESP_ERR_WIFI_NOT_INIT means there is nothing left to roll back, which is a clean
  // answer; anything else that did not also return memory is the poisoned case.
  return err == ESP_OK || err == ESP_ERR_WIFI_NOT_INIT;
#endif
}

// One-shot experiment, measured rather than assumed: this build is
// CONFIG_BT_CONTROLLER_ONLY=y with the controller never enabled when no remote has
// paired, which is the case esp_bt_controller_mem_release() documents as returning the
// controller's internal RAM to the heap. Wi-Fi asks ~42 KB of DMA-capable internal and
// the reader leaves ~38.6 KB, so any real return here is headroom every later bring-up
// gets for the rest of the boot. The call cannot be undone, so a running remote refuses
// it, and it is attempted once per boot rather than on every ask.
void releaseUnusedBtControllerMemory() {
#if defined(SIMULATOR) || defined(CROSSPOINT_PLUS_PORT)
  return;
#else
  static bool attempted = false;
  if (attempted) return;
  attempted = true;
  // Bisect 18: leave the BT controller's memory alone. This call is ours (0.8.7 has no
  // equivalent) and BT shares the radio with Wi-Fi, so it is a candidate for a bring-up
  // that authenticates badly rather than not at all.
  if (g_joinSecurityVariant.load(std::memory_order_relaxed) == 18) {
    LOG_INF("NET", "bisect 18: BT controller memory left allocated");
    return;
  }
  if (bleinput::isRunning()) {
    LOG_INF("NET", "BT controller left allocated: a remote is running");
    return;
  }
  const size_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  const esp_err_t err = esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
  const size_t after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  LOG_INF("NET", "BT controller release: err=%d DMA-capable internal %u->%u B", static_cast<int>(err),
          static_cast<unsigned>(before), static_cast<unsigned>(after));
#endif
}

bool setModeInternal(GfxRenderer* renderer, const wifi_mode_t mode) {
  ensureRadioEventClock();
  bleinput::stop();
  logMemory("after BLE stop");
  if (renderer != nullptr) {
    prepare(*renderer);
  } else {
    static bool warned = false;
    if (!warned) {
      warned = true;
      LOG_INF("NET", "no renderer registered; skipping the render-memory reclaim for this bring-up");
    }
    logMemory("before radio bring-up");
  }
  // Measured before the gate decides, because it can move the number the gate reads.
  releaseUnusedBtControllerMemory();
  // The CPU frequency at the moment the driver is initialised decides PHY
  // calibration; log it before anything boosts it. If this reads 80 MHz, the bring-up
  // is being calibrated in the low-power state and the fix is the power lock, not Wi-Fi.
  LOG_INF("NET", "cpu before radio bring-up: %u MHz (mode=%d)", cpuFrequencyMhz(), static_cast<int>(WiFi.getMode()));
  // A pending SNTP DNS callback is what makes lwIP assert when association
  // clears the DNS cache; hold the clock off for the whole radio session.
  const bool wasOff = WiFi.getMode() == WIFI_MODE_NULL;
  // After prepare(): the reclaim above is frequently what makes room for the driver.
  //
  // ★ Measured on readpico, both numbers from the device in one boot:
  //     cold bring-up granted  at DMA-capable internal free = 41,995 B
  //     cold bring-up refused  at DMA-capable internal free = 38,599 B
  //         wifi:Expected to init 4 rx buffer, actual is 2
  //         esp_wifi_init 0x101: ESP_ERR_NO_MEM
  // The four is Arduino's own count, not the sdkconfig's eight: WiFiGeneric.cpp builds
  // the init struct from WIFI_INIT_CONFIG_DEFAULT() and then overrides it, because
  // _wifiUseStaticBuffers is false by default in core 3.3.11. The aggregate is not a
  // predictor by itself -- 38.6 KB failed once and succeeded once in a different heap
  // shape -- so the gate stays on the conservative side of the *boot* ask.
  //
  // The ask is smaller after a deep release (the PDF reader tears the radio down on
  // entry): only the driver's own buffers come back, because the lwIP side stayed.
  // Measured: the deep release returned 24,872 B, and the same image then initialised
  // and associated with 38.6 KB free. Refusing that state does not protect anything --
  // the Arduino core's own mode() then initialises the driver anyway, outside this
  // module, which is exactly the ungated second owner the single-owner rule exists to
  // prevent. g_driverDeepReleased selects the smaller ask.
  //
  // A refused esp_wifi_init is not free: it leaves ~22 KB committed and
  // esp_wifi_deinit() refuses to take it back (rollbackFailedBringUp() measured
  // deinit=0x3001 with DMA free 16,463 -> 16,463). So asking anyway does not buy
  // information, it spends the rest of the boot: the next attempt in the same boot
  // reported "actual is 0". Asking is only right when the driver is already resident,
  // because then the ask has been paid and a low free number says nothing.
  //
  // 44 KiB is the measured boot ask with margin, not a boundary the heap has an
  // opinion about; 30 KiB is the same for the deep-released ask. Both are compared
  // against the same caps the driver asks with.
  const size_t coldInitNeed =
      g_driverDeepReleased.load(std::memory_order_relaxed) ? 30 * 1024 : 44 * 1024;
  if ((mode & WIFI_MODE_STA) != 0 && !stationDriverResident() &&
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT) < coldInitNeed) {
    LOG_ERR("NET", "cold bring-up skipped: the internal DMA pool cannot pay for the driver");
    gBringUpNeedsReboot.store(true, std::memory_order_relaxed);
    if (wasOff) resumeTimeSync();
    logMemory("radio bring-up refused for memory");
    return false;
  }
  if (wasOff) suspendTimeSync();
  // The mode change and its modem-sleep setting are one pair of driver calls:
  // both go inside the gate, and the retry sleeps *outside* it so a refused
  // attempt never occupies the gate while it waits.
  const auto applyMode = [&]() {
    CommandLock lock;
    WiFi.setAutoReconnect(true);  // releaseRadio() disables it; every session re-enables
    const bool ok = WiFi.mode(mode);
#if !defined(SIMULATOR) && !defined(CROSSPOINT_PLUS_PORT)
    if (ok) {
      // WiFi.mode() short-circuits when the mode is unchanged, which can hide a
      // driver that was stopped since (0.8.x keeps it resident between sessions).
      // Starting here makes "mode says STA but the station is down" impossible.
      const esp_err_t startErr = esp_wifi_start();
      if (startErr != ESP_OK) {
        // ESP_OK when already running; anything else names the driver state.
        LOG_ERR("NET", "station start after mode failed: %d", static_cast<int>(startErr));
      }
    }
#endif
    if (ok && (mode & WIFI_MODE_STA) != 0) {
      // Kill the modem-sleep path before it can kill the device: with PS enabled,
      // IDF toggles PHY power gating and calls phy_track_pll_init(), which creates
      // its timer through ESP_ERROR_CHECK -- at a time chosen by the power manager,
      // not by us.  Measured on device: that landed inside a PDF session holding
      // 820 B of largest internal block and aborted the whole machine
      // (`ESP_ERR_NO_MEM ... phy_common.c:118`).  Keeping PS off removes the code
      // path entirely.  This call is only a head start -- it is rejected while the
      // driver is still down, which is why enforceNoModemSleep() re-asserts it on
      // the idle path.
      WiFi.setSleep(false);
    }
    return ok;
  };

  const size_t dmaBeforeAsk = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  bool started = applyMode();
  // Did the refusal spend memory it then refused to give back? Measured on device: one
  // failed esp_wifi_init took DMA-capable internal from 38,599 B to 16,467 B and
  // esp_wifi_deinit() answered 0x3001 (not initialized), so it reclaimed nothing --
  // which is how a first attempt reporting "actual is 2" becomes a second attempt
  // reporting "actual is 0". Retrying that is not recovery, it is compounding, so the
  // retries below are for the refusal that left the heap alone (ESP_ERR_WIFI_STATE while
  // another task's radio command is still executing).
  const size_t dmaAfterAsk = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  const bool refusedAfterSpending = !started && !stationDriverResident() && dmaBeforeAsk > dmaAfterAsk + 8 * 1024;
  if (refusedAfterSpending) {
    LOG_ERR("NET", "bring-up spent %u B of internal DMA and refused it back; not retrying",
            static_cast<unsigned>(dmaBeforeAsk - dmaAfterAsk));
    gBringUpNeedsReboot.store(true, std::memory_order_relaxed);
  }
  if (!started && (mode & WIFI_MODE_STA) != 0 && !refusedAfterSpending) {
    // A refused mode change is what the driver answers while another task's
    // radio command is still executing (ESP_ERR_WIFI_STATE), and every screen in
    // the project reaches the radio through here -- so this is the one place
    // that can absorb it instead of each caller guessing which command was in
    // flight. Bounded to a single retry: a driver that still refuses has a real
    // problem and the caller should say so.
    LOG_INF("NET", "station mode refused; retrying once");
#if !defined(SIMULATOR)
    delay(400);
#endif
    started = applyMode();
  }
  const size_t dmaAfterRetry = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  if (!started && (mode & WIFI_MODE_STA) != 0 && !refusedAfterSpending &&
      dmaAfterRetry + 8 * 1024 > dmaBeforeAsk) {
    // Still refused: the driver itself is in the state that makes every later
    // attempt fail. Restart it once and try again, here, so every caller gets the
    // same recovery instead of each screen inventing one.
    LOG_ERR("NET", "station mode still refused; restarting the driver once");
    if (recoverStationInternal()) started = applyMode();
  }
  if (!started && wasOff) resumeTimeSync();
  if (started) {
    noteActivity();
    // A bring-up that worked proves the pool is usable again, whatever an earlier
    // failure left behind. Without clearing this, one bad attempt would keep
    // telling the user to reboot for the rest of the session.
    gBringUpNeedsReboot.store(false, std::memory_order_relaxed);
    g_driverDeepReleased.store(false, std::memory_order_relaxed);
  } else if ((mode & WIFI_MODE_STA) != 0) {
    gBringUpNeedsReboot.store(!rollbackFailedBringUp(), std::memory_order_relaxed);
  }
  logMemory(started ? "WiFi mode ready" : "radio bring-up failed");
  return started;
}

}  // namespace

void registerRenderer(GfxRenderer* renderer) { g_registeredRenderer = renderer; }

bool bringUpNeedsReboot() { return gBringUpNeedsReboot.load(std::memory_order_relaxed); }

void setJoinSecurityVariant(const int variant) {
  g_joinSecurityVariant.store(variant, std::memory_order_relaxed);
}

void setJoinPmfRequired(const bool required) { g_joinPmfRequired.store(required, std::memory_order_relaxed); }

int restoreDriverConfig() {
#if defined(SIMULATOR)
  // No Wi-Fi driver state to restore on the host; the firmware path below is
  // compiled out with <esp_wifi.h>.
  return 0;
#else
  CommandLock lock;
  return static_cast<int>(esp_wifi_restore());
#endif
}

void warmUpDriverOnceAfterBoot(const bool haveSavedNetwork) {
  static bool attempted = false;
  if (attempted || !haveSavedNetwork) return;
  if (g_networkHolds.load(std::memory_order_relaxed) > 0 || background_work::active()) return;
  if (stationDriverResident()) return;
  attempted = true;
#if defined(SIMULATOR)
  return;
#else
  const size_t dmaFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  LOG_INF("NET", "boot-time driver warm-up asking for the radio (DMA free=%u B)", static_cast<unsigned>(dmaFree));
  StationClaim claim;
  // The cast is the cross-target spelling: inside this function body `WIFI_MODE_STA`
  // resolves to IDF's enum while the parameter type is the compat layer's alias
  // (`compat/WiFi.h:8` renames `wifi_mode_t` to `idf_wifi_mode_t`), so the bare literal
  // compiles on Arduino -- with a -Wenum-compare warning -- and fails to convert on the
  // Plus. Same trap as `stationDriverResident()` above, arriving from the other direction.
  if (!setModeInternal(g_registeredRenderer, static_cast<wifi_mode_t>(WIFI_MODE_STA))) {
    LOG_ERR("NET", "boot-time warm-up refused; leaving the heap untouched for the next ask");
    return;
  }
  // Association only, never mode-off/deinit: the point of the warm-up is that the
  // ~40 KB stays spent. But "stays spent" must not mean "stays listening" -- leaving the
  // station started with modem sleep forced off would draw radio current for hours of
  // offline reading, which is a worse user-facing cost than the one being fixed. So park
  // the MAC the same way light sleep does: esp_wifi_stop() keeps the driver's buffers
  // allocated (that is precisely why it is the chosen primitive), and every later
  // bring-up re-arms it with esp_wifi_start() in applyMode().
  //
  // Done inline, and deliberately **inside** the claim still held by this function:
  // parkRadioForLightSleep() starts with `if (radioInUse()) return false`, so calling it
  // from here would refuse on our own claim, and its parked/resume flag belongs to the
  // sleep cycle rather than to boot. Holding the claim is also what stops another task
  // from issuing a radio command between the two calls -- the same reason every other
  // multi-call driver sequence in this file takes a claim.
  dropAssociation();
  {
    CommandLock lock;
    const esp_err_t stopErr = esp_wifi_stop();
    LOG_INF("NET", "boot-time driver warm-up done (stop=%d): driver stays paid, RF off",
            static_cast<int>(stopErr));
  }
  LOG_INF("NET", "later joins run on the resident driver");
#endif
}

bool setMode(GfxRenderer& renderer, const wifi_mode_t mode) { return setModeInternal(&renderer, mode); }

bool setMode(const wifi_mode_t mode) { return setModeInternal(g_registeredRenderer, mode); }

}  // namespace NetworkStartup
