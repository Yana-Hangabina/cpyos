#include "NetworkStartup.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalMemory.h>
#include <Logging.h>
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

#include <atomic>
#include <cassert>

#include "BackgroundWork.h"
#include "BleInput.h"
#include "CrossPointSettings.h"
#include "SdCardFontSystem.h"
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

constexpr size_t MIN_FREE_PSRAM = 256 * 1024;
constexpr size_t MIN_FREE_INTERNAL = 64 * 1024;
constexpr size_t MIN_LARGEST_INTERNAL_BLOCK = 32 * 1024;

struct MemorySnapshot {
  size_t freePsram;
  size_t freeInternal;
  size_t largestInternalBlock;
};

constexpr bool shouldReleaseRenderMemory(const MemorySnapshot& memory) {
  return memory.freePsram < MIN_FREE_PSRAM || memory.freeInternal < MIN_FREE_INTERNAL ||
         memory.largestInternalBlock < MIN_LARGEST_INTERNAL_BLOCK;
}

static_assert(shouldReleaseRenderMemory({0, MIN_FREE_INTERNAL, MIN_LARGEST_INTERNAL_BLOCK}));
static_assert(shouldReleaseRenderMemory({MIN_FREE_PSRAM - 1, MIN_FREE_INTERNAL, MIN_LARGEST_INTERNAL_BLOCK}));
static_assert(shouldReleaseRenderMemory({MIN_FREE_PSRAM, MIN_FREE_INTERNAL - 1, MIN_LARGEST_INTERNAL_BLOCK}));
static_assert(shouldReleaseRenderMemory({MIN_FREE_PSRAM, MIN_FREE_INTERNAL, MIN_LARGEST_INTERNAL_BLOCK - 1}));
static_assert(!shouldReleaseRenderMemory({MIN_FREE_PSRAM, MIN_FREE_INTERNAL, MIN_LARGEST_INTERNAL_BLOCK}));

MemorySnapshot readMemorySnapshot() {
#if defined(SIMULATOR)
  return {MIN_FREE_PSRAM, MIN_FREE_INTERNAL, MIN_LARGEST_INTERNAL_BLOCK};
#elif defined(BOARD_HAS_PSRAM) && defined(CONFIG_SPIRAM_USE_MALLOC) && CONFIG_SPIRAM_USE_MALLOC
  constexpr uint32_t INTERNAL_CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  return {heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_free_size(INTERNAL_CAPS),
          heap_caps_get_largest_free_block(INTERNAL_CAPS)};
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
  // `min_free` is the low-water mark since boot: a snapshot that says "50 KB free right
  // now" cannot tell whether the heap had already been drained deeper during this very
  // bring-up, which is the open question behind plan §26.7.
  LOG_INF("NET",
          "%s: internal free=%u largest=%u min_free=%u, DMA free=%u largest=%u, PSRAM free=%u", stage,
          static_cast<unsigned>(internal.freeBytes), static_cast<unsigned>(internal.largestBlockBytes),
          static_cast<unsigned>(internal.minFreeBytes),
          static_cast<unsigned>(dma.freeBytes), static_cast<unsigned>(dma.largestBlockBytes),
          static_cast<unsigned>(psram.freeBytes));
}

// Set when prepare() actually released render memory, cleared once the main loop
// has reloaded it. Kept here rather than in main.cpp because this module is the
// one that took the memory away, and a flag the releaser cannot set is a pairing
// that gets forgotten -- which is exactly how 0.8.2 shipped tofu in every list
// drawn after a network entry.
std::atomic<bool> g_renderMemoryPending{false};
std::atomic<uint32_t> g_renderMemoryArmedAtMs{0};

