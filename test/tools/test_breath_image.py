#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Contract this file protects: contract.md section 9.1 and the section 9.6 cases for wrong project, chip, flash
# parameters, revision range, checksum, hash, slot boundary, segment count, malformed trailing data, and signature layout.
# Defect that makes it fail: an image checker that accepts a non-C3 image, a fixed device revision, a wrong project,
# a bad or missing checksum/hash, a slot overflow, trailing bytes, or a signature block. Such an image would be
# written to the only inactive slot of a stock device.
# Why no stronger existing test covers it: test/tools/run.sh builds synthetic ESP32-C2 images for the PWR checker,
# which fixes the device revision at v1.2 and checks chip ID 12. No host or shell test builds a C3 image, exercises
# the ESP32-C3 revision range, or checks trailing data and signature blocks. No device write is authorized here.
"""Synthetic ESP32-C3 image tests for tools/image_check.py, run against the Breath product.

Run: python3 test/tools/test_breath_image.py
Exit status 0 means every case passed. The tests assert exit codes, the tab-separated identity fields, and the absence
of an identity record on a refusal. Error wording is not asserted.
The checker runs in this process, one image per case, because a fresh interpreter per case costs more than the
200 ms per-test budget. The command-line entry is still run as a child process by test/tools/test_breath.sh, which
installs and restores through the scripts that call the checker.
"""
import contextlib
import hashlib
import io
import os
import runpy
import struct
import sys
import tempfile
import unittest
from pathlib import Path

# Repository root, two levels above this test file.
ROOT = Path(__file__).resolve().parents[2]
# The checker under test, now the shared script. The Breath product directory supplies the chip,
# the app slot limit, and the expected project, so the matrix covers the shared C3 revision-range policy.
CHECK = ROOT / "tools" / "image_check.py"
# App slot limit of the stock Breath partition table (0x1E0000).
SLOT_LIMIT = 1966080
# App description magic at file offset 0x20.
APP_DESC_MAGIC = 0xABCD5432
# Valid C3 header values.
CHIP_C3 = 5
MODE_DIO = 0x02
PARAMS_4MB_80M = 0x2F


