#!/usr/bin/env bash
# Host regression for route selection: shortlist ordering, the RTT probe's decision
# core, the published mirror list, and the persisted-route policy.
#
#   src/network/DownloadRoutes.cpp        -- the ordered candidate list
#   src/network/DownloadProbe.h           -- bestIndex / bestTimingIndex / probeTarget
#   src/network/RouteMemory.h             -- what is trusted, for how long, on disk
#   src/network/RouteMemory.cpp           -- the SD half, against stubs/HalStorage.h
#   src/network/CrossMuxEndpoints.h       -- the mirror list itself
#
# Everything is compiled as shipped. The pure parts are inline in their headers for exactly
# this reason; the SD-writing half is compiled here against a storage stub rather than
# described. test/partition_pack_plan and test/http_header set the precedent.
#
# The mutations are not decoration. Each one removes a rule the shipped code used to violate
# in the field, and a suite that cannot fail is not evidence: the bug this harness exists for
# -- GitHub direct sorted ahead of every untried mirror -- was green under the previous
# suite, because that suite asserted the wrong order.
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
CXX=${CXX:-g++}
OUT=${TMPDIR:-/tmp}/download_routes_host_test
MUT=${TMPDIR:-/tmp}/download_routes_mut
STUBS=test/network_routes/stubs

cd "$ROOT"
rm -rf "$MUT"
mkdir -p "$OUT"

common_flags="-std=c++20 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined"

compile_routes() {  # compile_routes <outfile> <source-root>
  local out=$1 root=$2
  # stubs first: src/CrossPointSettings.h drags in ArduinoJson and the whole HAL, and
  # CrossMuxEndpoints.h only needs the ContentProfile enum.
  # shellcheck disable=SC2086
  $CXX $common_flags -I "$STUBS" -I "$root/src" -I "$root/src/network" \
    -o "$out" test/network_routes/DownloadRoutesTest.cpp "$root/src/network/DownloadRoutes.cpp"
}

compile_memory() {  # compile_memory <outfile> <source-root>
  local out=$1 root=$2
  # shellcheck disable=SC2086
  $CXX $common_flags -I "$STUBS" -I "$root/src" -I "$root/src/network" \
    -o "$out" test/network_routes/RouteMemoryDeviceTest.cpp "$root/src/network/RouteMemory.cpp"
}

echo "== shipped: route list, probe core, route policy =="
compile_routes "$OUT/routes" "$ROOT"
"$OUT/routes"

echo "== shipped: route memory on the card =="
compile_memory "$OUT/memory" "$ROOT"
"$OUT/memory"

# No second mirror list, and no dead route anywhere in the tree, as a literal the firmware
# can act on. CrossMuxEndpoints.h is the only owner; src/pdf/PdfEngineUpdate.cpp used to keep
# a seven-entry kFallbackMirrors copy for non-CPYOS_OTA_MANIFEST_URL builds and it went stale
# exactly as that header's comment predicts. Quoted literals only, so the comments explaining
# why each route was dropped do not count.
echo "== no duplicate or dead mirror literals in src/ =="
dead_hits=$(grep -rn '"https://git\.yylx\.win/"\|"https://ghproxy\.homeboyc\.cn/"' src 2>/dev/null || true)
if [ -n "$dead_hits" ]; then
  echo "FAIL: a dropped mirror is still compiled into the firmware:" >&2
  echo "$dead_hits" >&2
  exit 1
fi
fallback_copies=$(grep -rn 'return kFallbackMirrors;\|kFallbackMirrors\[\] *=' src 2>/dev/null || true)
if [ -n "$fallback_copies" ]; then
  echo "FAIL: a second mirror list is back (one owner: CrossMuxEndpoints.h):" >&2
  echo "$fallback_copies" >&2
  exit 1
fi
list_owners=$(grep -rln 'CPYOS_DOWNLOAD_MIRRORS' src | wc -l | tr -d ' ')
if [ "$list_owners" -lt 3 ]; then
  echo "FAIL: only $list_owners file(s) read CPYOS_DOWNLOAD_MIRRORS; the dead-literal grep above" >&2
  echo "      would then be checking a list nobody uses, which is a green light and not a gate" >&2
  exit 1
fi
echo "   clean: $list_owners files read the shared list, 0 dead literals, 0 fallback copies"

