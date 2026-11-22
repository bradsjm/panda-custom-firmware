#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for products/breath/main/breath_change.c: the native, stock /ws, and Home Assistant command parsers, the
# one settings builder, and the owner request order. The suite links the settings codec so the built patch is
# validated the same way that the firmware validates it. Needs only gcc and cJSON from the heater_settings vendor
# directory.
# Usage: test/host/breath_change/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PROD="$HERE/../../../products/breath/main"
VENDOR="$HERE/../heater_settings/vendor"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -I"$VENDOR" -I"$PROD" \
    "$HERE/test_breath_change.c" "$PROD/breath_change.c" "$PROD/breath_settings.c" "$PROD/breath_policy.c" \
    "$VENDOR/cJSON.c" -lm -o "$OUT/test_breath_change"
"$OUT/test_breath_change"
