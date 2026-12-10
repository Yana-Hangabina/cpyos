#!/usr/bin/env bash
# Host regression for the CloudZao update-version policy.
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
out="${TMPDIR:-/tmp}/plus_ota_version_test"
cc="${CXX:-c++}"
"$cc" -std=c++20 -O1 -Wall -Wextra -fsanitize=address,undefined \
    -I "$here/components/cpyos_app" -I "$here/../../src" \
    -o "$out" "$here/test/ota_version_host_test.cpp"
"$out"