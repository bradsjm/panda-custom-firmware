#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host regression test of the power mock in ui/devserver.py.

Contract: products/pwr/API.md and parity-plan.md P8. The mock is the executable form of the UI contract: the raw
countdown control (byte 42) has one presentation for control 2 and 3, control 1 with auto power-off off is frozen,
an upload freezes the countdown, zero duration expires once, a repeated duration write reloads the time left and keeps
the tick phase, POST /cmd is the Touch HTTP fallback with pwr_ok only for a stock handler result of 0, and a
GET /get_power contact counts only from the address that a valid POST /cmd came from.

Defect this test catches: a mock that keeps the old "control 2 cancels" rule, that counts down while auto power-off is
off or an upload runs, that lets a repeated duration write change the control, that reports byte 42 as a remapped or
boolean value, that returns pwr_ok for cmd 1, or that treats any /get_power client as the Touch.

Why no stronger test covers it: this is the only test of ui/devserver.py. The browser UI has no unit seam for the mock
process, and a real device cannot show the mock's fixed fixtures.

The mock does not model the UART, GPIO6, the radio RSSI, or transport timing. This test checks none of those and its
success is not evidence about them.
"""
import os
import socket
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
DEV_SERVER = ROOT + "/ui/devserver.py"


def crc16(data):
    """Returns the CRC-16/MODBUS of data, as the Touch AA frame uses it."""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def aa_frame(cmd, payload):
    """Builds one AA frame: head, cmd, length, payload, CRC low byte first, tail 5A A5."""
    crc = crc16(bytes([cmd, len(payload)]) + payload)
    return bytes([0xAA, cmd, len(payload)]) + payload + bytes([crc & 0xFF, crc >> 8, 0x5A, 0xA5])


def touch_selector(selector, value):
    """Builds a cmd 2 selector frame."""
    return aa_frame(2, bytes([selector, value]))


def touch_duration(seconds):
    """Builds a cmd 4 full-u32 duration frame."""
    return aa_frame(4, struct.pack("<I", seconds))


def wait_past_tick():
    """Waits past one one-second owner tick of the mock.

    The mock runs in another process on its own monotonic clock and offers no event or test clock. The countdown branch
    is the only observable, and a "frozen" assertion needs real time to pass. The wait is bounded by the mock's one
    second plus a margin, not an open retry.
    """
    time.sleep(1.2)


def free_port():
    """Returns a free TCP port on the loopback interface."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


