#!/usr/bin/env bash
# Per-translation-unit compile gate for the two files this change adds logic to.
#
# This is not a firmware build and does not replace one. It answers exactly one question --
# does the code type-check -- because the alternative is discovering a typo in a select()
# call inside a full build on a disk with 15 GB free.
#
# Three layers, each proving something the others cannot:
#
# 1. host, both branches of src/network/DownloadProbe.cpp. The SIMULATOR branch uses the
#    host's own BSD sockets. The device branch is compiled through
#    test/network_routes/stubs/posix-compat/lwip/*.h, which forwards to the same host
#    sockets so the call shapes -- socket()/fcntl(O_NONBLOCK)/connect()/select()/
#    FD_ISSET/getsockopt(SO_ERROR)/close(), which is exactly what lwIP exposes under those
#    names -- get type-checked instead of committed untested.
#
# 2. The cross compilers get src/network/RouteMemory.cpp and test/network_routes/SharedCodeTu.cpp,
#    which instantiates every inline body and static_assert in DownloadProbe.h, RouteMemory.h,
#    DownloadRoutes.h and CrossMuxEndpoints.h. This is where char signedness (the
#    `c <= 0x20` control test), size_t width and the "memcpy, never a cast" alignment rule
#    would bite, and inline-in-header code is otherwise never compiled for a target until
#    something calls it.
#
# 3. The SDK-header assertion. A cross compile of the lwIP branch is not achievable outside
#    the build system here -- the real chain needs pioarduino's full -isystem set, and
#    toolchain-xtensa-esp-elf in this install has no xtensa/config/core.h at all. So instead
#    of pretending, the gate asserts against the installed SDK that the two headers this file
#    includes exist for every shipping chip, and that getaddrinfo/freeaddrinfo are actually
#    declared reachable from <lwip/netdb.h>. A name that does not exist on the device is the
#    failure mode worth catching; the compiler flag soup is not.
#
# NOT PROVEN by any of this: that lwIP behaves like the host libc at runtime; that the Plus
# port's ESP32-S31 preview toolchain (ESP-IDF 6.1, --preview) accepts this file -- the riscv
# check uses esp32c3, the closest installed target, and says so; that anything links; that it
# fits in a partition; that it works on a device.
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
cd "$ROOT"

STUBS=test/network_routes/stubs
OUT=${TMPDIR:-/tmp}/download_probe_compile_gate
mkdir -p "$OUT"
ran=0
skipped=0

check() {  # check <label> <compiler> <source> <extra flags...>
  local label=$1 compiler=$2 source=$3
  shift 3
  if ! "$compiler" -std=c++20 -Wall -Wextra -Werror -fsyntax-only \
       -I "$STUBS" -I src -I src/network "$@" "$source" >"$OUT/log" 2>&1; then
    if grep -qi 'unrecognized command-line option\|unrecognized command line option' "$OUT/log"; then
      echo "SKIP $label (toolchain here does not accept the flags; not a code failure)"
      skipped=$((skipped + 1))
      return 0
    fi
    echo "FAIL $label"
    sed -n '1,40p' "$OUT/log"
    exit 1
  fi
  echo "OK   $label"
  ran=$((ran + 1))
}

PIO=${PLATFORMIO_DIR:-$HOME/.platformio}/packages
LIBS=$PIO/framework-arduinoespressif32-libs

echo "-- 1. host: both branches of the measurement layer --"
check "host / SIMULATOR branch (BSD sockets)" "${CXX:-g++}" src/network/DownloadProbe.cpp -DSIMULATOR
check "host / device branch (posix-compat lwip shim)" "${CXX:-g++}" src/network/DownloadProbe.cpp \
  -I "$STUBS/posix-compat"

echo "-- 2. cross compilers: the shared-code baseline --"
XT=$(ls "$PIO"/toolchain-xtensa-esp-elf/bin/xtensa-esp32-elf-g++ 2>/dev/null || true)
if [ -n "$XT" ]; then
  check "xtensa esp32: RouteMemory.cpp" "$XT" src/network/RouteMemory.cpp -mlongcalls
  check "xtensa esp32: every inline body and static_assert" "$XT" test/network_routes/SharedCodeTu.cpp -mlongcalls
else
  echo "SKIP xtensa (toolchain-xtensa-esp-elf not installed)"
  skipped=$((skipped + 1))
fi

RV=$(ls "$PIO"/toolchain-riscv32-esp/bin/riscv32-esp-elf-g++ 2>/dev/null || true)
if [ -n "$RV" ]; then
  # esp32c3 is the closest installed riscv-esp target to the Plus port's ESP32-S31. It is
  # not the S31: that needs the ESP-IDF 6.1 preview toolchain, which this gate will not
  # pretend to stand in for.
  RVFLAGS="-march=rv32imc -mabi=ilp32"
  # shellcheck disable=SC2086
  check "riscv32-esp esp32c3 (Plus family, not the S31): RouteMemory.cpp" "$RV" \
    src/network/RouteMemory.cpp $RVFLAGS
  # shellcheck disable=SC2086
  check "riscv32-esp esp32c3 (Plus family, not the S31): every inline body" "$RV" \
    test/network_routes/SharedCodeTu.cpp $RVFLAGS
