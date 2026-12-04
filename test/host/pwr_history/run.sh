#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure PWR power history ring: entry order, the wrap at 60 entries, null for
# skipped seconds, a gap longer than the ring, the deciwatt clamp, and a stale, negative, or non-finite reading.
# Needs only gcc.
# Usage: test/host/pwr_history/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
PWR="$HERE/../../../products/pwr/main"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -I"$PWR" -I"$HERE/../pwr_common" -I"$COMMON/stubs" \
    "$HERE/test_pwr_history.c" "$PWR/pwr_history.c" -lm -o "$OUT/test_pwr_history"
"$OUT/test_pwr_history"
