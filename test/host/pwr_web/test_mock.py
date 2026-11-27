#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host regression test of the power mock in ui/devserver.py.

Contract: products/pwr/API.md and parity-plan.md P8. The mock is the executable form of the UI contract: the raw
countdown control (byte 42) has one presentation for control 2 and 3, control 1 with auto power-off off is frozen,
an upload freezes the countdown, zero duration expires once, a repeated duration write reloads the time left and keeps
the tick phase, POST /cmd is the Touch HTTP fallback with pwr_ok only for a stock handler result of 0, a restart is
down for its delay and then forgets the learned Touch HTTP address, and a GET /get_power contact counts only from the
address that a valid POST /cmd came from.

Defect this test catches: a mock that keeps the old "control 2 cancels" rule, that counts down while auto power-off is
off or an upload runs, that lets a repeated duration write change the control, that reports byte 42 as a remapped or
boolean value, that returns pwr_ok for cmd 1, that treats any /get_power client as the Touch, that ends its restart
delay at once, or that reads the real clock for its owner tick and restart gate instead of its own clock, so no timer
can be driven from a test.

Why no stronger test covers it: this is the only test of ui/devserver.py. The browser UI has no unit seam for the mock
process, and a real device cannot show the mock's fixed fixtures.

Every test starts its own mock with --manual-clock, so a timer passes only when the test posts /__test/advance. The
tests therefore do not cover how often a mock on the real clock ticks, and the timings printed by this runner include
the start of one mock process.

The mock does not model the UART, GPIO6, the radio RSSI, or transport timing. This test checks none of those and its
success is not evidence about them.
"""
import http.client
import json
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


def free_port():
    """Returns a free TCP port on the loopback interface."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


class Mock:
    """A running power mock on a private port, on a clock that only this test moves."""

    def __init__(self, *extra):
        self.port = free_port()
        self.base = "http://127.0.0.1:%d" % self.port
        self.proc = subprocess.Popen(
            [sys.executable, DEV_SERVER, "--product", "pwr", "--port", str(self.port), "--no-ws", "--manual-clock",
             *extra],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        line = self.proc.stdout.readline()  # The mock prints its address once its socket listens.
        if not line:
            raise RuntimeError("mock exited: %s" % self.proc.stderr.read())

    def close(self):
        self.proc.terminate()
        self.proc.wait(timeout=5)
        self.proc.stdout.close()
        self.proc.stderr.close()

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
        return json.loads(body)["power"]

    def advance(self, seconds):
        """Moves the mock clock forward by seconds and runs the owner ticks that come due."""
        status, _, body = self.request("POST", "/__test/advance", json.dumps({"seconds": seconds}).encode(),
                                       {"Content-Type": "application/json"})
        assert status == 200, (status, body)
        return json.loads(body)["now"]

    def command(self, doc):
        """POSTs one /api/command document and returns (status, body)."""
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

    def get_power_from(self, address):
        """Requests GET /get_power with one loopback source address, so the mock sees another Touch client."""
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5, source_address=(address, 0))
        try:
            conn.request("GET", "/get_power")
            res = conn.getresponse()
            body = res.read()
            assert res.status == 200, res.status
            return dict(res.getheaders()), body
        finally:
            conn.close()


def test_http_contact_requires_learned_address(mock):
    """A GET /get_power contact counts only from the address that a valid POST /cmd came from, and it refreshes."""
    assert mock.state()["touch"]["http_last_s"] is None, "no contact exists before a valid /cmd"
    mock.get_power()
    assert mock.state()["touch"]["http_last_s"] is None, "an unlearned client is not the Touch"
    assert mock.cmd(touch_selector(0, 1))[2] == "pwr_ok", "a valid cmd teaches the address"
    assert mock.state()["touch"]["http_last_s"] == 0.0, "the valid /cmd is itself a contact"
    mock.advance(3.0)
    assert mock.state()["touch"]["http_last_s"] == 3.0, "the contact ages with the mock clock"
    mock.get_power_from("127.0.0.2")
    assert mock.state()["touch"]["http_last_s"] == 3.0, "a different client does not refresh the contact"
    mock.get_power()
    assert mock.state()["touch"]["http_last_s"] == 0.0, "the learned address refreshes the contact"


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
    for control in (2, 3):
        assert mock.cmd(touch_selector(2, control))[2] == "pwr_ok"
        power = mock.state()
        assert power["countdown_ctl"] == control, power
        assert power["countdown"] == "paused", power
        assert not power["countdown_ticking"], power
        headers, frame = mock.get_power()
        assert len(frame) == 67, len(frame)
        assert headers.get("Content-Type") == "application/octet-stream"
        assert headers.get("Content-Length") == "67"
        assert "Cache-Control" not in headers
        assert frame[3 + 42] == control, "byte 42 is the raw control"
        left = power["countdown_left_s"]
        mock.advance(1.0)  # One owner tick of the mock clock.
        assert mock.state()["countdown_left_s"] == left, "a paused countdown keeps its time left"


def test_gate_disabled_freezes(mock):
    """Control 1 with auto power-off off is reported as running but does not tick."""
    mock.command({"cmd": "auto_off_set", "on": False})
    mock.cmd(touch_duration(300))
    assert mock.cmd(touch_selector(2, 1))[2] == "pwr_ok"
    power = mock.state()
    assert power["countdown"] == "running" and power["countdown_ctl"] == 1
    assert not power["countdown_ticking"]
    left = power["countdown_left_s"]
    mock.advance(1.0)  # One owner tick of the mock clock.
    power = mock.state()
    assert power["countdown_left_s"] == left, "a frozen countdown keeps its time left"
    assert power["countdown_ctl"] == 1


