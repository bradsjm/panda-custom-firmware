#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Installs the maintenance firmware once over Wi-Fi on a Panda Jetpack v2 that still runs stock v1.0.0.
# The device has no USB access, so the stock updater is the only first-install path (docs/hardware-jetpack-v2.md).
# The stock updater always answers HTTP 200 and does not restart, so the result arrives on ws://<host>/ws (stock_ws.py).
# This script checks the image head locally, requires the stock page, uploads, and confirms the install through
# /api/info on the old host or on the setup hotspot. A stock HTTP 200 is never treated as success, and the upload is
# never repeated automatically.
# Usage: tools/install-from-stock.sh jetpack_v2 <host>   (for example: tools/install-from-stock.sh jetpack_v2 10.10.20.162)
#        This is the product-local script behind that command. Build first with tools/build.sh jetpack_v2.
#        Later updates use tools/ota.sh. The image must name the project of products/jetpack_v2/CMakeLists.txt.
set -euo pipefail
# Repository root, three levels above this script.
HERE="$(cd "$(dirname "$0")/../../.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
# Sets PRODUCT, PDIR, PROJECT (the image file stem), VERSION, and DEFAULT_HOST from products/jetpack_v2/.
product_load jetpack_v2 || exit 1
# Stock device host name or IPv4 address. It has no default, because this script writes a device that runs stock firmware.
HOST="${1:-}"
# Setup hotspot address of the maintenance firmware.
AP_HOST="192.168.254.1"
# App image written by tools/build.sh jetpack_v2.
IMAGE="$HERE/dist/$PRODUCT/$PROJECT.bin"
# Largest accepted image: the app slot size read from the owner's unit (0x1e0000, docs/hardware-jetpack-v2.md).
MAX_IMAGE_BYTES=1966080
# ESP32-C3 chip ID in the image header. The stock image declares chip ID 5.
CHIP_ID=5
# Highest accepted minimum chip revision, which is v0.3 as the encoded major * 100 + minor value.
MAX_MIN_REV=3
# Script that holds the stock WebSocket upload protocol.
WS="$PDIR/tools/stock_ws.py"
[ -n "$HOST" ] && [ "$#" -eq 1 ] || { echo "Usage: tools/install-from-stock.sh $PRODUCT <host of the stock Jetpack v2>"; exit 1; }
[ -f "$IMAGE" ] || { echo "ERROR: $IMAGE not found. Run tools/build.sh $PRODUCT first."; exit 1; }

# Image size and header, then identity from the esp_app_desc_t at offset 0x20: project, version, and "date time" as
# /api/info reports it. The chip ID is the uint16 at offset 12 and the minimum revision the uint16 at offset 15.
# The fields are tab-separated because the build date contains spaces.
HEADER=$(python3 - "$IMAGE" <<'EOF'
import os, struct, sys
d = open(sys.argv[1], "rb").read(0x100)
if len(d) < 0xB0 or d[0] != 0xE9:
    sys.exit("ERROR: no ESP32 app image header in the image")
if struct.unpack_from("<I", d, 0x20)[0] != 0xABCD5432:
    sys.exit("ERROR: no app description in the image")
s = lambda o, n: d[o:o + n].split(b"\0")[0].decode()
print(os.path.getsize(sys.argv[1]), struct.unpack_from("<H", d, 12)[0], struct.unpack_from("<H", d, 15)[0],
      s(0x50, 32), s(0x30, 32), s(0x80, 16) + " " + s(0x70, 16), sep="\t")
EOF
) || exit 1
IFS=$'\t' read -r IMG_SIZE IMG_CHIP IMG_REV IMG_PROJECT IMG_VERSION IMG_BUILD <<<"$HEADER"
echo "image:  $IMG_PROJECT $IMG_VERSION, built $IMG_BUILD ($IMG_SIZE bytes)"
# The image must belong to this product. The image version need not equal the CMake version.
if [ "$IMG_PROJECT" != "$PROJECT" ]; then
    echo "ERROR: $IMAGE is for project $IMG_PROJECT, but product $PRODUCT builds $PROJECT. Run tools/build.sh $PRODUCT first."; exit 1
fi
# The stock bootloader runs only images built for this chip.
if [ "$IMG_CHIP" -ne "$CHIP_ID" ]; then
    echo "ERROR: $IMAGE declares chip ID $IMG_CHIP, but Panda Jetpack v2 is chip ID $CHIP_ID (ESP32-C3)."; exit 1
