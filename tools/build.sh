#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds one product in the ESP-IDF v5.5.5 container and assembles its install package in dist/<product>/:
# the app image, the files from products/<product>/install/, SHA256SUMS.txt, and <project>-<version>.zip.
# SHA256SUMS.txt lists the app image and then each install/*.bin file. A product with only documents in install/ lists
# the app image alone. The ZIP holds the app image, every install file, and SHA256SUMS.txt, in that order.
# The Bun UI build runs for every product and writes one page per family. Each firmware embeds its own page, so a clean
# build never depends on a leftover components/pd_common/www/<family>/index.html.gz.
# Usage: tools/build.sh <product>            (build, for example: tools/build.sh status)
#        tools/build.sh <product> fullclean  (remove build output first)
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE="espressif/idf:v5.5.5"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# Sets PRODUCT, PDIR, PROJECT (the image and package file stem), and VERSION from products/<product>/.
product_load "${1:-}" || exit 1
# Byte order for every glob below, so the package order does not depend on the caller locale.
LC_COLLATE=C
# Product family from the one `set(PD_FAMILY <light|power|heater>)` line of products/<product>/CMakeLists.txt. The line may be
# absent (the family is then light); any other form of that line is an error before any external work.
FAMILY=light
FAMILY_LINES=()
while IFS= read -r LINE || [ -n "$LINE" ]; do
    if [[ "$LINE" =~ ^[[:space:]]*[Ss][Ee][Tt][[:space:]]*\([[:space:]]*PD_FAMILY([[:space:]]|\)|$) ]]; then FAMILY_LINES+=("$LINE"); fi
done <"$PDIR/CMakeLists.txt"
if [ "${#FAMILY_LINES[@]}" -gt 1 ]; then echo "ERROR: $PDIR/CMakeLists.txt has more than one set(PD_FAMILY ...) line"; exit 1; fi
if [ "${#FAMILY_LINES[@]}" -eq 1 ]; then
    [[ "${FAMILY_LINES[0]}" =~ ^set\(PD_FAMILY[[:space:]]+(light|power|heater)\)[[:space:]]*$ ]] || {
        echo "ERROR: $PDIR/CMakeLists.txt needs set(PD_FAMILY light), set(PD_FAMILY power), or set(PD_FAMILY heater)"; exit 1
    }
    FAMILY="${BASH_REMATCH[1]}"
fi
# Size of the app0 slot from the product partition table.
SLOT=0
if [ -f "$PDIR/partitions.csv" ] && [ -d "$PDIR/install" ]; then
    SLOT=$(( $(awk -F, '$1 ~ /^app0/ {gsub(/ /, "", $5); print $5}' "$PDIR/partitions.csv") ))
fi
[ "$SLOT" -gt 0 ] || { echo "ERROR: product '$PRODUCT' needs partitions.csv with an app0 row and an install/ directory"; exit 1; }
# UI pages: this build writes both family gzips, and each firmware embeds its own.
(cd "$HERE/ui" && bun install --frozen-lockfile && bun run build)
# idf.py actions for this run.
ARGS="build"
if [ "${2:-}" = "fullclean" ]; then ARGS="fullclean build"; fi
# sdkconfig.defaults is the only configuration source: ESP-IDF ignores it while a generated sdkconfig exists.
rm -f "$PDIR/sdkconfig"
docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$HERE":/project -w /project "$IMAGE" \
    bash -lc "idf.py -C products/$PRODUCT -B build/$PRODUCT $ARGS && idf.py -C products/$PRODUCT -B build/$PRODUCT size"
OUT="$HERE/dist/$PRODUCT"
rm -rf "$OUT"; mkdir -p "$OUT"
cp "$HERE/build/$PRODUCT/$PROJECT.bin" "$OUT/"
SIZE=$(stat -c %s "$OUT/$PROJECT.bin")
echo "app image: $SIZE bytes of $SLOT slot bytes ($((SIZE * 100 / SLOT))%)"
[ "$SIZE" -le "$SLOT" ] || { echo "ERROR: image does not fit the app slot"; exit 1; }
# Install files in byte order: every file for the package, and the .bin files for the checksums. An empty or
# documents-only install/ folder gives an empty or .bin-free list, never a failed glob.
shopt -s nullglob
INSTALL_ALL=("$PDIR"/install/*)
INSTALL_BINS=("$PDIR"/install/*.bin)
shopt -u nullglob
if [ "${#INSTALL_ALL[@]}" -gt 0 ]; then cp -- "${INSTALL_ALL[@]}" "$OUT/"; fi
# File names for the checksum file and the ZIP. The checksum lists use -- before the names. The ZIP names start with ./
# so that a name that starts with - does not read as an option. The ZIP keeps the bare names.
SUM_NAMES=("$PROJECT.bin"); ZIP_NAMES=("./$PROJECT.bin")
for F in ${INSTALL_BINS[@]+"${INSTALL_BINS[@]}"}; do SUM_NAMES+=("${F##*/}"); done
for F in ${INSTALL_ALL[@]+"${INSTALL_ALL[@]}"}; do ZIP_NAMES+=("./${F##*/}"); done
ZIP_NAMES+=("./SHA256SUMS.txt")
(cd "$OUT" && sha256sum -- "${SUM_NAMES[@]}" >SHA256SUMS.txt && python3 -m zipfile -c "$PROJECT-$VERSION.zip" "${ZIP_NAMES[@]}")
cat "$OUT/SHA256SUMS.txt"
echo "package: dist/$PRODUCT/$PROJECT-$VERSION.zip"
