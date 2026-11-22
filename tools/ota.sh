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
[ "$#" -le 2 ] || { echo "Usage: $0 <product> [host]"; exit 1; }
# Sets PRODUCT, PDIR, PROJECT (the image file stem), VERSION, and DEFAULT_HOST from products/<product>/.
product_load "${1:-}" || exit 1
# Device host name or IPv4 address.
HOST="${2:-$DEFAULT_HOST}"
# App image written by tools/build.sh.
IMAGE="$HERE/dist/$PRODUCT/$PROJECT.bin"
[ -f "$IMAGE" ] || { echo "ERROR: $IMAGE not found. Run tools/build.sh $PRODUCT first."; exit 1; }

# Identity from the image's esp_app_desc_t at offset 0x20: project, version, and "date time" as /api/info reports it.
# The fields are tab-separated because the build date contains spaces.
IFS=$'\t' read -r IMG_PROJECT IMG_VERSION IMG_BUILD < <(python3 - "$IMAGE" <<'EOF'
import struct, sys
d = open(sys.argv[1], "rb").read(0x100)
if len(d) < 0xB0 or struct.unpack_from("<I", d, 0x20)[0] != 0xABCD5432:
    sys.exit("ERROR: no app description in the image")
s = lambda o, n: d[o:o + n].split(b"\0")[0].decode()
print(s(0x50, 32), s(0x30, 32), s(0x80, 16) + " " + s(0x70, 16), sep="\t")
EOF
)
[ -n "${IMG_BUILD:-}" ] || { echo "ERROR: cannot read the app description from $IMAGE"; exit 1; }
echo "image:  $IMG_PROJECT $IMG_VERSION, built $IMG_BUILD ($(stat -c %s "$IMAGE") bytes)"
# The image must belong to the selected product. The image version need not equal the CMake version.
if [ "$IMG_PROJECT" != "$PROJECT" ]; then
    echo "ERROR: $IMAGE is for project $IMG_PROJECT, but product $PRODUCT builds $PROJECT. Run tools/build.sh $PRODUCT first."; exit 1
fi

# Reads one string field from an /api/info document on stdin.
info_field() { python3 -c 'import json,sys; v=json.load(sys.stdin).get(sys.argv[1]); print("" if v is None else v)' "$1"; }

# Device identity before the upload.
INFO=$(curl -fsS -m 10 "http://$HOST/api/info") || { echo "ERROR: http://$HOST/api/info did not answer. Check the host name and that the device runs this project's firmware."; exit 1; }
echo "device: $(info_field project <<<"$INFO") $(info_field version <<<"$INFO") on $(info_field running <<<"$INFO")"
if [ "$(info_field project <<<"$INFO")" != "$IMG_PROJECT" ]; then
    echo "ERROR: the device runs $(info_field project <<<"$INFO"), the image is $IMG_PROJECT. Use the web page or USB."; exit 1
fi

echo "uploading to http://$HOST/ota ..."
# A 503 means the device was changing Wi-Fi when the upload arrived and accepted nothing: try again a few times.
for ATTEMPT in 1 2 3 4 5; do
    # Upload response body, then the HTTP status code on the last line.
    RESPONSE=$(curl -sS -m 300 -w '\n%{http_code}' -X POST -H "OTA-Type: ota_fw" -H "Content-Type: application/octet-stream" \
        --data-binary @"$IMAGE" "http://$HOST/ota") || { echo "ERROR: upload failed. Check that the device is reachable, then run this script again."; exit 1; }
    [ "$(tail -n1 <<<"$RESPONSE")" = "503" ] && [ "$ATTEMPT" -lt 5 ] || break
    echo "device busy changing Wi-Fi, retrying in 3 s ..."
    sleep 3
done
if [ "$(tail -n1 <<<"$RESPONSE")" != "200" ]; then
    echo "ERROR: upload returned HTTP $(tail -n1 <<<"$RESPONSE"): $(sed '$d' <<<"$RESPONSE")"; exit 1
fi
echo "upload accepted, waiting for the restart ..."

# HTTP 200 does not prove the install: wait until /api/info reports the uploaded version and build.
# Last /api/info answer, kept for the failure message.
LAST="no answer"
for _ in $(seq 1 30); do
    sleep 3
    INFO=$(curl -fsS -m 5 "http://$HOST/api/info" 2>/dev/null) || continue
    LAST="$(info_field version <<<"$INFO") built $(info_field build <<<"$INFO") on $(info_field running <<<"$INFO")"
    if [ "$(info_field version <<<"$INFO")" = "$IMG_VERSION" ] && [ "$(info_field build <<<"$INFO")" = "$IMG_BUILD" ]; then
        echo "running: $IMG_PROJECT $LAST"
        exit 0
    fi
done
echo "ERROR: the device did not report $IMG_VERSION ($IMG_BUILD) within 90 s. Last answer: $LAST"
exit 1
