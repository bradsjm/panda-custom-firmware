#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Returns a device of one product that runs this firmware to its stock firmware over the network.
# It only runs products/<product>/tools/restore-stock.sh, which holds the stock image and protocol of that product.
# A product without that script is refused.
# Usage: tools/restore-stock.sh <product> [host]   (for example: tools/restore-stock.sh status 10.10.20.162)
#        The host defaults to DEFAULT_HOST in products/<product>/product.conf.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=tools/product.sh
source "$HERE/tools/product.sh"
[ "$#" -le 2 ] || { echo "Usage: $0 <product> [host]"; exit 1; }
# Sets PRODUCT, PDIR, and DEFAULT_HOST from products/<product>/. It stops on bad or unsupported products.
product_load "${1:-}" || exit 1
# Device host name or IPv4 address.
HOST="${2:-$DEFAULT_HOST}"
# Product-local implementation.
IMPL="$PDIR/tools/restore-stock.sh"
[ -f "$IMPL" ] || { echo "ERROR: product $PRODUCT has no stock restore ($IMPL is missing)"; exit 1; }
exec bash "$IMPL" "$HOST"
