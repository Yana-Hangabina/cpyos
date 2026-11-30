"""Compile the production font-restore pairing against host stubs.

What this used to be: a string extraction of an inline
`#if FREEINK_CAP_TOUCH && FREEINK_DEVICE_READPICO` block from ``src/main.cpp``. That block
became ``font_health::tick()`` -- and it had to move out of main.cpp because the Plus port has
its own main, which is how the reclaim/restore pairing once worked on one target only. The old
anchors vanished with the move, so this suite went red and nobody noticed; a permanently red
gate is not coverage.

It now compiles the REAL ``src/FontHealth.cpp`` and ``src/FontReclaim.cpp`` against stubs and
asserts the two halves of the contract:

  * ``font_reclaim::releaseForMemory()`` releases the faces AND arms the pairing;
  * ``font_health::tick()`` performs the restore only when the real ``FontRestorePolicy::due()``
    says it is safe, under the render lock, once, and repaints only when the faces came back;
    a failed restore re-arms and backs off instead of retrying every frame;
  * roles that went missing without a reclaim are rebuilt, and a missing system pack is a paced
    refusal (no repaint) rather than a loop.

Why it is worth compiling rather than grepping: the 0.8.2 report ("boxes after using the
network") was a reclaim that was armed and never performed, and the two ways to make it worse --
performing it while a bring-up is in flight, or retrying every frame -- freeze the device. None
of those shapes is visible in a code review.

The two .cpp files are copied into the temp directory before compiling: ``#include "X.h"``
searches the including file's own directory first, so compiling them in place would pick up the
real headers sitting next to them in ``src/`` and ignore the stubs.
"""

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# One shared state/declaration header; every stub header is a thin include of it so the
# signatures cannot drift from each other.
HARNESS = r'''
#pragma once
#include <cstdint>
#include <set>
#include <string>

extern uint32_t gNow;
extern bool gPending, gRadioIdle, gStationClaimed, gNetworkHeld;
extern uint32_t gArmedAtMs;
extern int gClearCalls, gRearmCalls, gReleaseCalls, gEnsureCalls, gTypoApplyCalls, gRepaints,
    gFaultRaises;
extern bool gBackgroundActive, gPackReady, gFaceOnSd, gSupplementsOk;
extern bool gLeaveRolesMissing, gInRenderLock, gNestedLock, gLoadOutsideLock;
extern std::set<int> gRegistered;
extern std::string gLastInfo, gLastErr;

inline uint32_t millis() { return gNow; }

constexpr int UI_10_FONT_ID = 10;
constexpr int UI_12_FONT_ID = 12;
constexpr int SMALL_FONT_ID = 13;
constexpr int CONTROL_18_FONT_ID = 18;

class GfxRenderer {
 public:
  bool isFontRegistered(int id) const { return gRegistered.count(id) != 0; }
};

struct SdCardFontSystemStub {
  void ensureLoaded(GfxRenderer&);
  void releaseLoadedFont(GfxRenderer&);
  bool hasSupplementFonts() const { return gSupplementsOk; }
};
inline SdCardFontSystemStub sdFontSystem;

inline void SdCardFontSystemStub::ensureLoaded(GfxRenderer&) {
  // The design is that the reload runs under the render lock: the render task shares these
  // maps. Recording a call made outside it is the whole point of the stub.
  if (!gInRenderLock) gLoadOutsideLock = true;
  ++gEnsureCalls;
  if (gLeaveRolesMissing) return;
  for (const int id : {UI_10_FONT_ID, UI_12_FONT_ID, SMALL_FONT_ID, CONTROL_18_FONT_ID}) gRegistered.insert(id);
}

inline void SdCardFontSystemStub::releaseLoadedFont(GfxRenderer&) {
  ++gReleaseCalls;
  // unloadAll() drops the role -> pack bindings along with the face.
  gRegistered.clear();
}

namespace system_font_pack {
inline bool ready() { return gPackReady; }
}
namespace system_core_font {
inline bool faceOnSd() { return gFaceOnSd; }
}
namespace background_work {
inline bool active() { return gBackgroundActive; }
}

struct CrossPointSettingsStub {
  int uiFontScale = 2;
};
inline CrossPointSettingsStub SETTINGS;

namespace typography {
inline void apply(GfxRenderer&, int) { ++gTypoApplyCalls; }
}

class ActivityManager {
 public:
  void requestUpdate() { ++gRepaints; }
};

// Non-reentrant, like the real one: nesting is a deadlock, not a slow path.
struct RenderLock {
  RenderLock() {
    if (gInRenderLock) gNestedLock = true;
    gInRenderLock = true;
  }
  ~RenderLock() { gInRenderLock = false; }
};

template <class... Args>
void logInfo(const char*, const char* fmt, Args&&...) {
  gLastInfo = fmt;
}
// Variadic like the real macro: a `((void)0)` stub makes every argument-only-for-logging
// variable "unused", and -Werror then rejects the production source rather than the stub.
template <class... Args>
void logErr(const char*, const char* fmt, Args&&...) {
  gLastErr = fmt;
}
#define LOG_INF(...) logInfo(__VA_ARGS__)
#define LOG_ERR(...) logErr(__VA_ARGS__)

namespace fault {
enum class Code : uint16_t { FontRolesRebuilt = 0xA6 };
inline void raise(Code, uint32_t = 0) { ++gFaultRaises; }
}  // namespace fault
'''

