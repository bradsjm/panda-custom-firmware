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
# shellcheck source=tools/lib.sh
source "$HERE/tools/lib.sh"
# Sets PRODUCT, PDIR, PROJECT (the image file stem), VERSION, and DEFAULT_HOST from products/jetpack_v2/.
product_load jetpack_v2 || exit 1
# Stock device host name or IPv4 address. It has no default, because this script writes a device that runs stock firmware.
HOST="${1:-}"
# Setup hotspot address of the maintenance firmware.
AP_HOST="192.168.254.1"
# App image written by tools/build.sh jetpack_v2.
IMAGE="$HERE/dist/$PRODUCT/$PROJECT.bin"
# Script that holds the stock WebSocket upload protocol.
WS="$PDIR/tools/stock_ws.py"
[ -n "$HOST" ] && [ "$#" -eq 1 ] || { echo "Usage: tools/install-from-stock.sh $PRODUCT <host of the stock Jetpack v2>"; exit 1; }
[ -f "$IMAGE" ] || { echo "ERROR: $IMAGE not found. Run tools/build.sh $PRODUCT first."; exit 1; }

# Identity from the image, checked against the product metadata (chip, app slot size, project)
# before any network call. The fields are tab-separated because the build date contains spaces.
HEADER=$(python3 "$HERE/tools/image_check.py" "$IMAGE" jetpack_v2) || { echo "$HEADER"; exit 1; }
IFS=$'\t' read -r IMG_SIZE IMG_PROJECT IMG_VERSION IMG_BUILD <<<"$HEADER"
echo "image:  $IMG_PROJECT $IMG_VERSION, built $IMG_BUILD ($IMG_SIZE bytes)"

# Tells whether the stock v1.0.0 web page answers at one address. The maintenance page title differs, so this match is exact.
is_stock() { local page; page=$(curl -fsS -m 10 --compressed "http://$1/" 2>/dev/null) && grep -q '<title>Panda Jetpack</title>' <<<"$page"; }

# The maintenance firmware answers /api/info with its project. Stock v1.0.0 redirects it to the captive portal with
# HTTP 302, which curl reports as success, so only an answer that names a project counts.
if INFO=$(curl -fsS -m 5 "http://$HOST/api/info" 2>/dev/null) && [ -n "$(json_field project <<<"$INFO")" ]; then
    echo "ERROR: $HOST answers /api/info as $(json_field project <<<"$INFO") $(json_field version <<<"$INFO"). Use tools/ota.sh $PRODUCT $HOST."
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
        if [ "$(json_field version <<<"$INFO")" = "$IMG_VERSION" ] && [ "$(json_field build <<<"$INFO")" = "$IMG_BUILD" ]; then
            echo "running: $IMG_PROJECT $IMG_VERSION built $IMG_BUILD on $(json_field running <<<"$INFO") at $H"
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
