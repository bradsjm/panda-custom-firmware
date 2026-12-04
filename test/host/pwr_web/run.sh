#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the shipped Panda Touch HTTP handlers in pwr_web.c and the /api/command mapping:
# the exact stock wire bytes of POST /cmd and GET /get_power, the whole-body read with the modulo-256 handler length,
# the 4096-byte overflow drain, the 408 and close paths, the 405 bytes, the owner barrier before pwr_ok, and the JSON
# countdown projection. pwr_web.c is compiled against an HTTP stub that renders the IDF v5.1.1/v5.5.5 header format
# and an owner fake that records each call and its wire order. Needs only gcc.
# Usage: test/host/pwr_web/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
CJSON="$HERE/../vendor/cjson"
. "$COMMON/cc.sh"
PWR="$HERE/../../../products/pwr/main"
CORE="$HERE/../../../components/pd_common"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -DPD_FAMILY_POWER=1 -I"$HERE/stubs" -I"$CJSON" -I"$PWR" -I"$CORE" -I"$HERE/../pwr_common" -I"$COMMON/stubs" \
    "$HERE/test_pwr_web.c" "$PWR/pwr_web.c" "$PWR/pwr_control_logic.c" "$PWR/pwr_persist.c" \
    "$PWR/pwr_protect.c" "$PWR/pwr_meter_logic.c" "$PWR/pwr_touch_logic.c" "$PWR/pwr_indicator_logic.c" \
    "$HERE/stubs/stubs.c" "$CJSON/cJSON.c" -lm -o "$OUT/test_pwr_web"
"$OUT/test_pwr_web"
