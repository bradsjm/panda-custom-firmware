#!/usr/bin/env bash
# Host tests for the pure effect engine. Builds components/pd_common/pd_fx.c with the host gcc and runs it.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
MAIN="$(cd "$HERE/../../../components/pd_common" && pwd)"
OUT="$(cd "$HERE/.." && pwd)/out"
CC="${CC:-gcc}"

mkdir -p "$OUT"
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror \
    -I "$MAIN" -I "$HERE/stub" \
    "$MAIN/pd_fx.c" "$HERE/test_fx.c" -o "$OUT/ps_fx_test"
"$OUT/ps_fx_test"
