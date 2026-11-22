#!/bin/sh
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the printer parsing code and the link transitions. Needs only gcc.
# Usage: test/host/printer/run.sh
set -e
cd "$(dirname "$0")"
OUT="${TMPDIR:-/tmp}/ps_printer_host_test"
SAN=""
if echo 'int main(void){return 0;}' | gcc -fsanitize=address,undefined -x c - -o /dev/null 2>/dev/null; then
    SAN="-fsanitize=address,undefined"
fi
gcc -std=gnu11 -g -O1 -Wall -Wextra $SAN \
    -DPD_FAMILY_LIGHT=1 -I stub -I vendor -I ../../../components/pd_common \
    test_printer.c ../../../components/pd_common/pd_bambu_parse.c ../../../components/pd_common/pd_printer.c \
    stub/stubs.c vendor/json_parser.c -lm -o "$OUT"
"$OUT"
