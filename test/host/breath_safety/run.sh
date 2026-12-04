#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the pure Breath safety admission tests: raw sensor bounds through the real conversion, staleness,
# table bounds, the reference strap, the printer holds, and the latch rules. Needs only gcc.
# Usage: test/host/breath_safety/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
BREATH="$HERE/../../../products/breath/main"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -I"$BREATH" -I"$COMMON" -I"$COMMON/stubs" "$HERE/test_breath_safety.c" "$BREATH/breath_safety.c" "$BREATH/breath_sensor_logic.c" -lm \
    -o "$OUT/test_breath_safety"
"$OUT/test_breath_safety"
