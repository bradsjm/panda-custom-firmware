#!/usr/bin/env bash
# Builds one product in the ESP-IDF v5.5.5 container and assembles its install package in dist/<product>/:
# the app image, the files from products/<product>/install/, SHA256SUMS.txt, and <project>-<version>.zip.
# Usage: tools/build.sh <product>            (build, for example: tools/build.sh status)
#        tools/build.sh <product> fullclean  (remove build output first)
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE="espressif/idf:v5.5.5"
# Product directory name under products/.
PRODUCT="${1:-}"
PDIR="$HERE/products/$PRODUCT"
if [ -z "$PRODUCT" ] || [ ! -f "$PDIR/CMakeLists.txt" ]; then
    echo "ERROR: unknown product '$PRODUCT'. Known: $(ls "$HERE/products" | tr '\n' ' ')"; exit 1
fi
(cd "$HERE/ui" && bun install --frozen-lockfile && bun run build)
# idf.py actions for this run.
ARGS="build"
if [ "${2:-}" = "fullclean" ]; then ARGS="fullclean build"; fi
docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$HERE":/project -w /project "$IMAGE" \
    bash -lc "idf.py -C products/$PRODUCT -B build/$PRODUCT $ARGS && idf.py -C products/$PRODUCT -B build/$PRODUCT size"
# ESP-IDF project name, which is also the image and package file stem.
PROJECT=$(sed -nE 's/^project\(([A-Za-z0-9_]+)\)/\1/p' "$PDIR/CMakeLists.txt")
# The release version, read from the product CMakeLists.txt.
VERSION=$(sed -nE 's/^set\(PROJECT_VER "([^"]+)"\)/\1/p' "$PDIR/CMakeLists.txt")
# Size of the app0 slot from the product partition table.
SLOT=$(( $(awk -F, '$1 ~ /^app0/ {gsub(/ /, "", $5); print $5}' "$PDIR/partitions.csv") ))
OUT="$HERE/dist/$PRODUCT"
rm -rf "$OUT"; mkdir -p "$OUT"
cp "$HERE/build/$PRODUCT/$PROJECT.bin" "$OUT/"
SIZE=$(stat -c %s "$OUT/$PROJECT.bin")
echo "app image: $SIZE bytes of $SLOT slot bytes ($((SIZE * 100 / SLOT))%)"
[ "$SIZE" -le "$SLOT" ] || { echo "ERROR: image does not fit the app slot"; exit 1; }
cp "$PDIR"/install/* "$OUT/"
(cd "$OUT" && sha256sum "$PROJECT.bin" $(cd "$PDIR/install" && ls *.bin) > SHA256SUMS.txt \
    && python3 -m zipfile -c "$PROJECT-$VERSION.zip" "$PROJECT.bin" $(cd "$PDIR/install" && ls) SHA256SUMS.txt)
cat "$OUT/SHA256SUMS.txt"
echo "package: dist/$PRODUCT/$PROJECT-$VERSION.zip"
