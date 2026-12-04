#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure PWR control logic: relay, USB1, follow, the one stock countdown, the stock
# Touch action results, the runtime checkpoint, boot policy, the native command queue and deadlines, completion slots,
# source labels, the OTA gate, and the state snapshot. The second binary runs the shipped owner task in pwr_control.c
# against host stubs of FreeRTOS, GPIO, NVS, the clock, the settings store, and the device-only adapters, so the drain
# budget, the event order, the settings store copy, the producer wait, the record write order, the admission epoch, the
# output alert, and the OTA gate are asserted on the production dispatch path. The Touch reply projection, its
# per-transport station-IP caches, the Touch energy reset, the zero-frame reply fallback, and the refusal texts run on
# that path too.
# Needs only gcc.
# Usage: test/host/pwr_control/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
CJSON="$HERE/../vendor/cjson"
. "$COMMON/cc.sh"
PWR="$HERE/../../../products/pwr/main"
CORE="$HERE/../../../components/pd_common"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -I"$PWR" -I"$HERE/../pwr_common" -I"$COMMON/stubs" \
    "$HERE/test_pwr_control.c" "$PWR/pwr_control_logic.c" "$PWR/pwr_persist.c" "$PWR/pwr_protect.c" \
    "$PWR/pwr_meter_logic.c" -lm -o "$OUT/test_pwr_control"
"$CC" $HOST_CFLAGS -Wno-unused-function -Wno-unused-variable -Wno-unused-parameter \
    -DPD_FAMILY_POWER=1 \
    -I"$HERE/stubs" -I"$CJSON" -I"$PWR" -I"$CORE" -I"$HERE/../pwr_common" -I"$COMMON/stubs" \
    "$HERE/test_pwr_owner.c" "$PWR/pwr_control_logic.c" "$PWR/pwr_persist.c" "$PWR/pwr_protect.c" \
    "$PWR/pwr_meter_logic.c" "$PWR/pwr_touch_logic.c" "$PWR/pwr_history.c" "$HERE/stubs/stubs.c" \
    -lm -o "$OUT/test_pwr_owner"
"$OUT/test_pwr_control"
"$OUT/test_pwr_owner"
