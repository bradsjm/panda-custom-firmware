#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests for products/breath/main/breath_ha.c: the 35 discovery components, the retired-topic migration, the
# command templates, the flat stock state keys, the nested heater object, the printer object, and the command
# adapter. breath_ha.c is compiled
# against fakes of the Home Assistant core helpers, the owner, the shared printer status, and the product descriptor.
# Needs only gcc and cJSON from test/host/vendor/cjson.
# Usage: test/host/breath_ha/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
CJSON="$HERE/../vendor/cjson"
. "$COMMON/cc.sh"
BREATH="$HERE/../../../products/breath/main"
CORE="$HERE/../../../components/pd_common"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -DPD_FAMILY_HEATER=1 \
    -I"$HERE/stubs" -I"$CJSON" -I"$BREATH" -I"$CORE" -I"$COMMON" -I"$COMMON/stubs" \
    "$HERE/test_breath_ha.c" "$BREATH/breath_ha.c" "$BREATH/breath_change.c" "$BREATH/breath_legacy.c" \
    "$BREATH/breath_native_json.c" "$BREATH/breath_policy.c" "$BREATH/breath_printer.c" \
    "$CORE/pd_printer_names.c" "$HERE/stubs/stubs.c" "$CJSON/cJSON.c" -lm -o "$OUT/test_breath_ha"
"$OUT/test_breath_ha"
