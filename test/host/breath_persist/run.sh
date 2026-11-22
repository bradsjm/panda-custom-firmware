#!/usr/bin/env bash
# Builds and runs the host tests of the Breath persistence codecs and store worker: explicit record layout and caps,
# version, length, and checksum rejection, filter accounting and 0.1 h display, replacement-baseline round-trip,
# 32-bit generation and sequence wrap, the 15-minute / four-per-hour commit gate, newest-first last-ten fault
# ordering, malformed latch mapping to latch_unreadable, one-worker submit and queues, generation tagging, bounded
# retry, persist-first latch clear, failed fault write keeping the latch, and no app_nvs open. Needs only gcc.
# Usage: test/host/breath_persist/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
BREATH="$HERE/../../../products/breath/main"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
CFLAGS=(-std=gnu11 -Wall -Wextra -Wno-unused-function -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined)
gcc "${CFLAGS[@]}" -I"$BREATH" "$HERE/test_breath_persist.c" "$BREATH/breath_persist.c" -lm \
    -o "$OUT/test_breath_persist"
gcc "${CFLAGS[@]}" -I"$HERE/stubs" -I"$BREATH" "$HERE/test_breath_store.c" "$BREATH/breath_persist.c" \
    "$HERE/stubs/stubs.c" -lm -o "$OUT/test_breath_store"
"$OUT/test_breath_persist"
"$OUT/test_breath_store"
