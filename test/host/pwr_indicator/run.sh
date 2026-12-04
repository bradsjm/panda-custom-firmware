#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host test of the pure PWR indicator logic: state priority, colour patterns, and the WS2812 encoding.
# Needs only gcc.
# Usage: test/host/pwr_indicator/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
PWR="$HERE/../../../products/pwr/main"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -I"$PWR" -I"$HERE/../pwr_common" -I"$COMMON/stubs" \
    "$HERE/test_pwr_indicator.c" "$PWR/pwr_indicator_logic.c" -lm -o "$OUT/test_pwr_indicator"
"$OUT/test_pwr_indicator"