else
  echo "SKIP riscv32-esp (toolchain-riscv32-esp not installed)"
  skipped=$((skipped + 1))
fi

echo "-- 3. the device socket headers and symbols exist in the installed SDK --"
PROBE="$OUT/lwip_surface.cpp"
cat >"$PROBE" <<'EOFPROBE'
// Proves the exact surface src/network/DownloadProbe.cpp uses is declared by the SDK.
#include <lwip/netdb.h>
#include <lwip/sockets.h>

static_assert(sizeof(struct addrinfo) > 0, "addrinfo missing from the SDK headers");
static_assert(sizeof(struct sockaddr_in) > 0, "sockaddr_in missing from the SDK headers");
static_assert(sizeof(fd_set) > 0, "fd_set missing from the SDK headers");

void* lwip_surface_probe() {
  (void)&getaddrinfo;
  (void)&freeaddrinfo;
  (void)&socket;
  (void)&connect;
  (void)&select;
  (void)&getsockopt;
  return nullptr;
}
EOFPROBE
for chip in esp32 esp32s3 esp32c3; do
  root="$LIBS/$chip/include/lwip"
  if [ ! -d "$root" ]; then
    echo "SKIP lwIP headers for $chip (not installed)"
    skipped=$((skipped + 1))
    continue
  fi
  # Ordered so lwip/include's #include_next reaches lwip/lwip/src/include, and newlib's
  # platform_include supplies the sys/ioctl.h that lwipopts.h wants.
  SDKINC="-I$root/include -I$root/lwip/src/include -I$root/port/include -I$LIBS/$chip/include/newlib/platform_include -I$LIBS/$chip/dio_qspi/include"
  for d in "$LIBS/$chip"/include/*/include "$LIBS/$chip"/include/*/*/include; do
    [ -d "$d" ] && SDKINC="$SDKINC -I$d"
  done
  compiler=${XT:-}
  [ -n "$compiler" ] || compiler=${CXX:-g++}
  # shellcheck disable=SC2086
  if "$compiler" -std=c++20 -fsyntax-only $SDKINC "$PROBE" >"$OUT/lwip.log" 2>&1; then
    echo "OK   lwIP socket surface resolves for $chip"
    ran=$((ran + 1))
  else
    echo "NOTE lwIP headers for $chip need the build system's full flag set here; falling back to a declaration grep"
    if grep -q "getaddrinfo" "$root/lwip/src/include/lwip/netdb.h" && [ -f "$root/include/lwip/sockets.h" ]; then
      echo "OK   $chip: <lwip/sockets.h> present and getaddrinfo declared in <lwip/netdb.h>"
      ran=$((ran + 1))
    else
      echo "FAIL $chip: neither the compile nor the header check passed" >&2
      tail -12 "$OUT/lwip.log" >&2
      exit 1
    fi
  fi
done

if [ "$ran" -lt 4 ]; then
  echo "FAIL: only $ran checks ran; that is not a gate" >&2
  exit 1
fi

# A compile gate that cannot fail is the same trap as a test that cannot fail.
TARGET=src/network/DownloadProbe.cpp
SAVED=$(mktemp "${TMPDIR:-/tmp}/download-probe.XXXXXX")
BEFORE=$(shasum -a 256 "$TARGET" | awk '{print $1}')
cp "$TARGET" "$SAVED"
restore_probe() { cp "$SAVED" "$TARGET"; rm -f "$SAVED"; }
trap restore_probe EXIT HUP INT TERM
python3 - "$TARGET" <<'PY'
import sys
path = sys.argv[1]
src = open(path, encoding="utf-8").read()
needle = "getsockopt(slots[i].fd, SOL_SOCKET, SO_ERROR, &soError, &len);"
if src.count(needle) != 1:
    sys.exit("compile-gate mutation needle appears %d times" % src.count(needle))
open(path, "w", encoding="utf-8").write(
    src.replace(needle, "getsockopt(slots[i].fd, SOL_SOCKET, SO_ERROR, soError, &len);", 1))
PY
if "${CXX:-g++}" -std=c++20 -Wall -Wextra -Werror -fsyntax-only \
     -I "$STUBS" -I src -I src/network -I "$STUBS/posix-compat" "$TARGET" >/dev/null 2>&1; then
  echo "FAIL: the gate accepted a getsockopt() call with a non-pointer argument" >&2
  exit 1
fi
echo "OK   gate self-check: a broken getsockopt call is rejected"
restore_probe
trap - EXIT HUP INT TERM
AFTER=$(shasum -a 256 "$TARGET" | awk '{print $1}')
if [ "$BEFORE" != "$AFTER" ]; then
  echo "FAIL: $TARGET was not restored ($BEFORE -> $AFTER)" >&2
  exit 1
fi
echo "   $TARGET restored byte-for-byte"

echo "download probe compile gate: $ran compiled, $skipped skipped"
echo "NOT PROVEN here: linking, the ESP32-S31 preview toolchain, image size, device behaviour"
