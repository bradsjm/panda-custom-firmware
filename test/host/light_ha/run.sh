#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the Home Assistant light command tests. The sources and stubs are those of the light_docs suite,
# so the same light modules, shared printer codec, and settings codec are compiled.
# Usage: test/host/light_ha/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
DOCS="$HERE/../light_docs"
CORE="$(cd "$HERE/../../../components/pd_common" && pwd -P)"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
DEFS=(-DPD_FAMILY_LIGHT=1 -DCJSON_NESTING_LIMIT=16)
SRCS=(
    "$HERE/test_light_ha.c"
    "$CORE/pd_light_ha.c"
    "$CORE/pd_light_web.c"
    "$CORE/pd_light_settings.c"
    "$CORE/pd_light_names.c"
    "$CORE/pd_printer.c"
    "$CORE/pd_printer_names.c"
    "$CORE/pd_bambu_parse.c"
    "$CORE/pd_settings_codec.c"
    "$CORE/pd_printer_settings.c"
)
gcc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-format-truncation \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$DOCS/stubs" -I"$DOCS/vendor" -I"$HERE/../printer/vendor" -I"$CORE" "${DEFS[@]}" \
    "${SRCS[@]}" "$DOCS/stubs/stubs.c" "$DOCS/vendor/cJSON.c" "$HERE/../printer/vendor/json_parser.c" \
    -lm -o "$OUT/test_light_ha"
"$OUT/test_light_ha"
