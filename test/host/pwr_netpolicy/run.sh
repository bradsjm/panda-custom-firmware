#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs the host tests of the pure Touch channel policy (pd_net_policy.c): legal channels, the background
# join gate, and manager timelines for bind quiesce, dwell, set failure, and release (a release is also the keep window).
# Needs only gcc.
# Usage: test/host/pwr_netpolicy/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
CORE="$HERE/../../../components/pd_common"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
gcc -std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$CORE" -I"$HERE/../pwr_common" \
    "$HERE/test_pwr_netpolicy.c" "$CORE/pd_net_policy.c" -o "$OUT/test_pwr_netpolicy"
"$OUT/test_pwr_netpolicy"
