#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the light document regression test. It compiles the light Home Assistant, web, settings, and name
# modules with the shared printer and settings codec, then compares five serialized documents with the stored output
# of the pre-heater baseline. PD_SRC selects the components/pd_common tree to compile; the default is this working
# tree. The expected files come from the baseline tree only.
# Usage: test/host/light_docs/run.sh [--write]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
CORE="$(cd "$HERE/../../../components/pd_common" && pwd -P)"
PD_SRC="${PD_SRC:-$CORE}"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
DEFS=(-DPD_FAMILY_LIGHT=1 -DCJSON_NESTING_LIMIT=16)
if [ "$(cd "$PD_SRC" && pwd -P)" != "$CORE" ]; then
    DEFS+=(-DPD_BASELINE=1)
fi
SRCS=(
    "$HERE/test_light_docs.c"
    "$PD_SRC/pd_light_ha.c"
    "$PD_SRC/pd_light_web.c"
    "$PD_SRC/pd_light_settings.c"
    "$PD_SRC/pd_light_names.c"
    "$PD_SRC/pd_printer.c"
    "$PD_SRC/pd_printer_names.c"
    "$PD_SRC/pd_bambu_parse.c"
    "$PD_SRC/pd_settings_codec.c"
)
if [ -f "$PD_SRC/pd_printer_settings.c" ]; then
    SRCS+=("$PD_SRC/pd_printer_settings.c")
fi
gcc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$HERE/stubs" -I"$HERE/vendor" -I"$HERE/../printer/vendor" -I"$PD_SRC" "${DEFS[@]}" \
    "${SRCS[@]}" "$HERE/stubs/stubs.c" "$HERE/vendor/cJSON.c" "$HERE/../printer/vendor/json_parser.c" \
    -lm -o "$OUT/test_light_docs"
"$OUT/test_light_docs" "$HERE" "$@"
