#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for products/breath/main/breath_settings.c: every documented member and range, foreign-member refusal,
# migration clamps, JSON round-trip, change bits, and the 3072-byte record bound. cJSON is taken from the
# heater_settings suite vendor directory; the frozen enum names come from the pure breath_policy.c.
# Usage: test/host/breath_settings/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PROD="$HERE/../../../products/breath/main"
VENDOR="$HERE/../heater_settings/vendor"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined \
    -I"$VENDOR" -I"$PROD" \
    "$HERE/test_breath_settings.c" "$PROD/breath_settings.c" "$PROD/breath_policy.c" "$VENDOR/cJSON.c" \
    -lm -o "$OUT/test_breath_settings"
"$OUT/test_breath_settings"
