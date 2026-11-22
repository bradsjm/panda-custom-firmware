#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the pure Breath safety admission tests: raw sensor bounds through the real conversion, staleness,
# table bounds, the reference strap, the printer holds, and the latch rules. Needs only gcc.
# Usage: test/host/breath_safety/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$BREATH" "$HERE/test_breath_safety.c" "$BREATH/breath_safety.c" "$BREATH/breath_sensor_logic.c" -lm \
    -o "$OUT/test_breath_safety"
"$OUT/test_breath_safety"
