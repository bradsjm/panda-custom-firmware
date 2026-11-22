#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure Panda Touch link logic: envelope and AA frame codecs, golden message
# sizes, CRC, commands 1 to 5, credentials, status payload, link state machine, binding, unbind, record codec,
# rejection without effects, HTTP presence, channel follow, and the Touch link state driving the countdown pause
# (with the pure control logic). It also compiles the real pwr_touch.c adapter with host stubs at the ESP-NOW, NVS,
# clock, Wi-Fi, and owner boundaries, so the failed-send unbind path runs as shipped.
# Needs only gcc.
# Usage: test/host/pwr_touch/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PWR="$HERE/../../../products/pwr/main"
CORE="$HERE/../../../components/pd_common"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DPD_FAMILY_POWER=1 -I"$HERE/stubs" -I"$PWR" -I"$CORE" -I"$HERE/../pwr_common" \
    "$HERE/test_pwr_touch.c" "$PWR/pwr_touch_logic.c" "$PWR/pwr_touch.c" "$HERE/stubs/stubs.c" \
    "$CORE/pd_net_policy.c" "$PWR/pwr_control_logic.c" "$PWR/pwr_persist.c" \
    "$PWR/pwr_protect.c" "$PWR/pwr_meter_logic.c" -lm -o "$OUT/test_pwr_touch"
"$OUT/test_pwr_touch"
