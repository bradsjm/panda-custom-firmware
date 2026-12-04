#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure Breath request hub: the 100000 us execution deadline, the four-request
# queue, six completion slots with generations, the 150000 us waiter timeout, late completion, and the OTA kill
# generation. Needs only gcc.
# Usage: test/host/breath_control/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
BREATH="$HERE/../../../products/breath/main"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -I"$BREATH" -I"$COMMON" -I"$COMMON/stubs" "$HERE/test_breath_control.c" "$BREATH/breath_control_logic.c" "$BREATH/breath_policy.c" \
    "$BREATH/breath_panel_logic.c" "$BREATH/breath_safety.c" "$BREATH/breath_thermostat.c" -lm \
    -o "$OUT/test_breath_control"
"$OUT/test_breath_control"