# mutate <name> <relpath> <compile-fn> <needle> <replacement>
mutate() {
  local name=$1 rel=$2 builder=$3 needle=$4 repl=$5
  local dir="$MUT/$(printf '%s' "$name" | tr -cd '[:alnum:]')"
  mkdir -p "$dir/src"
  cp -R src/network "$dir/src/network"
  python3 - "$dir/$rel" "$needle" "$repl" <<'PY'
import sys
path, needle, repl = sys.argv[1], sys.argv[2], sys.argv[3]
src = open(path, encoding="utf-8").read()
if src.count(needle) != 1:
    sys.exit("mutation needle %r appears %d times in %s" % (needle[:70], src.count(needle), path))
open(path, "w", encoding="utf-8").write(src.replace(needle, repl, 1))
PY
  if cmp -s "$dir/$rel" "$rel"; then
    echo "FAIL: mutation '$name' did not change $rel" >&2
    exit 1
  fi
  if ! "$builder" "$dir/bin" "$dir" 2>"$dir/build.log"; then
    echo "FAIL: mutation '$name' did not compile" >&2
    sed -n '1,25p' "$dir/build.log" >&2
    exit 1
  fi
  if "$dir/bin" >"$dir/run.log" 2>&1; then
    echo "FAIL: mutation '$name' was not detected -- the assertions are decorative" >&2
    tail -5 "$dir/run.log" >&2
    exit 1
  fi
  echo "   detected: '$name' -> $(grep -c '^FAIL line' "$dir/run.log") failing assertion(s)"
}

