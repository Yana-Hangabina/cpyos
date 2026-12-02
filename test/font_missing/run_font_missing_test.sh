#!/bin/sh
# Host regression for the missing-glyph coverage epoch.
#
#   lib/GfxRenderer/FontCacheManager.cpp -- the queue and its re-validation
#
# It compiles the REAL source against the doubles in stubs/ (a family whose
# coverage is the codepoint list you give it, a recording logger, empty SD/TTF
# registries), so what is tested is the shipped decision, not a re-typed copy.
#
# Why this exists: reportMissingCodepoint() runs at *draw* time and decides "no
# registered face covers this". The prompt that offers the font download runs
# later, in the same main-loop pass where font_health::tick() restores the faces
# that NetworkStartup::prepare() released for networking. On the device that
# produced the fix, 265 reclaims meant the UI faces were gone on every Wi-Fi
# bring-up, so a title rendered in that window queued a codepoint whose face was
# back a few milliseconds later -- and the user was told to download fonts.
#
# Each mutation removes one gate and must turn the suite red. Two vacuous green
# paths are refused outright:
#   * a patch that does not modify the file at all     -- caught by cmp
#   * a patch that modifies the wrong place in the file -- caught by marker
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
CPP_REL="lib/GfxRenderer/FontCacheManager.cpp"
CXX=${CXX:-g++}
BUILD_DIR=$(mktemp -d "${TMPDIR:-/tmp}/font-missing-test.XXXXXX")
trap 'rm -rf "$BUILD_DIR"' EXIT HUP INT TERM

run_suite() {
  out=$1
  src=$2
  mkdir -p "$(dirname "$out")"
  # -DENABLE_CHINESE_VERSION because the whole missing-glyph API is inside that
  # guard (it is the Chinese-capable builds' feature).
  "$CXX" -std=c++20 -O1 -Wall -Wextra -fsanitize=address,undefined \
    -DENABLE_CHINESE_VERSION=1 \
    -I"$SCRIPT_DIR/stubs" -I"$REPO_ROOT/lib/GfxRenderer" -I"$REPO_ROOT/lib/Utf8" \
    -o "$out" "$SCRIPT_DIR/FontMissingTest.cpp" "$src" "$REPO_ROOT/lib/Utf8/Utf8.cpp"
  "$out"
}

mutate() {
  label=$1
  marker=$2
  patch=$3
  dir="$BUILD_DIR/m_$(printf '%s' "$label" | tr -cd '[:alnum:]')"
  mkdir -p "$dir"
  cp "$REPO_ROOT/$CPP_REL" "$dir/FontCacheManager.cpp"
  "$patch" "$dir/FontCacheManager.cpp"
  if cmp -s "$dir/FontCacheManager.cpp" "$REPO_ROOT/$CPP_REL"; then
    echo "FAIL: '$label' did not modify $CPP_REL; the run below would pass vacuously" >&2
    exit 1
  fi
  if ! grep -qF "$marker" "$dir/FontCacheManager.cpp"; then
    echo "FAIL: '$label' did not land where intended (missing '$marker')" >&2
    exit 1
  fi
  if run_suite "$dir-run/test" "$dir/FontCacheManager.cpp" >/dev/null 2>&1; then
    echo "FAIL: mutation not detected ($label)" >&2
    exit 1
  fi
  echo "mutation detected ($label)"
}

# --- the mutations -----------------------------------------------------------------------

# 1. The epoch gate is removed: an entry recorded under a face set that no longer
#    exists is served to the prompt as if it had been measured just now.
drop_epoch_gate() {
  perl -0pi -e 's/if \(entry\.epoch != coverageEpoch_\) continue;/if (false) continue; \/* XM-NOEPOCH *\//' "$1"
}
# 2. The coverage re-check is removed: a face that was added after the entry was
#    recorded (and before the next registry notification) no longer clears it.
drop_coverage_gate() {
  perl -0pi -e 's/if \(anyRegisteredFaceCovers\(entry\.codepoint, entry\.style\)\) continue;/if (false) continue; \/* XM-NOCOVER *\//' "$1"
}
# 3. The re-stamp is removed: a miss that is still being reported keeps its first
#    epoch, so the first reclaim/restore pair silences a genuine miss forever.
drop_restamp() {
  perl -0pi -e 's/missingCodepoints_\[i\]\.epoch = coverageEpoch_;/(void)0; \/* XM-NORESTAMP *\//' "$1"
}

echo "== font missing: coverage epoch =="
run_suite "$BUILD_DIR/normal/test" "$REPO_ROOT/$CPP_REL"

mutate "epoch gate removed"    '/* XM-NOEPOCH */'    drop_epoch_gate
mutate "coverage gate removed" '/* XM-NOCOVER */'    drop_coverage_gate
mutate "re-stamp removed"      '/* XM-NORESTAMP */'  drop_restamp

# The epoch is only useful if the renderer bumps it at the two places fontMap is
# mutated. That pair is not host-compilable (GfxRenderer.cpp needs the ESP HAL), so
# it is checked statically here -- including a synthetic broken sample, because a
# source grep that matches nothing passes silently.
python3 "$SCRIPT_DIR/check_registry_wiring.py"

echo "font missing host regression: PASS"