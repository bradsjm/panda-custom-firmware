#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for the pure effect engine. Builds components/pd_common/pd_fx.c with the host gcc and runs it,
# with AddressSanitizer and UndefinedBehaviorSanitizer when the compiler supports them.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
MAIN="$(cd "$HERE/../../../components/pd_common" && pwd)"
OUT="$(cd "$HERE/.." && pwd)/out"
CC="${CC:-gcc}"
SAN=""

mkdir -p "$OUT"
if echo 'int main(void){return 0;}' | "$CC" -fsanitize=address,undefined -x c - -o /dev/null 2>/dev/null; then
    SAN="-fsanitize=address,undefined"
fi
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror $SAN \
    -DPD_FAMILY_LIGHT=1 -I "$MAIN" -I "$HERE/stub" \
    "$MAIN/pd_fx.c" "$HERE/test_fx.c" -o "$OUT/ps_fx_test"
"$OUT/ps_fx_test"