STUBS = {
    "Arduino.h": "#include \"harness.h\"\n",
    "FaultLog.h": "#include \"harness.h\"\n",
    "GfxRenderer.h": "#include \"harness.h\"\n",
    "SystemCoreFont.h": "#include \"harness.h\"\n",
    "SystemFontPack.h": "#include \"harness.h\"\n",
    "BackgroundWork.h": "#include \"harness.h\"\n",
    "CrossPointSettings.h": "#include \"harness.h\"\n",
    "Logging.h": "#include \"harness.h\"\n",
    "SdCardFontSystem.h": "#include \"harness.h\"\n",
    "Typography.h": "#include \"harness.h\"\n",
    "fontIds.h": "#include \"harness.h\"\n",
    "activities/ActivityManager.h": "#include \"harness.h\"\n",
    "activities/RenderLock.h": "#include \"harness.h\"\n",
    "NetworkStartup.h": r'''#include "harness.h"
// The reclaim pairing's state, as the real NetworkStartup exposes it.
namespace NetworkStartup {
inline bool renderMemoryRestorePending() { return gPending; }
inline bool radioIdle() { return gRadioIdle; }
inline bool stationClaimed() { return gStationClaimed; }
inline bool networkHeld() { return gNetworkHeld; }
inline uint32_t renderMemoryArmedAtMs() { return gArmedAtMs; }
inline void clearRenderMemoryRestore() {
  gPending = false;
  ++gClearCalls;
}
inline void rearmRenderMemoryRestore() {
  gPending = true;
  ++gRearmCalls;
}
}  // namespace NetworkStartup
''',
}

