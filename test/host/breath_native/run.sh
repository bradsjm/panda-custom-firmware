#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests of the Breath native state, fault, and history serializers (findings U-1, U-2, U-3, U-4) and the real
# printer adapter with the real Auto policy. It compiles the real products/breath/main/breath_ext.c extension hooks,
# history route and ring, the pure serializers, and the printer adapter and Auto policy, so the tests drive the
# production functions. ESP-IDF headers are replaced by the small stubs in stubs/. cJSON is vendored in test/host/vendor/cjson.
# Usage: test/host/breath_native/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
COMMON="$HERE/../common"
CJSON="$HERE/../vendor/cjson"
. "$COMMON/cc.sh"
MAIN="$HERE/../../../components/pd_common"
PROD="$HERE/../../../products/breath/main"
"$CC" $HOST_CFLAGS -Wno-unused-function \
    -DPD_FAMILY_HEATER=1 -DCJSON_NESTING_LIMIT=16 -I"$HERE/stubs" -I"$CJSON" -I"$MAIN" -I"$PROD" -I"$COMMON/stubs" \
    -I"$HERE/../breath_ha/stubs" -ffunction-sections -Wl,--gc-sections \
    "$HERE/test_breath_native.c" "$PROD/breath_ext.c" "$PROD/breath_native_json.c" \
    "$PROD/breath_web.c" "$PROD/breath_history.c" \
    "$PROD/breath_settings.c" "$PROD/breath_policy.c" "$PROD/breath_printer.c" "$MAIN/pd_settings_codec.c" \
    "$MAIN/pd_printer_settings.c" "$MAIN/pd_printer_names.c" "$HERE/stubs/stubs.c" "$CJSON/cJSON.c" \
    -lm -o "$OUT/test_breath_native"
"$OUT/test_breath_native"
