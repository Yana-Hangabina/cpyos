#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
out="${TMPDIR:-/tmp}/cpyos_power_gesture_gate_test"
g++ -std=c++20 -O1 -Wall -Wextra -I src -o "$out" test/power_gesture/PowerGestureGateTest.cpp
"$out"