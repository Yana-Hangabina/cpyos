#!/usr/bin/env bash
# Host regression for the CloudZao factory-image layout probe.
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
out="${TMPDIR:-/tmp}/plus_ota_image_layout_test"
cc="${CXX:-c++}"
"$cc" -std=c++20 -O1 -Wall -Wextra -fsanitize=address,undefined \
    -I "$here/components/cpyos_app" -o "$out" "$here/test/ota_image_layout_host_test.cpp"
"$out"