def test_zero_duration_expires_once(mock):
    """A zero duration with control 1 ends once: relay off, control 0, auto power-off cleared."""
    mock.command({"cmd": "relay_set", "on": True})
    mock.command({"cmd": "auto_off_set", "on": True})
    mock.cmd(touch_duration(0))
    assert mock.state()["countdown_left_s"] == 0
    assert mock.cmd(touch_selector(2, 1))[2] == "pwr_ok"
    power = mock.state()
    assert power["relay"] is True and power["countdown_ticking"], power
    mock.advance(1.0)  # One owner tick of the mock clock.
    power = mock.state()
    assert power["relay"] is False and power["countdown_ctl"] == 0, power
    assert power["auto_off"] is False and power["countdown_left_s"] == 0
    assert not power["countdown_ticking"]
    # The expiry is one transition: with control 0 the next ticks must not turn the relay off again.
    mock.command({"cmd": "relay_set", "on": True})
    mock.command({"cmd": "auto_off_set", "on": True})
    mock.advance(1.0)
    power = mock.state()
    assert power["relay"] is True and power["auto_off"] is True, power
    assert power["countdown_ctl"] == 0, power


def test_repeated_duration_write_reloads(mock):
    """A repeated duration write reloads the stored time left and keeps control 1 and the tick phase."""
    mock.command({"cmd": "auto_off_set", "on": True})
    mock.cmd(touch_duration(100))
    mock.cmd(touch_selector(2, 1))
    mock.advance(2.5)  # Two whole ticks and a half second that is not a tick boundary.
    assert mock.state()["countdown_left_s"] == 98
    mock.cmd(touch_duration(100))
    power = mock.state()
    assert power["countdown_left_s"] == 100, "an unchanged duration still reloads the time left"
    assert power["countdown_ctl"] == 1 and power["countdown_ticking"]
    mock.advance(0.5)  # The next decrement is still due one second after the last tick.
    assert mock.state()["countdown_left_s"] == 99, "the write keeps the tick phase"


def test_restart_clears_learned_http_address(mock):
    """The learned Touch HTTP address is boot-local: a restart is down for its delay, then forgets the address."""
    assert mock.cmd(touch_selector(0, 1))[2] == "pwr_ok"
    assert mock.state()["touch"]["http_last_s"] is not None
    status, _ = mock.command({"cmd": "restart"})
    assert status == 200, status
    status, _, _ = mock.request("GET", "/api/state")
    assert status == 503, "the device answers 503 until the clock passes the restart delay"
    mock.advance(5.0)  # The restart delay of the mock is five seconds.
    power = mock.state()
    assert power["touch"]["http_last_s"] is None, "the restart forgets the learned address"
    mock.get_power()
    assert mock.state()["touch"]["http_last_s"] is None, "GET /get_power alone must not restore presence"


def test_ota_freezes(mock):
    """An upload freezes the running countdown without remapping byte 42 or expiring the time."""
    power = mock.state()
    assert power["countdown_ctl"] == 1 and power["auto_off"] is True
    assert power["countdown_left_s"] == 600
    assert not power["countdown_ticking"]
    mock.advance(1.0)  # One owner tick of the mock clock.
    power = mock.state()
    assert power["countdown_left_s"] == 600, "OTA time must not expire the countdown"
    assert mock.get_power()[1][3 + 42] == 1


def test_touch_http_scenario_keeps_reachable(mock):
    """The touch-http fixture keeps its lost Touch reachable through the periodic HTTP polls."""
    power = mock.state()["touch"]
    assert power["state"] == "lost" and power["channel_conflict"], power
    assert power["http_last_s"] is not None, "the fixture Touch contacts the device over HTTP"
    assert power["reachable"], "the fixture contact keeps the Touch reachable"
    mock.advance(200.0)  # Longer than the 180 s that one contact keeps the Touch reachable.
    power = mock.state()["touch"]
    assert power["reachable"], "the periodic poll keeps the Touch reachable"
    assert power["http_last_s"] < 180.0, power


# Every test with the mock arguments it needs. Each test gets its own mock process, so no test inherits the state of
# another and the runner order cannot change a result.
TESTS = (
    (test_http_contact_requires_learned_address, ()),
    (test_fallback_bodies, ()),
    (test_status_frame_and_shared_pause, ()),
    (test_gate_disabled_freezes, ()),
    (test_zero_duration_expires_once, ()),
    (test_repeated_duration_write_reloads, ()),
    (test_restart_clears_learned_http_address, ()),
    (test_ota_freezes, ("--pwr-scenario", "ota")),
    (test_touch_http_scenario_keeps_reachable, ("--pwr-scenario", "touch-http")),
)


def main(names):
    """Runs the named tests in the given order, or all of them in file order, each on its own mock. Returns the exit code."""
    by_name = {test.__name__: (test, extra) for test, extra in TESTS}
    unknown = [name for name in names if name not in by_name]
    if unknown:
        print("unknown test: %s" % ", ".join(unknown))
        return 2
    chosen = [by_name[name] for name in names] if names else list(TESTS)
    failures = 0
    for test, extra in chosen:
        start = time.perf_counter()
        try:
            with Mock(*extra) as mock:
                test(mock)
            print("ok   %s (%.1f ms)" % (test.__name__, (time.perf_counter() - start) * 1000))
        except Exception as err:  # noqa: BLE001 - report every assertion as a test failure.
            failures += 1
            print("FAIL %s (%.1f ms): %s" % (test.__name__, (time.perf_counter() - start) * 1000, err))
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
