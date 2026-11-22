#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the pure Breath mode, material, and printer policy tests: off, Auto triggers and hysteresis, class
# targets, holds, purge, and drying timer. The stored session limit never changes a demand. Needs only gcc.
# Usage: test/host/breath_policy/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$BREATH" "$HERE/test_breath_policy.c" "$BREATH/breath_policy.c" -lm -o "$OUT/test_breath_policy"
"$OUT/test_breath_policy"
