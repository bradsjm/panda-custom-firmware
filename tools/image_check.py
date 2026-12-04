#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks an ESP32 app image against the stock bootloader of one product before any network call.

Purpose: one checker for every product, replacing the inline header reads in tools/ota.sh,
products/status/tools/install-from-stock.sh, and products/jetpack_v2/tools/install-from-stock.sh
and the product-local copies. It uses the strictest current checks as their union.
Owner: tools/.
Usage: image_check.py <image> <product> [project]
It reads the product chip from products/<product>/product.conf (CHIP), the app slot size from
products/<product>/partitions.csv (the app0 row), and the expected project from
products/<product>/CMakeLists.txt (the project(<name>) line), unless the caller names a project
(the stock restore scripts check a stock image whose project differs from the firmware).
It checks the size, the image header, the chip ID, the revision range, the flash settings, the app
description project name, the segment bounds and checksum, and the appended SHA-256, and it refuses
trailing bytes. It reads one file and writes nothing.
On success it prints one tab-separated line: size, project, version, and "date time" as /api/info
reports it. On failure it prints one line that starts with ERROR and exits with status 1.
"""
import hashlib
import os
import re
import struct
import sys

# ESP32 chip IDs in the image header (esp_chip_id_t ESP_CHIP_ID_ESP32C3/ESP32C2).
CHIP_IDS = {"esp32c3": 5, "esp32c2": 12}
# Chip revision of the stock PWR unit, v1.2, as the encoded major * 100 + minor value.
PWR_DEVICE_REV = 102
# Real ESP32-C3 revision numbers as encoded major * 100 + minor.
LOWEST_C3_REVISION = 3
HIGHEST_C3_REVISION = 199
# The newest minimum revision the stock status and Jetpack v2 bootloaders accept (v0.3).
OLDEST_STOCK_MIN_REVISION = 3
# Products whose stock bootloader runs only images that accept the oldest chip revision.
MIN3_PRODUCTS = frozenset({"status", "jetpack_v2"})
# Header bytes 2 and 3: flash mode DIO, then flash size 4 MB with the speed nibble the stock images use.
FLASH_MODE_DIO = 0x02
FLASH_PARAMS_4MB = 0x2F
# App description magic at file offset 0x20, after the 24-byte header and the first 8-byte segment header.
APP_DESC_MAGIC = 0xABCD5432
# Fixed sizes of the ESP-IDF image format: header, segment header, and appended SHA-256.
HEADER_LEN = 24
SEGMENT_HEADER_LEN = 8
SHA256_LEN = 32
# The image format allows at most 16 segments.
MAX_SEGMENTS = 16
# Size of an appended secure-boot signature block. This checker does not verify signatures.
SIGNATURE_BLOCK_LEN = 4096
# Largest accepted field values, so a corrupt length cannot allocate before the bounds check.
VERSION_FIELD_LEN = 32
PROJECT_FIELD_LEN = 32
DATETIME_FIELD_LEN = 16


def fail(message):
    """Prints one error line and stops with status 1."""
    print("ERROR: " + message)
    sys.exit(1)


def read_text(data, offset, length):
    """Reads one NUL-terminated string field of the app description."""
    return data[offset:offset + length].split(b"\0")[0].decode("ascii", "replace")


def product_value(path, key):
    """Reads one KEY=value line from a product.conf data file, ignoring comments and blanks."""
    found = None
    try:
        with open(path, "r", encoding="ascii") as handle:
            for line in handle.read().splitlines():
                if line == "" or line.startswith("#"):
                    continue
                match = re.fullmatch(r"([A-Z][A-Z0-9_]*)=(.*)", line)
                if not match:
                    fail("%s has a line that is not KEY=value, a comment, or empty." % path)
                if match.group(1) == key:
                    if found is not None:
                        fail("%s repeats %s." % (path, key))
                    found = match.group(2)
    except OSError as error:
        fail("cannot read %s: %s." % (path, error))
    if found is None:
        fail("%s has no %s line." % (path, key))
    return found


def app0_size(path):
    """Reads the app slot size in bytes from the app0 row of a partition table."""
    try:
        with open(path, "r", encoding="ascii") as handle:
            rows = handle.read().splitlines()
    except OSError as error:
        fail("cannot read %s: %s." % (path, error))
    for row in rows:
        cells = [cell.strip() for cell in row.split(",")]
        if cells and cells[0] == "app0":
            if len(cells) < 5:
                fail("%s app0 row has no size column." % path)
            try:
                size = int(cells[4], 0)
            except ValueError:
                fail("%s app0 size %r is not a number." % (path, cells[4]))
            if size <= 0:
                fail("%s app0 size is %d." % (path, size))
            return size
    fail("%s has no app0 row." % path)


def cmake_project(path):
    """Reads the project(<name>) line from a product CMakeLists.txt file."""
    try:
        with open(path, "r", encoding="ascii") as handle:
            text = handle.read()
    except OSError as error:
        fail("cannot read %s: %s." % (path, error))
    names = re.findall(r"^project\(([A-Za-z0-9_]+)\)[ \t]*$", text, re.MULTILINE)
    if len(names) != 1:
        fail("%s needs exactly one project(<name>) line." % path)
    return names[0]


def main():
    """Validates the image named on the command line and prints its identity."""
    if len(sys.argv) not in (3, 4):
        fail("usage: image_check.py <image> <product> [project]")
    path, product = sys.argv[1], sys.argv[2]
    if not re.fullmatch(r"[a-z][a-z0-9_]*", product):
        fail("invalid product name %r." % product)
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    pdir = os.path.join(root, "products", product)
    chip_name = product_value(os.path.join(pdir, "product.conf"), "CHIP")
    if chip_name not in CHIP_IDS:
        fail("product %s has unknown chip %r." % (product, chip_name))
    max_bytes = app0_size(os.path.join(pdir, "partitions.csv"))
    project = sys.argv[3] if len(sys.argv) == 4 else cmake_project(os.path.join(pdir, "CMakeLists.txt"))
    size = os.path.getsize(path)
    if size > max_bytes:
        fail("%s is %d bytes, above the %d-byte limit (the app slot size)." % (path, size, max_bytes))
    with open(path, "rb") as handle:
        data = handle.read()
    if len(data) < 0xB0 or data[0] != 0xE9:
        fail("no ESP32 app image header in %s." % path)
    segments = data[1]
    chip = struct.unpack_from("<H", data, 12)[0]
    min_rev = struct.unpack_from("<H", data, 15)[0]
    max_rev = struct.unpack_from("<H", data, 17)[0]
    if chip != CHIP_IDS[chip_name]:
        fail("%s declares chip ID %d, but product %s uses chip ID %d (%s)."
             % (path, chip, product, CHIP_IDS[chip_name], chip_name))
    if chip_name == "esp32c2":
        # The stock PWR unit runs v1.2, so the image must accept that revision.
        if min_rev > PWR_DEVICE_REV:
            fail("%s needs chip revision %d or later, above the stock unit revision %d (v1.2)."
                 % (path, min_rev, PWR_DEVICE_REV))
        if max_rev < PWR_DEVICE_REV:
            fail("%s supports chip revision %d at most, below the stock unit revision %d (v1.2)."
                 % (path, max_rev, PWR_DEVICE_REV))
    else:
        # The installed C3 revision is not known, so the range itself is checked: it must not be
        # inverted and it must overlap the real ESP32-C3 revisions.
        if min_rev > max_rev:
            fail("%s declares minimum chip revision %d above maximum revision %d." % (path, min_rev, max_rev))
        if min_rev > HIGHEST_C3_REVISION:
            fail("%s needs chip revision %d, above the highest ESP32-C3 revision v1.99." % (path, min_rev))
        if max_rev < LOWEST_C3_REVISION:
            fail("%s supports chip revision %d at most, below the lowest ESP32-C3 revision v0.3."
                 % (path, max_rev))
        if product in MIN3_PRODUCTS and min_rev > OLDEST_STOCK_MIN_REVISION:
            fail("%s needs chip revision %d or later, above the oldest stock revision v0.3." % (path, min_rev))
    if data[2] != FLASH_MODE_DIO or data[3] != FLASH_PARAMS_4MB:
        fail("%s has flash mode 0x%02x and flash parameters 0x%02x, but the stock bootloader needs DIO (0x02), 4 MB (0x2f)."
             % (path, data[2], data[3]))
    if data[23] != 1:
        fail("%s has no appended SHA-256 (header byte 23 is %d)." % (path, data[23]))
    if struct.unpack_from("<I", data, 0x20)[0] != APP_DESC_MAGIC:
        fail("no app description in %s." % path)
    if segments < 1 or segments > MAX_SEGMENTS:
        fail("%s has %d segments." % (path, segments))
    # Segment walk: the 24-byte header, then an 8-byte header and the data of each segment.
    offset, checksum = HEADER_LEN, 0xEF
    for _ in range(segments):
        if offset + SEGMENT_HEADER_LEN > len(data):
            fail("%s ends inside a segment header." % path)
        length = struct.unpack_from("<I", data, offset + 4)[0]
        offset += SEGMENT_HEADER_LEN
        if offset + length > len(data):
            fail("%s ends inside a segment." % path)
        for byte in data[offset:offset + length]:
            checksum ^= byte
        offset += length
    # The checksum byte pads the image so that the total length is a multiple of 16. The SHA-256 follows it.
    total = (offset + 1 + 15) // 16 * 16
    if len(data) < total + SHA256_LEN:
        fail("%s is too short for its appended SHA-256." % path)
    if data[total - 1] != checksum:
        fail("%s has a bad segment checksum." % path)
    if hashlib.sha256(data[:total]).digest() != data[total:total + SHA256_LEN]:
        fail("%s has a bad appended SHA-256." % path)
    trailing = len(data) - (total + SHA256_LEN)
    if trailing > 0:
        if trailing % SIGNATURE_BLOCK_LEN == 0:
            fail("%s has a %d-byte signature block after the appended SHA-256, which this checker does not support."
                 % (path, trailing))
        fail("%s has %d bytes after the appended SHA-256." % (path, trailing))
    found = read_text(data, 0x50, PROJECT_FIELD_LEN)
    if found != project:
        fail("%s is for project %s, but %s is expected." % (path, found, project))
    print(size, found, read_text(data, 0x30, VERSION_FIELD_LEN),
          read_text(data, 0x80, DATETIME_FIELD_LEN) + " " + read_text(data, 0x70, DATETIME_FIELD_LEN), sep="\t")


main()