void prepare(GfxRenderer& renderer) {
#if defined(CROSSPOINT_PLUS_PORT)
  // The S31 panel feeder queues and the audio I2S DMA pool share internal RAM;
  // with the full shell the Wi-Fi driver cannot allocate unless the audio
  // channels are gone. A later cue re-creates them on demand.
  plus_audio_release_i2s();
#endif
  logMemory("before font reclaim");
  const MemorySnapshot before = readMemorySnapshot();
  if (!shouldReleaseRenderMemory(before)) return;

  {
    RenderLock lock;
    sdFontSystem.releaseLoadedFont(renderer);
    if (auto* fontCache = renderer.getFontCacheManager()) {
      // clearCache() only drops glyph references; the SD font arenas and the
      // decompressor's resident buffers stay allocated. Wi-Fi init needs
      // internal/DMA RAM, so release those too (the same call the browser
      // makes before its first handshake).
      fontCache->clearCache();
      fontCache->releaseSdFontCaches();
    }
  }
  // Something the UI needs to draw CJK is now gone. Arm the restore; the main
  // loop performs it when the network no longer needs the room (see
  // font_restore::due()). Arming even when the reload later proves impossible is
  // deliberate: the flag is the honest statement that the state is missing.
  g_renderMemoryArmedAtMs.store(static_cast<uint32_t>(millis()), std::memory_order_relaxed);
  g_renderMemoryPending.store(true, std::memory_order_relaxed);
  logMemory("after font reclaim");
}

namespace {
int g_timeSyncPauseDepth = 0;
std::atomic<int> g_networkHolds{0};
std::atomic<uint32_t> g_lastNetworkActivityMs{0};
std::atomic<bool> g_idleReleaseEnabled{false};
std::atomic<uint32_t> g_psCheckMs{0};
std::atomic<bool> g_psVerified{false};

// Whether esp_wifi_init() has run and not been undone by esp_wifi_deinit(). It decides which
// memory floor a bring-up is held to (see canAffiliate): a warm driver only changes mode, a
// cold one allocates its whole context and buffers. Cleared at every deinit site, set after a
// successful bring-up.
bool gDriverInitialised = false;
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
// Radio event clock -- see the block comment in NetworkStartup.h.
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
// The simulator has no radio, and the Plus compat layer logs the IDF reason
// inside its own WiFi.cpp without offering an event API, so nothing can be
// attributed to the join that is running. Callers are told, in the one place
// that decides, rather than being handed a count that would always say zero.
void ensureRadioEventClock() {}
#endif

}  // namespace

bool tracksRadioEvents() {
#if !defined(SIMULATOR) && !defined(CROSSPOINT_PLUS_PORT)
  return true;
#else
  return false;
#endif
}

wifi_attempt::Snapshot radioSnapshot() {
  ensureRadioEventClock();
  wifi_attempt::Snapshot snap;
#if defined(SIMULATOR)
  snap.status = wifi_attempt::kStatusDisconnected;
#else
  snap.status = static_cast<int>(WiFi.status());
#if !defined(CROSSPOINT_PLUS_PORT)
  snap.disconnectEvents = g_staDisconnectEvents.load(std::memory_order_relaxed);
#endif
#endif
  return snap;
}

uint8_t lastDisconnectReason() {
#if !defined(SIMULATOR) && !defined(CROSSPOINT_PLUS_PORT)
  return g_lastDisconnectReason.load(std::memory_order_relaxed);
#else
  return 0;
#endif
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

int joinStation(const char* ssid, const char* password, const bool connect) {
#if defined(SIMULATOR)
  (void)ssid;
  (void)password;
  (void)connect;
  return static_cast<int>(WL_DISCONNECTED);
#else
  if (ssid == nullptr || ssid[0] == '\0') return static_cast<int>(WL_DISCONNECTED);
  ensureRadioEventClock();
  const wifi_attempt::Snapshot before = radioSnapshot();
  int status;
  {
    // The five-argument form, so an empty passphrase is an open network rather
    // than a literal empty string, and so a screen that runs its own connect
    // state machine can ask the driver only to configure the station.
    CommandLock lock;
#if !defined(SIMULATOR) && !defined(CROSSPOINT_PLUS_PORT)
    // Prevention, not repair: whatever stopped the driver earlier, a join cannot
    // be issued on a stopped station if every join starts it first. The call is
    // idempotent -- ESP_OK when already started -- so it only costs a driver call.
    const esp_err_t startErr = esp_wifi_start();
    if (startErr != ESP_OK) {
      LOG_ERR("NET", "station start before join failed: %d", static_cast<int>(startErr));
    }
#endif
    // int, not wl_status_t: the Plus compatibility layer's begin() returns int and
    // an int does not convert implicitly to an unscoped enum, so naming the enum
    // type here would break that target while compiling fine on Arduino.
    status = WiFi.begin(ssid, (password != nullptr && password[0] != '\0') ? password : nullptr,
                        /*channel=*/0, /*bssid=*/nullptr, connect);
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
        status = WiFi.begin(ssid, (password != nullptr && password[0] != '\0') ? password : nullptr,
                            /*channel=*/0, /*bssid=*/nullptr, connect);
      }
      LOG_INF("NET", "join retry after a station reset: status=%d", status);
    }
  }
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
  CommandLock lock;
  WiFi.disconnect(false);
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

