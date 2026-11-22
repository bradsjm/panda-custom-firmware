#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the pure Breath panel tests: debounce, boot-held ignore, short actions, Power hold, and LED
# priorities. Needs only gcc.
# Usage: test/host/breath_panel/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$BREATH" "$HERE/test_breath_panel.c" "$BREATH/breath_panel_logic.c" -lm -o "$OUT/test_breath_panel"
"$OUT/test_breath_panel"
