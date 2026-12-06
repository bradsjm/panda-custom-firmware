#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Uploads a built app image to a running device over the network, then confirms that the device runs it.
# It uses the same POST /ota contract as the web page (docs/API.md) and writes only the inactive app slot.
# Usage: tools/ota.sh <product> [host]   (for example: tools/ota.sh status 10.10.20.162)
#        The host defaults to DEFAULT_HOST in products/<product>/product.conf. Build first with tools/build.sh <product>.
#        The product and the image must name the same project, or the script stops before any network request.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# shellcheck source=tools/lib.sh
source "$HERE/tools/lib.sh"
[ "$#" -le 2 ] || { echo "Usage: $0 <product> [host]"; exit 1; }
# Sets PRODUCT, PDIR, PROJECT (the image file stem), VERSION, and DEFAULT_HOST from products/<product>/.
product_load "${1:-}" || exit 1
# Device host name or IPv4 address.
HOST="${2:-$DEFAULT_HOST}"
# App image written by tools/build.sh.
IMAGE="$HERE/dist/$PRODUCT/$PROJECT.bin"
[ -f "$IMAGE" ] || { echo "ERROR: $IMAGE not found. Run tools/build.sh $PRODUCT first."; exit 1; }

# Identity from the image, checked against the product metadata (chip, app slot size, project)
# before any network request. The fields are tab-separated because the build date contains spaces.
HEADER=$(python3 "$HERE/tools/image_check.py" "$IMAGE" "$PRODUCT") || { echo "$HEADER"; exit 1; }
IFS=$'\t' read -r IMG_SIZE IMG_PROJECT IMG_VERSION IMG_BUILD <<<"$HEADER"
# ELF SHA-256 of the image as /api/info elf_sha256 reports it: esp_app_desc_t app_elf_sha256 at file offset 0xB0.
IMG_SHA=$(python3 -c 'import sys; print(open(sys.argv[1], "rb").read(0xD0)[0xB0:].hex())' "$IMAGE")
echo "image:  $IMG_PROJECT $IMG_VERSION, built $IMG_BUILD ($IMG_SIZE bytes)"
# The image must belong to the selected product. The image version need not equal the CMake version.
if [ "$IMG_PROJECT" != "$PROJECT" ]; then
    echo "ERROR: $IMAGE is for project $IMG_PROJECT, but product $PRODUCT builds $PROJECT. Run tools/build.sh $PRODUCT first."; exit 1
fi

# Device identity before the upload.
INFO=$(curl -fsS -m 10 "http://$HOST/api/info") || { echo "ERROR: http://$HOST/api/info did not answer. Check the host name and that the device runs this project's firmware."; exit 1; }
echo "device: $(json_field project <<<"$INFO") $(json_field version <<<"$INFO") on $(json_field running <<<"$INFO")"
if [ "$(json_field project <<<"$INFO")" != "$IMG_PROJECT" ]; then
    echo "ERROR: the device runs $(json_field project <<<"$INFO"), the image is $IMG_PROJECT. Use the web page or USB."; exit 1
fi

echo "uploading to http://$HOST/ota ..."
# A 503 means the device was changing Wi-Fi when the upload arrived and accepted nothing: try again a few times.
for ATTEMPT in 1 2 3 4 5; do
    # Upload response body, then the HTTP status code on the last line.
    ota_post "$HOST" "$IMAGE" || { echo "ERROR: upload failed. Check that the device is reachable, then run this script again."; exit 1; }
    [ "$(tail -n1 <<<"$RESPONSE")" = "503" ] && [ "$ATTEMPT" -lt 5 ] || break
    echo "device busy changing Wi-Fi, retrying in 3 s ..."
    sleep 3
done
if [ "$(tail -n1 <<<"$RESPONSE")" != "200" ]; then
    echo "ERROR: upload returned HTTP $(tail -n1 <<<"$RESPONSE"): $(sed '$d' <<<"$RESPONSE")"; exit 1
fi
echo "upload accepted, waiting for the restart ..."

# HTTP 200 does not prove the install: wait until /api/info reports the uploaded image. The ELF SHA-256 identifies it
# exactly; the build time stays the same across rebuilds without a reconfigure. Firmware that does not report
# elf_sha256 yet is confirmed by version and build.
# Last /api/info answer, kept for the failure message.
LAST="no answer"
for _ in $(seq 1 30); do
    sleep 3
    INFO=$(curl -fsS -m 5 "http://$HOST/api/info" 2>/dev/null) || continue
    LAST="$(json_field version <<<"$INFO") built $(json_field build <<<"$INFO") on $(json_field running <<<"$INFO")"
    # ELF SHA-256 that the device reports, empty on older firmware.
    DEV_SHA=$(json_field elf_sha256 <<<"$INFO")
    if { [ -n "$DEV_SHA" ] && [ "$DEV_SHA" = "$IMG_SHA" ]; } ||
       { [ -z "$DEV_SHA" ] && [ "$(json_field version <<<"$INFO")" = "$IMG_VERSION" ] &&
         [ "$(json_field build <<<"$INFO")" = "$IMG_BUILD" ]; }; then
        echo "running: $IMG_PROJECT $LAST"
        exit 0
    fi
done
echo "ERROR: the device did not report $IMG_VERSION ($IMG_BUILD, ELF ${IMG_SHA:0:12}) within 90 s. Last answer: $LAST"
exit 1
