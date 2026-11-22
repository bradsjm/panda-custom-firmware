#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure Breath probe logic: zero-cross edge statistics (empty, first edge,
# 50/60 Hz, bounce, long gaps, counter saturation), every strap class, divider boundaries, table interpolation,
# open/short thresholds, calibration faults, and the hotter-estimate conversion. Needs only gcc.
# Usage: test/host/breath_probe/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$BREATH" "$HERE/test_breath_probe.c" "$BREATH/breath_probe_logic.c" -lm -o "$OUT/test_breath_probe"
"$OUT/test_breath_probe"
