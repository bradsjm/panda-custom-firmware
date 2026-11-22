#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host test of the pure PWR indicator logic: state priority, colour patterns, and the WS2812 encoding.
# Needs only gcc.
# Usage: test/host/pwr_indicator/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PWR="$HERE/../../../products/pwr/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$PWR" -I"$HERE/../pwr_common" \
    "$HERE/test_pwr_indicator.c" "$PWR/pwr_indicator_logic.c" -lm -o "$OUT/test_pwr_indicator"
"$OUT/test_pwr_indicator"
