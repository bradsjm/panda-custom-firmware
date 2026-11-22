#!/bin/sh
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the printer-data sharing code: packets, serial filter, relay
# choice, and handover. Needs only gcc.
# Usage: test/host/relay/run.sh
set -e
cd "$(dirname "$0")"
OUT="${TMPDIR:-/tmp}/ps_relay_host_test"
SAN=""
if echo 'int main(void){return 0;}' | gcc -fsanitize=address,undefined -x c - -o /dev/null 2>/dev/null; then
    SAN="-fsanitize=address,undefined"
fi
gcc -std=gnu11 -g -O1 -Wall -Wextra $SAN \
    -DPD_FAMILY_LIGHT=1 -I ../printer/stub -I ../../../components/pd_common \
    test_relay.c ../../../components/pd_common/pd_relay_logic.c -lm -o "$OUT"
"$OUT"
