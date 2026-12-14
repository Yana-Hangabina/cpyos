#pragma once

#include <WiFi.h>

#include <cstdint>

#include "activities/network/WifiAttempt.h"

class GfxRenderer;

namespace NetworkStartup {

// Hold the radio for the lifetime of a network operation (TLS request, download,
// upload, web-server work). While a hold is active the idle timer cannot tear
// the radio down; the reference count makes nested transport guards safe.
void hold();
void releaseHold();

class ActivityGuard {
 public:
  ActivityGuard() { hold(); }
  ~ActivityGuard() { releaseHold(); }
  ActivityGuard(const ActivityGuard&) = delete;
  ActivityGuard& operator=(const ActivityGuard&) = delete;
};

// Renew the idle deadline. Safe from any task; cheap (two relaxed stores).
void noteActivity();

// Main-loop idle check. Releases a connected STA after the configured quiet
// period when no hold, background job, or web server is using it.
void pollIdle(uint32_t nowMs);

// One snapshot per network lifecycle transition; no persistent buffers.
void logMemory(const char* stage);

// Preserve render memory when the radio's pool has room; otherwise release it
// before the Wi-Fi driver starts allocating.
//
// The gate is the DMA-capable internal pool (the driver's ask plus handshake
// headroom) -- see prepare() in NetworkStartup.cpp for the measured thresholds.
//
// Scope::BringUp is a driver bring-up: on the Plus port it also releases the
// audio DMA pool, which the shell's Wi-Fi driver cannot allocate alongside.
// Scope::Handshake is an in-app handshake on an already-resident driver: the
// same render-memory gate, but playback is left alone.
enum class PrepareScope { BringUp, Handshake };
void prepare(GfxRenderer& renderer, PrepareScope scope = PrepareScope::BringUp);

// ---------------------------------------------------------------------------
// Render-memory reclaim, paired
//
// prepare() releasing the font state is not free: on the system-font-pack
// targets the font-extension supplements (which carry the reading core) are the
// only registered faces covering CJK past the UI subset baked into app0, so an
// unreverted reclaim makes every later screen box characters the data partition
// has. The pairing therefore belongs to the module that owns both halves:
// prepare() arms it when it really released something, and the main loop performs
// the restore once font_restore::due() says the network no longer needs the room.
// ---------------------------------------------------------------------------
// True while a reclaim is waiting to be undone.
bool renderMemoryRestorePending();
// Millis() at the moment the reclaim happened; 0 when nothing is pending.
uint32_t renderMemoryArmedAtMs();
// Called by the main loop immediately before it reloads, so a failed reload
// re-arms with a fresh timestamp instead of retrying every loop pass.
void rearmRenderMemoryRestore();
// Called by the main loop once the reload has been attempted.
void clearRenderMemoryRestore();
// True while a request, download or web-server operation holds the radio
// session. The restore waits for this.
bool networkHeld();

// The only entry point for enabling STA/AP mode in application code.
bool setMode(GfxRenderer& renderer, wifi_mode_t mode);

// ---------------------------------------------------------------------------
// Radio ownership
//
// Two separate problems, so two separate rules.
//
//  1. Interleaved commands. esp_wifi does not tolerate a second mode/begin/
//     disconnect/scan while one is executing (ESP_ERR_WIFI_STATE -- observed on
//     device, and recorded in main.cpp's CMD:WIFICONNECT comment). Callers read
//     that refusal as a dead network, which is how a healthy screen ended up on
//     「连接失败 / <SSID> / 错误:通用故障」. Every driver command therefore runs
//     under a short exclusive lock, inside this module, never held across a
//     RenderLock or a wait.
//  2. Overlapping attempts. A lock does not order them: a background queue and
//     a foreground sheet can each "mode then begin" and still be associating at
//     the same moment, which costs the sheet a refusal and a stall. So whoever
//     is bringing the station up holds a *claim* for the whole sequence, and
//     background work asks stationClaimed() and stays off the radio. The claim
//     is a counter (nested claims are free) and it never blocks a foreground
//     screen -- a screen is not supposed to lose the station to a queue.
//
// Rule for callers: create a StationClaim from the UI task's loop/onEnter path,
// never while holding the RenderLock (the same contract as RenderLock itself).
// ---------------------------------------------------------------------------

// True while any screen or worker holds the station.
bool stationClaimed();
// The non-RAII half, for owners whose lifetime is an Activity's onEnter/onExit
// rather than a scope. releaseStation() is clamped at zero and a double claim
// from one owner counts twice, so callers must pair them; the sheet keeps a flag
// for exactly that.
void claimStation(uint32_t quietTimeoutMs = 1200);
void releaseStation();
// True while a driver command is executing (used to wait, not to decide).
bool radioCommandActive();
// True when no driver command is executing. This is the gate on the periodic
// idle policy work (NetworkStartup::pollIdle re-asserts WIFI_PS_NONE once a
// second, and that is a driver call), so that neither main loop asks the driver
// to do two things at once. A *claim* is deliberately not part of the test --
// see the comment on the implementation, because skipping the modem-sleep
// re-assertion for as long as a screen is open would be the silent kind of
// regression. Both main loops call this instead of restating the rule.
bool radioIdle();
// Wait for command activity to stop. Returns false if it never did, which is
// reported rather than swallowed: a wedged driver must be visible.
bool waitForRadioQuiet(uint32_t timeoutMs);

class StationClaim {
 public:
  // Waits (bounded) for an in-flight command before claiming, so the sequence
  // starts on a quiet driver. Never blocks on another task's *claim*: a screen
  // must not lose the station to a queue.
  explicit StationClaim(uint32_t quietTimeoutMs = 1200);
  ~StationClaim();
  StationClaim(const StationClaim&) = delete;
  StationClaim& operator=(const StationClaim&) = delete;
};

// Driver commands that are not part of a mode change. These exist so that no
// caller has to reach for the Arduino API directly and miss the lock; each one
// is a thin, guarded wrapper.
//
// joinStation() returns exactly what WiFi.begin() returned (a wl_status_t as an
// int) so the caller keeps its own classification -- the value is ambiguous by
// design, see activities/network/WifiAttempt.h.
//
// connect=false is the standby screen's silent-candidate form: the driver is
// asked to configure the station without starting the association, because that
// screen runs its own connect/poll state machine and cycles candidates.
int joinStation(const char* ssid, const char* password, bool connect = true);
// Asynchronous scan start: true when the driver accepted the scan.
bool scanStationAsync();
// Ask the driver to keep the station awake (esp_wifi_set_ps(WIFI_PS_NONE)),
// under the gate. setMode() already does this for every bring-up and the idle
// path re-asserts it once a second, so this is for the session that must not
// stall the moment it opens: the web server's loss-recovery loop and a KOReader
// sync transaction. A raw WiFi.setSleep() from those places is a driver command
// like any other, which is why they ask here instead.
void requestNoModemSleep();
// Stop the station, leaving the driver allocated: for the screen that wants the
// radio quiet while the user reads a result, and expects the next bring-up to be
// cheap. This is the gated form of the raw esp_wifi_stop() the KOReader sync used
// to call. Heavier levels are deliberately not this one's job -- mode-off and
// deinit are the calls that panic inside tcpip_thread on a live session.
void stopStation();
// Drop the association without turning the radio off.
void dropAssociation();
// Full station shutdown, under one gate: disconnect, WiFi.mode(WIFI_OFF), then
// esp_wifi_deinit().  This is the sequence the app screens used to write out by
// hand when they owned the whole radio session; it lives here so that the gate
// rule cannot be forgotten at a later call site.  Screens that merely borrowed a
// session keep using releaseRadio().
//
// All teardowns in this file now run through one owner, which makes the
// "keep the 4G modem" decision once. Before that, only releaseRadio() knew the
// Plus compat layer maps the modem onto WIFI_STA, so this function and
// powerDownRadio() reached plus_cellular_stop() on a cellular unit and killed the
// configured transport from the exit path of any app that had merely used it.
void shutdownStation();

// Mode-off only, under the gate. For the path whose intent is literally "turn
// the radio off" -- silentRestart()'s touch-device variant, which stops the
// session instead of rebooting -- where the extra disconnect and driver deinit
// of shutdownStation() would be a behaviour change, not a fix.
void powerDownRadio();

// ---------------------------------------------------------------------------
// Radio event clock
//
// A wl_status_t on its own cannot say which attempt it belongs to: the Arduino
// core stores the value the last event wrote (libraries/WiFi/src/STA.cpp:251),
// so a WL_CONNECT_FAILED left by an earlier network is still readable while a new
// join is in flight -- and WiFi.begin() returns that same stale field as well as
// reporting a genuine driver refusal. Counting STA disconnect events is what
// separates "this attempt was rejected" from "the previous one was", and
// wifi_attempt::classifyBegin()/polledFailureIsLive() are the rules that consume
// it.
//
// It lives here rather than in one screen because it is global driver state and
// because the join that needs it is often not the sheet's: the standby silent
// reconnect and the background queue both read a status they did not write. The
// clock starts with the first radio command any caller makes through this module.
//
// Targets without an Arduino event API used to report
// tracksRadioEvents() == false, and wifi_attempt then kept a failure to the
// attempt it could date. That is now only the simulator: the Plus compat layer
// latches the 802.11 reason and counts the events itself
// (ports/metalio_plus/components/cpyos_ui/compat/WiFi.cpp) and hands both over
// through the accessors below, because it used to log the reason and drop it.
// ---------------------------------------------------------------------------
bool tracksRadioEvents();
// The two values an attempt is bracketed by: the status the core currently
// stores, and how many disconnect events have been seen since boot.
wifi_attempt::Snapshot radioSnapshot();
// True while the driver itself reports a station link (esp_wifi_sta_get_ap_info).
// This is the only answer to "is the access point carrying us" that does not go
// through a field some other component last wrote.
bool stationAssociated();
// What the station is doing for an attempt that started at `attemptStart`:
// Ready / Associated (linked, address pending) / Joining / Rejected / DriverDown.
// This is the only supported way to ask the question -- reading WiFi.status()
// directly cannot tell a join that is two seconds from an address from one the
// access point rejected, which is what turned slow DHCP into 「连接失败」.
wifi_attempt::Phase stationPhase(const wifi_attempt::Snapshot& attemptStart);
// True while the Wi-Fi driver is allocated, as the driver itself answers it
// (esp_wifi_get_channel → ESP_ERR_WIFI_NOT_INIT before esp_wifi_init). Callers use
// this to keep "the ~43 KB bring-up" and "a re-join on a resident driver" apart.
bool stationDriverResident();
// The Arduino core runs its own association retry when a join ends on a
// reconnectable reason (libraries/WiFi/src/STA.cpp:159-170), and it keeps the
// driver busy doing so -- which is how a scan issued right after a failed join
// gets refused. suspendCoreReconnect() turns that loop off for the caller's
// sequence and resumeCoreReconnect() puts it back, so a screen can be quiet
// without leaving the station permanently passive. Both are no-ops that report
// success on the Plus port, where the compat layer has no retry loop to race
// (its setAutoReconnect() is a no-op) and on the simulator.
bool suspendCoreReconnect();
void resumeCoreReconnect();
// Last 802.11 reason code the clock saw (0 when untracked). Logged, never
// shown: 「错误:通用故障」 cannot tell a wrong password from an auth timeout.
uint8_t lastDisconnectReason();
// One short technical line describing the last join attempt: status, 802.11
// reason and disconnect-event count ("wifi=4 reason=15 events=3"). No i18n, no
// allocation, safe to call on every redraw -- diagnostics pages show it next to
// the localised sentence so a report carries the cause, not only the symptom.
const char* lastFailureDetail();

// Background workers (queue services, download jobs) are not Activities and so
// hold no renderer reference. Registering the app's renderer once at boot lets
// them reach the same entry point instead of writing a second, weaker version of
// it. The SNTP hold is the one difference that matters most: it is what keeps a
// pending NTP DNS callback from aborting lwIP at association. Without a
// registration the renderer-free overload still applies every other rule (BLE
// stop, SNTP hold, modem-sleep policy, affordability) and only skips the
// render-memory reclaim.
void registerRenderer(GfxRenderer* renderer);
bool setMode(wifi_mode_t mode);

// True when the last failed bring-up could not be rolled back. esp_wifi_init can fail
// partway and fail to undo itself (measured: 4 rx buffers requested, 2 allocated, then
// `Failed to deinit Wi-Fi driver (0x3001)`, leaving the DMA-capable internal pool 26 KB
// smaller for the rest of the boot). Callers use this to say a reboot is required
// instead of offering a Retry that cannot work; a successful bring-up clears it.
bool bringUpNeedsReboot();

// Measures whether the internal heap looks able to carry a Wi-Fi bring-up. The answer is
// used to *name* a failure ("内存不足" versus "连接失败"), and a resident driver is
// reported as affordable because the ~43 KB has already been spent. Pass verbose=false to
// ask without writing the line again.
//
// ★ It is a reporter, not the bring-up gate. setModeInternal() has its own gate and
// compares a different quantity: DMA-capable internal against the cold esp_wifi_init ask
// (44 KiB). Conflating the two is what made the earlier version of this comment argue for
// "ask the driver anyway and retry" -- and a refused init is not free: measured, it keeps
// 22 KB it will not give back, so the retry inherits a worse heap than it started with.
bool canAffiliate(bool verbose = true);

// Bench-only diagnostic knob for the station's security fields; 0 (the default) is the
// shipping configuration. Values are documented where they are applied, in
// restoreStationSecurityDefaults(). It exists because the Plus port connects to the same
// access point while this one is refused with reason 202, and the two differ in one field
// (threshold) -- so the honest way to find out is to vary it against the real AP instead
// of shipping one guess per build. Never call it outside CMD:WIFIJOIN.
void setJoinSecurityVariant(int variant);

// Bench-only, and destructive to the driver's own saved configuration (never the
// credential store, which is a card file): erases what esp_wifi_init persisted so the
// next boot starts from the firmware's defaults. Reached only from CMD:WIFINVS, which
// reboots right after -- a stale-but-valid blob is not something the driver re-derives
// on its own, so this is the only way to rule it out against the real AP.
int restoreDriverConfig();

// Set per attempt from the scanned access point's security type (WPA3-only requires
// PMF). Left false for every path that has no scan result and for WPA2/transition
// networks: requiring PMF globally refuses WPA2-only APs.
void setJoinPmfRequired(bool required);

// Brings the driver up once, early, before the font subsystem and the UI allocate.
//
// esp_wifi_init costs ~42.8 KB of internal DMA and this target never gives it back:
// releaseRadio() keeps the driver initialised for the rest of the boot (mode-off/deinit
// panicked inside tcpip_thread, 2026-11-20), so every later session runs on the resident
// driver. That makes the *only* expensive moment the first cold init, and the reader's
// heap (38.6 KB measured) is ~2-4 KB short of it while the boot heap (~145 KB before the
// panel) is not. Paying the cold ask from inside 晋江书架 is what produced
// 「连接失败 / reason=0」, and the refusal was sticky for the whole boot.
//
// ★ Position matters as much as timing: the caller must run this BEFORE
// setupDisplayAndFonts(). The render state that the paired reclaim later strips carries
// the UI faces, and their ~6.5 KB is what the SAE / 4-way exchange needs as DMA headroom.
// Loading the driver first puts those faces in the DMA pool; loading it after (the 0.8.8
// order, at the end of setup) made the reclaim strip faces the dashboard was already
// drawing with, and the paired reload then landed in the non-DMA RTC heap -- measured:
// a later join freed 7.6 KB of internal of which only 1.2 KB was DMA-capable, leaving the
// handshake 4.4 KB and failing every attempt with AUTH_FAIL (202). With the driver paid
// first the same join has 10.5-11 KB and connects.
//
// So: before anything has taken internal RAM, if a network is actually saved, allocate the
// driver and then park the RF -- `dropAssociation()` plus `esp_wifi_stop()`, which keeps the
// driver's buffers allocated. Leaving the station *started* with modem sleep forced off
// would draw radio current through hours of offline reading, which is a worse user-facing
// cost than the one being fixed.
//
// Costs ~42.8 KB of internal for the rest of the boot on a device that has said it wants
// Wi-Fi, and turns every later join into the resident path. Returns silently (heap
// untouched) when the pool cannot pay, when there is nothing saved, or on ports that own
// their radio stack elsewhere. `haveSavedNetwork` is the caller's question -- this module
// deliberately does not read the credential store, so a device with no saved network pays
// nothing.
void warmUpDriverOnceAfterBoot(bool haveSavedNetwork);

// "The radio is actually being used": a screen/worker holds it, a command is
// in flight, or the station is associated. Driver *existence* is deliberately
// not part of this: since 0.8.0 releaseRadio() keeps the station initialised
// (deinit/mode-off panic inside tcpip_thread) and only drops the association,
// so WiFi.getMode() stays STA for the rest of the boot. Sleep decisions must ask
// this, not the mode.
bool radioInUse();

// Light-sleep radio parking (esp_wifi_stop, never deinit/mode-off). Only valid
// when radioInUse() is false; the driver stays resident and is started again by
// resumeRadioAfterLightSleep(). Both are safe to call when the radio is already
// off, and resume is a no-op unless park succeeded.
bool parkRadioForLightSleep();
void resumeRadioAfterLightSleep();

// Drop the radio entirely (disconnect, WIFI_OFF, driver deinit). Idempotent.
// This is the immediate path: sleep/standby and screens that explicitly must
// not keep the radio use it. Normal "connect and leave" screens leave the STA
// up; pollIdle() releases it after SETTINGS.wifiIdleTimeoutSeconds of no
// network activity.
void releaseRadio();
// Full teardown: stop and deinit the driver, destroy the default netif, and leave
// the radio off.  This is the only form that gives the ~40 KB of driver/lwIP
// memory back to the heap, and it is the form that used to panic inside
// tcpip_thread -- an observation made before the module was stopped from zeroing
// the app's external-RAM bss (docs/engineering/pdf-xip.md, crash class 1).
// Reachable today only from the bench (CMD:WIFIDEINIT); promote it into
// releaseRadio() once it has run clean repeatedly in the degenerate state.
bool releaseRadioDeep();

/// The reader cannot call releaseRadioDeep() itself: onEnter runs on the
/// render task (PSRAM stack) and the PHY teardown is not safe there.  It
/// schedules it; the main loop (internal stack) performs it.
void requestDeepRelease();
bool flushDeepRelease();


// Nested-safe SNTP suspension for a radio session. setMode() takes one hold and
// releaseRadio() drops it, so no caller has to remember: a pending NTP DNS
// query at the moment something clears the DNS cache (on association) is what
// trips lwIP's "Required to lock TCPIP core functionality" assert. Activities
// that must keep the clock off for longer hold their own nested suspension.
void suspendTimeSync();
void resumeTimeSync();

}  // namespace NetworkStartup