# ---------------------------------------------------------------- download_routes
# 1. The original bug, restored exactly: GitHub direct placed before the mirrors.
#    addUnique() de-duplicates, so the later "github" add is a no-op and the shortlist is
#    the pre-fix order -- which is what this whole change is about.
mutate "github-direct-ahead-of-mirrors" src/network/DownloadRoutes.cpp compile_routes \
  '  if (includeAllMirrors && mirrors != nullptr) {' \
  '  addUnique(out, "github", origin, timeoutMs, maxCandidates);  // XM-ORDER
  if (includeAllMirrors && mirrors != nullptr) {'

# 1b. The 2026-12-07 field failure, restored: only one ordinary mirror fallback,
#     so the second-best mirror (the only one that delivered bytes) is never a
#     candidate and R2 + direct take the remaining slots.
mutate "one-mirror-fallback" src/network/DownloadRoutes.cpp compile_routes \
  '    constexpr size_t kOrdinaryMirrorCount = 3;' \
  '    constexpr size_t kOrdinaryMirrorCount = 1;  // XM-ONEFALLBACK'

# 2. The RTT rule: let a bytes/s measurement outvote a connect time.
mutate "throughput-outvotes-rtt" src/network/DownloadProbe.h compile_routes \
  '    const bool tClearlyFaster = t.connectMs + kRttTieMs < b.connectMs;
    const bool bClearlyFaster = b.connectMs + kRttTieMs < t.connectMs;' \
  '    const bool tClearlyFaster = t.bytesPerSecond > b.bytesPerSecond;  // XM-BPS
    const bool bClearlyFaster = t.bytesPerSecond < b.bytesPerSecond;'

# 3. An unmeasured first byte must not win by being zero.
mutate "zero-first-byte-wins" src/network/DownloadProbe.h compile_routes \
  '      const uint32_t tFirst = (t.firstByteMs == 0) ? UINT32_MAX : t.firstByteMs;
      const uint32_t bFirst = (b.firstByteMs == 0) ? UINT32_MAX : b.firstByteMs;' \
  '      const uint32_t tFirst = t.firstByteMs;  // XM-ZEROFIRST
      const uint32_t bFirst = b.firstByteMs;'

# 3b. The RTT noise band, dropped and widened. Both directions matter: without a band a
#     5 ms jitter overrides the measured-quality order, and with an infinite band the
#     probe stops eliminating the routes it exists to eliminate.
mutate "rtt-band-dropped" src/network/DownloadProbe.h compile_routes \
  'inline constexpr uint32_t kRttTieMs = 80;' \
  'inline constexpr uint32_t kRttTieMs = 0;  // XM-NOBAND'
mutate "rtt-band-infinite" src/network/DownloadProbe.h compile_routes \
  'inline constexpr uint32_t kRttTieMs = 80;' \
  'inline constexpr uint32_t kRttTieMs = 100000u;  // XM-ALLBAND'

# 4. probeTarget: truncating instead of rejecting would probe a different host.
mutate "probe-target-truncates" src/network/DownloadProbe.h compile_routes \
  '  const size_t length = hostEnd - start;
  if (length == 0 || length > kMaxProbeHostBytes || length >= cap) return false;' \
  '  size_t length = hostEnd - start;  // XM-TRUNC
  if (length == 0) return false;
  if (length > kMaxProbeHostBytes) length = kMaxProbeHostBytes;
  if (length >= cap) length = cap - 1;'

# 5. The legacy comparator must still prefer a working route over a failed one.
mutate "failed-route-beats-working-one" src/network/DownloadProbe.h compile_routes \
  '    if (!m.ok) continue;' \
  '    if (!m.ok && false) continue;  // XM-FAILEDOK'

# 6. route_memory's "-" must mean "direct won", not "nothing remembered".
mutate "remembered-direct-is-ignored" src/network/DownloadRoutes.cpp compile_routes \
  '  const bool preferDirect = preferredMirror == "-";' \
  '  const bool preferDirect = false;  // XM-NODIRECT'

# 7. The evicting failure has to reach the card, or every reboot retries a dead mirror.
mutate "eviction-not-persisted" src/network/RouteMemory.cpp compile_memory \
  '  if (!writeRecord(g_memory)) {' \
  '  if (false) {'

# 8. The eviction counter must saturate, not wrap.
mutate "failure-counter-wraps" src/network/RouteMemory.h compile_routes \
  '  if (next.failures < kForgetAfterFailures) ++next.failures;' \
  '  ++next.failures;  // XM-WRAP'

# 7. A success must clear the consecutive-failure streak.
mutate "success-keeps-the-failure-streak" src/network/RouteMemory.h compile_routes \
  '  next.failures = 0;
  next.savedAt = clockLooksSet(now) ? now : current.savedAt;' \
  '  next.failures = current.failures;  // XM-STREAK
  next.savedAt = clockLooksSet(now) ? now : current.savedAt;'

# 8. An expired record must stop being trusted while the clock is set.
mutate "ttl-never-expires" src/network/RouteMemory.h compile_routes \
  '  return (now - memory.savedAt) <= kTtlSeconds;' \
  '  return true;  // XM-NOTTL'

# 9. The record's magic is what makes an old format read as "no memory".
mutate "record-magic-unchecked" src/network/RouteMemory.h compile_routes \
  '  if (ends[0] - bounds[0] != magicLen || std::strncmp(text + bounds[0], kRecordMagic, magicLen) != 0) return false;' \
  '  if (false) return false;  // XM-NOMAGIC
  (void)magicLen;'

# 10. A remembered route must be a bare prefix: no path, no port, no userinfo.
mutate "route-authority-charset-widened" src/network/RouteMemory.h compile_routes \
  "                    c == '-';" \
  "                    c == '-' || c == '/' || c == ':' || c == '@';  // XM-SMUGGLE"

# 11. The published mirror list is data the device acts on, so pin its contents too.
mutate "mirror-list-regains-a-dead-route" src/network/CrossMuxEndpoints.h compile_routes \
  '    "https://ghproxy.net/",' \
  '    "https://git.yylx.win/",  // XM-DEAD'

# ---------------------------------------------------------------- route memory, on the card
# 12. An invalid prefix must not enter the RAM cache either, not merely fail to save.
mutate "invalid-prefix-reaches-the-cache" src/network/RouteMemory.cpp compile_memory \
  '  if (!routeLooksValid(wanted)) {' \
  '  if (false) {  // XM-UNCHECKED'

# 13. The point of `changed` is that a repeated answer costs no SD traffic.
mutate "every-success-rewrites-the-card" src/network/RouteMemory.h compile_memory \
  '  changed = (!current.known || current.failures != 0 || current.savedAt != next.savedAt ||
             std::strncmp(current.route, next.route, sizeof(next.route)) != 0);' \
  '  changed = true;  // XM-ALWAYSWRITE'

# 14. The cache is what stops one card read per download.
mutate "card-reread-on-every-call" src/network/RouteMemory.cpp compile_memory \
  'void load() {
  if (g_loaded) return;' \
  'void load() {
  g_loaded = false;  // XM-NOCACHE
  if (g_loaded) return;'

# 15. A short write is a failed write; reporting it as success leaves a corrupt record.
mutate "short-write-reported-as-saved" src/network/RouteMemory.cpp compile_memory \
  '  if (written != length) {' \
  '  if (false) {  // XM-SHORTOK'

echo "download routes: all checks and mutations passed"
