#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure Breath sensor logic: every strap class, divider boundaries, table
# interpolation, open/short thresholds, calibration faults, and the hotter-estimate conversion. Needs only gcc.
# Usage: test/host/breath_sensor/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
BREATH="$HERE/../../../products/breath/main"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -I"$BREATH" -I"$COMMON" -I"$COMMON/stubs" "$HERE/test_breath_sensor.c" "$BREATH/breath_sensor_logic.c" -lm -o "$OUT/test_breath_sensor"
"$OUT/test_breath_sensor"
