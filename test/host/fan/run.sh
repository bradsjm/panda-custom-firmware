#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for the pure fan duty logic: a 200 Hz PWM train, the three-entry duty window, the steady
# phase, and the missed-edge rules of pd_fan_logic.c. ESP-IDF is not needed.
# Usage: test/host/fan/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
MAIN="$(cd "$HERE/../../../components/pd_common" && pwd)"
"$CC" $HOST_CFLAGS -Werror -I "$MAIN" -I"$COMMON/stubs" \
    "$MAIN/pd_fan_logic.c" "$HERE/test_fan.c" -o "$OUT/test_fan"
"$OUT/test_fan"
