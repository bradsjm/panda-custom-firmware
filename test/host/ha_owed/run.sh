#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for the owed Home Assistant broker work of pd_ha_owed.c: connect, retry delay, requests during a pass,
# and stale passes after a reconnect. ESP-IDF is not needed.
# Usage: test/host/ha_owed/run.sh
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
    "$MAIN/pd_ha_owed.c" "$HERE/test_ha_owed.c" -o "$OUT/test_ha_owed"
"$OUT/test_ha_owed"
