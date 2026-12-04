#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for the owed Home Assistant broker work of pd_ha_owed.c: connect, retry delay, requests during a pass,
# and stale passes after a reconnect. ESP-IDF is not needed.
# Usage: test/host/ha_owed/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
MAIN="$(cd "$HERE/../../../components/pd_common" && pwd)"
"$CC" $HOST_CFLAGS -Werror -I "$MAIN" -I"$COMMON/stubs" \
    "$MAIN/pd_ha_owed.c" "$HERE/test_ha_owed.c" -o "$OUT/test_ha_owed"
"$OUT/test_ha_owed"
