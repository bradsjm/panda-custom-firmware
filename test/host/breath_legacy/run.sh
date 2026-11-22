#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for products/breath/main/breath_legacy.c: the stock V1.0.4 key names, scalar types, ranges, read-only
# writes, unknown writable names, Klipper refusal, whole-frame validation, and generated snapshot types. Fixtures are
# minimal extracted objects under fixtures/. cJSON comes from the heater_settings suite vendor directory.
# Usage: test/host/breath_legacy/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PROD="$HERE/../../../products/breath/main"
VENDOR="$HERE/../heater_settings/vendor"
CORE="$HERE/../../../components/pd_common"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined \
    -I"$VENDOR" -I"$PROD" -I"$CORE" -I"$HERE/../pwr_ha/stubs" -DPD_FAMILY_HEATER=1 \
    "$HERE/test_breath_legacy.c" "$PROD/breath_legacy.c" "$PROD/breath_settings.c" "$PROD/breath_policy.c" \
    "$PROD/breath_printer.c" \
    "$VENDOR/cJSON.c" -lm -o "$OUT/test_breath_legacy"
"$OUT/test_breath_legacy" "$HERE/fixtures"
