#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests for pd_settings.c, the printer name tables (pd_printer_names.c), and the pd_state.c event log.
# ESP-IDF headers are replaced by the small stubs in stubs/. cJSON is vendored in vendor/.
# Usage: test/host/settings/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
MAIN="$HERE/../../../components/pd_common"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined \
    -DPD_FAMILY_LIGHT=1 -DCJSON_NESTING_LIMIT=16 -I"$HERE/stubs" -I"$HERE/vendor" -I"$MAIN" \
    "$HERE/test_settings.c" "$MAIN/pd_state.c" "$MAIN/pd_settings_codec.c" "$MAIN/pd_light_settings.c" "$MAIN/pd_light_names.c" "$MAIN/pd_printer_names.c" "$MAIN/pd_printer_settings.c" "$HERE/stubs/stubs.c" "$HERE/vendor/cJSON.c" \
    -lm -o "$OUT/test_settings"
"$OUT/test_settings"