def build_image(path, project="panda_breath_open", chip=CHIP_C3, min_rev=3, max_rev=199, size=4096,
                corrupt="none", mode=MODE_DIO, params=PARAMS_4MB_80M, segments=1):
    """Writes one synthetic image. `corrupt` selects one defect; the default image is valid.

    Every segment above the first carries 16 bytes, so an image that declares 17 segments is still valid in every
    other rule and the segment limit is the only check that can refuse it.
    """
    total = (size - 32) // 16 * 16
    data_len = total - 33
    data = bytearray(data_len)
    if corrupt != "nodesc":
        struct.pack_into("<I", data, 0, APP_DESC_MAGIC)
    for offset, value in ((0x10, "0.1.0"), (0x30, project), (0x50, "10:00:00"), (0x60, "Nov 21 2026"),
                          (0x70, "v5.5.5")):
        data[offset:offset + len(value)] = value.encode("ascii")
    header = bytearray(24)
    header[0] = 0xE9
    header[1] = segments
    header[2] = mode
    header[3] = params
    struct.pack_into("<H", header, 12, chip)
    header[14] = min(min_rev, 255)
    struct.pack_into("<H", header, 15, min_rev)
    struct.pack_into("<H", header, 17, max_rev)
    header[23] = 0 if corrupt == "nohash" else 1
    payloads = [bytes(data)] + [bytes(16)] * max(0, segments - 1)
    body = bytes(header)
    checksum = 0xEF
    for payload in payloads:
        for byte in payload:
            checksum ^= byte
        body += struct.pack("<II", 0x3C000020, len(payload)) + payload
    if corrupt == "badchecksum":
        checksum ^= 0xFF
    # The checksum byte pads the image to a 16-byte boundary, and the appended SHA-256 follows it.
    total = (len(body) + 1 + 15) // 16 * 16
    body += bytes(total - 1 - len(body)) + bytes([checksum])
    if corrupt == "truncated":
        Path(path).write_bytes(body[:max(0, total // 2)])
        return
    digest = hashlib.sha256(body).digest()
    if corrupt == "badsha":
        digest = bytes([digest[0] ^ 1]) + digest[1:]
    image = body + digest
    if corrupt == "trailing":
        image += b"X" * 16
    elif corrupt == "signature":
        image += b"S" * 4096
    Path(path).write_bytes(image)


def run_check(path=None, project=None):
    """Runs the checker for one image in this process and returns (exit status, stdout lines)."""
    # Command line of the checker, and the standard output it writes.
    argv = [str(CHECK)] + ([str(path), "breath"] + ([project] if project is not None else [])
                            if path is not None else [])
    output = io.StringIO()
    # Exit status of the checker; 0 when it returns instead of stopping.
    status = 0
    saved_argv = sys.argv
    sys.argv = argv
    try:
        with contextlib.redirect_stdout(output):
            runpy.run_path(str(CHECK), run_name="__main__")
    except SystemExit as stop:
        status = stop.code if isinstance(stop.code, int) else 1
    finally:
        sys.argv = saved_argv
    return status, output.getvalue().splitlines()


class BreathImageTest(unittest.TestCase):
    """One temporary folder for the synthetic images."""

    @classmethod
    def setUpClass(cls):
        """Creates the temporary image folder."""
        cls.directory = tempfile.TemporaryDirectory()

    @classmethod
    def tearDownClass(cls):
        """Removes the temporary image folder."""
        cls.directory.cleanup()

    def image(self, name, **kwargs):
        """Builds one image in the temporary folder and returns its path."""
        path = os.path.join(self.directory.name, name + ".bin")
        build_image(path, **kwargs)
        return path

    def assert_identity(self, path, size, project="panda_breath_open", version="0.1.0",
                        build="Nov 21 2026 10:00:00"):
        """Asserts a successful identity line with the expected fields."""
        code, lines = run_check(path)
        self.assertEqual(code, 0, lines)
        self.assertEqual(len(lines), 1, lines)
        fields = lines[0].split("\t")
        self.assertEqual(fields, [str(size), project, version, build])

    def assert_no_identity(self, lines):
        """Asserts stdout holds no identity record, which is the only success output."""
        # Identity record: a byte count and three description fields, separated by tabs.
        self.assertEqual([line for line in lines if len(line.split("\t")) == 4], [], lines)

    def assert_rejected(self, path):
        """Asserts a refused image: status 1 and no identity record on stdout."""
        code, lines = run_check(path)
        self.assertEqual(code, 1, lines)
        self.assert_no_identity(lines)

    def test_valid_image(self):
        """A valid C3 image prints its exact identity fields."""
        self.assert_identity(self.image("valid"), 4096)

    def test_slot_boundary(self):
        """An image of exactly the app slot size passes; one 16 bytes above it is refused."""
        for name, size, over in (("exact", SLOT_LIMIT, False), ("over", SLOT_LIMIT + 16, True)):
            with self.subTest(size=size):
                path = self.image(name, size=size)
                if over:
                    self.assert_rejected(path)
                else:
                    self.assert_identity(path, size)

    def test_wrong_project(self):
        """An image of another project is refused."""
        self.assert_rejected(self.image("project", project="other_fw"))

    def test_c2_chip(self):
        """An ESP32-C2 image is refused."""
        self.assert_rejected(self.image("c2", chip=12))

    def test_chip_zero(self):
        """A header without a real chip ID is refused."""
        self.assert_rejected(self.image("chip0", chip=0))

    def test_flash_mode(self):
        """A flash mode other than DIO is refused."""
        self.assert_rejected(self.image("mode", mode=0x03))

    def test_flash_parameters(self):
        """Flash parameters for 2 MB are refused."""
        self.assert_rejected(self.image("params", params=0x1F))

    def test_inverted_revision_range(self):
        """A minimum revision above the maximum is refused."""
        self.assert_rejected(self.image("inverted", min_rev=199, max_rev=3))

    def test_revision_above_c3(self):
        """A minimum revision above the highest C3 revision is refused."""
        self.assert_rejected(self.image("aboverev", min_rev=200, max_rev=300))

    def test_revision_below_c3(self):
        """A maximum revision below the lowest C3 revision is refused."""
        self.assert_rejected(self.image("belowrev", min_rev=0, max_rev=0))

    def test_high_minimum_revision_accepted(self):
        """No fixed device revision is assumed, so a v1.11 to v1.99 image passes."""
        self.assert_identity(self.image("highmin", min_rev=111, max_rev=199), 4096)

    def test_missing_appended_hash(self):
        """An image without the appended SHA-256 is refused."""
        self.assert_rejected(self.image("nohash", corrupt="nohash"))

    def test_missing_app_description(self):
        """An image without the app description magic is refused."""
        self.assert_rejected(self.image("nodesc", corrupt="nodesc"))

    def test_bad_segment_checksum(self):
        """An image with a bad segment checksum is refused."""
        self.assert_rejected(self.image("checksum", corrupt="badchecksum"))

    def test_bad_appended_hash(self):
        """An image with a bad appended SHA-256 is refused."""
        self.assert_rejected(self.image("badsha", corrupt="badsha"))

    def test_trailing_data(self):
        """Bytes after the appended SHA-256 are refused: 16 extra bytes, and a 4096-byte signature block."""
        for corrupt, added in (("trailing", 16), ("signature", 4096)):
            with self.subTest(added=added):
                self.assert_rejected(self.image("after-%d" % added, corrupt=corrupt))

    def test_truncated_image(self):
        """An image that ends inside a segment is refused."""
        self.assert_rejected(self.image("truncated", corrupt="truncated"))

    def test_no_image_header(self):
        """A file that is not an app image is refused."""
        path = os.path.join(self.directory.name, "text.bin")
        Path(path).write_text("not an app image\n", encoding="ascii")
        self.assert_rejected(path)

    def test_zero_segments(self):
        """An image whose header declares no segment is refused, as a general rejection."""
        self.assert_rejected(self.image("zeroseg", segments=0))

    def test_too_many_segments(self):
        """An otherwise-valid image that declares 17 segments is refused by the 16-segment limit."""
        self.assert_rejected(self.image("manyseg", segments=17))

    def test_usage(self):
        """A wrong argument count is a usage error, not an image verdict."""
        code, lines = run_check()
        self.assertEqual(code, 1, lines)
        self.assert_no_identity(lines)


if __name__ == "__main__":
    unittest.main(verbosity=2)
