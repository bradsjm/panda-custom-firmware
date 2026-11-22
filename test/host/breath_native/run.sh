#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests of the Breath native state and history serializers (findings U-1, U-3, U-4) and the real printer
# adapter with the real Auto policy. It compiles the real products/breath/main/breath_ext.c extension hooks, the
# pure breath_native_json.c and breath_history.c, and the production breath_printer.c and breath_policy.c, so the
# tests drive the production functions. ESP-IDF headers are replaced by the small stubs in stubs/. cJSON is
# vendored in vendor/.
# Usage: test/host/breath_native/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
MAIN="$HERE/../../../components/pd_common"
PROD="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined \
    -DPD_FAMILY_HEATER=1 -DCJSON_NESTING_LIMIT=16 -I"$HERE/stubs" -I"$HERE/vendor" -I"$MAIN" -I"$PROD" \
    "$HERE/test_breath_native.c" "$PROD/breath_ext.c" "$PROD/breath_native_json.c" "$PROD/breath_history.c" \
    "$PROD/breath_settings.c" "$PROD/breath_policy.c" "$PROD/breath_printer.c" "$MAIN/pd_settings_codec.c" \
    "$MAIN/pd_printer_settings.c" "$MAIN/pd_printer_names.c" "$HERE/stubs/stubs.c" "$HERE/vendor/cJSON.c" \
    -lm -o "$OUT/test_breath_native"
"$OUT/test_breath_native"