CHECK = r'''
#include "harness.h"
#include <cassert>
#include <cstdio>

uint32_t gNow = 0;
bool gPending = false, gRadioIdle = true, gStationClaimed = false, gNetworkHeld = false;
uint32_t gArmedAtMs = 0;
int gClearCalls = 0, gRearmCalls = 0, gReleaseCalls = 0, gEnsureCalls = 0, gTypoApplyCalls = 0,
    gRepaints = 0, gFaultRaises = 0;
bool gBackgroundActive = false, gPackReady = true, gFaceOnSd = true, gSupplementsOk = true;
bool gLeaveRolesMissing = false, gInRenderLock = false, gNestedLock = false, gLoadOutsideLock = false;
std::set<int> gRegistered;
std::string gLastInfo, gLastErr;

#include "FontRestorePolicy.h"

namespace font_health {
void tick(GfxRenderer& renderer, ActivityManager& activityManager);
}
namespace font_reclaim {
void releaseForMemory(GfxRenderer& renderer);
}

namespace {

// Counters are per scenario; TIME IS NOT. tick() keeps its pacing in function-local statics, so
// this program walks one forward-only clock across every scenario -- resetting the clock between
// them made a later scenario's first tick fall inside the previous one's backoff, and the
// failure looked like a policy bug instead of a test bug.
void reset() {
  gPending = false;
  gRadioIdle = true;
  gStationClaimed = gNetworkHeld = gBackgroundActive = gLeaveRolesMissing = false;
  gArmedAtMs = 0;
  gClearCalls = gRearmCalls = gReleaseCalls = gEnsureCalls = gTypoApplyCalls = gRepaints =
      gFaultRaises = 0;
  gPackReady = gFaceOnSd = gSupplementsOk = true;
  gInRenderLock = false;
  gRegistered = {UI_10_FONT_ID, UI_12_FONT_ID, SMALL_FONT_ID, CONTROL_18_FONT_ID};
  gLastInfo.clear();
  gLastErr.clear();
}

void advance(uint32_t ms) { gNow += ms; }

font_restore::Situation situation(bool pending, bool idle, bool claimed, bool held, uint32_t elapsed) {
  font_restore::Situation s;
  s.pending = pending;
  s.radioIdle = idle;
  s.stationClaimed = claimed;
  s.networkHeld = held;
  s.elapsedMs = elapsed;
  return s;
}

}  // namespace

int main() {
  GfxRenderer renderer;
  ActivityManager activityManager;

  // ---- the pairing rule itself (the real header, compiled here) ------------------------
  assert(!font_restore::due(situation(false, true, false, false, 100000)));
  assert(!font_restore::due(situation(true, true, false, false, font_restore::kMinQuietMs - 1)));
  assert(font_restore::due(situation(true, true, false, false, font_restore::kMinQuietMs)));
  assert(!font_restore::due(situation(true, false, false, false, 100000)));   // driver busy
  assert(!font_restore::due(situation(true, true, true, false, 100000)));     // bring-up claimed
  assert(!font_restore::due(situation(true, true, false, true, 100000)));     // request in flight

  // ---- arming: the reclaim half of the contract ---------------------------------------
  advance(10000);
  reset();
  font_reclaim::releaseForMemory(renderer);
  assert(gReleaseCalls == 1);
  assert(gRearmCalls == 1);
  assert(gPending);
  assert(gRegistered.empty());

  // ---- performing it: once, under the render lock, then one repaint -------------------
  advance(10000);
  reset();
  gPending = true;
  gRegistered.clear();       // the reclaim dropped them
  gArmedAtMs = gNow - 2000;  // past kMinQuietMs, nothing claimed, no request in flight
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 1);
  assert(gTypoApplyCalls == 1);
  assert(!gLoadOutsideLock);  // the reload took the lock itself
  assert(!gNestedLock);       // and never nested it
  assert(!gPending);          // consumed, not left armed
  assert(gClearCalls == 1);
  assert(gRepaints == 1);
  assert(gLastInfo.find("given back") != std::string::npos);  // the line an operator greps for
  // Nothing more happens for the same reclaim.
  advance(1000);
  font_health::tick(renderer, activityManager);
  advance(5000);
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 1 && gRepaints == 1);

  // ---- a reclaim armed while the network is busy stays armed -------------------------
  advance(10000);
  reset();
  gPending = true;
  gArmedAtMs = gNow - 60000;
  gNetworkHeld = true;       // a TLS request or the web server holds the radio
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 0 && gRepaints == 0 && gPending);
  gNetworkHeld = false;
  advance(2000);
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 1 && gRepaints == 1 && !gPending);

  // ---- a restore that did not bring everything back ---------------------------------
  // The post-checks exist only in a vector-font build (without the macro the code skips them),
  // so the two configurations have different contracts and both are asserted. A missing
  // *supplement* isolates the restore path: roles stay registered, so the independent role
  // watchdog has nothing to rebuild and cannot mask the result.
  advance(10000);
  reset();
  gPending = true;
  gArmedAtMs = gNow - 2000;
  gSupplementsOk = false;
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 1);
  assert(gTypoApplyCalls == 1);
#if CROSSPOINT_VECTOR_FONTS
  assert(gPending);            // re-armed, so a later attempt can still happen
  assert(gRearmCalls == 1);
  assert(gRepaints == 0);      // no repaint for a repair that did not happen
  // Backoff: the very next tick must not try again ...
  advance(1);
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 1);
  // ... and it must try again once the backoff expires rather than never.
  advance(20000);
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 2);
#else
  // No vector fonts: the reclaim is a plain reload, so it completes and repaints even with the
  // supplement missing. Pin that difference rather than pretending the builds agree.
  assert(!gPending);
  assert(gRearmCalls == 0);
  assert(gRepaints == 1);
  advance(20000);
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 1);   // and it does not run again for the same reclaim
#endif
  assert(!gNestedLock && !gLoadOutsideLock);

  // ---- roles missing WITHOUT a reclaim: rebuild, or pace a refusal --------------------
  advance(10000);
  reset();
  gRegistered.clear();
  gPackReady = false;
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 0);   // nothing to rebuild from
  assert(gRepaints == 0);
  assert(gFaultRaises == 0);   // a refusal is not a rebuild
  assert(gLastErr.find("unavailable") != std::string::npos);
  gPackReady = true;
  advance(20000);
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 1);
  assert(gRepaints == 1);
  assert(gFaultRaises == 1);   // the watchdog reports what it rebuilt
  advance(1000);
  font_health::tick(renderer, activityManager);
  assert(gEnsureCalls == 1 && gRepaints == 1);

  // ---- a healthy loop does nothing ---------------------------------------------------
  advance(10000);
  reset();
  for (int i = 0; i < 40; ++i) {
    advance(250);
    font_health::tick(renderer, activityManager);
  }
  assert(gEnsureCalls == 0 && gTypoApplyCalls == 0 && gRepaints == 0 && gRearmCalls == 0);
  assert(!gNestedLock && !gLoadOutsideLock);

  printf("font-restore pairing: all assertions passed\n");
  return 0;
}
'''