class Mock:
    """A running power mock on a private port."""

    def __init__(self, *extra):
        self.port = free_port()
        self.base = "http://127.0.0.1:%d" % self.port
        self.proc = subprocess.Popen(
            [sys.executable, DEV_SERVER, "--product", "pwr", "--port", str(self.port), "--no-ws", *extra],
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        deadline = time.time() + 10
        while time.time() < deadline:
            try:
                self.state()
                return
            except (urllib.error.URLError, ConnectionError):
                if self.proc.poll() is not None:
                    raise RuntimeError("mock exited: %s" % self.proc.stderr.read().decode())
                time.sleep(0.02)
        raise RuntimeError("mock did not start")

    def close(self):
        self.proc.terminate()
        self.proc.wait(timeout=5)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def request(self, method, path, body=None, headers=None):
        """Sends one request and returns (status, headers, body bytes)."""
        req = urllib.request.Request(self.base + path, data=body, method=method, headers=headers or {})
        try:
            with urllib.request.urlopen(req, timeout=5) as res:
                return res.status, dict(res.headers), res.read()
        except urllib.error.HTTPError as err:
            return err.code, dict(err.headers), err.read()

    def state(self):
        """Returns the power member of /api/state."""
        status, _, body = self.request("GET", "/api/state")
        assert status == 200, status
        import json
        return json.loads(body)["power"]

    def command(self, doc):
        """POSTs one /api/command document and returns (status, body)."""
        import json
        status, _, body = self.request("POST", "/api/command", json.dumps(doc).encode(),
                                      {"Content-Type": "application/json"})
        return status, json.loads(body)

    def cmd(self, frame):
        """POSTs one Touch AA frame to /cmd and returns (status, headers, body text)."""
        status, headers, body = self.request("POST", "/cmd", frame, {"Content-Type": "application/octet-stream"})
        return status, headers, body.decode()

    def get_power(self):
        """Returns the 67-byte GET /get_power frame and its headers."""
        status, headers, body = self.request("GET", "/get_power")
        assert status == 200, status
        return headers, body


def test_http_contact_requires_learned_address(mock):
    """A GET /get_power contact counts only from the address that a valid POST /cmd came from."""
    assert mock.state()["touch"]["http_last_s"] is None, "no contact exists before a valid /cmd"
    mock.get_power()
    assert mock.state()["touch"]["http_last_s"] is None, "an unlearned client is not the Touch"
    assert mock.cmd(touch_selector(0, 1))[2] == "pwr_ok", "a valid cmd teaches the address"
    assert mock.state()["touch"]["http_last_s"] is not None, "the valid /cmd is itself a contact"
    mock.get_power()
    assert mock.state()["touch"]["http_last_s"] is not None, "the learned address stays a contact"


def test_restart_clears_learned_http_address(mock):
    """The learned Touch HTTP address is boot-local: a restart forgets it until a new valid POST /cmd."""
    assert mock.cmd(touch_selector(0, 1))[2] == "pwr_ok"
    assert mock.state()["touch"]["http_last_s"] is not None
    status, _ = mock.command({"cmd": "restart"})
    assert status == 200, status
    power = None
    deadline = time.time() + 6
    while time.time() < deadline:
        try:
            power = mock.state()
            break
        except Exception:  # noqa: BLE001 - the restart answers 503 until the fake device boots.
            time.sleep(0.05)
    assert power is not None, "the mock did not finish its restart"
    assert power["touch"]["http_last_s"] is None, "the restart forgets the learned address"
    mock.get_power()
    assert mock.state()["touch"]["http_last_s"] is None, "GET /get_power alone must not restore presence"


def test_touch_http_scenario_starts(mock):
    """The touch-http fixture starts and its fake Touch is the learned HTTP contact."""
    power = mock.state()["touch"]
    assert power["state"] == "lost" and power["channel_conflict"], power
    assert power["http_last_s"] is not None, "the fixture Touch contacts the device over HTTP"
    assert power["reachable"], "the fixture contact keeps the Touch reachable"


def test_fallback_bodies(mock):
    """POST /cmd is the stock fallback: pwr_ok only for a handler result of 0, pwr_failed otherwise, 405 for GET.

    The "pwr_ok", "pwr_failed", and 405 texts are the stock wire bodies of P9, so here the exact text is the contract,
    not a human-readable message. The 405 body is asserted as one string because the firmware sends these bytes.
    """
    status, headers, body = mock.cmd(touch_selector(0, 1))
    assert (status, body) == (200, "pwr_ok"), (status, body)
    assert headers.get("Content-Type") == "text/html"
    assert "Cache-Control" not in headers

    status, _, body = mock.cmd(aa_frame(1, b""))
    assert (status, body) == (200, "pwr_failed"), "cmd 1 has no HTTP node"

    status, _, body = mock.cmd(b"\x00\x01\x02")
    assert (status, body) == (200, "pwr_failed"), "a malformed frame fails"

    status, _, body = mock.request("GET", "/cmd")
    assert status == 405 and body == b"Specified method is invalid for this resource", (status, body)

    status, _, body = mock.request("POST", "/get_power", b"")
    assert status == 405 and body == b"Specified method is invalid for this resource", (status, body)


def test_status_frame_and_shared_pause(mock):
    """Control 2 and 3 are both paused, and byte 42 echoes the raw stored control."""
    mock.command({"cmd": "auto_off_set", "on": True})
    assert mock.cmd(touch_selector(2, 2))[2] == "pwr_ok"
    power = mock.state()
    assert power["countdown_ctl"] == 2 and power["countdown"] == "paused", power
    assert not power["countdown_ticking"]
    headers, frame = mock.get_power()
    assert len(frame) == 67, len(frame)
    assert headers.get("Content-Type") == "application/octet-stream"
    assert headers.get("Content-Length") == "67"
    assert "Cache-Control" not in headers
    assert frame[3 + 42] == 2, "byte 42 is the raw control"

    assert mock.cmd(touch_selector(2, 3))[2] == "pwr_ok"
    assert mock.state()["countdown_ctl"] == 3
    assert mock.get_power()[1][3 + 42] == 3


def test_gate_disabled_freezes(mock):
    """Control 1 with auto power-off off is reported as running but does not tick."""
    mock.command({"cmd": "auto_off_set", "on": False})
    mock.cmd(touch_duration(300))
    assert mock.cmd(touch_selector(2, 1))[2] == "pwr_ok"
    power = mock.state()
    assert power["countdown"] == "running" and power["countdown_ctl"] == 1
    assert not power["countdown_ticking"]
    left = power["countdown_left_s"]
    wait_past_tick()  # The mock owns a real monotonic clock in another process and exposes no event or test clock.
    power = mock.state()
    assert power["countdown_left_s"] == left, "a frozen countdown keeps its time left"
    assert power["countdown_ctl"] == 1


def test_zero_duration_expires_once(mock):
    """A zero duration with control 1 ends once: relay off, control 0, auto power-off cleared."""
    mock.command({"cmd": "auto_off_set", "on": True})
    mock.cmd(touch_duration(0))
    assert mock.state()["countdown_left_s"] == 0
    assert mock.cmd(touch_selector(2, 1))[2] == "pwr_ok"
    assert mock.state()["countdown_ticking"]
    wait_past_tick()  # No event or injected clock exists across the process boundary; the wait is one tick.
    power = mock.state()
    assert power["relay"] is False and power["countdown_ctl"] == 0, power
    assert power["auto_off"] is False and power["countdown_left_s"] == 0
    assert not power["countdown_ticking"]


def test_repeated_duration_write_reloads(mock):
    """A repeated duration write reloads the stored time left and keeps control 1 and the tick phase."""
    mock.command({"cmd": "auto_off_set", "on": True})
    mock.cmd(touch_duration(100))
    mock.cmd(touch_selector(2, 1))
    wait_past_tick()  # The mock in another process owns the only clock; one tick must elapse.
    assert mock.state()["countdown_left_s"] == 99
    mock.cmd(touch_duration(100))
    power = mock.state()
    assert power["countdown_left_s"] == 100, "an unchanged duration still reloads the time left"
    assert power["countdown_ctl"] == 1 and power["countdown_ticking"]


def test_ota_freezes(mock):
    """An upload freezes the running countdown without remapping byte 42 or expiring the time."""
    power = mock.state()
    assert power["countdown_ctl"] == 1 and power["auto_off"] is True
    assert power["countdown_left_s"] == 600
    assert not power["countdown_ticking"]
    wait_past_tick()  # No event or injected clock crosses the process boundary; the wait is one tick.
    power = mock.state()
    assert power["countdown_left_s"] == 600, "OTA time must not expire the countdown"
    assert mock.get_power()[1][3 + 42] == 1


def main():
    failures = 0
    with Mock() as mock:
        for test in (test_http_contact_requires_learned_address, test_fallback_bodies,
                     test_status_frame_and_shared_pause, test_gate_disabled_freezes,
                     test_zero_duration_expires_once, test_repeated_duration_write_reloads,
                     test_restart_clears_learned_http_address):
            try:
                test(mock)
                print("ok   %s" % test.__name__)
            except Exception as err:  # noqa: BLE001 - report every assertion as a test failure.
                failures += 1
                print("FAIL %s: %s" % (test.__name__, err))
    with Mock("--pwr-scenario", "ota") as mock:
        try:
            test_ota_freezes(mock)
            print("ok   %s" % test_ota_freezes.__name__)
        except Exception as err:  # noqa: BLE001
            failures += 1
            print("FAIL %s: %s" % (test_ota_freezes.__name__, err))
    with Mock("--pwr-scenario", "touch-http") as mock:
        try:
            test_touch_http_scenario_starts(mock)
            print("ok   %s" % test_touch_http_scenario_starts.__name__)
        except Exception as err:  # noqa: BLE001
            failures += 1
            print("FAIL %s: %s" % (test_touch_http_scenario_starts.__name__, err))
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
