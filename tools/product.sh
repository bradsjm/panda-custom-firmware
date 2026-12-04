#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Product metadata helper for tools/*.sh and products/<product>/tools/*.sh. Source it. Do not run it.
#   product_list          prints the name of each product that has a firmware target, one per line, sorted.
#   product_load <name>   sets PRODUCT, PDIR, PROJECT, VERSION, and DEFAULT_HOST. It returns 1 and leaves them empty on error.
# The metadata of a product is products/<name>/CMakeLists.txt and products/<name>/product.conf.
# CMakeLists.txt is the only source of PROJECT and VERSION: one `project(<name>)` line and one
# `set(PROJECT_VER "<version>")` line. product.conf is data, not shell: `KEY=value` lines, `#` comment lines, and empty
# lines. It needs exactly one DEFAULT_HOST line and accepts one optional CHIP line (`esp32c2` or `esp32c3`, read by
# tools/image_check.py). Any other line, any other key, and any repeated key is an error.
# A folder with neither file (for example a product that only has documents) is not a target.
# The helper does not change shell options. It finds the repository from its own path, not from the working directory.

# Repository root, found from the path of this file.
_PRODUCT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# Reads and checks the metadata of one product, then sets the five variables.
# Returns 0 on success, 1 for bad metadata, and 2 for a name that is not a firmware target. Nothing is set on failure.
_product_parse() {
    # The C locale keeps every character class below to ASCII.
    local LC_ALL=C
    # Product name, its folder, the two metadata files, and the loop variables.
    local slug="$1" dir cmake conf f line key
    # Values found in the files, and how many matching lines each file has.
    local project="" version="" host="" chip="" n_project=0 n_version=0 n_host=0 n_chip=0
    # Safe product name.
    local re_slug='^[a-z][a-z0-9_]*$'
    # Any project( line, and the one accepted form of it.
    local re_project_any='^[[:space:]]*[Pp][Rr][Oo][Jj][Ee][Cc][Tt][[:space:]]*\('
    local re_project='^project\(([A-Za-z0-9_]+)\)[[:space:]]*$'
    # Any set(PROJECT_VER line, and the one accepted form of it.
    local re_version_any='^[[:space:]]*[Ss][Ee][Tt][[:space:]]*\([[:space:]]*PROJECT_VER([[:space:]]|\)|$)'
    local re_version='^set\(PROJECT_VER "([A-Za-z0-9._+-]+)"\)[[:space:]]*$'
    # One product.conf line, a safe default host, and the accepted chip names.
    local re_conf='^([A-Z][A-Z0-9_]*)=(.*)$'
    local re_host='^[A-Za-z0-9][A-Za-z0-9.-]*(:[0-9]{1,5})?$'
    local re_chip='^esp32c[23]$'

    [[ "$slug" =~ $re_slug ]] || {
        printf 'ERROR: invalid product name %q (use a-z, 0-9, and _, starting with a letter)\n' "$slug" >&2; return 2
    }
    dir="$_PRODUCT_ROOT/products/$slug"; cmake="$dir/CMakeLists.txt"; conf="$dir/product.conf"
    if [ ! -f "$cmake" ] && [ ! -f "$conf" ]; then
        echo "ERROR: '$slug' is not a supported product (it has no CMakeLists.txt and no product.conf)" >&2; return 2
    fi
    [ -f "$cmake" ] || { echo "ERROR: product '$slug' has no CMakeLists.txt" >&2; return 1; }
    [ -f "$conf" ] || { echo "ERROR: product '$slug' has no product.conf" >&2; return 1; }
    for f in "$cmake" "$conf"; do
        tr -d '\0' <"$f" | cmp -s - "$f" || { echo "ERROR: $f contains a NUL byte" >&2; return 1; }
    done

    while IFS= read -r line || [ -n "$line" ]; do
        if [[ "$line" =~ $re_project_any ]]; then
            n_project=$((n_project + 1)); project=""
            if [[ "$line" =~ $re_project ]]; then project="${BASH_REMATCH[1]}"; fi
        elif [[ "$line" =~ $re_version_any ]]; then
            n_version=$((n_version + 1)); version=""
            if [[ "$line" =~ $re_version ]]; then version="${BASH_REMATCH[1]}"; fi
        fi
    done <"$cmake"
    [ "$n_project" -eq 1 ] && [ -n "$project" ] || {
        echo "ERROR: $cmake needs exactly one line project(<name>) with letters, digits, and _ only" >&2; return 1
    }
    [ "$n_version" -eq 1 ] && [ -n "$version" ] || {
        echo "ERROR: $cmake needs exactly one line set(PROJECT_VER \"<version>\") with letters, digits, and . _ + - only" >&2
        return 1
    }

    while IFS= read -r line || [ -n "$line" ]; do
        case "$line" in ''|'#'*) continue ;; esac
        [[ "$line" =~ $re_conf ]] || { echo "ERROR: $conf has a line that is not KEY=value, a comment, or empty" >&2; return 1; }
        key="${BASH_REMATCH[1]}"
        case "$key" in
            DEFAULT_HOST) n_host=$((n_host + 1)); host="${BASH_REMATCH[2]}" ;;
            CHIP) n_chip=$((n_chip + 1)); chip="${BASH_REMATCH[2]}" ;;
            *) echo "ERROR: $conf has the unknown key $key" >&2; return 1 ;;
        esac
    done <"$conf"
    [ "$n_host" -eq 1 ] || { echo "ERROR: $conf needs exactly one DEFAULT_HOST line" >&2; return 1; }
    [[ "$host" =~ $re_host ]] || { echo "ERROR: $conf has an unsafe DEFAULT_HOST value" >&2; return 1; }
    [ "$n_chip" -le 1 ] || { echo "ERROR: $conf needs at most one CHIP line" >&2; return 1; }
    { [ "$n_chip" -eq 0 ] || [[ "$chip" =~ $re_chip ]]; } || { echo "ERROR: $conf has an unknown CHIP value" >&2; return 1; }

    PRODUCT="$slug"; PDIR="$dir"; PROJECT="$project"; VERSION="$version"; DEFAULT_HOST="$host"
}

# Prints the name of every product with a firmware target and valid metadata, one per line, in a stable order.
product_list() {
    # Product folder and its name.
    local d slug
    for d in "$_PRODUCT_ROOT"/products/*/; do
        [ -d "$d" ] || continue
        d="${d%/}"; slug="${d##*/}"
        if (_product_parse "$slug") >/dev/null 2>&1; then echo "$slug"; fi
    done | LC_ALL=C sort
}

# Loads the metadata of one product into PRODUCT, PDIR, PROJECT, VERSION, and DEFAULT_HOST.
# Prints the reason and the known products on stderr, and returns 1 on error. Run it before any external work.
product_load() {
    # Result of the parse.
    local rc=0
    PRODUCT=""; PDIR=""; PROJECT=""; VERSION=""; DEFAULT_HOST=""
    _product_parse "${1:-}" || rc=$?
    if [ "$rc" -eq 2 ]; then echo "Known products: $(product_list | paste -sd' ' -)" >&2; fi
    [ "$rc" -eq 0 ] || return 1
}
