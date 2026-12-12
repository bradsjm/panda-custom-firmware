#!/bin/sh
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the printer parsing code and the link transitions. Needs only gcc.
# Usage: test/host/printer/run.sh
set -e
cd "$(dirname "$0")"
COMMON="../common"
. "../common/cc.sh"
"$CC" $HOST_CFLAGS \
    -DPD_FAMILY_LIGHT=1 -I stub -I vendor -I ../../../components/pd_common -I"$COMMON" -I"$COMMON/stubs" \
    -I"$COMMON/../vendor/cjson" \
    test_printer.c ../../../components/pd_common/pd_bambu_parse.c ../../../components/pd_common/pd_printer.c \
    ../../../components/pd_common/pd_printer_names.c ../../../components/pd_common/pd_relay_logic.c \
    stub/stubs.c vendor/json_parser.c "$COMMON/../vendor/cjson/cJSON.c" -lm -o "$OUT/test_printer"
"$OUT/test_printer"
