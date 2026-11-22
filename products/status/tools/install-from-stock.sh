#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Installs the open firmware once over Wi-Fi on a Panda Status V1 that still runs the stock BIGTREETECH firmware.
# It sends dist/status/panda_status_open.bin to the stock updater (POST /ota, OTA-Type: ota_fw, docs/hardware-status.md).
# The stock app writes the inactive slot app0 and keeps stock V2.0.0 in app1. Bootloader, partition table, and NVS stay.
# A first install starts without Wi-Fi settings and opens the setup hotspot. Settings kept from an earlier install
# rejoin the home Wi-Fi instead. So the script confirms the install through /api/info on the old host or on 192.168.254.1.
# Usage: tools/install-from-stock.sh status <host>   (for example: tools/install-from-stock.sh status 10.10.20.162)
#        This is the product-local script behind that command. Build first with tools/build.sh status.
#        Later updates use tools/ota.sh. The image must name the project of products/status/CMakeLists.txt.
set -euo pipefail
# Repository root, three levels above this script.
HERE="$(cd "$(dirname "$0")/../../.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# Sets PRODUCT, PDIR, PROJECT (the image file stem), VERSION, and DEFAULT_HOST from products/status/.
product_load status || exit 1
# Stock device host name or IPv4 address. It has no default, because this script writes a device that runs stock firmware.
HOST="${1:-}"
# Setup hotspot address of the open firmware.
AP_HOST="192.168.254.1"
# App image written by tools/build.sh status.
IMAGE="$HERE/dist/$PRODUCT/$PROJECT.bin"
[ -n "$HOST" ] && [ "$#" -eq 1 ] || { echo "Usage: tools/install-from-stock.sh $PRODUCT <host of the stock light bar>"; exit 1; }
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
echo "image:  $IMG_PROJECT $IMG_VERSION, built $IMG_BUILD"
# The image must belong to this product. The image version need not equal the CMake version.
if [ "$IMG_PROJECT" != "$PROJECT" ]; then
    echo "ERROR: $IMAGE is for project $IMG_PROJECT, but product $PRODUCT builds $PROJECT. Run tools/build.sh $PRODUCT first."; exit 1
fi

# Reads one string field from an /api/info document on stdin.
info_field() { python3 -c 'import json,sys; v=json.load(sys.stdin).get(sys.argv[1]); print("" if v is None else v)' "$1"; }

# Tells whether the stock V2.0.0 web page answers on the host.
is_stock() { local page; page=$(curl -fsS -m 10 --compressed "http://$HOST/" 2>/dev/null) && grep -q 'Panda Status V1' <<<"$page"; }

# The open firmware answers /api/info, the stock firmware does not.
if INFO=$(curl -fsS -m 5 "http://$HOST/api/info" 2>/dev/null); then
    echo "ERROR: $HOST already runs $(info_field project <<<"$INFO") $(info_field version <<<"$INFO"). Use tools/ota.sh $PRODUCT $HOST."
    exit 1
fi
is_stock || { echo "ERROR: http://$HOST/ does not serve the stock Panda Status V1 page"; exit 1; }
echo "device: stock Panda Status V1 at $HOST"

echo "uploading to http://$HOST/ota (writes app0, stock V2.0.0 stays in app1) ..."
# Upload response body, then the HTTP status code on the last line.
RESPONSE=$(curl -sS -m 300 -w '\n%{http_code}' -X POST -H "OTA-Type: ota_fw" -H "Content-Type: application/octet-stream" \
    --data-binary @"$IMAGE" "http://$HOST/ota") || { echo "ERROR: upload failed. Check that the device is reachable, then run this script again."; exit 1; }
if [ "$(tail -n1 <<<"$RESPONSE")" != "200" ]; then
    echo "ERROR: upload returned HTTP $(tail -n1 <<<"$RESPONSE"): $(sed '$d' <<<"$RESPONSE")"; exit 1
fi

echo "upload accepted. The bar restarts and opens the hotspot PandaStatus-XXXX (password 987654321)."
echo "Join that hotspot from this computer to let the script confirm the install. Waiting up to 5 minutes ..."
# The stock HTTP 200 does not prove the install: wait until /api/info reports the uploaded version and build.
# Shell time in seconds at which the wait ends.
DEADLINE=$((SECONDS + 300))
while [ "$SECONDS" -lt "$DEADLINE" ]; do
    sleep 5
    for H in "$HOST" "$AP_HOST"; do
        INFO=$(curl -fsS -m 3 "http://$H/api/info" 2>/dev/null) || continue
        if [ "$(info_field version <<<"$INFO")" = "$IMG_VERSION" ] && [ "$(info_field build <<<"$INFO")" = "$IMG_BUILD" ]; then
            echo "running: $IMG_PROJECT $IMG_VERSION built $IMG_BUILD on $(info_field running <<<"$INFO") at $H"
            echo "Open http://$H/ to finish the setup."
            exit 0
        fi
    done
done
if is_stock; then
    echo "ERROR: $HOST still runs the stock firmware. Unplug the bar, plug it in again, and run this script again."
else
    echo "ERROR: no /api/info answer with $IMG_VERSION ($IMG_BUILD) within 5 minutes."
    echo "Join the hotspot PandaStatus-XXXX and open http://$AP_HOST/. If the bar does not start, see products/status/install/FLASHING.md."
fi
exit 1