fi
# The stock image runs on chip revision v0.3, so the device revision is at least v0.3. An image that needs a newer
# revision would fail the bootloader check.
if [ "$IMG_REV" -gt "$MAX_MIN_REV" ]; then
    echo "ERROR: $IMAGE needs chip revision $IMG_REV or later, above the accepted maximum $MAX_MIN_REV (v0.3)."; exit 1
fi
# The stock updater refuses an image larger than its inactive slot, so this check fails early with a clear message.
if [ "$IMG_SIZE" -gt "$MAX_IMAGE_BYTES" ]; then
    echo "ERROR: $IMAGE is $IMG_SIZE bytes, above the $MAX_IMAGE_BYTES-byte limit (the app slot size)."; exit 1
fi

# Reads one string field from an /api/info document on stdin. A body that is not a JSON object gives an empty field.
info_field() { python3 -c '
import json, sys
try:
    v = json.load(sys.stdin).get(sys.argv[1])
except (ValueError, AttributeError):
    v = None
print("" if v is None else v)' "$1"; }

# Tells whether the stock v1.0.0 web page answers at one address. The maintenance page title differs, so this match is exact.
is_stock() { local page; page=$(curl -fsS -m 10 --compressed "http://$1/" 2>/dev/null) && grep -q '<title>Panda Jetpack</title>' <<<"$page"; }

# The maintenance firmware answers /api/info with its project. Stock v1.0.0 redirects it to the captive portal with
# HTTP 302, which curl reports as success, so only an answer that names a project counts.
if INFO=$(curl -fsS -m 5 "http://$HOST/api/info" 2>/dev/null) && [ -n "$(info_field project <<<"$INFO")" ]; then
    echo "ERROR: $HOST answers /api/info as $(info_field project <<<"$INFO") $(info_field version <<<"$INFO"). Use tools/ota.sh $PRODUCT $HOST."
    exit 1
fi
is_stock "$HOST" || { echo "ERROR: http://$HOST/ does not serve the stock Panda Jetpack page"; exit 1; }
echo "device: stock Panda Jetpack v1.0.0 at $HOST"

echo "uploading to http://$HOST/ota over ws://$HOST/ws ..."
# Exit status of the upload client: 0 success, 4 a failed write, 5 no result, 6 a lost connection after the upload,
# other values a failure before the upload finished.
UPLOAD_RC=0
UPLOAD_OUT=$(python3 "$WS" upload "$HOST" "$IMAGE" 2>&1) || UPLOAD_RC=$?
if [ "$UPLOAD_RC" -ne 0 ]; then
    [ -z "$UPLOAD_OUT" ] || echo "$UPLOAD_OUT"
    case "$UPLOAD_RC" in
        4) echo "The image did not take effect; the device still runs stock. Check the device, then run this script once more." ;;
        5|6)
           # The stock updater selects the new slot before it reports, so a lost result does not prove a failed write.
           echo "ERROR: the upload result is unknown (exit $UPLOAD_RC). If the write finished, the stock updater already"
           echo "selected the new image, and it starts at the next restart. Power the Jetpack off and on, then open"
           echo "http://$HOST/ or http://$AP_HOST/ to see which firmware runs. Run this script again only if the stock page answers." ;;
        *) echo "ERROR: the upload did not finish (exit $UPLOAD_RC). The device probably still runs stock."
           echo "Run this script again after http://$HOST/ answers the stock page." ;;
    esac
    exit 1
fi

echo "upload reported ok. The device restarts into the maintenance firmware."
echo "It rejoins the home Wi-Fi with settings saved by an earlier install. Without them, it opens the hotspot"
echo "PandaJetpack-XXXX (password 987654321): join it to let the script confirm the install. Waiting up to 5 minutes ..."
# The WebSocket result does not prove the boot: wait until /api/info reports the uploaded version and build.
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
if is_stock "$HOST"; then
    echo "ERROR: the upload did not take effect: $HOST still runs the stock firmware."
else
    echo "ERROR: no /api/info answer with $IMG_VERSION ($IMG_BUILD) within 5 minutes."
    echo "Join the hotspot PandaJetpack-XXXX (password 987654321) and open http://$AP_HOST/."
fi
exit 1
