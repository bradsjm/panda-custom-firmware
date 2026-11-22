#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Validates an ESP32-C3 application image for Panda Breath before any network call.

Purpose: checks the header, the app description, the chip ID, the revision range, the flash settings, the project
name, the size, the segment bounds and checksum, and the appended SHA-256. It reads one file and writes nothing.
Owner: products/breath/tools/.
Contract: contract.md section 9.1. The C3 checker must not copy the PWR checker's fixed device revision. It accepts
a range that includes a real ESP32-C3 revision and reports the actual device revision as an open hardware gate.
Usage: image_check.py <image> <project> <max bytes>
On success it prints one tab-separated line: size, project, version, and "date time", as /api/info reports them.
On failure it prints one line that starts with ERROR and exits with status 1.
"""
import hashlib
import os
import struct
import sys

# ESP32-C3 chip ID in the image header (esp_chip_id_t ESP_CHIP_ID_ESP32C3).
CHIP_ID_ESP32C3 = 5
# Header bytes 2 and 3: flash mode DIO, then flash size 4 MB (nibble 2) with the 80 MHz speed nibble (0xF).
FLASH_MODE_DIO = 0x02
FLASH_PARAMS_4MB_80M = 0x2F
# App description magic at file offset 0x20, after the 24-byte header and the first 8-byte segment header.
APP_DESC_MAGIC = 0xABCD5432
# Fixed sizes from the ESP-IDF image format: header, segment header, and appended SHA-256.
HEADER_LEN = 24
SEGMENT_HEADER_LEN = 8
SHA256_LEN = 32
# The image format allows at most 16 segments.
MAX_SEGMENTS = 16
# Real ESP32-C3 revision numbers as encoded major * 100 + minor: the stock image accepts v0.3 to v1.99.
LOWEST_C3_REVISION = 3
HIGHEST_C3_REVISION = 199
# Size of an appended secure-boot signature block. This checker does not verify signatures.
SIGNATURE_BLOCK_LEN = 4096


def fail(message):
    """Prints one error line and stops with status 1."""
    print("ERROR: " + message)
    sys.exit(1)


def read_text(data, offset, length):
    """Reads one NUL-terminated string field of the app description."""
    return data[offset:offset + length].split(b"\0")[0].decode("ascii", "replace")


def main():
    """Validates the image named on the command line and prints its identity."""
    if len(sys.argv) != 4:
        fail("usage: image_check.py <image> <project> <max bytes>")
    path, project, max_bytes = sys.argv[1], sys.argv[2], int(sys.argv[3])
    size = os.path.getsize(path)
    if size > max_bytes:
        fail("%s is %d bytes, above the %d-byte limit (the app slot size)." % (path, size, max_bytes))
    with open(path, "rb") as f:
        data = f.read()

    if len(data) < 0xB0 or data[0] != 0xE9:
        fail("no ESP32 app image header in %s." % path)
    segments = data[1]
    chip = struct.unpack_from("<H", data, 12)[0]
    min_rev = struct.unpack_from("<H", data, 15)[0]
    max_rev = struct.unpack_from("<H", data, 17)[0]
    if chip != CHIP_ID_ESP32C3:
        fail("%s declares chip ID %d, but Panda Breath is chip ID %d (ESP32-C3)."
             % (path, chip, CHIP_ID_ESP32C3))
    # The installed chip revision is not known, so only the range itself is checked. It must not be inverted and it
    # must overlap the real ESP32-C3 revisions.
    if min_rev > max_rev:
        fail("%s declares minimum chip revision %d above maximum revision %d." % (path, min_rev, max_rev))
    if min_rev > HIGHEST_C3_REVISION:
        fail("%s needs chip revision %d, above the highest ESP32-C3 revision v1.99." % (path, min_rev))
    if max_rev < LOWEST_C3_REVISION:
        fail("%s supports chip revision %d at most, below the lowest ESP32-C3 revision v0.3."
             % (path, max_rev))
    if data[2] != FLASH_MODE_DIO or data[3] != FLASH_PARAMS_4MB_80M:
        fail("%s has flash mode 0x%02x and flash parameters 0x%02x, but the C3 image needs DIO (0x02), "
             "4 MB, 80 MHz (0x2f)." % (path, data[2], data[3]))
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

    found = read_text(data, 0x50, 32)
    if found != project:
        fail("%s is for project %s, but %s is expected." % (path, found, project))
    print(size, found, read_text(data, 0x30, 32),
          read_text(data, 0x80, 16) + " " + read_text(data, 0x70, 16), sep="\t")


main()
