#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Installs the open firmware once over Wi-Fi on a device of one product that still runs its stock firmware.
# It only runs products/<product>/tools/install-from-stock.sh, which holds the stock protocol of that product.
# The host has no default, because the script writes a device. A product without that script is refused.
# Usage: tools/install-from-stock.sh <product> <host>   (for example: tools/install-from-stock.sh status 10.10.20.162)
#        Build first with tools/build.sh <product>. Later updates use tools/ota.sh.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
[ "$#" -le 2 ] || { echo "Usage: $0 <product> <host>"; exit 1; }
# Sets PRODUCT and PDIR from products/<product>/. It stops on bad or unsupported products.
product_load "${1:-}" || exit 1
[ -n "${2:-}" ] || { echo "Usage: $0 $PRODUCT <host of the stock device>"; exit 1; }
# Product-local implementation.
IMPL="$PDIR/tools/install-from-stock.sh"
[ -f "$IMPL" ] || { echo "ERROR: product $PRODUCT has no stock install ($IMPL is missing)"; exit 1; }
exec bash "$IMPL" "$2"
