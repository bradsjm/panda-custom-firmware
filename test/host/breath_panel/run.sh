#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the pure Breath panel tests: debounce, boot-held ignore, short actions, Power hold, and LED
# priorities. Needs only gcc.
# Usage: test/host/breath_panel/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
. "$COMMON/cc.sh"
BREATH="$HERE/../../../products/breath/main"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -I"$BREATH" -I"$COMMON" -I"$COMMON/stubs" "$HERE/test_breath_panel.c" "$BREATH/breath_panel_logic.c" -lm -o "$OUT/test_breath_panel"
"$OUT/test_breath_panel"
