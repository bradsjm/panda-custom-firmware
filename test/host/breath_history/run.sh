#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the pure Breath graph ring tests: gaps, cursor, page bound, ring wrap, and lost history. Needs only
# gcc. Usage: test/host/breath_history/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
BREATH="$HERE/../../../products/breath/main"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -I"$BREATH" -I"$COMMON" -I"$COMMON/stubs" "$HERE/test_breath_history.c" "$BREATH/breath_history.c" -lm -o "$OUT/test_breath_history"
"$OUT/test_breath_history"