void shutdownStation() {
#if !defined(SIMULATOR)
  CommandLock lock;
  // The three calls the screens used to write out by hand, in the same order:
  // the association first (sockets and DHCP close on top of it), then the mode
  // off, then the deinit that Arduino's mode() short-circuits past when it
  // already believes itself off.
  WiFi.disconnect(false);
  delay(100);
  WiFi.mode(WIFI_OFF);
  esp_wifi_deinit();
  gDriverInitialised = false;  // the next bring-up pays the cold price again
  // The session ends here, so the SNTP hold setMode() took must go with it: the
  // hold is owned by the *session*, not by the mode value a caller happens to see.
#endif
  resumeTimeSync();
}

void powerDownRadio() {
#if !defined(SIMULATOR)
  CommandLock lock;
  WiFi.mode(WIFI_OFF);
#endif
  resumeTimeSync();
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
#if defined(CROSSPOINT_PLUS_PORT)
  // 4G: the compat layer reports the modem link as WIFI_STA (so the Arduino API
  // behaves), which means the teardown below would stop the data path the caller
  // is about to use. An immediate "release on exit" would silently kill the
  // modem on exit. The modem is the configured transport and the boot path
  // starts it, so releasing the radio leaves it up.
  if (plus_cellular_active()) {
    LOG_INF("NET", "releaseRadio: cellular link active, keeping the modem");
    return;
  }
#endif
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
    WiFi.disconnect(false);
  }
  LOG_INF("NET", "radio released (association dropped, stack intact), mode=%d",
          static_cast<int>(WiFi.getMode()));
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
  if (err != ESP_OK) {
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
  // Order matters: disconnect drops sockets/DHCP first, mode(WIFI_OFF) stops and
  // deinits the driver and releases the netif, and the explicit esp_wifi_deinit()
  // covers the case where mode() short-circuits because it already believed off.
  // ★ This is a diagnostic/bench path now: the PDF reader stopped using it after
  // a reproducible `Cache error` panic (2026-11-22) and went back to
  // releaseRadio().  It remains callable from tasks whose stack is in PSRAM
  // (CMD:WIFIDEINIT runs it from the main loop; the storage switch below exists
  // because onEnter used to call it from the render task).  Internal-flash
  // writes from a PSRAM stack trip
  // IDF's cache guard (`esp_task_stack_is_sane_cache_disabled`), and Arduino's
  // WiFi.mode() persists the mode to NVS while storage is FLASH.  Switching the
  // driver to RAM storage first keeps this teardown entirely off internal flash;
  // the mode is re-established by whatever network feature runs next anyway.
  // One gate for the entire teardown: a half-applied one -- driver deinit'd
  // while another task still believes the station is up, or storage left on RAM
  // because a second caller interleaved -- is worse than a slow one.
  CommandLock teardownLock;
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  WiFi.disconnect(false, false);  // association only; wifioff=true would re-enter mode()
  WiFi.mode(WIFI_OFF);
  esp_wifi_deinit();
  gDriverInitialised = false;
  // Put the driver back on flash storage: RAM storage applies to EVERY later
  // config write, so leaving it on would silently stop new Wi-Fi credentials
  // from being saved for the rest of the session (a connected-function bug that
  // would only show up the next boot).  Setting it before the next init is fine.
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

bool canAffiliate(const bool verbose) {
#if defined(SIMULATOR)
  (void)verbose;
  return true;  // no esp heap caps under the native stub
#else
  // What this is measured against, and what it is not:
  //   * granted, and the association then succeeded, at internal free=22,511 with
  //     largest=7,156 and DMA largest=5,620 (2026-11-20, after four PDF open/close
  //     cycles in one session);
  //   * `esp_wifi_init` returned ESP_ERR_NO_MEM at largest=7,668 while the reader
  //     still held its page caches -- a *larger* largest block than the success case.
  // So largest-free-block does not predict this, and every threshold built on it has
  // been wrong twice, including one that refused a download whose radio was already
  // connected. What the driver needs is total internal room for many small
  // internal/DMA allocations, so that is what is measured. 12 KiB sits below every
  // observed success and above the state where the driver had nothing to work with;
  // it is an interpolation, not a boundary, and the driver's own error stays the
  // authority -- a refused attempt is recoverable, a wrong guess here is only a
  // slower "can't connect".
  //
  // The floor depends on whether the driver is already resident, because the two cases
  // differ by an order of magnitude. Measured on readpico (2026-11-30, `setMode 1 ready
  // in 109 ms (ble 0, prepare 13, gate 2, driver 94)`): a COLD bring-up took internal free
  // from 62,167 to 19,331 -- ~42.8 KB for the driver's own context and buffers, with the
  // low-water mark at 9,784 -- while a warm mode change moves a few KB. The 2026-11-20
  // success at free=22,511 was a warm one, which is why it looked like the cold case needs
  // no room at all. A cold bring-up short of room aborts the machine from inside
  // `esp_wifi_start()` (the PLL-tracking timer is created through ESP_ERROR_CHECK, plan
  // §26.7), so the cold floor is the measured appetite plus a margin; refusing here parks
  // the queue and the next trigger retries.
  constexpr size_t kMinInternalFree = 12 * 1024;      // warm: a mode change
  constexpr size_t kColdBringUpFree = 48 * 1024;      // cold: 42.8 KB measured + margin
  const size_t floor = gDriverInitialised ? kMinInternalFree : kColdBringUpFree;
  const size_t freeInternal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (freeInternal >= floor) {
    // Free bytes alone is still a proxy, and 2026-11-29 showed a session where the
    // proxy said fine and the allocator said no: the abort decoded in plan §26.7 came
    // from `esp_timer_create` inside `esp_wifi_start()` asking for tens of internal
    // bytes while the crash context reported free=50351 largest=31732. The driver wants
    // a *stream* of small internal allocations, not one big one, so ask for that shape
    // here. Refusing a bring-up is recoverable; letting a driver-internal
    // ESP_ERROR_CHECK abort the machine is not.
    constexpr size_t kProbeSlots = 16;
    constexpr size_t kProbeBytes = 256;
    void* probe[kProbeSlots] = {};
    size_t filled = 0;
    bool refused = false;
    for (size_t i = 0; i < kProbeSlots; ++i) {
      probe[i] = heap_caps_calloc(1, kProbeBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      if (probe[i] == nullptr) {
        refused = true;
        break;
      }
      ++filled;
    }
    for (size_t i = 0; i < filled; ++i) heap_caps_free(probe[i]);
    // Printed every bring-up, not only on refusal: the aggregate counters proved
    // misleading here (the `SPIRAM_MALLOC_RESERVE_INTERNAL` pool is registered with
    // caps a plain `MALLOC_CAP_8BIT|MALLOC_CAP_INTERNAL` request cannot use), so the
    // only number worth comparing against a driver-side failure is whether the
    // allocator actually handed out small internal blocks at this instant.
    LOG_INF("NET", "radio probe: %u x %u B internal -> %s (free=%u largest=%u min_free=%u DMA largest=%u)",
            static_cast<unsigned>(kProbeSlots), static_cast<unsigned>(kProbeBytes), refused ? "refused" : "ok",
            static_cast<unsigned>(freeInternal),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
            static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)));
    if (!refused) return true;
    if (verbose) {
      LOG_ERR("NET",
              "radio refused: the allocator would not hand out %u x %u B internal blocks "
              "(free=%u largest=%u)",
              static_cast<unsigned>(kProbeSlots), static_cast<unsigned>(kProbeBytes),
              static_cast<unsigned>(freeInternal),
              static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    }
    return false;
  }
  if (verbose) {
    LOG_ERR("NET", "too little internal RAM for the radio: free=%u B (want %u B, %s), largest=%u B, "
                   "DMA largest=%u B",
            static_cast<unsigned>(freeInternal), static_cast<unsigned>(floor),
            gDriverInitialised ? "warm driver" : "cold driver",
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
bool setModeInternal(GfxRenderer* renderer, const wifi_mode_t mode) {
  // Where the time goes. The console path measured an 8.3 s loop block during a join
  // (plan §26.4), and "the bring-up is slow" was neither actionable nor attributable: the
  // fence, the font reclaim and the driver start are three different suspects. One line
  // per attempt splits them, and `[LOOP] New max loop duration` then has a named cause.
  const uint32_t tEntry = millis();
  uint32_t tBle = tEntry;
  uint32_t tPrepare = tEntry;
  ensureRadioEventClock();
  bleinput::stop();
  tBle = millis();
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
  tPrepare = millis();
  // After prepare(): the reclaim above is frequently what makes room for the driver,
  // so deciding before it refuses work that would have succeeded.
  if ((mode & WIFI_MODE_STA) != 0 && !canAffiliate()) {
    logMemory("radio refused");
    LOG_INF("NET", "setMode %d refused in %u ms (ble %u, prepare %u, gate %u)", static_cast<int>(mode),
            static_cast<unsigned>(millis() - tEntry), static_cast<unsigned>(tBle - tEntry),
            static_cast<unsigned>(tPrepare - tBle), static_cast<unsigned>(millis() - tPrepare));
    return false;
  }
  const uint32_t tGate = millis();
  // A pending SNTP DNS callback is what makes lwIP assert when association
  // clears the DNS cache; hold the clock off for the whole radio session.
  const bool wasOff = WiFi.getMode() == WIFI_MODE_NULL;
  if (wasOff) suspendTimeSync();
  // One more line of evidence at the only moment that matters, because the state the
  // crash report shows is loopTask's once-a-second ambient snapshot, not this instant:
  // 2026-11-29's abort (plan §26.7) reported free=50351 while the driver was already
  // mid-`esp_wifi_start()`. `min_free` is the lowest internal free since boot and turns
  // "there was 50 KB" into "there was 50 KB, and at some point it went down to X".
  // Read in a normal task context, so taking the heap lock here is fine.
  logMemory("radio bring-up state");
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

  bool started = applyMode();
  if (!started && (mode & WIFI_MODE_STA) != 0) {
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
  if (!started && (mode & WIFI_MODE_STA) != 0) {
    // Still refused: the driver itself is in the state that makes every later
    // attempt fail. Restart it once and try again, here, so every caller gets the
    // same recovery instead of each screen inventing one.
    LOG_ERR("NET", "station mode still refused; restarting the driver once");
    if (recoverStationInternal()) started = applyMode();
  }
  if (!started && wasOff) resumeTimeSync();
  if (started) {
    noteActivity();
    gDriverInitialised = true;
  }
  logMemory(started ? "WiFi mode ready" : "WiFi mode failed");
  LOG_INF("NET", "setMode %d %s in %u ms (ble %u, prepare %u, gate %u, driver %u)", static_cast<int>(mode),
          started ? "ready" : "failed", static_cast<unsigned>(millis() - tEntry),
          static_cast<unsigned>(tBle - tEntry), static_cast<unsigned>(tPrepare - tBle),
          static_cast<unsigned>(tGate - tPrepare), static_cast<unsigned>(millis() - tGate));
  return started;
}

}  // namespace

void registerRenderer(GfxRenderer* renderer) { g_registeredRenderer = renderer; }

bool setMode(GfxRenderer& renderer, const wifi_mode_t mode) { return setModeInternal(&renderer, mode); }

bool setMode(const wifi_mode_t mode) { return setModeInternal(g_registeredRenderer, mode); }

}  // namespace NetworkStartup
