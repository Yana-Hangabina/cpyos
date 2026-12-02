#!/bin/sh
# Host regression for the release tag a build's data packs travel under.
#
#   src/network/PackRelease.h  -- which tag the device asks for, and in what order
#
# The header is pure, so this compiles the shipped file itself. A copy would let the device's
# idea of its tag and the test's idea drift, which is how 0.8.8 shipped a Plus whose pack
# update could never resolve: the workflow published under `cpyos-X.Y.Z` while the app asked
# for `cpyos-plus-X.Y.Z`.
#
# Each mutation removes one rule and must turn the suite red. Two silent-green shapes are
# refused outright (both have bitten this tree):
#   * a patch that does not modify the file at all        -- caught by cmp
#   * a patch that lands somewhere else in the file       -- caught by the marker grep
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
HEADER_REL="src/network/PackRelease.h"
CXX=${CXX:-g++}
BUILD_DIR=$(mktemp -d "${TMPDIR:-/tmp}/pack-release-test.XXXXXX")
trap 'rm -rf "$BUILD_DIR"' EXIT HUP INT TERM

run_suite() {
  out=$1
  root=$2
  mkdir -p "$(dirname "$out")"
  "$CXX" -std=c++20 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$root/src" -o "$out" "$SCRIPT_DIR/PackReleaseTest.cpp"
  "$out"
}

echo "== shipped tag rule =="
run_suite "$BUILD_DIR/real" "$REPO_ROOT"

patch_file() {
  file=$1
  body=$2
  python3 - "$file" <<PY
import pathlib, sys
path = pathlib.Path(sys.argv[1])
text = path.read_text(encoding='utf-8')
$body
path.write_text(text, encoding="utf-8")
PY
}

mutate() {
  label=$1
  marker=$2
  body=$3
  dir="$BUILD_DIR/m_$(printf '%s' "$label" | tr -cd '[:alnum:]')"
  mkdir -p "$dir/src/network"
  cp "$REPO_ROOT/$HEADER_REL" "$dir/$HEADER_REL"
  patch_file "$dir/$HEADER_REL" "$body"
  if cmp -s "$dir/$HEADER_REL" "$REPO_ROOT/$HEADER_REL"; then
    echo "FAIL: '$label' did not modify $HEADER_REL; the run below would pass vacuously" >&2
    exit 1
  fi
  if ! grep -qF "$marker" "$dir/$HEADER_REL"; then
    echo "FAIL: '$label' did not land where intended (missing '$marker')" >&2
    exit 1
  fi
  echo "== mutation: $label (must fail) =="
  if run_suite "$dir/bin" "$dir" >"$dir/log" 2>&1; then
    echo "FAIL: mutation '$label' was not detected" >&2
    cat "$dir/log" >&2
    exit 1
  fi
  grep -c '^FAIL line' "$dir/log" | sed 's/^/   detected by /'
}

mutate "no fallback tag" "XM-NOFALLBACK" '
text = text.replace(
    "  if (isTestVersion(version)) return {plusOnly, shared};",
    "  /* XM-NOFALLBACK */ (void)plusOnly;",
    1)
text = text.replace(
    "  return {shared, plusOnly};",
    "  return {shared, shared};",
    1)'

mutate "tag order swapped" "XM-SWAPORDER" '
text = text.replace(
    "  if (isTestVersion(version)) return {plusOnly, shared};",
    "  if (isTestVersion(version)) return {shared, plusOnly};  // XM-SWAPORDER",
    1)
text = text.replace(
    "  return {shared, plusOnly};",
    "  return {plusOnly, shared};",
    1)'

mutate "device suffix not stripped" "XM-NODEVTAG" '
text = text.replace(
    "  if (device != std::string::npos && device + std::strlen(kDeviceTag) == base.size()) {",
    "  if (false) {  // XM-NODEVTAG",
    1)'

mutate "test infix not rewritten" "XM-NOTEST" '
text = text.replace(
    "  const size_t infix = base.find(kTestInfix);",
    "  const size_t infix = std::string::npos;  // XM-NOTEST",
    1)'

echo "pack_release: all checks and mutations passed"