#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the power and heater mocks of ui/devserver.py: the model, the settings rules, the command statuses, and the HTTP route table.

Run from the repository root: python3 -m unittest discover -s ui -p 'test_devserver.py'

Each group states the contract it protects (products/pwr/API.md), the defect that makes it fail, and why no stronger test exists:
the browser UI has no test runner, and the firmware logic has host C tests but cannot run here, so these tests are the only
check of the mock that the UI development and the UI acceptance runs depend on. They test route and status semantics of the mock,
not hardware or radio behavior.

Message text: a test asserts exact wording only where products/pwr/API.md itemizes the text as the wire contract: the family rejection
("<key> is not a setting of this product"), the 400 texts of a command payload, the 409 and 503 command texts, and the OTA settings
refusal. The UI shows the server detail, and the mock must send what the firmware sends. Every other message (range errors, Touch
and Wi-Fi error texts, the mock join hooks) is checked by status, field, or "has an error" only.
"""
import json
import math
import subprocess
import sys
import threading
import unittest
import urllib.error
import urllib.request
from argparse import Namespace
from http.server import ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import devserver as ds  # noqa: E402


class FakeClock:
    """A monotonic clock that a test advances by hand."""

    def __init__(self, t: float = 1000.0):
        """Starts at t seconds."""
        self.t = t

    def __call__(self) -> float:
        """Returns the current fake time."""
        return self.t

    def advance(self, s: float) -> None:
        """Moves the fake time forward."""
        self.t += s


def make(setup=False, scenario="normal", safe=False, pair_after=8.0):
    """Returns a (mock, clock) pair on a fake clock."""
    clock = FakeClock()
    return ds.PowerMock(setup, scenario, safe, clock=clock, pair_after=pair_after), clock


def run(m, doc):
    """Runs a command and returns (status, body); an error status comes back the same way."""
    try:
        return m.command(doc)
    except ds.MockHttpError as e:
        return e.status, {"ok": False, "error": e.message}


class SettingsContract(unittest.TestCase):
    """Contract: defaults, secret omission, atomic validation, family rejection, and change groups of API.md.
    Defect: a patch that half-applies, a root light/source/printer member that slips through, an integer field that accepts a fraction,
    or a change group that mixes the touch preference into power. No other test covers the mock validators."""

    def test_defaults_match_api_md(self):
        """The pwr defaults and the member order of API.md, with secrets replaced by *_set flags."""
        m, _ = make(setup=True)
        d = m.settings(False)
        self.assertEqual(list(d), ["version", "device", "wifi", "ha", "pwr"])
        self.assertEqual(d["pwr"], {"relay_boot": "last", "usb1_follow": False, "auto_off": False, "countdown_s": 60,
                                    "touch": {"link_priority": "wifi"},
                                    "protect": {"limit_w": None, "limit_s": 30, "sustained_w": None, "sustained_min": 20,
                                                "meter_fail_off": True}})
        self.assertEqual(list(d["wifi"]), ["ssid", "password_set", "ap_mode", "ap_ssid", "ap_password_set", "ap_ip"])
        self.assertNotIn("password", d["ha"])
        self.assertIn("password", m.settings(True)["wifi"])
        self.assertFalse(d["device"]["setup_done"])
        for g in ("light", "source", "printer"):
            self.assertNotIn(g, d)

    def test_family_rejection_by_key_presence(self):
        """A root light, source, or printer member is refused even when null or empty, and nothing changes."""
        for key in ds.PWR_FOREIGN_KEYS:
            for val in (None, {}, "", 0, {"x": 1}):
                m, _ = make()
                before = m.settings(True)
                with self.assertRaises(ValueError) as cm:
                    m.apply({key: val, "pwr": {"countdown_s": 99}})
                self.assertEqual(str(cm.exception), f"{key} is not a setting of this product")
                self.assertEqual(m.settings(True), before)

    def test_unknown_root_members_are_ignored(self):
        """Unknown root members other than the family keys are ignored, like the shared codec."""
        m, _ = make()
        self.assertEqual(m.apply({"mystery": 1, "audio": {}}), [])

    def test_old_meter_fail_min_is_ignored(self):
        """A POST with the removed meter failure delay is accepted with any value, and the settings document has no such member."""
        m, _ = make()
        m.apply({"pwr": {"protect": {"meter_fail_min": 999, "meter_fail_off": False}}})
        s = m.settings(False)["pwr"]["protect"]
        self.assertFalse(s["meter_fail_off"])
        self.assertNotIn("meter_fail_min", s)

    def test_ranges(self):
        """Every integer boundary and threshold rule of the pwr table: accepted at the edge, refused one step outside."""
        ok = [{"pwr": {"countdown_s": 1}}, {"pwr": {"countdown_s": 86400}},
              {"pwr": {"protect": {"limit_w": 10}}}, {"pwr": {"protect": {"limit_w": 3000}}},
              {"pwr": {"protect": {"limit_w": 1234.5}}}, {"pwr": {"protect": {"limit_w": None}}}, {"pwr": {"protect": {"sustained_w": 10.25}}},
              {"pwr": {"protect": {"limit_s": 5}}}, {"pwr": {"protect": {"limit_s": 600}}}, {"pwr": {"protect": {"sustained_min": 1}}},
              {"pwr": {"protect": {"sustained_min": 240}}}, {"pwr": {"protect": {"meter_fail_off": True}}},
              {"pwr": {"relay_boot": "off"}}, {"pwr": {"touch": {"link_priority": "touch"}}}, {"pwr": {"countdown_s": 60.0}}]
        bad = [{"pwr": {"countdown_s": 0}}, {"pwr": {"countdown_s": 86401}}, {"pwr": {"countdown_s": 1.5}}, {"pwr": {"countdown_s": "5"}},
               {"pwr": {"countdown_s": True}},
               {"pwr": {"protect": {"limit_w": 9.9}}}, {"pwr": {"protect": {"limit_w": 3000.1}}},
               {"pwr": {"protect": {"limit_w": 0}}}, {"pwr": {"protect": {"limit_w": "100"}}}, {"pwr": {"protect": {"limit_w": True}}},
               {"pwr": {"protect": {"limit_w": float("nan")}}}, {"pwr": {"protect": {"limit_w": float("inf")}}},
               {"pwr": {"protect": {"limit_s": 4}}}, {"pwr": {"protect": {"limit_s": 601}}}, {"pwr": {"protect": {"limit_s": 5.5}}},
               {"pwr": {"protect": {"sustained_min": 0}}}, {"pwr": {"protect": {"sustained_min": 241}}},
               {"pwr": {"protect": {"meter_fail_off": 1}}}, {"pwr": {"usb1_follow": "yes"}}, {"pwr": {"auto_off": None}},
               {"pwr": {"relay_boot": "maybe"}}, {"pwr": {"touch": {"link_priority": "both"}}}, {"pwr": "x"}, {"pwr": None},
               {"pwr": {"touch": []}}, {"pwr": {"protect": 3}}, {"device": {"lang": "fr"}}, {"device": {"hostname": "bad name"}},
               {"device": {"setup_done": "true"}}, {"wifi": {"ap_mode": "sometimes"}}, {"wifi": {"password": "short"}},
               {"ha": {"port": 0}}, {"ha": {"port": 65536}}, {"ha": {"enabled": True, "host": ""}}, [], "x", {"version": 2}]
        for doc in ok:
            m, _ = make()
            m.apply(doc)
        for doc in bad:
            m, _ = make()
            before = m.settings(True)
            with self.assertRaises(ValueError, msg=repr(doc)):
                m.apply(doc)
            self.assertEqual(m.settings(True), before, msg=repr(doc))

    def test_patch_is_atomic_across_groups(self):
        """A bad pwr member after a good wifi member commits neither: settings, join timers, and outputs stay."""
        m, _ = make()
        before = m.settings(True)
        join = dict(m.wifi)
        with self.assertRaises(ValueError):
            m.apply({"wifi": {"ssid": "Other-Net", "password": "longenough"}, "pwr": {"usb1_follow": True, "countdown_s": 0}})
        self.assertEqual(m.settings(True), before)
        self.assertEqual(m.wifi, join)
        self.assertFalse(m.usb1)

    def test_change_groups_keep_power_and_touch_apart(self):
        """power covers every pwr field except the Touch preference, and touch covers only pwr.touch.link_priority."""
        m, _ = make()
        self.assertEqual(m.apply({"pwr": {"touch": {"link_priority": "touch"}}}), ["touch"])
        self.assertEqual(m.apply({"pwr": {"countdown_s": 90}}), ["power"])
        self.assertEqual(m.apply({"pwr": {"countdown_s": 91, "touch": {"link_priority": "wifi"}}}), ["power", "touch"])
        self.assertEqual(m.apply({"pwr": {"countdown_s": 91}}), [])
        self.assertEqual(m.apply({"device": {"lang": "zh"}, "ha": {"discovery": False}}), ["device", "ha"])
        self.assertEqual(m.apply({"pwr": {"protect": {"limit_w": 800}}}), ["power"])

    def test_secrets_keep_on_empty_and_new_network_drops_password(self):
        """An empty or absent secret keeps the stored value; a new SSID without a password clears the old password."""
        m, _ = make()
        m.apply({"wifi": {"password": ""}, "ha": {"password": ""}})
        self.assertEqual(m.settings(True)["wifi"]["password"], "secret123")
        self.assertEqual(m.settings(True)["ha"]["password"], "mqttpass")
        m.apply({"wifi": {"ssid": "Another"}})
        self.assertEqual(m.settings(True)["wifi"]["password"], "")
        self.assertFalse(m.settings(False)["wifi"]["password_set"])

    def test_ota_refuses_output_settings_only(self):
        """During an OTA a patch that changes usb1_follow, auto_off, or relay_boot answers 409; protection limits pass."""
        m, _ = make(scenario="ota")
        for patch in ({"usb1_follow": True}, {"auto_off": True}, {"relay_boot": "off"}):
            with self.assertRaises(ds.MockHttpError) as cm:
                m.apply({"pwr": patch})
            self.assertEqual((cm.exception.status, cm.exception.message), (409, "ota: output settings cannot change during an update"))
        self.assertEqual(m.apply({"pwr": {"protect": {"limit_w": 900}}}), ["power"])
        self.assertEqual(m.apply({"pwr": {"usb1_follow": False}}), [])


class LightMockUnchanged(unittest.TestCase):
    """Contract: the light mock keeps its behavior and refuses pwr like the light firmware (docs/API.md family rejection).
    Defect: a power branch that leaks into the light model, or a light mock that accepts pwr. The light browser flows are not automated."""

    def test_light_refuses_pwr_and_keeps_valid_patches(self):
        """A pwr member answers a 400 with the key and changes nothing; an ordinary light patch still applies."""
        ds.PRODUCT = ds.PRODUCTS["status"]
        m = ds.Mock(False, None)
        before = json.dumps(m.cfg, sort_keys=True)
        for doc in ({"pwr": {}}, {"pwr": None}, {"light": {"brightness": 10}, "pwr": {"countdown_s": 5}}):
            with self.assertRaises(ValueError) as cm:
                m.apply(doc)
            self.assertIn("pwr", str(cm.exception))
            self.assertEqual(json.dumps(m.cfg, sort_keys=True), before)
        self.assertEqual(m.apply({"light": {"brightness": 10}}), ["light"])


class LightRangeMock(unittest.TestCase):
    """A jetpack light mock: the light ranges of docs/API.md checked where Mock.apply checks them."""

    def setUp(self):
        """Gives each test a fresh jetpack mock."""
        ds.PRODUCT = ds.PRODUCTS["jetpack"]
        self.m = ds.Mock(False, None)

    def tearDown(self):
        """Puts the status product back."""
        ds.PRODUCT = ds.PRODUCTS["status"]

    # Contract: docs/API.md ranges of the light fields and the profile brightness and speed; Mock.apply raises ValueError for a
    # value out of range and keeps the stored light group, and stores a value at the limit. Defect: the mock stores any value. No
    # existing test checks the light ranges; the firmware host tests cannot exercise the mock.
    def test_light_ranges(self):
        """Each field refuses a value outside the range and accepts the limit values; standby_min accepts 0 and 5, refuses 3."""
        # Rows of (path to the stored field, refused values, accepted values).
        table = [
            (("brightness",), (-1, 101), (0, 100)),
            (("standby_min",), (3, 241), (0, 5, 240)),
            (("finish_hold_min",), (-1, 241), (0, 240)),
            (("led_count",), (0, 101), (1, 100)),
            (("current_ma",), (99, 1201), (100, 1200)),
            (("color_order",), ("XYZ",), ("GRB", "BGR")),
            (("manual", "brightness"), (-1, 101), (0, 100)),
            (("manual", "speed"), (0, 101), (1, 100)),
            (("states", "printing", "brightness"), (-1, 101), (0, 100)),
            (("states", "printing", "speed"), (0, 101), (1, 100)),
        ]
        for path, bad, good in table:
            def patch(v):
                doc = {path[-1]: v}
                for key in reversed(path[:-1]):
                    doc = {key: doc}
                return {"light": doc}

            def read():
                node = self.m.cfg["light"]
                for key in path:
                    node = node[key]
                return node

            for v in bad:
                before = read()
                with self.assertRaises(ValueError, msg=(path, v)):
                    self.m.apply(patch(v))
                self.assertEqual(read(), before, (path, v))
            for v in good:
                self.m.apply(patch(v))
                self.assertEqual(read(), v, (path, v))


class CommandContract(unittest.TestCase):
    """Contract: the command table, payload rules, and the 200/202/400/404/409/503 side effects of API.md.
    Defect: an error that still changes an output, a 409 that is a 400, an emergency off that waits behind the queue or the OTA gate,
    a 202 that applies twice, or a persistence failure that rolls the output back. No other test covers these mock paths."""

    def test_payload_errors_are_400(self):
        """Missing cmd, a non-string cmd, a bad on, and a bad seconds give the firmware texts and change nothing."""
        m, _ = make()
        self.assertEqual(run(m, {"on": True}), (400, {"ok": False, "error": "missing cmd field"}))
        self.assertEqual(run(m, {"cmd": 5}), (400, {"ok": False, "error": "missing cmd field"}))
        self.assertEqual(run(m, []), (400, {"ok": False, "error": "missing cmd field"}))
        for name in ds.PWR_ON_COMMANDS:
            for on in (None, "true", 1, 0):
                self.assertEqual(run(m, {"cmd": name, "on": on}), (400, {"ok": False, "error": "on must be true or false"}))
            self.assertEqual(run(m, {"cmd": name}), (400, {"ok": False, "error": "on must be true or false"}))
        text = "seconds must be a whole number from 1 to 86400"
        m.set_relay(True)
        for sec in (None, 0, 86401, 1.5, "30", True, float("nan")):
            self.assertEqual(run(m, {"cmd": "countdown_start", "seconds": sec}), (400, {"ok": False, "error": text}))
        self.assertEqual(m.cd["state"], "idle")
        self.assertEqual(run(m, {"cmd": "countdown_start", "seconds": 86400})[0], 200)

    def test_unknown_light_and_deferred_names_are_404(self):
        """Light, printer, deferred, and unknown names answer 404 unknown command on the power family."""
        m, _ = make()
        for name in ("power", "preview", "printer_scan", "lighting_reset", "led_test", "countdown_pause", "nope", ""):
            self.assertEqual(run(m, {"cmd": name}), (404, {"ok": False, "error": "unknown command"}), name)

    def test_conflicts_409_change_nothing(self):
        """USB1 under follow, a countdown with the relay off, and every owner command during an OTA answer 409."""
        m, _ = make()
        self.assertEqual(run(m, {"cmd": "countdown_start", "seconds": 5}), (409, {"ok": False, "error": "the relay is off"}))
        self.assertEqual(run(m, {"cmd": "follow_set", "on": True})[0], 200)
        self.assertEqual(run(m, {"cmd": "usb1_set", "on": True}),
                         (409, {"ok": False, "error": "USB1 follows the relay (usb1_follow is on)"}))
        self.assertFalse(m.usb1)
        o, _ = make(scenario="ota")
        snap = (o.relay, o.usb1, dict(o.cd), o.cfg["pwr"]["auto_off"])
        for name in ("relay_set", "usb1_set", "follow_set", "auto_off_set"):
            self.assertEqual(run(o, {"cmd": name, "on": False}), (409, {"ok": False, "error": "a firmware update is running"}), name)
        for name in ("countdown_start", "countdown_cancel", "energy_reset", "touch_bind_start", "touch_unbind"):
            self.assertEqual(run(o, {"cmd": name, "seconds": 10})[0], 409, name)
        self.assertEqual(snap, (o.relay, o.usb1, dict(o.cd), o.cfg["pwr"]["auto_off"]))
        self.assertEqual(run(o, {"cmd": "factory_reset"})[0], 409)
        self.assertEqual(o.cfg["device"]["setup_done"], True)

    def test_follow_mirrors_relay(self):
        """With follow on USB1 equals the relay; turning follow on copies the relay level."""
        m, _ = make()
        run(m, {"cmd": "relay_set", "on": True})
        self.assertFalse(m.usb1)
        run(m, {"cmd": "follow_set", "on": True})
        self.assertTrue(m.usb1)
        run(m, {"cmd": "relay_set", "on": False})
        self.assertFalse(m.usb1)
        self.assertTrue(m.state()["power"]["usb1_follow"])
        self.assertTrue(m.settings(False)["pwr"]["usb1_follow"])

    def test_emergency_off_bypasses_gates(self):
        """protect_trip works during an OTA and past busy, expired, and trip-first faults; it latches P7 with value null."""
        for scenario in ("ota", "busy", "expired", "trip-first", "pending"):
            m, _ = make(scenario=scenario)
            m.set_relay(True)
            self.assertEqual(run(m, {"cmd": "protect_trip"}), (200, {"ok": True}), scenario)
            p = m.state()["power"]
            self.assertFalse(p["relay"], scenario)
            self.assertTrue(p["protect"]["lockout"], scenario)
            self.assertEqual({k: p["protect"]["trip"][k] for k in ("check", "value", "unit")}, {"check": "P7", "value": None, "unit": "none"})
        m, _ = make(scenario="owner-unavailable")
        self.assertEqual(run(m, {"cmd": "protect_trip"})[0], 503)

    def test_relay_on_clears_the_trip_and_off_cancels_the_countdown(self):
        """An explicit relay on clears lockout and trip and switches on; relay off returns the countdown to idle."""
        m, _ = make()
        run(m, {"cmd": "protect_trip"})
        self.assertTrue(m.lockout)
        self.assertEqual(run(m, {"cmd": "relay_set", "on": True}), (200, {"ok": True}))
        p = m.state()["power"]
        self.assertTrue(p["relay"])
        self.assertFalse(p["protect"]["lockout"])
        self.assertIsNone(p["protect"]["trip"])
        run(m, {"cmd": "countdown_start", "seconds": 50})
        self.assertEqual(m.state()["power"]["countdown"], "running")
        run(m, {"cmd": "relay_set", "on": False})
        p = m.state()["power"]
        self.assertEqual((p["countdown"], p["countdown_left_s"]), ("idle", None))

    def test_busy_expired_owner_and_trip_first_change_nothing(self):
        """The 503 faults leave outputs, settings, and countdown as they were, with the firmware texts."""
        texts = {"busy": "busy, nothing changed", "expired": "busy, the command expired before it started, nothing changed",
                 "owner-unavailable": "power control is not running"}
        for scenario, text in texts.items():
            m, _ = make(scenario=scenario)
            before = (m.relay, m.usb1, dict(m.cd), json.dumps(m.cfg, sort_keys=True))
            for doc in ({"cmd": "relay_set", "on": True}, {"cmd": "follow_set", "on": True}, {"cmd": "countdown_start", "seconds": 5},
                        {"cmd": "touch_bind_start"}, {"cmd": "protect_profile_reset"}):
                self.assertEqual(run(m, doc), (503, {"ok": False, "error": text}), (scenario, doc))
            self.assertEqual(before, (m.relay, m.usb1, dict(m.cd), json.dumps(m.cfg, sort_keys=True)))
        m, _ = make(scenario="trip-first")
        self.assertEqual(run(m, {"cmd": "relay_set", "on": True}),
                         (503, {"ok": False, "error": "a protection trip came first, nothing changed"}))
        self.assertFalse(m.relay)
        self.assertEqual(run(m, {"cmd": "relay_set", "on": False})[0], 200)

    def test_pending_is_202_without_replay(self):
        """A 202 leaves the output unchanged until the owner finishes, applies once, and is never replayed by the mock."""
        m, clock = make(scenario="pending")
        self.assertEqual(run(m, {"cmd": "relay_set", "on": True}), (202, {"ok": True, "pending": True}))
        self.assertFalse(m.state()["power"]["relay"])
        clock.advance(2)
        self.assertTrue(m.state()["power"]["relay"])
        self.assertEqual(m.deferred, [])
        run(m, {"cmd": "relay_set", "on": False})  # Also pending; a conflict is still a plain 409 at once.
        clock.advance(2)
        self.assertFalse(m.state()["power"]["relay"])
        self.assertEqual(run(m, {"cmd": "usb1_set", "on": True})[0], 202)
        m.cfg["pwr"]["usb1_follow"] = True
        self.assertEqual(run(m, {"cmd": "usb1_set", "on": True})[0], 409)

    def test_persistence_failure_keeps_the_changed_output(self):
        """A failed relay-off write answers 503 persist_failed, but the relay is off and relay_persist_ok is false; a recovered write clears it."""
        m, clock = make(scenario="persist-failed")
        m.relay_persist_ok = True
        m.set_relay(True)
        text = "persist_failed: the output changed but the record was not saved, retrying"
        self.assertEqual(run(m, {"cmd": "relay_set", "on": False}), (503, {"ok": False, "error": text}))
        p = m.state()["power"]
        self.assertFalse(p["relay"])
        self.assertFalse(p["relay_persist_ok"])
        m.energy_mwh = m.energy_ram_mwh = 123456.0
        self.assertEqual(run(m, {"cmd": "energy_reset"}), (503, {"ok": False, "error": text}))
        self.assertEqual(m.state()["power"]["meter"]["energy_kwh"], 0.123456)  # A failed reset keeps the old committed value.
        m.persist_fail = False
        clock.advance(1)
        p = m.state()["power"]
        self.assertTrue(p["relay_persist_ok"] and p["protect"]["persist_ok"])

    def test_energy_counts_commits_and_resets(self):
        """Energy is the committed total: 0 on a new record, growing in 10 Wh commits while power flows, null only for an unreadable
        record until an explicit reset repairs it, and kept by a failed write. The meter counts the RAM total, but the API never reports
        it, and a restart drops the uncommitted part. Defect: an energy that stays null after the counter was enabled, that reports the
        uncommitted RAM total, or that a failed reset zeroes."""
        m, clock = make()
        self.assertEqual(m.state()["power"]["meter"]["energy_kwh"], 0)
        run(m, {"cmd": "relay_set", "on": True})
        m.state()
        clock.advance(3600)  # About 118 Wh.
        e = m.state()["power"]["meter"]["energy_kwh"]
        self.assertTrue(0.10 < e < 0.13, e)
        committed = m.energy_mwh
        clock.advance(10)  # Under 10 Wh more: the committed value does not move.
        m.state()
        self.assertEqual(m.energy_mwh, committed)
        self.assertGreater(m.energy_ram_mwh, committed)
        m.restart()
        self.assertEqual(m.energy_ram_mwh, committed)  # The restart boots from the record.
        m.persist_fail = True
        m.relay = True
        clock.advance(3600)
        self.assertEqual(m.state()["power"]["meter"]["energy_kwh"], round(committed / 1e6, 6))  # No commit while the write fails.
        m.persist_fail = False
        self.assertEqual(run(m, {"cmd": "energy_reset"}), (200, {"ok": True}))
        self.assertEqual(m.state()["power"]["meter"]["energy_kwh"], 0)
        m.set_fixture(energy_valid=False)
        self.assertIsNone(m.state()["power"]["meter"]["energy_kwh"])
        clock.advance(3600)
        self.assertIsNone(m.state()["power"]["meter"]["energy_kwh"])  # Unreadable record: null, not zero, and no commit.
        self.assertEqual(run(m, {"cmd": "energy_reset"}), (200, {"ok": True}))
        self.assertEqual(m.state()["power"]["meter"]["energy_kwh"], 0)

    def test_profile_reset_clears_only_the_profile(self):
        """protect_profile_reset empties the RAM profile and keeps the lockout, the trip, and the outputs; it works during an OTA."""
        m, _ = make(scenario="tripped")
        self.assertEqual(m.state()["power"]["protect"]["profile"]["peak_w"], 1520.3)
        m.ota = True
        self.assertEqual(run(m, {"cmd": "protect_profile_reset"}), (200, {"ok": True}))
        p = m.state()["power"]["protect"]
        self.assertEqual(p["profile"], {"peak_w": None, "above_limit_s": 0, "above_sustained_min": 0, "avg_1m_w": None})
        self.assertTrue(p["lockout"])
        self.assertEqual(p["trip"]["check"], "P1")

    def test_meter_fixtures_keep_null_and_zero_apart(self):
        """Unavailable is null, stale keeps a fresh per-field value, and a measured zero is 0, never null."""
        m, _ = make(scenario="meter-unavailable")
        me = m.state()["power"]["meter"]
        self.assertEqual((me["valid"], me["age_s"], me["power_w"], me["voltage_v"], me["energy_kwh"]), (False, None, None, None, 0))  # Energy is the committed total, apart from the UART readings.
        m, _ = make(scenario="meter-stale")
        me = m.state()["power"]["meter"]
        self.assertFalse(me["valid"])
        self.assertEqual((me["age_s"], me["voltage_v"], me["frequency_hz"], me["power_w"], me["current_a"]), (4.2, 229.8, 50.0, None, None))
        m, _ = make(scenario="meter-zero")
        me = m.state()["power"]["meter"]
        self.assertEqual((me["valid"], me["power_w"], me["current_a"]), (True, 0, 0))
        self.assertIsNotNone(me["power_w"])


class CountdownAndProtection(unittest.TestCase):
    """Contract: countdown semantics and the stored-only automatic limits of API.md.
    Defect: a countdown that never expires or switches the relay on, a pause the mock invents, auto-off that shuts the relay, or a trip
    that clears itself. The fake clock makes the timing exact, so these are stronger than a browser run."""

    def test_countdown_start_restart_cancel_expire(self):
        """Start sets running with rounded-up seconds, restart replaces it, cancel returns idle, and expiry switches the relay off."""
        m, clock = make()
        run(m, {"cmd": "relay_set", "on": True})
        run(m, {"cmd": "countdown_start", "seconds": 10})
        clock.advance(2.5)
        p = m.state()["power"]
        self.assertEqual((p["countdown"], p["countdown_left_s"]), ("running", 8))
        run(m, {"cmd": "countdown_start", "seconds": 100})
        self.assertEqual(m.state()["power"]["countdown_left_s"], 100)
        run(m, {"cmd": "countdown_cancel"})
        p = m.state()["power"]
        self.assertEqual((p["countdown"], p["countdown_left_s"], p["relay"]), ("idle", None, True))
        self.assertEqual(m.cfg["pwr"]["countdown_s"], 60)  # Cancel never changes the saved duration.
        run(m, {"cmd": "countdown_start", "seconds": 3})
        clock.advance(3.5)
        p = m.state()["power"]
        self.assertEqual((p["countdown"], p["countdown_left_s"], p["relay"]), ("idle", None, False))

    def test_countdown_pauses_only_for_ota(self):
        """An OTA pauses a running countdown with the time unchanged, and it resumes when the OTA ends; nothing else pauses it."""
        m, clock = make()
        run(m, {"cmd": "relay_set", "on": True})
        run(m, {"cmd": "countdown_start", "seconds": 100})
        clock.advance(10)
        m.ota = True
        p = m.state()["power"]
        self.assertEqual((p["countdown"], p["countdown_left_s"]), ("paused", 90))
        clock.advance(500)
        self.assertEqual(m.state()["power"]["countdown_left_s"], 90)
        self.assertTrue(m.relay)
        m.ota = False
        m.state()
        clock.advance(20)
        p = m.state()["power"]
        self.assertEqual((p["countdown"], p["countdown_left_s"]), ("running", 70))
        m.touch.update(state="lost")
        clock.advance(5)
        self.assertEqual(m.state()["power"]["countdown"], "running")  # Touch loss never pauses an API countdown.

    def test_auto_off_limits_are_echoes(self):
        """auto_off is stored and echoed; it starts no countdown and switches nothing. The removed limit keys are accepted and ignored."""
        m, clock = make()
        run(m, {"cmd": "relay_set", "on": True})
        run(m, {"cmd": "auto_off_set", "on": True})
        m.apply({"pwr": {"auto_off_bed_c": 40, "auto_off_nozzle_c": 50}})
        clock.advance(600)
        p = m.state()["power"]
        self.assertEqual((p["auto_off"], p["relay"], p["countdown"]), (True, True, "idle"))
        s = m.settings(False)["pwr"]
        self.assertTrue(s["auto_off"])
        self.assertNotIn("auto_off_bed_c", s)
        self.assertNotIn("auto_off_nozzle_c", s)

    def test_overpower_trip_and_lockout_persist_across_restart(self):
        """P1 trips after limit_s above limit_w, latches, survives a restart as a lockout that blocks relay_boot on, and an explicit on clears it."""
        m, clock = make()
        m.apply({"pwr": {"relay_boot": "on", "protect": {"limit_w": 50, "limit_s": 5}}})
        run(m, {"cmd": "relay_set", "on": True})
        m.state()
        clock.advance(6)
        p = m.state()["power"]["protect"]
        self.assertTrue(p["lockout"])
        self.assertEqual((p["trip"]["check"], p["trip"]["unit"]), ("P1", "W"))
        self.assertFalse(m.relay)
        m.restart()
        self.assertFalse(m.relay)  # The lockout overrides relay_boot on.
        self.assertTrue(m.state()["power"]["protect"]["lockout"])
        run(m, {"cmd": "relay_set", "on": True})
        self.assertTrue(m.relay)
        m.restart()
        self.assertTrue(m.relay)

    def test_stale_on_command_is_discarded_after_a_trip(self):
        """Review defect 1: a deferred relay on admitted before an emergency off carries the old trip generation and is refused, so it
        cannot energize the outlet behind the trip (API.md Lockout: ON commands admitted before the trip are discarded). A command
        admitted after the trip still runs. Defect: the mock applies the stale ON and the UI shows a relay on under lockout."""
        m, clock = make(scenario="pending")
        self.assertEqual(run(m, {"cmd": "relay_set", "on": True})[0], 202)
        self.assertEqual(run(m, {"cmd": "protect_trip"})[0], 200)
        clock.advance(2)
        p = m.state()["power"]
        self.assertFalse(p["relay"])
        self.assertTrue(p["protect"]["lockout"])
        self.assertEqual(m.deferred, [])
        self.assertEqual(run(m, {"cmd": "relay_set", "on": True})[0], 202)  # Admitted after the trip: allowed to clear it.
        clock.advance(2)
        p = m.state()["power"]
        self.assertTrue(p["relay"])
        self.assertFalse(p["protect"]["lockout"])

    def test_persist_recovery_writes_the_runtime_state(self):
        """Review defect 2: when the write fault clears, relay_last and the lockout record take the state of now, not the state at the
        failure, so a restart after recovery restores what the outlet really was. Defect: a stale relay_last (on) or a missing lockout
        record survives recovery and a restart energizes the outlet or drops the lockout."""
        m, clock = make(scenario="persist-failed")
        m.persist_fail = True
        m.set_relay(True)  # The on write fails: relay_last stays off.
        self.assertFalse(m.relay_last)
        m.persist_fail = False
        clock.advance(1)
        m.state()
        self.assertTrue(m.relay_last)  # Reconciled with the relay that is on.
        n, clock = make(scenario="persist-failed")
        n.relay_last = True  # A stale on record from before a failed off write.
        n.persist_fail = False
        clock.advance(1)
        n.state()
        self.assertFalse(n.relay_last)  # The relay is off (tripped), so the record becomes off.
        self.assertIsNotNone(n.trip_record)  # The lockout was latched, so its record is written.
        n.restart()
        self.assertTrue(n.lockout)
        self.assertFalse(n.relay)
        k, clock = make(scenario="persist-failed")
        k.lockout, k.trip_info = False, None  # A clear that failed to delete the record, then the fault ends.
        k.trip_record = {"check": "P1"}
        k.persist_fail = False
        clock.advance(1)
        k.state()
        self.assertIsNone(k.trip_record)

    def test_profile_reset_leaves_the_safety_timers(self):
        """Review defect 3: protect_profile_reset clears the profile and its own run tracking only. The P1 safety timer keeps its start, so
        a reset during an overload does not buy time before the trip. Defect: the reset restarts the safety timer and delays the trip."""
        m, clock = make()
        m.apply({"pwr": {"protect": {"limit_w": 50, "limit_s": 10}}})
        run(m, {"cmd": "relay_set", "on": True})
        m.state()
        clock.advance(6)
        m.state()
        self.assertGreater(m.state()["power"]["protect"]["profile"]["above_limit_s"], 0)
        self.assertEqual(run(m, {"cmd": "protect_profile_reset"}), (200, {"ok": True}))
        self.assertEqual(m.state()["power"]["protect"]["profile"]["peak_w"] is not None, True)  # Profiling restarts at once.
        self.assertLess(m.state()["power"]["protect"]["profile"]["above_limit_s"], 1)
        clock.advance(5)
        p = m.state()["power"]["protect"]
        self.assertTrue(p["lockout"])  # 11 s since the overload began, although the profile only saw 5 s.
        self.assertEqual(p["trip"]["check"], "P1")

    def test_boot_policy(self):
        """relay_boot off, on, and last decide the relay after a restart from the stored record."""
        for boot, last, want in (("off", True, False), ("on", False, True), ("last", True, True), ("last", False, False)):
            m, _ = make()
            m.apply({"pwr": {"relay_boot": boot}})
            m.relay_last = last
            m.restart()
            self.assertEqual(m.relay, want, (boot, last))

    def test_factory_reset_keeps_power_records(self):
        """factory_reset deletes only the settings: relay_last, the lockout record, and the Touch peer record survive."""
        m, _ = make()
        m.apply({"pwr": {"countdown_s": 77}})
        run(m, {"cmd": "relay_set", "on": True})
        run(m, {"cmd": "protect_trip"})
        m.link_peer(m.now())
        self.assertEqual(run(m, {"cmd": "factory_reset"}), (200, {"ok": True}))
        self.assertEqual(m.cfg, ds.pwr_defaults(True))
        self.assertTrue(m.lockout)
        self.assertEqual(m.trip_info["check"], "P7")
        self.assertEqual(m.touch["peer"], ds.PWR_PEER)
        self.assertFalse(m.cfg["device"]["setup_done"])


class TouchLink(unittest.TestCase):
    """Contract: Touch bind acceptance versus link completion, one window, unbind, and the persistence warnings of API.md.
    Defect: a bind command that reports a linked peer at once, a repeated bind that extends the window, or an unbind that hides a pending
    record erase. No other test covers the Touch fixtures."""

    def test_bind_accepts_before_it_links(self):
        """touch_bind_start answers 200 and the state is binding; a peer appears only when the fake Touch answers, and a window can end unanswered."""
        m, clock = make(pair_after=8.0)
        self.assertEqual(run(m, {"cmd": "touch_bind_start"}), (200, {"ok": True}))
        t = m.state()["power"]["touch"]
        self.assertEqual((t["state"], t["peer"]), ("binding", None))
        until = m.touch["bind_until"]
        clock.advance(3)
        run(m, {"cmd": "touch_bind_start"})
        self.assertEqual(m.touch["bind_until"], until)  # An open window is not extended.
        clock.advance(6)
        self.assertEqual(m.state()["power"]["touch"]["state"], "hello")
        clock.advance(1.5)
        t = m.state()["power"]["touch"]
        self.assertEqual((t["state"], t["peer"], t["persist_ok"], t["error"]), ("linked", ds.PWR_PEER, True, ""))
        n, clock = make(pair_after=0)
        run(n, {"cmd": "touch_bind_start"})
        clock.advance(121)
        self.assertEqual(n.state()["power"]["touch"]["state"], "disabled")

    def test_bind_window_length_follows_the_station(self):
        """The window is 120 s with the station up and 195 s while it is down (13 channels at 15 s)."""
        m, clock = make()
        run(m, {"cmd": "touch_bind_start"})
        self.assertEqual(m.touch["bind_until"] - clock(), 120.0)
        n, clock = make(setup=True)
        run(n, {"cmd": "touch_bind_start"})
        self.assertEqual(n.touch["bind_until"] - clock(), 195.0)

    def test_unbind_is_idempotent_and_reports_a_pending_erase(self):
        """Unbind with nothing bound answers 200; a failed record erase answers 503 and a restart brings the peer back."""
        m, _ = make()
        self.assertEqual(run(m, {"cmd": "touch_unbind"}), (200, {"ok": True}))
        m, _ = make(scenario="unbind-persist-failed")
        code, body = run(m, {"cmd": "touch_unbind"})
        self.assertEqual(code, 503)
        self.assertIn("restart", body["error"])  # API.md: the text says that a restart can restore the old peer.
        t = m.state()["power"]["touch"]
        self.assertEqual((t["state"], t["peer"], t["persist_ok"]), ("disabled", None, False))
        self.assertTrue(t["error"])
        m.restart()
        self.assertEqual(m.touch["peer"], ds.PWR_PEER)
        k, _ = make(scenario="touch-lost")
        self.assertEqual(run(k, {"cmd": "touch_unbind"}), (200, {"ok": True}))
        self.assertIsNone(k.touch["stored_peer"])

    def test_fixtures_report_their_states(self):
        """touch-lost, channel-conflict, and touch-binding report the states, channels, and errors of the API."""
        t = make(scenario="touch-lost")[0].state()["power"]["touch"]
        self.assertEqual((t["state"], t["last_rx_s"]), ("lost", 31.4))
        self.assertTrue(t["error"])
        t = make(scenario="channel-conflict")[0].state()["power"]["touch"]
        self.assertEqual((t["channel"], t["wifi_channel"], t["channel_conflict"]), (6, 11, True))
        self.assertTrue(t["error"])
        t = make(scenario="touch-binding")[0].state()["power"]["touch"]
        self.assertEqual(t["state"], "binding")
        t = make(scenario="persist-failed")[0].state()["power"]["touch"]
        self.assertEqual((t["state"], t["persist_ok"]), ("linked", False))
        self.assertTrue(t["error"])

    def test_http_contact_hides_the_lost_and_conflict_errors(self):
        """Contract: while power.touch.reachable is true, error holds no lost or conflict text, and state, last_rx_s, and
        channel_conflict keep their ESP-NOW meaning; any other error stays (products/pwr/API.md, Touch presence). The touch-http
        fixture is a lost ESP-NOW link with a channel conflict whose fake Touch sends its HTTP poll every 60 s. A restart clears the
        contact. Defect: a mock that reports the lost or conflict error while HTTP reaches the Touch (defect 2), so a browser run shows
        a working Touch as broken, or a touch-http fixture that stops being reachable. test_fixtures_report_their_states reads these
        fixtures without any HTTP contact, and no other test reads the error rule."""
        m, clock = make(scenario="touch-http")
        t = m.state()["power"]["touch"]
        self.assertEqual((t["state"], t["last_rx_s"], t["channel_conflict"], t["reachable"], t["http_last_s"]), ("lost", 31.4, True, True, 0))
        self.assertFalse(t["error"])
        clock.advance(59)
        self.assertEqual(m.state()["power"]["touch"]["http_last_s"], 59)
        clock.advance(1)  # The fake Touch polls again.
        t = m.state()["power"]["touch"]
        self.assertEqual((t["reachable"], t["http_last_s"]), (True, 0))
        m, clock = make(scenario="touch-lost")
        m.touch_http(clock())
        t = m.state()["power"]["touch"]
        self.assertEqual((t["state"], t["last_rx_s"], t["reachable"]), ("lost", 31.4, True))
        self.assertFalse(t["error"])
        clock.advance(180)  # The presence window ends: the lost error returns.
        t = m.state()["power"]["touch"]
        self.assertFalse(t["reachable"])
        self.assertTrue(t["error"])
        m.touch_http(clock())
        m.restart()
        self.assertIsNone(m.state()["power"]["touch"]["http_last_s"])  # null before the first contact since boot.
        m, clock = make(scenario="persist-failed")
        m.touch_http(clock())
        t = m.state()["power"]["touch"]
        self.assertEqual((t["reachable"], t["persist_ok"]), (True, False))
        self.assertTrue(t["error"])  # A persistence error is not a lost or conflict error, so it stays.

    def test_touch_limits_are_null_until_the_touch_links_since_boot(self):
        """Contract: every power state document has power.touch_limits; each of bed and nozzle is null until the Touch sends cmd 3 after
        boot, then {"c": degrees, "on": switch} (products/pwr/API.md). Defect: a mock that drops the member, or shows limits before a link
        or after a restart, so the Power rows and the Home Assistant list in a browser run show values that no Touch sent. No other
        mock test reads this member, and the UI has no browser test runner."""
        m, clock = make()
        self.assertEqual(m.state()["power"]["touch_limits"], {"bed": None, "nozzle": None})  # Unbound since boot: both null.
        run(m, {"cmd": "touch_bind_start"})
        clock.advance(9)
        self.assertEqual(m.state()["power"]["touch_limits"]["bed"], None)  # The fake Touch answered: hello, no cmd 3 yet.
        clock.advance(1.5)  # Linked.
        self.assertEqual(m.state()["power"]["touch_limits"], {"bed": {"c": 25, "on": False}, "nozzle": {"c": 50, "on": True}})
        m.restart()
        self.assertEqual(m.state()["power"]["touch_limits"], {"bed": None, "nozzle": None})  # RAM only: null again until the next link.


class SetupAndNetwork(unittest.TestCase):
    """Contract: setup_done is persisted by the settings save, an auto hotspot closes only under its real conditions, and a completed setup
    joins without the unfinished-setup quiet wait (pd_net.c ap_wanted and the background join gate).
    Defect: a setup that finishes in browser storage only, a hotspot that closes under a client or never closes, or a quiet wait for a
    completed setup. These rules decide whether the wizard works on a device, and only the mock models them for the UI."""

    def test_setup_done_survives_restart_and_hotspot_rules(self):
        """A fresh device keeps the hotspot; after Wi-Fi and setup_done the hotspot waits for clients and the 30 s grace, then closes."""
        m, clock = make(setup=True)
        self.assertTrue(m.state()["wifi"]["ap_on"])
        self.assertFalse(m.state()["setup_done"])
        self.assertEqual(m.apply({"wifi": {"ssid": "Workshop-2G", "password": "secret123"}}), ["wifi"])
        clock.advance(5)
        s = m.state()
        self.assertTrue(s["wifi"]["connected"])
        self.assertTrue(s["wifi"]["ap_on"])  # The setup is not done, so the hotspot stays.
        self.assertEqual(m.apply({"device": {"setup_done": True}}), ["device"])
        self.assertTrue(m.state()["wifi"]["ap_on"])  # A client is still on it.
        m.ap_clients = 0
        clock.advance(29)
        self.assertTrue(m.state()["wifi"]["ap_on"])
        clock.advance(2)
        self.assertFalse(m.state()["wifi"]["ap_on"])
        m.restart()  # The completed setup survives the restart.
        self.assertTrue(m.state()["setup_done"])
        self.assertTrue(m.cfg["device"]["setup_done"])

    def test_completed_setup_joins_without_the_quiet_wait(self):
        """After a restart a completed auto setup starts without a hotspot and joins in a few seconds; an unfinished one waits for 30 s of quiet."""
        done, clock = make()
        done.restart()
        clock.advance(6.5)
        s = done.state()
        self.assertTrue(s["wifi"]["connected"])
        self.assertFalse(s["wifi"]["ap_on"])
        unfinished, clock = make()
        unfinished.apply({"device": {"setup_done": False}})
        unfinished.ap_clients = 0
        unfinished.restart()
        clock.advance(10)
        s = unfinished.state()
        self.assertFalse(s["wifi"]["connected"])
        self.assertTrue(s["wifi"]["ap_on"])
        clock.advance(25)
        self.assertTrue(unfinished.state()["wifi"]["connected"])
        busy, clock = make()
        busy.apply({"device": {"setup_done": False}})
        busy.ap_clients = 1
        busy.restart()
        clock.advance(120)
        self.assertFalse(busy.state()["wifi"]["connected"])  # A client holds the background join off.

    def test_always_and_off_modes_are_exceptions(self):
        """ap_mode always keeps the hotspot and its quiet wait; ap_mode off never runs it."""
        m, clock = make()
        m.apply({"wifi": {"ap_mode": "always"}})
        clock.advance(100)
        self.assertTrue(m.state()["wifi"]["ap_on"])
        m.restart()
        clock.advance(10)
        self.assertFalse(m.state()["wifi"]["connected"])
        n, clock = make(setup=True)
        n.apply({"wifi": {"ap_mode": "off"}})
        self.assertFalse(n.state()["wifi"]["ap_on"])

    def test_join_failure_hooks_and_broker(self):
        """Wrong password reports an error, a hanging password never answers, and broker host bad reports a refusal."""
        m, clock = make(setup=True)
        m.apply({"wifi": {"ssid": "Net", "password": "wrongpass"}})
        clock.advance(6)
        s = m.state()["wifi"]
        self.assertEqual(s["connected"], False)
        self.assertTrue(s["error"])
        m.apply({"wifi": {"password": "hangpass"}})
        clock.advance(60)
        s = m.state()["wifi"]
        self.assertEqual((s["connected"], s["error"]), (False, ""))
        m.apply({"wifi": {"password": "goodpass1"}})
        clock.advance(6)
        self.assertTrue(m.state()["wifi"]["connected"])
        m.apply({"ha": {"enabled": True, "host": "bad"}})
        clock.advance(3)
        h = m.state()["ha"]
        self.assertEqual(h["connected"], False)
        self.assertTrue(h["error"])
        m.apply({"ha": {"host": "192.168.1.10"}})
        clock.advance(3)
        self.assertTrue(m.state()["ha"]["connected"])

    def test_wizard_flow_sends_only_core_settings(self):
        """The wizard patch shape (Wi-Fi, HA, setup_done) commits and answers the core groups only; source is refused."""
        m, clock = make(setup=True)
        self.assertEqual(m.apply({"ha": {"enabled": True, "host": "broker.local", "port": 1883, "user": "u", "password": "p"}}), ["ha"])
        self.assertEqual(m.apply({"device": {"setup_done": True}}), ["device"])
        with self.assertRaises(ValueError):
            m.apply({"source": "ha", "ha": {"enabled": False}})
        self.assertTrue(m.cfg["ha"]["enabled"])


class HttpRoutes(unittest.TestCase):
    """Contract: the route table, status codes, and bodies of API.md through the real handler, including the safe-mode table and the
    power UI bundle at /. Defect: a power route that falls through to a light handler, a JSON 404 that becomes a 400, or a safe mode that serves
    state. The HTTP layer is the part of the mock that the browser sees, and nothing else exercises it."""

    @classmethod
    def setUpClass(cls):
        """Starts the handler on a free port with a power mock; tests replace ds.MOCK."""
        ds.ARGS = Namespace(no_ws=True)
        ds.PRODUCT = ds.PRODUCTS["pwr"]
        ds.MOCK, _ = make()
        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), ds.Handler)
        cls.port = cls.server.server_address[1]
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        """Stops the server."""
        cls.server.shutdown()
        cls.server.server_close()

    def setUp(self):
        """Gives each test a fresh normal mock."""
        ds.MOCK, self.clock = make()

    def call(self, method, path, body=None, raw=None):
        """Returns (status, headers, parsed or text body)."""
        data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}{path}", data=data, method=method)
        try:
            r = urllib.request.urlopen(req, timeout=5)
        except urllib.error.HTTPError as e:
            r = e
        text = r.read()
        try:
            return r.status, r.headers, json.loads(text)
        except ValueError:
            return r.status, r.headers, text

    def test_info_and_state_shape(self):
        """/api/info carries the power features and no light members; /api/state has the power root, the same as the snapshot builder."""
        code, _, info = self.call("GET", "/api/info")
        self.assertEqual(code, 200)
        self.assertEqual(info["features"], {"diagnostics": False, "light": False, "power": True, "touch": True})
        for k in ("effects", "logo_effects", "logo_count"):
            self.assertNotIn(k, info)
        self.assertEqual(info["project"], "panda_pwr_open")
        self.assertIn("ESP32-C2", info["chip"])
        code, _, st = self.call("GET", "/api/state")
        self.assertEqual(list(st), ["uptime_s", "power", "wifi", "ha", "setup_done", "log_seq"])
        self.assertEqual(st["ha"]["base"], "panda_pwr/188b0eafdaf0")
        self.assertEqual(st["power"], ds.MOCK.power_doc(ds.MOCK.now()))

    def test_light_products_send_explicit_family_flags(self):
        """The light products send light true and power and touch false, like the light firmware."""
        for name in ("status", "jetpack"):
            f = ds.PRODUCTS[name]["features"]
            self.assertEqual((f["light"], f["power"], f["touch"]), (True, False, False))

    def test_absent_routes_are_json_404(self):
        """Printers, audio, diagnostics, stock routes, and any other /api path answer JSON 404 unknown API path, for GET and POST."""
        for path in ("/api/printers", "/api/audio", "/api/diagnostics", "/api/diagnostics/flash", "/api/nope"):
            self.assertEqual(self.call("GET", path)[0::2], (404, {"ok": False, "error": "unknown API path"}), path)
            self.assertEqual(self.call("POST", path, {})[0::2], (404, {"ok": False, "error": "unknown API path"}), path)
        for path in ("/set", "/getaplist"):
            self.assertEqual(self.call("GET", path)[0], 404)

    def test_touch_http_fallback_routes(self):
        """Contract: POST /cmd answers text pwr_ok for a whole AA frame with a correct CRC and pwr_failed (status 200) for an empty body, a bad CRC,
        or a wrong length; GET /get_power answers the 67-byte status frame; GET /update_ele_data answers the stock monitoring JSON; safe mode serves none. Defect: the Touch fallback routes fall
        to the JSON 404 and the UI development run cannot use them. Nothing else covers these two stock routes of the mock."""
        good = ds.pwr_aa_frame(2, bytes([2, 1]))
        self.assertEqual(good.hex(), "aa0202020160fc5aa5")  # The frame observed from the Touch: countdown start, CRC low byte first.
        code, headers, body = self.call("POST", "/cmd", raw=good)
        self.assertEqual((code, body, headers["Content-Type"]), (200, b"pwr_ok", "text/plain"))
        for bad in (b"", good[:-1], good[:5] + b"\x00" + good[6:], b"\xaa" * 9):
            self.assertEqual(self.call("POST", "/cmd", raw=bad)[0::2], (200, b"pwr_failed"), bad)
        code, headers, body = self.call("GET", "/get_power")
        self.assertEqual((code, headers["Content-Type"], len(body)), (200, "application/octet-stream", 67))
        self.assertTrue(ds.pwr_aa_valid(body) and body[1] == 1)
        # The stock monitoring JSON: the keys and types of BIGTREETECH pwr_api.md, idle countdown_state 0 with the duration left.
        code, _, doc = self.call("GET", "/update_ele_data")
        self.assertEqual(code, 200)
        self.assertEqual(sorted(doc), ["auto_poweroff", "countdown", "countdown_state", "current", "ele", "power", "power_state",
                                       "usb_state", "voltage"])
        self.assertEqual((doc["countdown_state"], doc["auto_poweroff"], doc["countdown"]), (0, "0", "60"))
        ds.MOCK, _ = make(safe=True)
        self.assertEqual(self.call("GET", "/get_power")[0], 404)
        self.assertEqual(self.call("GET", "/update_ele_data")[0], 404)
        self.assertEqual(self.call("POST", "/cmd", raw=good)[0], 404)

    def test_touch_http_contact_sets_reachable(self):
        """Contract: a POST /cmd frame that decodes (the cmd 1 poll included) or a GET /get_power is an HTTP contact. power.touch then
        has reachable true for 180 s and http_last_s as the seconds since the contact (null before the first one), and the contact
        changes no ESP-NOW state, last_rx_s, or peer; a frame that does not decode is no contact (products/pwr/API.md, Touch presence).
        Defect: a mock without the two members, or one that ignores a route, so the browser run cannot show a Touch that only HTTP
        reaches. test_touch_http_fallback_routes checks only the reply of each route, and no other test reads these members."""
        touch = lambda: self.call("GET", "/api/state")[2]["power"]["touch"]  # The power.touch object of the state route.
        t = touch()
        self.assertEqual((t["state"], t["reachable"], t["http_last_s"]), ("disabled", False, None))
        self.assertEqual(self.call("GET", "/get_power")[0], 200)
        t = touch()
        self.assertEqual((t["state"], t["last_rx_s"], t["peer"], t["reachable"], t["http_last_s"]), ("disabled", None, None, True, 0))
        self.clock.advance(179.5)
        self.assertEqual((touch()["reachable"], touch()["http_last_s"]), (True, 179.5))
        self.clock.advance(0.5)  # 180 s: the presence window has ended.
        self.assertEqual((touch()["reachable"], touch()["http_last_s"]), (False, 180))
        poll = ds.pwr_aa_frame(1, b"")
        self.assertEqual(self.call("POST", "/cmd", raw=poll)[0::2], (200, b"pwr_ok"))
        self.assertEqual((touch()["reachable"], touch()["http_last_s"]), (True, 0))
        self.clock.advance(5)
        self.assertEqual(self.call("POST", "/cmd", raw=poll[:-1])[0::2], (200, b"pwr_failed"))
        self.assertEqual(touch()["http_last_s"], 5)  # A frame that does not decode is no contact.

    def test_cmd_above_8_is_refused(self):
        """Contract: an AA frame with a command number above 8, or a payload that the firmware parse_frame rejects, answers pwr_failed
        with status 200 and records no HTTP contact; commands 0, 6, and 7 stay accepted (products/pwr/API.md). Defect: a parser that
        accepts cmd 9 and above, which the stock parser rejects, or a mock that counts a frame as presence that the firmware refuses.
        test_touch_http_fallback_routes sends only cmd 2 and malformed frames, so no other test checks the command range or payloads."""
        for cmd in (9, 0x10, 0xFF):
            self.assertEqual(self.call("POST", "/cmd", raw=ds.pwr_aa_frame(cmd, b"\x01"))[0::2], (200, b"pwr_failed"), cmd)
        bad = ((1, b"\x01"), (5, b"\x00"), (2, b"\x05\x01"), (2, b"\x00\x02"), (3, b"\x02\x10"), (4, b"\x00\x00\x00\x00"),
               (4, (86401).to_bytes(4, "little")), (8, b"\x41" * 103))  # Correct CRC, payload refused by parse_frame.
        for cmd, payload in bad:
            self.assertEqual(self.call("POST", "/cmd", raw=ds.pwr_aa_frame(cmd, payload))[0::2], (200, b"pwr_failed"), (cmd, payload))
        self.assertIsNone(self.call("GET", "/api/state")[2]["power"]["touch"]["http_last_s"])
        good = ((0, b"\x01"), (6, b"\x01"), (7, b"\x01"), (1, b""), (2, b"\x02\x03"), (3, b"\x01\x7f"), (4, b"\x3c\x00\x00\x00"),
                (8, b"\x00" * 103))
        for cmd, payload in good:
            self.assertEqual(self.call("POST", "/cmd", raw=ds.pwr_aa_frame(cmd, payload))[0::2], (200, b"pwr_ok"), (cmd, payload))

    def test_command_statuses_over_http(self):
        """The wire statuses: 200, 400 invalid JSON, 400 missing cmd, 404 unknown command, 409, and 202 with the pending body."""
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "relay_set", "on": True})[0::2], (200, {"ok": True}))
        self.assertEqual(self.call("POST", "/api/command", raw=b"{nope")[0::2], (400, {"ok": False, "error": "invalid JSON"}))
        self.assertEqual(self.call("POST", "/api/command", raw=b'{"cmd":"x","on":NaN}')[0], 400)
        self.assertEqual(self.call("POST", "/api/command", raw=b"")[0], 400)
        self.assertEqual(self.call("POST", "/api/command", {"on": True})[0::2], (400, {"ok": False, "error": "missing cmd field"}))
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "led_test"})[0::2], (404, {"ok": False, "error": "unknown command"}))
        self.call("POST", "/api/command", {"cmd": "follow_set", "on": True})
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "usb1_set", "on": True})[0], 409)
        ds.MOCK, _ = make(scenario="pending")
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "relay_set", "on": True})[0::2], (202, {"ok": True, "pending": True}))
        ds.MOCK, _ = make(scenario="busy")
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "relay_set", "on": True})[0], 503)

    def test_settings_over_http(self):
        """Settings: family rejection 400 with the key, a bad value 400 with the path, a change list, and 409 during an OTA."""
        code, _, body = self.call("POST", "/api/settings", {"light": None})
        self.assertEqual((code, body), (400, {"ok": False, "error": "light is not a setting of this product"}))
        code, _, body = self.call("POST", "/api/settings", {"pwr": {"protect": {"limit_s": 4}}})
        self.assertEqual(code, 400)
        self.assertIn("pwr.protect.limit_s", body["error"])  # The message names the rejected path.
        self.assertEqual(self.call("POST", "/api/settings", {"pwr": {"countdown_s": 5}})[0::2], (200, {"ok": True, "changed": ["power"]}))
        self.assertEqual(self.call("POST", "/api/settings", raw=b"nope")[0::2], (400, {"ok": False, "error": "Settings are not valid JSON"}))
        self.assertEqual(self.call("GET", "/api/settings")[2]["pwr"]["countdown_s"], 5)
        ds.MOCK, _ = make(scenario="ota")
        code, _, body = self.call("POST", "/api/settings", {"pwr": {"relay_boot": "on"}})
        self.assertEqual((code, body["error"]), (409, "ota: output settings cannot change during an update"))

    # Contract: the power mock serves the power family bundle, components/pd_common/www/power/index.html.gz, the file that the power
    # firmware embeds. Defect: the mock serves the old shared www/index.html.gz or the light bundle, so a browser run of --product pwr
    # tests a page that the power firmware does not ship. No other test reads the page path; the firmware embed is checked only by a
    # firmware build, which cannot run here.
    def test_root_serves_the_power_bundle(self):
        """GET / on normal mode serves the power bundle bytes with Content-Encoding gzip when the bundle is built."""
        page = ds.page_path("power")  # The power UI bundle.
        if not page.exists():
            self.skipTest("UI not built")
        code, headers, body = self.call("GET", "/")
        self.assertEqual((code, headers["Content-Encoding"]), (200, "gzip"))
        self.assertEqual(body, page.read_bytes())

    # Contract: GET /api/power/history of products/pwr/API.md: status 200, application/json, no-store, {"interval_s":1,"power_w":[...]}
    # with 0 to 60 entries, oldest first, one per second, null for a second without a valid reading; empty at boot; 404 in safe mode
    # and on a light product. Defect: the ring grows past 60, puts the newest entry first, writes 0 for an invalid meter, or the
    # route answers in safe mode or on a light product. The firmware ring has its own host test, which cannot exercise the mock, and
    # the browser check of the power graph depends on this route, so no stronger test covers it.
    def test_power_history_route(self):
        """The history starts empty, adds one entry per second oldest first with null for an invalid meter, keeps the last 60, and
        answers JSON 404 in safe mode and on a light product."""
        m = ds.MOCK
        code, headers, body = self.call("GET", "/api/power/history")
        self.assertEqual((code, headers["Content-Type"], headers["Cache-Control"]), (200, "application/json", "no-store"))
        self.assertEqual(body, {"interval_s": 1, "power_w": []})
        m.set_relay(True)
        self.clock.advance(3)
        self.assertEqual(self.call("GET", "/api/power/history")[2]["power_w"], [m.meter(m.t0 + s)["power_w"] for s in (1, 2, 3)])
        m.set_fixture(meter_mode="unavailable")
        self.clock.advance(1)
        self.assertIsNone(self.call("GET", "/api/power/history")[2]["power_w"][-1])
        m.set_fixture(meter_mode="normal")
        self.clock.advance(100)
        h = self.call("GET", "/api/power/history")[2]["power_w"]  # The last 60 s, all valid after the null second dropped out.
        self.assertEqual(len(h), 60)
        self.assertEqual(h[-1], m.meter(m.now())["power_w"])
        self.assertNotIn(None, h)
        ds.MOCK, _ = make(safe=True)
        self.assertEqual(self.call("GET", "/api/power/history")[0::2], (404, {"ok": False, "error": "unknown API path"}))
        ds.PRODUCT = ds.PRODUCTS["status"]
        try:
            ds.MOCK = ds.Mock(False, None)
            self.assertEqual(self.call("GET", "/api/power/history")[0], 404)
        finally:
            ds.PRODUCT = ds.PRODUCTS["pwr"]

    def test_safe_mode_keeps_the_restricted_table(self):
        """Safe mode serves the recovery page at /, info with safe_mode true, restart and boot_inactive only, and 404 for the rest."""
        ds.MOCK, _ = make(safe=True)
        code, _, page = self.call("GET", "/")
        self.assertEqual(code, 200)
        self.assertIn(b"Recovery mode", page)
        self.assertNotEqual(page[:2], b"\x1f\x8b")
        self.assertTrue(self.call("GET", "/api/info")[2]["safe_mode"])
        for path in ("/api/state", "/api/settings", "/api/log", "/api/wifi/scan"):
            self.assertEqual(self.call("GET", path)[0::2], (404, {"ok": False, "error": "unknown API path"}), path)
        self.assertEqual(self.call("POST", "/api/settings", {})[0], 404)
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "relay_set", "on": True})[0::2],
                         (400, {"ok": False, "error": "not available in safe mode"}))
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "restart"})[0::2], (200, {"ok": True}))
        self.assertFalse(ds.MOCK.relay)

    def test_websocket_sends_the_same_snapshot(self):
        """GET /ws upgrades and its first message is a state document with the power member, like GET /api/state; --no-ws refuses it."""
        import base64
        import socket
        ds.ARGS = Namespace(no_ws=False)
        try:
            with socket.create_connection(("127.0.0.1", self.port), timeout=5) as sock:
                key = base64.b64encode(b"0123456789abcdef").decode()
                sock.sendall((f"GET /ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                              f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
                buf = b""
                while b"\r\n\r\n" not in buf:
                    buf += sock.recv(4096)
                head, _, rest = buf.partition(b"\r\n\r\n")
                self.assertIn(b"101", head.split(b"\r\n")[0])
                while len(rest) < 4:
                    rest += sock.recv(4096)
                n = rest[1] & 0x7F  # The server sends unmasked text frames.
                off = 2
                if n == 126:
                    n = int.from_bytes(rest[2:4], "big")
                    off = 4
                while len(rest) < off + n:
                    rest += sock.recv(4096)
                msg = json.loads(rest[off:off + n])
            self.assertEqual(msg["type"], "state")
            self.assertEqual(list(msg["power"]), list(ds.MOCK.power_doc(ds.MOCK.now())))
            self.assertNotIn("light", msg)
        finally:
            ds.ARGS = Namespace(no_ws=True)
        self.assertEqual(self.call("GET", "/ws")[0], 503)

    def test_fixture_setter_rejects_typos(self):
        """The test fixture setter changes known fixtures and refuses an unknown name or value."""
        ds.MOCK.set_fixture(meter_mode="stale", ota=True)
        self.assertEqual((ds.MOCK.meter_mode, ds.MOCK.ota), ("stale", True))
        for bad in ({"meter": "stale"}, {"meter_mode": "broken"}, {"fault": "slow"}, {"ap_clients": -1}):
            with self.assertRaises(ValueError):
                ds.MOCK.set_fixture(**bad)

    def test_captive_probes_redirect(self):
        """A captive probe answers 302 to the hotspot address while the hotspot is on."""
        ds.MOCK, _ = make(setup=True)

        class NoRedirect(urllib.request.HTTPRedirectHandler):
            """Stops redirects so the 302 is visible."""

            def redirect_request(self, *a, **k):
                """Returns no new request."""
                return None

        opener = urllib.request.build_opener(NoRedirect)
        try:
            opener.open(f"http://127.0.0.1:{self.port}/generate_204", timeout=5)
            self.fail("no redirect")
        except urllib.error.HTTPError as e:
            self.assertEqual((e.code, e.headers["Location"]), (302, "http://192.168.254.1/"))


class HeaterMockRoutes(unittest.TestCase):
    """Contract: --product breath serves what the native heater firmware serves to the UI (products/breath/API.md): /api/info with the
    heater family flags, settings with the heater member and printer section, state with the heater and printer members, a 400 for a
    foreign settings root member with nothing changed, a 404 for a power or probe command and for the power routes, the 0x1E0000 OTA
    slot, and the heater bundle components/pd_common/www/heater/index.html.gz at /.
    Defect: the mock serves the power or light bundle, or leaks a pwr or power member, so a browser run of --product breath checks a
    page or document that the heater firmware does not ship; or it accepts a power setting or command that the firmware refuses.
    Why no stronger test: the existing mock tests cover status, jetpack, and pwr only, and the heater firmware cannot run here."""

    # The request helper of the power route tests.
    call = HttpRoutes.call

    @classmethod
    def setUpClass(cls):
        """Starts the handler on a free port with a heater mock."""
        ds.ARGS = Namespace(no_ws=True)
        ds.PRODUCT = ds.PRODUCTS["breath"]
        ds.MOCK = ds.HeaterMock(True)
        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), ds.Handler)
        cls.port = cls.server.server_address[1]
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        """Stops the server."""
        cls.server.shutdown()
        cls.server.server_close()

    def setUp(self):
        """Gives each test a fresh heater mock of a fresh device."""
        ds.MOCK = ds.HeaterMock(True)

    def test_info_and_documents_are_heater_documents(self):
        """/api/info names the heater family; settings and state hold the core, heater, and printer members only."""
        code, _, info = self.call("GET", "/api/info")
        self.assertEqual(code, 200)
        self.assertEqual({k: info["features"].get(k) for k in ("light", "power", "touch", "heater", "probe")},
                         {"light": False, "power": False, "touch": False, "heater": True, "probe": True})
        self.assertEqual((info["family"], info["app_slot_bytes"], info["project"]), ("heater", 1966080, "panda_breath_open"))
        self.assertEqual(sorted(self.call("GET", "/api/settings")[2]), ["device", "ha", "heater", "printer", "source", "version", "wifi"])
        self.assertEqual(sorted(self.call("GET", "/api/state")[2]), ["ha", "heater", "log_seq", "printer", "setup_done", "uptime_s", "wifi"])
        self.assertNotIn("access_code", self.call("GET", "/api/settings")[2]["printer"])

    def test_foreign_settings_and_power_commands_are_refused(self):
        """Every foreign root member returns 400 and changes nothing; power and probe commands return 404; core settings save."""
        before = self.call("GET", "/api/settings")[2]
        for key in ("light", "pwr", "power", "touch", "probe"):
            code, _, body = self.call("POST", "/api/settings", {key: {}, "device": {"setup_done": True}})
            self.assertEqual((code, body["ok"]), (400, False), key)
        self.assertEqual(self.call("POST", "/api/settings", {"heater": {"target_c": 61}})[0], 400)
        self.assertEqual(self.call("GET", "/api/settings")[2], before)
        # The power owner commands of products/pwr/API.md and the removed probe commands, written out so a dropped name still fails.
        for name in ("relay_set", "usb1_set", "follow_set", "auto_off_set", "countdown_start", "countdown_cancel", "energy_reset",
                     "protect_trip", "protect_profile_reset", "touch_bind_start", "touch_unbind", "led", "blower", "heater", "stop"):
            self.assertEqual(self.call("POST", "/api/command", {"cmd": name, "on": True})[0], 404, name)
        self.assertEqual(self.call("POST", "/api/settings", {"device": {"setup_done": True}, "heater": {"target_c": 40}})[0], 200)
        got = self.call("GET", "/api/settings")[2]
        self.assertEqual((got["device"]["setup_done"], got["heater"]["target_c"]), (True, 40))

    def test_power_routes_are_absent(self):
        """The power history route answers the JSON 404 of an absent API path."""
        self.assertEqual(self.call("GET", "/api/power/history")[0], 404)

    def test_ota_slot_is_the_heater_slot(self):
        """POST /ota takes an image of exactly 0x1E0000 bytes and refuses one byte more."""
        ok = b"\xe9" + bytes(0x1E0000 - 1)
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}/ota", data=ok + b"\0", method="POST", headers={"OTA-Type": "ota_fw"})
        with self.assertRaises(urllib.error.HTTPError) as e:
            urllib.request.urlopen(req, timeout=10)
        self.assertEqual(e.exception.code, 400)
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}/ota", data=ok, method="POST", headers={"OTA-Type": "ota_fw"})
        self.assertEqual(urllib.request.urlopen(req, timeout=10).status, 200)

    def test_root_serves_the_heater_bundle(self):
        """GET / serves the heater bundle bytes with Content-Encoding gzip when the bundle is built."""
        page = ds.page_path("heater")  # The heater UI bundle.
        if not page.exists():
            self.skipTest("UI not built")
        code, headers, body = self.call("GET", "/")
        self.assertEqual((code, headers["Content-Encoding"]), (200, "gzip"))
        self.assertEqual(body, page.read_bytes())


class HeaterMockNative(unittest.TestCase):
    """Contract: the heater mock models the native routes and commands of products/breath/API.md that the UI reads: the state member
    shapes with RAM-only faults and a fixed fault-clear compatibility object, history pages of at most 120 points with a next cursor,
    fault history newest first, Off as the only fault clear, the refusal of a session_h change, the 409 of Start drying outside Dry,
    and the --breath-scenario option that only --product breath accepts.
    Defect: a mock shape that differs from the API document, so a browser check of --product breath passes against a document the
    firmware does not send; a guarded fault clear, a session limit, or a saved fault record that the firmware no longer has; or a
    scenario that silently applies to another product.
    Why no stronger test: the firmware routes cannot run here, and the existing heater mock tests cover only the probe documents."""

    call = HttpRoutes.call

    @classmethod
    def setUpClass(cls):
        """Starts the handler on a free port."""
        ds.ARGS = Namespace(no_ws=True)
        ds.PRODUCT = ds.PRODUCTS["breath"]
        ds.MOCK = ds.HeaterMock(False)
        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), ds.Handler)
        cls.port = cls.server.server_address[1]
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        """Stops the server."""
        cls.server.shutdown()
        cls.server.server_close()

    def setUp(self):
        """Gives each test a fresh bound heater mock with a fixed clock."""
        self.t = [1000.0]
        ds.MOCK = ds.HeaterMock(False, clock=lambda: self.t[0])

    def test_nested_printer_source_disconnect(self):
        """The amendment U10 disconnect payload sets source none and clears the stored binding."""
        m = ds.MOCK
        self.assertEqual(m.apply({"printer": {"name": "X1", "serial": "01P00A", "ip": "192.168.1.9"}}), ["printer"])
        self.assertEqual(m.cfg["source"], "bambu")
        self.assertEqual(m.apply({"printer": {"source": "none"}}), ["printer"])
        self.assertEqual(m.cfg["source"], "none")
        self.assertEqual(m.cfg["printer"]["serial"], "")

    def test_state_member_shapes(self):
        """The heater and printer members carry the documented member names."""
        st = self.call("GET", "/api/state")[2]
        self.assertEqual(sorted(st["heater"]), sorted(["mode", "selected", "enabled", "op", "reason", "inhibit", "target", "chamber", "element",
                                                       "heater_on", "blower_on", "foldback", "dry", "session_left_s", "purge_left_s", "cool_s",
                                                       "material", "filter", "fault", "leds", "boot_id", "seq", "point"]))
        self.assertEqual(sorted(st["heater"]["point"]), ["c", "e", "f", "s", "t"])
        self.assertEqual(st["heater"]["fault"]["clear"], {"ready": False, "block": None, "wait_s": None, "ack": False})
        self.assertEqual((st["heater"]["fault"]["persist_ok"], st["heater"]["session_left_s"], st["heater"]["foldback"]), (False, None, False))
        self.assertEqual(sorted(st["heater"]["leds"]), ["auto", "dry", "on", "power"])
        for k in ("tray", "material", "chamber", "relay_rev", "fields"):
            self.assertIn(k, st["printer"])
        self.assertEqual(sorted(st["printer"]["fields"]), ["bed", "material", "phase", "tray"])

    def test_history_pages(self):
        """History answers at most 120 points after the cursor with next at the newest returned point, and refuses limit 121."""
        code, _, a = self.call("GET", "/api/heater/history?limit=120")
        self.assertEqual((code, len(a["points"]), a["interval_s"]), (200, 120, 1))
        self.assertEqual(a["next"], a["points"][-1]["s"])
        b = self.call("GET", f"/api/heater/history?after={a['next']}&limit=120")[2]
        self.assertEqual(b["points"][0]["s"], a["next"] + 1)
        self.assertEqual(sorted(b["points"][0]), ["c", "e", "f", "s", "t"])
        self.assertEqual(self.call("GET", "/api/heater/history?limit=121")[0], 400)
        self.assertEqual(self.call("GET", "/api/heater/history?after=1&limit=5")[2]["lost"], True)

    def test_faults_route(self):
        """The fault route lists at most 10 RAM-only records newest first; faults-fail answers 500."""
        ds.MOCK.set_fixture(scenario="faults-10")
        code, _, d = self.call("GET", "/api/heater/faults")
        self.assertEqual((code, len(d["faults"]), d["persist_ok"]), (200, 10, False))
        self.assertEqual([f["seq"] for f in d["faults"][:3]], [42, 41, 40])
        self.assertEqual(d["faults"][0]["m"], {})
        ds.MOCK.set_fixture(scenario="faults-fail")
        self.assertEqual(self.call("GET", "/api/heater/faults")[0], 500)

    def test_fault_clear_is_off_alias(self):
        """A latched fault refuses a new mode, and Off (heater_enable false or fault_clear) clears it at once; ack is ignored."""
        ds.MOCK.set_fixture(scenario="fault-sensor_open")
        st = self.call("GET", "/api/state")[2]["heater"]
        self.assertEqual((st["fault"]["code"], st["fault"]["persist_ok"]), ("sensor_open", False))
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "heater_mode", "mode": "auto"})[0], 409)
        # The Turn off action sends heater_enable false: heater off, fault cleared, selected mode kept.
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "heater_enable", "on": False})[0], 200)
        h = self.call("GET", "/api/state")[2]["heater"]
        self.assertEqual((h["fault"]["code"], h["mode"], h["enabled"], h["selected"]), (None, "off", False, "auto"))
        # A fault_clear frame is the same Off path, and a non-boolean ack is ignored rather than refused.
        ds.MOCK.set_fixture(scenario="fault-welded")
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "fault_clear", "ack": "yes"})[0], 200)
        h = self.call("GET", "/api/state")[2]["heater"]
        self.assertEqual((h["fault"]["code"], h["mode"], h["enabled"]), (None, "off", False))
        # Dry is cancelled by Off as well.
        ds.MOCK.set_fixture(scenario="dry-running")
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "fault_clear"})[0], 200)
        h = self.call("GET", "/api/state")[2]["heater"]
        self.assertEqual((h["dry"]["running"], h["mode"]), (False, "off"))

    def test_session_h_refusal(self):
        """A changed session_h is refused with the exact error and changes nothing; an unchanged value is accepted."""
        before = self.call("GET", "/api/settings")[2]["heater"]
        code, _, body = self.call("POST", "/api/settings", {"heater": {"session_h": 12}})
        self.assertEqual((code, body["ok"], body["error"]), (400, False, "session_h is not supported"))
        self.assertEqual(self.call("GET", "/api/settings")[2]["heater"], before)
        code, _, body = self.call("POST", "/api/settings", {"heater": {"session_h": before["session_h"], "target_c": 40}})
        self.assertEqual((code, body["ok"]), (200, True))
        self.assertEqual(self.call("GET", "/api/settings")[2]["heater"]["target_c"], 40)

    def test_drying_start_needs_dry_and_pending_fixture(self):
        """Start drying outside Dry is 409; the pending fixture answers 202."""
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "drying_start"})[0], 409)
        ds.MOCK.set_fixture(pending=True)
        self.assertEqual(self.call("POST", "/api/command", {"cmd": "heater_mode", "mode": "dry"})[:1], (202,))

    def test_breath_scenario_is_refused_for_other_products(self):
        """--breath-scenario with another product exits with status 2 before serving."""
        for prod in ("status", "pwr"):
            r = subprocess.run([sys.executable, str(Path(ds.__file__)), "--product", prod, "--breath-scenario", "off", "--port", "0"],
                               capture_output=True, timeout=20)
            self.assertEqual(r.returncode, 2, prod)


if __name__ == "__main__":
    unittest.main()
