#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the pure Breath mode, material, and printer policy tests: off, Auto triggers and hysteresis, class
# targets, holds, purge, and drying timer. Needs only gcc.
# Usage: test/host/breath_policy/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
BREATH="$HERE/../../../products/breath/main"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -I"$BREATH" -I"$COMMON" -I"$COMMON/stubs" "$HERE/test_breath_policy.c" "$BREATH/breath_policy.c" -lm -o "$OUT/test_breath_policy"
"$OUT/test_breath_policy"
