#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for the pure fan duty logic: a 200 Hz PWM train, the three-entry duty window, the steady
# phase, and the missed-edge rules of pd_fan_logic.c. ESP-IDF is not needed.
# Usage: test/host/fan/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
MAIN="$(cd "$HERE/../../../components/pd_common" && pwd)"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
CC="${CC:-gcc}"
SAN=""
if echo 'int main(void){return 0;}' | "$CC" -fsanitize=address,undefined -x c - -o /dev/null 2>/dev/null; then
    SAN="-fsanitize=address,undefined"
fi
"$CC" -std=c11 -Wall -Wextra -Werror -O2 -g $SAN -I "$MAIN" \
    "$MAIN/pd_fan_logic.c" "$HERE/test_fan.c" -o "$OUT/test_fan"
"$OUT/test_fan"