class WifiFontRecoveryTest(unittest.TestCase):
    def test_production_pairing(self):
        with tempfile.TemporaryDirectory(prefix="font-restore-") as directory:
            base = Path(directory)
            stubs = base / "stubs"
            (stubs / "activities").mkdir(parents=True)
            (stubs / "harness.h").write_text(HARNESS)
            for name, text in STUBS.items():
                (stubs / name).write_text(text)
            # Real implementations, copied so the incidental headers next to them in src/ do not
            # shadow the stubs.
            for name in ("FontHealth.cpp", "FontReclaim.cpp"):
                shutil.copyfile(ROOT / "src" / name, base / name)
            check = base / "check.cpp"
            check.write_text(CHECK)
            binary = base / "check"
            # Both shipping configurations: readpico defines CROSSPOINT_VECTOR_FONTS, C3 does
            # not, and the failure/backoff half of the contract exists only in the former.
            for define in ("-DCROSSPOINT_VECTOR_FONTS=1", "-DCROSSPOINT_VECTOR_FONTS=0"):
                with self.subTest(define=define):
                    subprocess.run(
                        [*CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", define,
                         "-I" + str(stubs), "-I" + str(ROOT / "src"),
                         str(check), str(base / "FontHealth.cpp"), str(base / "FontReclaim.cpp"),
                         "-o", str(binary)],
                        check=True,
                    )
                    subprocess.run([str(binary)], check=True)


CXX = ("c++",)
if "CXX" in __import__("os").environ:
    CXX = tuple(__import__("os").environ["CXX"].split())

if __name__ == "__main__":
    unittest.main()