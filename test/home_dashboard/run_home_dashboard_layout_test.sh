#!/usr/bin/env bash
# Home dashboard card geometry: standard parity and the compact card stack at
# the extra-large UI font scale.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
c++ -std=c++20 -O1 -Wall -Wextra -Werror -I src -o "$OUT/t" test/home_dashboard/HomeDashboardLayoutTest.cpp
"$OUT/t"
