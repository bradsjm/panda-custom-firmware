#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for products/breath/main/breath_ha.c: the 35 discovery components, the retired-topic migration, the
# command templates, the flat stock state keys, the nested heater object, the printer object, and the command
# adapter. breath_ha.c is compiled
# against fakes of the Home Assistant core helpers, the owner, the shared printer status, and the product descriptor.
# Needs only gcc and cJSON from the pwr_ha vendor directory.
# Usage: test/host/breath_ha/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
CORE="$HERE/../../../components/pd_common"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -DPD_FAMILY_HEATER=1 \
    -I"$HERE/stubs" -I"$HERE/vendor" -I"$BREATH" -I"$CORE" \
    "$HERE/test_breath_ha.c" "$BREATH/breath_ha.c" "$BREATH/breath_change.c" "$BREATH/breath_legacy.c" \
    "$BREATH/breath_native_json.c" "$BREATH/breath_policy.c" "$BREATH/breath_printer.c" \
    "$CORE/pd_printer_names.c" "$HERE/stubs/stubs.c" "$HERE/vendor/cJSON.c" -lm -o "$OUT/test_breath_ha"
"$OUT/test_breath_ha"
