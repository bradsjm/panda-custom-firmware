#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks an ESP32-C2 app image against the Panda PWR stock bootloader before any network call.

Usage: image_check.py <image> <project> <max bytes>
It checks the image header, the app description, the project name, the size, the segment checksum, and the appended
SHA-256. On success it prints one tab-separated line: size, project, version, and "date time" as /api/info reports it.
On failure it prints one line that starts with ERROR and exits with status 1. It reads one file and writes nothing.
"""
import hashlib
import os
import struct
import sys

# ESP32-C2 chip ID in the image header (esp_chip_id_t ESP_CHIP_ID_ESP32C2).
CHIP_ID = 12
# Chip revision of the stock unit, v1.2, as the encoded major * 100 + minor value. The image must accept it.
DEVICE_REV = 102
# Header bytes 2 and 3: flash mode DIO, then flash size 4 MB (nibble 2) with the 60 MHz speed nibble (0xF).
FLASH_MODE_DIO = 0x02
FLASH_PARAMS_4MB_60M = 0x2F
# App description magic at file offset 0x20, after the 24-byte header and the first 8-byte segment header.
APP_DESC_MAGIC = 0xABCD5432


def fail(message):
    """Prints one error line and stops with status 1."""
    print("ERROR: " + message)
    sys.exit(1)


def main():
    """Validates the image named on the command line and prints its identity."""
    if len(sys.argv) != 4:
        fail("usage: image_check.py <image> <project> <max bytes>")
    path, project, max_bytes = sys.argv[1], sys.argv[2], int(sys.argv[3])
    size = os.path.getsize(path)
    if size > max_bytes:
        fail("%s is %d bytes, above the %d-byte limit (the app slot size)." % (path, size, max_bytes))
    with open(path, "rb") as f:
        d = f.read(max_bytes + 1)
    if len(d) < 0xB0 or d[0] != 0xE9:
        fail("no ESP32 app image header in %s." % path)
    segments = d[1]
    chip = struct.unpack_from("<H", d, 12)[0]
    min_rev = struct.unpack_from("<H", d, 15)[0]
    max_rev = struct.unpack_from("<H", d, 17)[0]
    if chip != CHIP_ID:
        fail("%s declares chip ID %d, but Panda PWR is chip ID %d (ESP32-C2)." % (path, chip, CHIP_ID))
    if min_rev > DEVICE_REV:
        fail("%s needs chip revision %d or later, above the stock unit revision %d (v1.2)." % (path, min_rev, DEVICE_REV))
    if max_rev < DEVICE_REV:
        fail("%s supports chip revision %d at most, below the stock unit revision %d (v1.2)." % (path, max_rev, DEVICE_REV))
    if d[2] != FLASH_MODE_DIO or d[3] != FLASH_PARAMS_4MB_60M:
        fail("%s has flash mode 0x%02x and flash parameters 0x%02x, but the stock bootloader needs DIO (0x02), 4 MB, 60 MHz (0x2f)."
             % (path, d[2], d[3]))
    if d[23] != 1:
        fail("%s has no appended SHA-256 (header byte 23 is %d)." % (path, d[23]))
    if struct.unpack_from("<I", d, 0x20)[0] != APP_DESC_MAGIC:
        fail("no app description in %s." % path)
    if segments < 1 or segments > 16:
        fail("%s has %d segments." % (path, segments))
    # Segment walk: header of 24 bytes, then an 8-byte header and the data of each segment.
    offset, checksum = 24, 0xEF
    for _ in range(segments):
        if offset + 8 > len(d):
            fail("%s ends inside a segment header." % path)
        length = struct.unpack_from("<I", d, offset + 4)[0]
        offset += 8
        if offset + length > len(d):
            fail("%s ends inside a segment." % path)
        for b in d[offset:offset + length]:
            checksum ^= b
        offset += length
    # The checksum byte pads the image so that its total length is a multiple of 16. The SHA-256 follows it.
    total = (offset + 1 + 15) // 16 * 16
    if len(d) < total + 32:
        fail("%s is too short for its appended SHA-256." % path)
    if d[total - 1] != checksum:
        fail("%s has a bad segment checksum." % path)
    if hashlib.sha256(d[:total]).digest() != d[total:total + 32]:
        fail("%s has a bad appended SHA-256." % path)

    def text(off, n):
        """Reads one NUL-terminated string field of the app description."""
        return d[off:off + n].split(b"\0")[0].decode("ascii", "replace")

    found = text(0x50, 32)
    if found != project:
        fail("%s is for project %s, but %s is expected." % (path, found, project))
    print(size, found, text(0x30, 32), text(0x80, 16) + " " + text(0x70, 16), sep="\t")


main()
