#!/bin/sh
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the printer-data sharing code: packets, serial filter, relay
# choice, and handover. Needs only gcc.
# Usage: test/host/relay/run.sh
set -e
cd "$(dirname "$0")"
COMMON="../common"
. "../common/cc.sh"
"$CC" $HOST_CFLAGS \
    -DPD_FAMILY_LIGHT=1 -I ../printer/stub -I ../../../components/pd_common -I"$COMMON" -I"$COMMON/stubs" \
    test_relay.c ../../../components/pd_common/pd_relay_logic.c -lm -o "$OUT/test_relay"
"$OUT/test_relay"
