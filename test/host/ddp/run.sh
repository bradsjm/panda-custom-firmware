#!/bin/sh
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure DDP packet parser: header rules, pixel writes,
# stream commits, and a generated-input loop. Needs only gcc.
# Usage: test/host/ddp/run.sh
set -e
cd "$(dirname "$0")"
COMMON="../common"
. "../common/cc.sh"
"$CC" $HOST_CFLAGS \
    -DPD_FAMILY_LIGHT=1 -I stub -I ../../../components/pd_common -I"$COMMON" -I"$COMMON/stubs" \
    test_ddp.c ../../../components/pd_common/pd_ddp_parse.c -lm -o "$OUT/test_ddp"
"$OUT/test_ddp"
