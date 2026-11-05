#!/usr/bin/env python3
"""Local mock of the Panda Status device API for testing the web UI in a browser.

Usage: python3 ui/devserver.py [--port 8080] [--product status|jetpack] [--setup] [--no-ws] [--phase printing] [--source none]
                               [--mode music] [--stream on] [--link offline] [--relay follow]

It serves components/pd_common/www/index.html.gz (run `bun run build` in ui/ first) and fakes the HTTP API,
the WebSocket /ws, and POST /ota from docs/API.md. It keeps all data in memory.
It is a development tool only and is not part of the firmware image.

Test hooks: Wi-Fi password "wrongpass" fails to join, "hangpass" never answers, access code "00000000" is refused,
broker host "bad" is not reachable.
--source and --mode seed the stored source and light mode before the start-up migration, to test it.
--stream on holds the fake DDP stream on for source ddp. Without it, no sender streams.
--link holds the printer link of a printer source, for example offline to show the printer problem light.
--relay holds the sharing role of a bound Bambu printer: direct (the default), follow (data from the fake Panda device
192.168.1.60), follow_wait (a follower without relay data yet), listen, claim, or off. --follow is the same as --relay follow.
Without --link, follow_wait, listen, and claim report the link connecting, and off reports it offline.
--product jetpack serves the Panda Jetpack: a 12-pixel ring with the chase effects, a 4-pixel logo light in light.logo and
state light.logo_frame, and no audio (no music settings, no light.mic, and GET /api/audio returns 404). The default is status.
"""
import argparse
import base64
import colorsys
import copy
import hashlib
import json
import math
import random
import socket
import struct
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlparse, parse_qs

# The built page.
PAGE = Path(__file__).resolve().parent.parent / "components" / "pd_common" / "www" / "index.html.gz"
# Lock for all mock data.
LOCK = threading.RLock()
# Start time for up time.
T0 = time.monotonic()
# Default light profiles from API.md.
DEFAULT_LIGHT = {
    "power": True, "mode": "printer", "idle_music": False, "brightness": 50, "reverse": False,
    "standby_min": 120, "finish_hold_min": 15, "led_count": 25, "color_order": "GRB", "current_ma": 600,
    "manual": {"effect": "static", "color": "#ffffff", "brightness": 100, "speed": 50, "speed_fan": False, "fill": False, "rest": "#000000"},
    "music": {"effect": "pulse", "palette": "fixed", "color": "#00b0ff", "brightness": 100, "speed": 50, "sensitivity": 50},
    "states": {
        "idle": {"effect": "breathing", "color": "#ffffff", "brightness": 25, "speed": 30, "speed_fan": False, "fill": False, "rest": "#000000"},
        "preparing": {"effect": "wave", "color": "#ffb000", "brightness": 70, "speed": 50, "speed_fan": False, "fill": False, "rest": "#000000"},
        "heating": {"effect": "thermometer", "color": "#ffb000", "brightness": 70, "speed": 50, "speed_fan": False, "fill": False, "rest": "#000000"},
        "printing": {"effect": "static", "color": "#ffffff", "brightness": 80, "speed": 50, "speed_fan": False, "fill": True, "rest": "#101010"},
        "paused": {"effect": "breathing", "color": "#ffb000", "brightness": 70, "speed": 40, "speed_fan": False, "fill": False, "rest": "#000000"},
        "finished": {"effect": "static", "color": "#00c853", "brightness": 80, "speed": 50, "speed_fan": False, "fill": False, "rest": "#000000"},
        "error": {"effect": "breathing", "color": "#ff1a1a", "brightness": 100, "speed": 35, "speed_fan": False, "fill": False, "rest": "#000000"},
    },
}
# Light modes from API.md.
MODES = ("printer", "manual", "music")
# Light data sources from API.md, in picker order.
SOURCES = ("bambu", "ha", "ddp", "none")
# Printer sources that connect a printer. With one of them the light mode must be printer.
CONNECTED = ("bambu", "ha")
# Printer link states that show the printer problem light in printer mode.
PROBLEM_LINKS = ("offline", "auth_failed", "stale")
# The fixed printer problem light: dim magenta breathing at a slow speed.
PROBLEM_PROFILE = {"effect": "breathing", "color": "#ff00c0", "brightness": 35, "speed": 25, "speed_fan": False, "fill": False, "rest": "#000000"}
# The fixed no-data light of printer mode: dim blue breathing while the link connects or the phase is unknown.
UNKNOWN_PROFILE = {"effect": "breathing", "color": "#2870ff", "brightness": 20, "speed": 25, "speed_fan": False, "fill": False, "rest": "#000000"}
# Music effects from API.md, in wire order.
MUSIC_FXS = ("pulse", "level", "beat", "bloom", "rings", "flow", "spark")
# Music palettes from API.md: the profile color, a hue step on each beat, or a drifting rainbow.
MUSIC_PALS = ("fixed", "beat", "rainbow")
# Music profile number fields and their ranges, as the firmware checks them.
MUSIC_RANGES = {"brightness": (0, 100), "speed": (1, 100), "sensitivity": (1, 100)}
# Secret fields per group, replaced by *_set booleans without credentials.
SECRETS = {"wifi": ["password", "ap_password"], "printer": ["access_code"], "ha": ["password"]}
# Main-string effects of Panda Status, in wire order.
STATUS_FXS = ["static", "breathing", "strobe", "wave", "marquee", "color_cycle", "rainbow", "temperature", "thermometer", "cylon"]
# The chase effects that only the ring product offers, in wire order after cylon.
CHASE_FXS = ("chase", "twin_chase", "rainbow_chase")
# The mock products: the /api/info identity and features, the effect lists, and the device defaults, like the product descriptors.
PRODUCTS = {
    "status": {"name": "Panda Status", "project": "panda_status_ng", "hostname": "pandastatus", "ap_ssid": "PandaStatus-DAF0",
               "ha_id": "panda_status", "led_count": 25,
               "features": {"audio": True, "logo": False, "ring": False, "diagnostics": False},
               "effects": STATUS_FXS, "logo_effects": [], "logo_count": 0},
    "jetpack": {"name": "Panda Jetpack", "project": "panda_jetpack_ng", "hostname": "pandajetpack", "ap_ssid": "PandaJetpack-DAF0",
                "ha_id": "panda_jetpack", "led_count": 12,
                "features": {"audio": False, "logo": True, "ring": True, "diagnostics": True},
                "effects": [fx for fx in STATUS_FXS if fx != "cylon"] + list(CHASE_FXS),
                "logo_effects": ["static", "breathing", "strobe", "color_cycle", "rainbow"], "logo_count": 4},
}
# The served product, set from --product at start.
PRODUCT = PRODUCTS["status"]
# Default logo light settings of a product with a logo.
DEFAULT_LOGO = {"power": True, "effect": "static", "color": "#ffffff", "brightness": 50, "speed": 50}
# Logo number fields and their ranges, as the firmware checks them.
LOGO_RANGES = {"brightness": (0, 100), "speed": (1, 100)}
# The firmware gamma 2.2 table: index is the linear value, value is round(255 * (i/255)^2.2).
GAMMA = [round(255 * (i / 255) ** 2.2) for i in range(256)]


def default_light() -> dict:
    """Returns the default light settings of the served product: no music without audio, a logo group with a logo light."""
    L = copy.deepcopy(DEFAULT_LIGHT)  # The light settings to adjust for the product.
    L["led_count"] = PRODUCT["led_count"]
    if not PRODUCT["features"]["audio"]:
        del L["music"], L["idle_music"]
    if PRODUCT["features"]["logo"]:
        L["logo"] = copy.deepcopy(DEFAULT_LOGO)
    return L


def check_profile(p: dict) -> None:
    """Checks a partial light profile from a settings patch. Raises ValueError on a non-object profile, a non-boolean speed_fan, or an
    effect that the product does not offer; like the firmware, it ignores extra keys."""
    if not isinstance(p, dict):
        raise ValueError("A light profile must be an object")
    if "speed_fan" in p and not isinstance(p["speed_fan"], bool):
        raise ValueError("speed_fan must be true or false")
    if "effect" in p and p["effect"] not in PRODUCT["effects"]:
        raise ValueError(f"Effect {p['effect']} is not available on this device")


def check_logo(g) -> None:
    """Checks a partial logo group like the firmware: an object, a logo effect, a #rrggbb color, and whole numbers in range."""
    if not isinstance(g, dict):
        raise ValueError('"logo" must be an object')
    if "power" in g and not isinstance(g["power"], bool):
        raise ValueError("light.logo.power must be true or false")
    if "effect" in g and g["effect"] not in PRODUCT["logo_effects"]:
        raise ValueError("light.logo.effect must be one of: " + ", ".join(PRODUCT["logo_effects"]))
    if "color" in g:
        c = g["color"]
        if not isinstance(c, str) or len(c) != 7 or c[0] != "#" or any(ch not in "0123456789abcdefABCDEF" for ch in c[1:]):
            raise ValueError("light.logo.color must be a color like #ff8800")
    for k, (lo, hi) in LOGO_RANGES.items():
        if k in g:
            v = g[k]
            if isinstance(v, bool) or not isinstance(v, (int, float)) or v != int(v) or not lo <= v <= hi:
                raise ValueError(f"light.logo.{k} must be a whole number from {lo} to {hi}")


def inv_gamma(lin: int) -> int:
    """Returns the command value whose gamma table entry reaches lin, 0 to 255: the firmware inv_gamma."""
    cmd = 0  # The command value that walks up from black.
    while GAMMA[cmd] < lin:
        cmd += 1
    return cmd


def hue_wheel(hue: int) -> list:
    """Returns the firmware hue-wheel color for a hue 0 to 255: six sectors of 43 steps at full saturation and value."""
    sector = hue // 43  # The wheel sector.
    up = (hue - sector * 43) * 255 // 43  # The rising ramp inside the sector.
    down = 255 - up  # The falling ramp inside the sector.
    return [[255, up, 0], [down, 255, 0], [0, 255, up], [0, down, 255], [up, 0, 255]][sector] if sector < 5 else [255, 0, down]


def chase_frame(e: str, base: list, u: float, n: int) -> list:
    """Returns the chase colors of n pixels at the period phase u, 0 to 1, with the firmware Q8 arithmetic, before brightness.
    The head runs from pixel 0 toward the last pixel; twin_chase adds a head half a lap away; rainbow_chase takes the hue of the phase."""
    span = n * 256  # The lap length in Q8 units.
    head = int(u * span)  # The Q8 head position.
    tail = max(2, n // 3)  # The tail length in whole pixels.
    col = hue_wheel(int(u * 256) & 255) if e == "rainbow_chase" else base  # The color of every lit pixel.

    def lvl(i: int, h: int) -> int:
        """Returns the linear level 0 to 255 of pixel i behind the Q8 head h."""
        d = (h - i * 256) % span  # The Q8 distance behind the head.
        return 0 if d >= tail * 256 else (((256 - d // tail) * 255) + 128) // 256

    out = []
    for i in range(n):
        lin = max(lvl(i, head), lvl(i, (head + 128 * n) % span) if e == "twin_chase" else 0)  # The larger level of the heads.
        out.append([v * inv_gamma(lin) / 255 for v in col])
    return out


def mode_error(source: str, mode: str) -> str:
    """Returns the plain error for a light mode that the source does not allow, or "" when the pair is valid.
    A printer source needs mode printer; source ddp needs manual (My color); source none needs manual or music."""
    if source in CONNECTED and mode != "printer":
        return "light.mode must be printer while a printer source is set"
    if source == "ddp" and mode != "manual":
        return "light.mode must be manual while the source is ddp"
    if source not in CONNECTED and mode == "printer":
        return "light.mode must be manual or music while the source is none"
    return ""


def migrate_light(cfg: dict) -> None:
    """Fixes a stored source and mode pair at start, like the planned firmware: a printer source with music becomes printer
    with idle music on, a printer source with manual becomes printer, source ddp with printer or music becomes manual,
    and source none with printer becomes manual."""
    L = cfg["light"]
    if cfg["source"] in CONNECTED and L["mode"] == "music":
        L["mode"] = "printer"
        if "idle_music" in L:
            L["idle_music"] = True
    elif cfg["source"] in CONNECTED and L["mode"] == "manual":
        L["mode"] = "printer"
    elif cfg["source"] == "ddp" and L["mode"] != "manual":
        L["mode"] = "manual"
    elif cfg["source"] not in CONNECTED and L["mode"] == "printer":
        L["mode"] = "manual"


def check_music(m) -> None:
    """Checks a partial music profile like the firmware: an object, a known effect and palette, a #rrggbb color, and whole numbers in range. Extra keys are ignored."""
    if not isinstance(m, dict):
        raise ValueError('"music" must be an object')
    if "effect" in m and m["effect"] not in MUSIC_FXS:
        raise ValueError("light.music.effect must be one of: " + ", ".join(MUSIC_FXS))
    if "palette" in m and m["palette"] not in MUSIC_PALS:
        raise ValueError("light.music.palette must be one of: " + ", ".join(MUSIC_PALS))
    if "color" in m:
        c = m["color"]
        if not isinstance(c, str) or len(c) != 7 or c[0] != "#" or any(ch not in "0123456789abcdefABCDEF" for ch in c[1:]):
            raise ValueError("light.music.color must be a color like #ff8800")
    for k, (lo, hi) in MUSIC_RANGES.items():
        if k in m:
            v = m[k]
            if isinstance(v, bool) or not isinstance(v, (int, float)) or v != int(v) or not lo <= v <= hi:
                raise ValueError(f"light.music.{k} must be a whole number from {lo} to {hi}")


def music_level(t: float, sensitivity: int) -> tuple:
    """Returns a fake (level 0..255, beat count) at time t: a 120 BPM kick that decays, over a slow swell, scaled like the firmware sensitivity."""
    level, beats = music_level_at(t, sensitivity, random.uniform(-12, 12))
    return level, beats


def music_level_at(t: float, sensitivity: int, noise: float = 0.0) -> tuple:
    """Returns the fake (level 0..255, beat count) at time t with a given noise, so the history effects can sample the past without jitter."""
    beats = int(t * 2)  # Beats since start at 2 per second.
    since = t * 2 - beats  # Part of the beat period since the last beat.
    raw = 40 + 50 * (0.5 + 0.5 * math.sin(t * 0.7)) + 150 * math.exp(-since * 6) + noise
    scale = 4 ** ((sensitivity - 50) / 50)  # x0.25 at 1, x1 at 50, x4 at 100.
    return max(0, min(255, int(raw * scale))), beats


def hue_shift(rgb: list, steps: float) -> list:
    """Returns a color with its hue turned by steps of 256 per full turn. Saturation and value stay, like the firmware palette."""
    h, s, v = colorsys.rgb_to_hsv(*(c / 255 for c in rgb))
    return [c * 255 for c in colorsys.hsv_to_rgb((h + steps / 256) % 1, s, v)]


def palette_base(m: dict, t: float, beats: int) -> list:
    """Returns the base color of the music palette at time t after beats beats: fixed, +40 hue steps per beat, or a 16 s rainbow drift plus 16 steps per beat."""
    base = [int(m["color"][i:i + 2], 16) for i in (1, 3, 5)]
    pal = m.get("palette", "fixed")
    if pal == "beat":
        return hue_shift(base, beats * 40)
    if pal == "rainbow":
        return hue_shift(base, t / 16 * 256 + beats * 16)
    return base


def xorshift32(x: int) -> int:
    """Returns the next value of a xorshift32 generator, like the firmware spark effect."""
    x ^= (x << 13) & 0xFFFFFFFF
    x ^= x >> 17
    x ^= (x << 5) & 0xFFFFFFFF
    return x & 0xFFFFFFFF


def eff_speed(prof: dict, fan) -> int:
    """Returns the speed a profile runs at: with speed_fan on and a known fan percent, it rises from speed to 100."""
    s = prof["speed"]
    if not prof.get("speed_fan") or fan is None:
        return s
    return int(s + (100 - s) * max(0, min(100, fan)) / 100 + 0.5)


def rate(speed: int) -> float:
    """Returns the effect cycles per second of a speed, capped at 1 so a strobe never flashes faster than 3 Hz."""
    return min(1.0, 0.15 + speed / 100 * 0.9)


def period_ms(speed: int) -> int:
    """Returns the firmware animation period of a speed in milliseconds, pd_fx_period_ms: 8000 ms at speed 1 down to 500 ms at speed 100.
    The rounded exponential formula reproduces every entry of the firmware k_period_ms table."""
    s = max(1, min(100, int(speed) or 1))  # The clamped speed.
    return int(8000 * (1 / 16) ** ((s - 1) / 99) + 0.5)


def fx_rate(effect: str, speed: int) -> float:
    """Returns the effect cycles per second: one firmware period per lap for the chase effects, the mock rate for the others."""
    return 1000 / period_ms(speed) if effect in CHASE_FXS else rate(speed)


def heater_heating(actual, target, cold: float) -> bool:
    """Returns True when a heater has known readings and is more than 5 deg C under a target above its cold point."""
    return (actual is not None and target is not None
            and math.isfinite(actual) and math.isfinite(target)
            and target > cold and target - actual > 5)


def grad_rgb(k: float) -> list:
    """Returns the temperature bar gradient at position k: pure blue at the first pixel toward pure red at the last, on the 256-step hue wheel."""
    return [v * 255 for v in colorsys.hsv_to_rgb(172 / 256 * (1 - max(0, min(1, k))), 1, 1)]


def defaults(setup: bool) -> dict:
    """Returns a settings document. setup=True gives a fresh device."""
    return {
        "version": 1,
        "device": {"hostname": PRODUCT["hostname"], "lang": "en", "setup_done": not setup},
        "wifi": {"ssid": "" if setup else "Workshop-2G", "password": "" if setup else "secret123", "ap_mode": "auto",
                 "ap_ssid": PRODUCT["ap_ssid"], "ap_password": "987654321", "ap_ip": "192.168.254.1"},
        "source": "bambu",
        "printer": {"name": "" if setup else "Workshop P1S", "serial": "" if setup else "01P00A3B1234567",
                    "ip": "" if setup else "192.168.1.42", "access_code": "" if setup else "12345678",
                    "model": "" if setup else "C12", "auto_address": True},
        "ha": {"enabled": not setup, "host": "" if setup else "192.168.1.10", "port": 1883, "user": "" if setup else "panda",
               "password": "" if setup else "mqttpass", "discovery": True},
        "light": default_light(),
    }


class Mock:
    """Fake device: settings, simulated printer, light frame, log, scans, and timers."""

    follow = False  # True serves the printer data as if another Panda device relayed it.
    stream_hold = False  # True when a fake DDP sender streams to source ddp.
    link_hold = None  # A printer link state to report for a printer source, or None to simulate the link.
    relay_hold = None  # A sharing role to report for a bound Bambu printer, or None for direct (or follow with --follow).

    def __init__(self, setup: bool, phase: str | None, source: str | None = None, mode: str | None = None):
        """Creates the fake device. source and mode seed the stored settings before the start-up migration."""
        self.cfg = defaults(setup)  # Settings with credentials.
        if source:
            self.cfg["source"] = source
        if mode:
            self.cfg["light"]["mode"] = mode
        migrate_light(self.cfg)
        self.fixed_phase = phase  # Phase to hold, or None to cycle.
        self.log = []  # Event log entries.
        self.seq = 0  # Newest log sequence number.
        self.preview = None  # (state, end time) or None.
        self.color_test_until = 0.0  # End time of the color test.
        self.wifi = {"connected": not setup, "error": "", "join_at": 0.0, "drop_at": 0.0, "since": time.monotonic()}  # Station state.
        self.link = "live" if not setup else "off"  # Printer link.
        self.link_at = 0.0  # Time when a pending printer connect finishes.
        self.wait_at = 0.0  # Time when a pending printer connect starts waiting for the first report.
        self.ha = {"connected": not setup, "error": "", "at": 0.0}  # Broker state.
        self.scan_wifi_until = 0.0  # End time of a Wi-Fi scan.
        self.scan_pr_until = 0.0  # End time of a printer scan.
        self.down_until = 0.0  # The fake device is "restarting" until this time.
        self.version = "1.0.0"  # Running firmware version.
        self.build = "20261101-1"  # Running build id.
        self.fx_pos = 0.0  # Effect position: the time integral of the speed rate, so speed changes do not jump.
        self.fx_at = time.monotonic()  # Time of the last effect position update.
        self.beat_seq = 0  # Fake beat counter for GET /api/audio. It only grows.
        self.logo_pos = 0.0  # Logo effect position: the time integral of the logo speed rate.
        self.logo_at = time.monotonic()  # Time of the last logo effect position update.
        self.event("info", f"Started {PRODUCT['name']} 1.0.0")
        if not setup:
            self.event("info", "Connected to Workshop-2G, IP 192.168.1.57")
            self.event("info", "Connected to Workshop P1S at 192.168.1.42")

    def event(self, level: str, msg: str) -> None:
        """Adds one event to the log."""
        self.seq += 1
        self.log.append({"t": int(time.monotonic() - T0), "level": level, "msg": msg, "seq": self.seq})
        del self.log[:-32]

    def settings(self, creds: bool) -> dict:
        """Returns the settings document, with or without credentials."""
        d = copy.deepcopy(self.cfg)
        if not creds:
            for g, keys in SECRETS.items():
                for k in keys:
                    d[g][k + "_set"] = bool(d[g].pop(k))
        return d

    def apply(self, doc: dict) -> list:
        """Merges a partial settings document. Returns the changed groups. Raises ValueError on bad input and then keeps the old settings.
        A source change without light.mode sets the mode: printer for a printer source; manual for ddp; manual for none, or music when it was music."""
        saved = copy.deepcopy(self.cfg)  # Settings before the patch, restored when the patch is refused.
        try:
            changed = self.merge(doc)
            L = self.cfg["light"]
            mode_set = isinstance(doc.get("light"), dict) and "mode" in doc["light"]  # True when the patch names the mode.
            if "source" in changed and not mode_set:
                src = self.cfg["source"]  # The new source.
                if src in CONNECTED:
                    L["mode"] = "printer"
                elif src == "ddp":
                    L["mode"] = "manual"
                else:
                    L["mode"] = "music" if saved["light"]["mode"] == "music" else "manual"
                if L != saved["light"] and "light" not in changed:
                    changed.append("light")
            err = mode_error(self.cfg["source"], L["mode"])
            if err:
                raise ValueError(err)
        except Exception:
            self.cfg = saved
            raise
        self.after_apply(changed)
        return changed

    def merge(self, doc: dict) -> list:
        """Merges a partial settings document into the settings and checks each value. Returns the changed groups."""
        changed = []
        for g, v in doc.items():
            if g == "version":
                continue
            if g not in self.cfg:
                raise ValueError(f"Unknown setting {g}")
            if g == "source":
                if v not in SOURCES:
                    raise ValueError("Unknown source")
                if v != self.cfg["source"]:
                    self.cfg["source"] = v
                    changed.append(g)
                continue
            before = json.dumps(self.cfg[g], sort_keys=True)
            for k, val in v.items():
                if k.endswith("_set"):
                    continue
                if g == "light" and k in ("music", "idle_music") and not PRODUCT["features"]["audio"]:
                    if k == "idle_music" and val is False:
                        continue
                    raise ValueError("This device has no microphone, so music settings are not available")
                if g == "light" and k == "mode" and val == "music" and not PRODUCT["features"]["audio"]:
                    raise ValueError("This device has no microphone, so music mode is not available")
                if g == "light" and k == "logo" and not PRODUCT["features"]["logo"]:
                    raise ValueError("This device has no logo light")
                if k not in self.cfg[g]:
                    raise ValueError(f"Unknown setting {g}.{k}")
                if k in SECRETS.get(g, []) and val == "":
                    continue
                if g == "light" and k == "mode" and val not in MODES:
                    raise ValueError("light.mode must be one of: " + ", ".join(MODES))
                if g == "light" and k == "idle_music" and not isinstance(val, bool):
                    raise ValueError("light.idle_music must be true or false")
                if isinstance(self.cfg[g][k], dict) and k != "states":
                    if k == "manual":
                        check_profile(val)
                    if k == "music":
                        check_music(val)
                    if k == "logo":
                        check_logo(val)
                    self.cfg[g][k].update(val)
                elif k == "states":
                    for s, p in val.items():
                        check_profile(p)
                        self.cfg[g][k][s].update(p)
                else:
                    self.cfg[g][k] = val
            if json.dumps(self.cfg[g], sort_keys=True) != before:
                changed.append(g)
        return changed

    def after_apply(self, changed: list) -> None:
        """Starts the Wi-Fi, printer, and broker reconnects that a saved change needs."""
        now = time.monotonic()
        if "wifi" in changed and self.cfg["wifi"]["ssid"]:
            # Like the device, the old link stays up for about a second after the save.
            self.wifi.update(error="", join_at=now + 4, drop_at=now + 1)
            self.event("info", f"Joining {self.cfg['wifi']['ssid']}")
        if ("printer" in changed or "source" in changed) and self.cfg["source"] == "bambu" and self.cfg["printer"]["serial"]:
            self.link, self.wait_at, self.link_at = "connecting", now + 1, now + 4
        if "source" in changed and self.cfg["source"] == "ha":
            self.link, self.wait_at, self.link_at = "connecting", now + 2, now + 6
        if "ha" in changed:
            self.ha = {"connected": False, "error": "", "at": now + 2}

    def tick(self) -> None:
        """Advances timers: Wi-Fi join, printer connect, broker connect."""
        now = time.monotonic()
        if self.wifi["drop_at"] and now >= self.wifi["drop_at"]:
            self.wifi["drop_at"] = 0
            self.wifi["connected"] = False
        if self.wifi["join_at"] and now >= self.wifi["join_at"]:
            self.wifi["join_at"] = 0
            if self.cfg["wifi"]["password"] == "hangpass":
                pass  # A hanging network: no address and no error, so only the page deadline ends the wait.
            elif self.cfg["wifi"]["password"] == "wrongpass":
                self.wifi["error"] = "Wrong password"
                self.event("warn", f"Could not join {self.cfg['wifi']['ssid']}: wrong password")
            else:
                self.wifi["connected"] = True
                self.wifi["since"] = now
                self.event("info", f"Connected to {self.cfg['wifi']['ssid']}, IP 192.168.1.57")
        if self.wait_at and now >= self.wait_at:
            self.wait_at = 0
            if self.link == "connecting":
                self.link = "waiting"
        if self.link_at and now >= self.link_at:
            self.link_at = 0
            if self.cfg["source"] == "bambu" and self.cfg["printer"]["access_code"] == "00000000":
                self.link = "auth_failed"
                self.event("warn", "The printer refused the access code")
            else:
                self.link = "live"
                self.event("info", "Connected to printer" if self.cfg["source"] == "bambu" else "First status from Home Assistant")
        if self.ha["at"] and now >= self.ha["at"]:
            self.ha["at"] = 0
            if not self.cfg["ha"]["enabled"]:
                self.ha["connected"] = False
            elif self.cfg["ha"]["host"] == "bad":
                self.ha["error"] = "Connection refused"
            else:
                self.ha["connected"] = True
                self.event("info", f"Connected to MQTT broker {self.cfg['ha']['host']}")
        if self.preview and now >= self.preview[1]:
            self.preview = None

    def printer(self) -> dict:
        """Returns the simulated printer part of the state."""
        src = self.cfg["source"]
        t = time.monotonic() - T0
        cycle = int(t // 3) % 60  # Position in a 3-minute print cycle.
        if self.fixed_phase:
            phase = self.fixed_phase
            progress = 47
        else:
            phase = "preparing" if cycle < 4 else "printing" if cycle < 54 else "finished" if cycle < 58 else "idle"
            progress = max(0, min(100, (cycle - 4) * 2)) if phase == "printing" else (100 if phase == "finished" else None)
        # The nozzle heats up during preparing, holds while printing, and cools down after the print.
        ct = t % 180  # Seconds inside the 3-minute print cycle.
        if self.fixed_phase:
            nozzle_target = 220.0 if phase in ("preparing", "printing", "paused") else 0.0
            nozzle = 220.0 if phase in ("preparing", "printing", "paused") else 31.0
        elif phase == "preparing":
            nozzle, nozzle_target = 31 + 189 * min(1, ct / 10), 220.0
        elif phase in ("printing", "paused"):
            nozzle, nozzle_target = 220.0, 220.0
        else:
            nozzle, nozzle_target = max(31, 220 - (ct - 162) * 12), 0.0
        # The bed heats up during preparing and holds while printing, so the mock shows the heating light.
        if self.fixed_phase and phase in ("preparing", "printing", "paused"):
            bed, bed_target = 60.0, 60.0
        elif phase == "preparing":
            bed, bed_target = 28 + 32 * min(1, ct / 12), 60.0
        elif phase in ("printing", "paused"):
            bed, bed_target = 60.0, 60.0
        else:
            bed, bed_target = 28.0, 0.0
        if src != "bambu":
            nozzle, nozzle_target = None, None  # The Home Assistant source supplies no nozzle temperatures.
        p = self.cfg["printer"]
        # Sharing role: a bound Bambu printer is connected directly, or follows another Panda device, or holds a relay phase.
        role = (Mock.relay_hold or ("follow" if Mock.follow else "direct")) if src == "bambu" and p["serial"] else "off"
        # A relay phase without data: the link connects, and a device without Wi-Fi is offline, unless --link holds it.
        phase_link = {"follow_wait": "connecting", "listen": "connecting", "claim": "connecting", "off": "offline"}.get(role) if src == "bambu" and p["serial"] else None
        link = self.link_hold or phase_link or self.link  # The reported link: the held one, the relay phase one, or the simulated one.
        live = link == "live" and src in CONNECTED
        if not live:
            phase = "unknown" if link != "stale" else phase
        active = phase in ("printing", "paused")
        # Part-cooling fan: only the Bambu source reports it. It sweeps 0..100 while printing in Bambu's 0..15 steps.
        fan = None
        if src == "bambu" and link in ("live", "stale"):
            fan = round(round(7.5 + 7.5 * math.sin(2 * math.pi * t / 20)) * 100 / 15) if phase == "printing" else 0
        relay = "follow" if role == "follow_wait" else role  # The wire role: a follower without relay data is still follow.
        # Smoothed signals: a follower knows the relay signal from its packets, and a sharing device knows its own signal.
        relay_rssi = -55 if role == "follow" else None  # The followed relay's smoothed signal in dBm, or None when unknown.
        rssi_smooth = {"follow": -67, "direct": -55}.get(role)  # This device's smoothed signal in dBm, or None when unknown.
        return {
            "source": src, "link": link if src in CONNECTED else "off", "phase": phase if src in CONNECTED else "unknown",
            "progress": progress if active and live else (100 if phase == "finished" else None),
            "remaining_min": int((100 - (progress or 0)) * 1.6) if active else None,
            "layer": int((progress or 0) * 2.4) if active else None, "total_layers": 240 if active else None,
            "nozzle": nozzle, "nozzle_target": nozzle_target,
            "bed": bed, "bed_target": bed_target,
            "fan": fan,
            "stage": 2 if phase == "preparing" else 0, "stage_text": "Bed leveling" if phase == "preparing" else "",
            "error": phase == "failed", "warning": False, "print_error": 0,
            "job": "gridfinity_3x2.3mf" if active or phase in ("preparing", "finished") else "",
            "age_s": 1 if live else None, "full_wait_s": 0,
            "name": p["name"], "model": p["model"], "serial": p["serial"], "ip": p["ip"] or ("192.168.1.42" if p["serial"] else ""),
            "relay": relay, "relay_ip": "192.168.1.60" if role == "follow" else "",
            "relay_rssi": relay_rssi, "rssi_smooth": rssi_smooth,
        }

    def mic(self) -> str:
        """Returns the fake microphone state like the firmware: running with the power on, no restart or update, and music mode or idle music, otherwise off."""
        L = self.cfg["light"]
        if not PRODUCT["features"]["audio"]:
            return "off"
        return "running" if L["power"] and time.monotonic() >= self.down_until and (L["mode"] == "music" or self.idle_music_on()) else "off"

    def idle_music_on(self) -> bool:
        """Returns True when idle music is set: printer mode, a printer source, and light.idle_music on."""
        L = self.cfg["light"]
        return L["mode"] == "printer" and self.cfg["source"] in CONNECTED and L.get("idle_music", False)

    def stream_on(self) -> bool:
        """Returns True while the fake DDP stream drives the bar: source ddp, the power on, no color test or preview, and a sender that streams."""
        L = self.cfg["light"]
        if self.cfg["source"] != "ddp" or not L["power"] or self.preview or time.monotonic() < self.color_test_until:
            return False
        return Mock.stream_hold

    def light_state(self, pr: dict) -> str:
        """Returns the light state like the firmware: idle with a link that is not live, heating while a preparing heater is
        more than 5 deg C under its target, else the profile name of the printer phase."""
        if pr["link"] != "live":
            return "idle"
        state = {"preparing": "preparing", "printing": "printing", "paused": "paused", "finished": "finished", "failed": "error"}.get(pr["phase"], "idle")
        if state == "preparing" and (heater_heating(pr["nozzle"], pr["nozzle_target"], 40) or heater_heating(pr["bed"], pr["bed_target"], 25)):
            return "heating"
        return state

    def frame(self, pr: dict) -> str:
        """Renders the current LED frame as hex rrggbb per LED."""
        L = self.cfg["light"]
        n = L["led_count"]
        t = time.monotonic()
        if t < self.color_test_until:
            third = math.ceil(n / 3)
            return "".join("400000" if i < third else "004000" if i < 2 * third else "000040" for i in range(n))
        if not L["power"]:
            return "000000" * n
        state = self.preview[0] if self.preview else self.light_state(pr)
        # My color (manual) and Music exist only without a printer source, so no printer error can show over them.
        if L["mode"] == "music" and not self.preview:
            return self.music_frame(n, t)
        # A received DDP stream drives the bar with source ddp. Between streams the bar shows My color.
        if self.stream_on():
            return self.stream_frame(n, t)
        printer_mode = L["mode"] == "printer" and not self.preview  # True when the printer status picks the light.
        # A link that is not live already resolved the state to idle, so a retained error or finished phase cannot show here.
        no_data = pr["link"] != "live" or pr["phase"] == "unknown"  # True without fresh printer data.
        if printer_mode and pr["link"] in PROBLEM_LINKS:
            prof = PROBLEM_PROFILE  # A printer link problem shows the magenta problem light.
        elif printer_mode and no_data:
            prof = UNKNOWN_PROFILE  # A connecting link or an unknown phase shows the dim blue light.
        elif printer_mode and self.idle_music_on() and state == "idle":
            # Idle music replaces only the Idle light. A print, a finished print, a printer error, and missing data keep their lights.
            return self.music_frame(n, t)
        else:
            manual = not self.preview and L["mode"] == "manual"  # My color, unless a preview shows.
            prof = L["manual"] if manual else L["states"][state]
        base = [int(prof["color"][i:i + 2], 16) for i in (1, 3, 5)]
        k = prof["brightness"] / 100 * L["brightness"] / 100
        # The effect position grows by the time step times the rate of the effective speed, so a speed change does not jump.
        self.fx_pos += (t - self.fx_at) * fx_rate(prof["effect"], eff_speed(prof, pr["fan"] if pr["link"] == "live" else None))
        self.fx_at = t
        x = self.fx_pos
        pct = pr["progress"] if state == "printing" and pr["progress"] is not None else -1
        # The temperature effects draw the same bar from their own heater and ignore the progress fill.
        e = prof["effect"]  # Effect of the selected profile.
        bed = e == "thermometer"  # True for the bed source, False for the nozzle source.
        cold, fallback = (25.0, 120.0) if bed else (40.0, 300.0)  # The cold point and fallback top of that heater.
        actual = pr["bed"] if bed else pr["nozzle"]  # The actual temperature of that heater.
        target = pr["bed_target"] if bed else pr["nozzle_target"]  # The target temperature of that heater.
        known = pr["link"] == "live" and actual is not None and math.isfinite(actual)  # True when the actual temperature is known.
        top = target if known and target is not None and math.isfinite(target) and target > cold else fallback  # The bar top, from the target or the fallback.
        frac = max(0, min(1, (actual - cold) / (top - cold))) if known else 0.0  # The lit fraction of the bar.
        lit = max(256, int(frac * n * 256)) if known else 0  # The lit length in 1/256 pixel units, at least one pixel.
        full = lit >> 8  # The fully lit pixel count.
        boundary = (lit & 0xff) / 256  # The lit fraction of the boundary pixel.
        rest = [int(prof["rest"][j:j + 2], 16) for j in (1, 3, 5)]  # Color above the fill boundary and of the progress fill.
        chase = chase_frame(e, base, x % 1, n) if e in CHASE_FXS else None  # The chase colors, only for a chase effect.
        out = []
        for i in range(n):
            if chase:
                c = chase[i]
            elif e in ("temperature", "thermometer"):
                level = 0.25 + 0.75 * (0.5 + 0.5 * math.sin(2 * math.pi * (i / n - x)))  # The wave level of this pixel, 0.25 to 1.
                if not known:
                    c = [v * level for v in base]
                else:
                    gc = [v * level for v in grad_rgb((i + 0.5) / n)]  # The waved gradient color of this pixel.
                    if i < full:
                        c = gc
                    elif i == full:
                        c = [gc[j] * boundary + rest[j] * (1 - boundary) for j in range(3)]
                    else:
                        c = rest
            elif e == "breathing":
                c = [v * (0.15 + 0.85 * (0.5 - 0.5 * math.cos(2 * math.pi * x))) for v in base]
            elif e == "strobe":
                c = base if (x * 3) % 1 < 0.5 else [0, 0, 0]
            elif e == "wave":
                c = [v * (0.15 + 0.85 * (0.5 + 0.5 * math.sin(2 * math.pi * (i / n * 1.6 - x)))) for v in base]
            elif e == "marquee":
                c = base if math.floor(i / 3 - x * 6) % 2 == 0 else [v * 0.08 for v in base]
            elif e == "color_cycle":
                c = [v * 255 for v in colorsys.hsv_to_rgb((x * 0.2) % 1, 1, 1)]
            elif e == "rainbow":
                c = [v * 255 for v in colorsys.hsv_to_rgb((i / n - x * 0.25) % 1, 1, 1)]
            elif e == "cylon":
                # Cylon: last: last LED index; s: unfolded head path; h: bouncing head; w: tail length; d: LEDs since the head passed i.
                last = n - 1
                s = (x % 1) * 2 * last
                h = s if s <= last else 2 * last - s
                w = max(1.5, 3 * last / 31)
                d = s - (2 * last - i) if s >= 2 * last - i else (s - i if s >= i else s + i)
                c = [v * max(1 - abs(h - i), math.exp(-3 * d / w)) ** (1 / 2.2) for v in base]
            else:
                c = base
            if prof["fill"] and pct >= 0 and e not in ("temperature", "thermometer") and i >= round(n * pct / 100):
                c = rest
            out.append("".join(f"{max(0, min(255, int(v * k))):02x}" for v in c))
        # The firmware publishes the logical frame before reverse; the status mock keeps its old reversed frame.
        if L["reverse"] and not PRODUCT["features"]["ring"]:
            out.reverse()
        return "".join(out)

    def logo_frame(self) -> str:
        """Renders the logo frame as hex rrggbb per logo pixel from light.logo, independent of the master power, standby, and the printer.
        It is dark during the color test. The effects follow the main frame approximations; brightness is the logo brightness alone."""
        g = self.cfg["light"]["logo"]  # The logo settings.
        n = PRODUCT["logo_count"]  # The logo pixel count.
        t = time.monotonic()
        # The logo position grows by the time step times the rate of the logo speed, so a speed change does not jump.
        self.logo_pos += (t - self.logo_at) * rate(g["speed"])
        self.logo_at = t
        x = self.logo_pos
        if not g["power"] or t < self.color_test_until:
            return "000000" * n
        base = [int(g["color"][i:i + 2], 16) for i in (1, 3, 5)]  # The logo color.
        k = g["brightness"] / 100  # The logo brightness factor.
        e = g["effect"]  # The logo effect.
        out = []
        for i in range(n):
            if e == "breathing":
                c = [v * (0.15 + 0.85 * (0.5 - 0.5 * math.cos(2 * math.pi * x))) for v in base]
            elif e == "strobe":
                c = base if (x * 3) % 1 < 0.5 else [0, 0, 0]
            elif e == "color_cycle":
                c = [v * 255 for v in colorsys.hsv_to_rgb((x * 0.2) % 1, 1, 1)]
            elif e == "rainbow":
                c = [v * 255 for v in colorsys.hsv_to_rgb((i / n - x * 0.25) % 1, 1, 1)]
            else:
                c = base
            out.append("".join(f"{max(0, min(255, int(v * k))):02x}" for v in c))
        return "".join(out)

    def stream_frame(self, n: int, t: float) -> str:
        """Renders a fake DDP frame: a moving rainbow at the master brightness, without the profile brightness, like the firmware stream plan."""
        L = self.cfg["light"]
        k = L["brightness"] / 100  # Master brightness. Profile brightness does not apply to a stream.
        out = []  # The pixels as hex rrggbb.
        for i in range(n):
            c = colorsys.hsv_to_rgb((i / n + t * 0.15) % 1, 1, 1)  # The sender's color for pixel i.
            out.append("".join(f"{max(0, min(255, int(v * 255 * k))):02x}" for v in c))
        # The ring product publishes the logical frame and the UI applies reverse; the status mock keeps its old reversed frame.
        if L["reverse"] and not PRODUCT["features"]["ring"]:
            out.reverse()
        return "".join(out)

    def music_frame(self, n: int, t: float) -> str:
        """Renders a rough music frame from the fake level in the palette base color. Center-out effects mirror about the strip center. A 20% glow of the base color stays on every pixel, as in the firmware."""
        L = self.cfg["light"]
        m = L["music"]
        tm = t - T0  # Mock time in seconds, the clock of the fake sound.
        sens = m["sensitivity"]
        level, beats = music_level(tm, sens)
        base = palette_base(m, tm, beats)
        k = m["brightness"] / 100 * L["brightness"] / 100
        f = max(0.2, level / 255)
        e = m["effect"]  # Music effect name.
        half = (n + 1) // 2  # Distinct distances from the center: the middle pixel, or the two middle pixels, is distance 0.
        speed = m["speed"]  # Release speed, 1 to 100. The rings and flow effects also use it for their travel speed.
        glow = [v * 0.2 for v in base]  # The glow floor: 20% of the base color on every pixel.
        spark = self.spark_frame(n, tm, m) if e == "spark" else None  # Spark colors per pixel, only for the spark effect.
        out = []
        for i in range(n):
            d = int(abs(i - (n - 1) / 2))  # Distance from the center, mirrored to both ends.
            if e == "level":
                c = base if i < round(n * level / 255) else [v * 0.2 for v in base]
            elif e == "beat":
                since = tm * 2 - beats  # Part of the beat period since the last beat: a flash that falls by the release speed.
                c = [v * math.exp(-since * (2 + speed / 10)) for v in base]
            elif e == "bloom":
                # A level bar from the center out, a partial boundary pixel, and a peak that holds about 0.5 s and falls.
                lit = level / 255 * half  # Lit distance from the center, with a fraction for the boundary pixel.
                peak = max(music_level_at(tm - j * 0.05, sens)[0] for j in range(11)) / 255 * half  # Highest lit distance of the last 0.5 s.
                hue = hue_shift(base, 60 * d / max(1, half - 1))  # Base hue at the center, +60 steps at the ends.
                a = 1.0 if d < int(lit) else (lit - int(lit) if d == int(lit) else 0.0)  # Pixel brightness factor.
                if d == max(0, math.ceil(peak) - 1):
                    a = 1.0
                c = [v * a for v in hue]
            elif e == "rings":
                # A ring per beat from the center to both ends: 600 ms at speed 1, 250 ms at speed 100. At most 4 rings live.
                travel = 0.6 - 0.35 * (speed - 1) / 99  # Seconds from the center to the ends.
                c = [0.0, 0.0, 0.0]
                for b in range(beats, beats - 4, -1):
                    age = tm - b / 2  # Seconds since the ring of beat b started.
                    if b < 0 or age < 0 or age > travel:
                        continue
                    r = age / travel * max(1, half - 1)  # Ring center distance.
                    # Ring brightness: a soft 2-pixel band that fades as it travels, at least 50% of the level at birth.
                    a = max(0.0, 1 - abs(d - r) / 1.5) * (1 - age / travel) * max(0.5, music_level_at(b / 2, sens)[0] / 255)
                    rc = palette_base(m, b / 2, b)  # Ring color: the base color at its birth.
                    c = [max(c[j], rc[j] * a) for j in range(3)]
            elif e == "flow":
                # A history stream: the center shows the current loudness, older values move out at 10 to 30 pixels per second.
                rate_px = 10 + 20 * (speed - 1) / 99  # Push rate in pixels per second.
                lv = level if d == 0 else music_level_at(tm - d / rate_px, sens)[0]  # Loudness that reached this distance.
                c = [v * lv / 255 for v in hue_shift(base, lv * 170 / 255)]
            elif e == "spark":
                c = spark[i]
            else:
                c = [v * f for v in base]
            c = [max(c[j], glow[j]) for j in range(3)]
            out.append("".join(f"{max(0, min(255, int(v * k))):02x}" for v in c))
        if L["reverse"]:
            out.reverse()
        return "".join(out)

    def spark_frame(self, n: int, tm: float, m: dict) -> list:
        """Returns n spark colors: it replays the last frames at 30 fps, each spawning level / 64 sparks plus 6 on a new beat, from a xorshift32 seeded by the frame number."""
        fps = 30  # Render rate of the firmware.
        fade = 1 - (0.04 + 0.16 * m["speed"] / 100)  # Per-frame fade from the release speed.
        span = int(math.log(0.03) / math.log(fade)) + 1  # Frames until a spark is too dim to see.
        now = int(tm * fps)  # Current frame number.
        buf = [[0.0, 0.0, 0.0] for _ in range(n)]  # Spark colors per pixel.
        for fr in range(max(0, now - span), now + 1):
            ft = fr / fps  # Time of frame fr.
            lv, beats = music_level_at(ft, m["sensitivity"])  # Level and beat count at frame fr.
            count = lv // 64 + (6 if beats != int((fr - 1) / fps * 2) else 0)  # Sparks born in frame fr.
            x = (fr * 2654435761) & 0xFFFFFFFF or 1  # Generator state, seeded by the frame number so each call repeats.
            a = fade ** (now - fr)  # Brightness left of a spark born in frame fr.
            for _ in range(count):
                x = xorshift32(x)
                pos = x % n  # Spark pixel.
                x = xorshift32(x)
                col = hue_shift(palette_base(m, ft, beats), (x % 97) - 48)  # Base hue plus a random offset within 48 steps.
                buf[pos] = [max(buf[pos][j], col[j] * a) for j in range(3)]
        return buf

    def state(self) -> dict:
        """Returns the state document."""
        self.tick()
        pr = self.printer()
        now = time.monotonic()
        L = self.cfg["light"]
        w = self.cfg["wifi"]
        light = {"power": L["power"], "standby": False, "state": self.light_state(pr), "finish_hold": self.light_state(pr) == "finished",
                 "preview": {"state": self.preview[0], "left_s": math.ceil(self.preview[1] - now)} if self.preview else None,
                 "color_test": now < self.color_test_until, "mic": self.mic(), "stream": self.stream_on(), "frame": self.frame(pr)}  # The light part.
        if not PRODUCT["features"]["audio"]:
            del light["mic"]  # A product without audio omits the microphone state.
        if PRODUCT["features"]["logo"]:
            light["logo_frame"] = self.logo_frame()
        return {
            "uptime_s": int(now - T0),
            "printer": pr,
            "light": light,
            "wifi": {"configured": bool(w["ssid"]), "connected": self.wifi["connected"], "ssid": w["ssid"] if self.wifi["connected"] else "",
                     "ip": "192.168.1.57" if self.wifi["connected"] else "", "rssi": -52 if self.wifi["connected"] else 0,
                     "since_s": int(self.wifi["since"] - T0) if self.wifi["connected"] else None,
                     "error": self.wifi["error"], "ap_on": not self.wifi["connected"] or w["ap_mode"] == "always",
                     "ap_ip": w["ap_ip"], "ap_ssid": w["ap_ssid"]},
            "ha": {"enabled": self.cfg["ha"]["enabled"], "connected": self.ha["connected"] and self.cfg["ha"]["enabled"],
                   "error": self.ha["error"], "base": f"{PRODUCT['ha_id']}/188b0eafdaf0"},
            "setup_done": self.cfg["device"]["setup_done"],
            "log_seq": self.seq,
        }

    def command(self, c: dict) -> None:
        """Runs one command. Raises ValueError on bad input."""
        name = c.get("cmd")
        now = time.monotonic()
        if name == "power":
            self.cfg["light"]["power"] = bool(c.get("on"))
        elif name == "preview":
            if c.get("state") not in DEFAULT_LIGHT["states"] or not 1 <= int(c.get("seconds", 0)) <= 60:
                raise ValueError("Unknown state or time")
            self.preview = (c["state"], now + int(c["seconds"]))
        elif name == "preview_stop":
            self.preview, self.color_test_until = None, 0
        elif name == "color_test":
            self.color_test_until = now + 15
        elif name == "wifi_scan":
            self.scan_wifi_until = now + 2.5
        elif name == "wifi_retry":
            if not self.cfg["wifi"]["ssid"]:
                raise ValueError("no Wi-Fi network is saved")
            if not self.wifi["connected"] and not self.wifi["join_at"]:
                self.wifi.update(error="", join_at=now + 4)
                self.event("info", f"Joining {self.cfg['wifi']['ssid']} (retry)")
        elif name == "printer_scan":
            self.scan_pr_until = now + 4
        elif name == "refresh":
            self.event("info", "Asked the printer for a full report")
        elif name == "lighting_reset":
            self.cfg["light"] = default_light()
            migrate_light(self.cfg)  # The default mode is printer; source none and source ddp need My color (manual).
            self.event("info", "Light settings reset")
        elif name == "factory_reset":
            self.__init__(True, self.fixed_phase)
            self.down_until = now + 5
        elif name in ("restart", "boot_inactive"):
            self.event("info", "Restart")
            self.down_until = now + 5
        elif name == "log_clear":
            self.log.clear()
        else:
            raise ValueError("Unknown command")


# The fake device.
MOCK: Mock


def ws_frame(text: str) -> bytes:
    """Encodes one unmasked WebSocket text frame."""
    data = text.encode()
    n = len(data)
    head = bytes([0x81]) + (bytes([n]) if n < 126 else bytes([126]) + struct.pack(">H", n) if n < 65536 else bytes([127]) + struct.pack(">Q", n))
    return head + data


class Handler(BaseHTTPRequestHandler):
    """Serves the page, the fake API, the WebSocket, and OTA."""

    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        """Keeps the console quiet except for errors."""

    def send_json(self, code: int, obj) -> None:
        """Sends a JSON answer."""
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def down(self) -> bool:
        """Answers 503 while the fake device restarts. Returns True when it did."""
        if time.monotonic() < MOCK.down_until:
            self.send_json(503, {"ok": False, "error": "restarting"})
            return True
        return False

    def body(self) -> bytes:
        """Reads the request body."""
        return self.rfile.read(int(self.headers.get("Content-Length") or 0))

    def do_GET(self):
        """Handles GET requests."""
        u = urlparse(self.path)
        if u.path == "/":
            data = PAGE.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Encoding", "gzip")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)
            return
        if u.path == "/ws":
            self.websocket()
            return
        if self.down():
            return
        with LOCK:
            now = time.monotonic()
            if u.path == "/api/state":
                return self.send_json(200, MOCK.state())
            if u.path == "/api/settings":
                return self.send_json(200, MOCK.settings(parse_qs(u.query).get("credentials") == ["1"]))
            if u.path == "/api/info":
                return self.send_json(200, {"product": PRODUCT["name"], "version": MOCK.version, "project": PRODUCT["project"],
                                            "features": PRODUCT["features"], "effects": PRODUCT["effects"],
                                            "logo_effects": PRODUCT["logo_effects"], "logo_count": PRODUCT["logo_count"],
                                            "build": MOCK.build, "idf": "v5.5.5", "mac": "18:8b:0e:af:da:f0", "chip": "ESP32-C3 rev 0.4",
                                            "running": "app0", "safe_mode": False, "inactive": {"label": "app1", "project": "panda_status", "version": "V2.0.0",
                                                                            "valid": True, "is_stock": True},
                                            "web": {"ws_clients": 1, "ws_send_fails": 0, "work_max_ms": 12}})
            if u.path == "/api/log":
                return self.send_json(200, {"seq": MOCK.seq, "events": [{k: e[k] for k in ("t", "level", "msg")} for e in MOCK.log]})
            if u.path == "/api/audio" and not PRODUCT["features"]["audio"]:
                return self.send_json(404, {"ok": False, "error": "This device has no microphone"})
            if u.path == "/api/audio":
                # Bring-up diagnostics in the docs/API.md "Audio diagnostics" shape. gain_db and reset are ignored and the statistics stay static.
                # level and beat_seq move only while the fake microphone runs (music mode with the power on).
                running = MOCK.mic() == "running"
                level, beats = music_level(now - T0, MOCK.cfg["light"]["music"]["sensitivity"]) if running else (0, 0)
                MOCK.beat_seq = max(MOCK.beat_seq, beats) if running else MOCK.beat_seq
                chan = {"dc": -12, "rms": 41, "rms_dbfs": -58.0, "rms_min": 18, "rms_min_dbfs": -65.2, "rms_max": 2900,
                        "rms_max_dbfs": -21.1, "peak": 160, "peak_max": 14100, "clips": 0}
                return self.send_json(200, {"stage": "running" if running else "idle", "error": "", "i2c_found": ["0x18"], "chip_id": "0x8311", "chip_ver": 0,
                                            "gain_db": 24, "level": level, "beat_seq": MOCK.beat_seq, "rate_hz": 16000, "window_s": 12.5, "rate_measured_hz": 16000, "blocks": 781,
                                            "read_errors": 0, "proc_us_last": 410, "proc_us_max": 690, "block_us": 16000,
                                            "channels": [dict(chan, slot="left"), dict(chan, slot="right", dc=0, rms=0, rms_dbfs=-96.0, rms_min=0,
                                                                                     rms_min_dbfs=-96.0, rms_max=0, rms_max_dbfs=-96.0,
                                                                                     peak=0, peak_max=0)],
                                            "heap_free": 98000, "heap_min": 71000, "stack_free": 2400})
            if u.path == "/api/wifi/scan":
                busy = now < MOCK.scan_wifi_until
                nets = [] if busy else [{"ssid": "Workshop-2G", "rssi": -48, "secure": True}, {"ssid": "HomeNet", "rssi": -61, "secure": True},
                                         {"ssid": "Garage_IoT", "rssi": -70, "secure": True}, {"ssid": "Guest", "rssi": -74, "secure": False},
                                         {"ssid": "HomeNet", "rssi": -80, "secure": True}, {"ssid": "", "rssi": -85, "secure": True}]
                return self.send_json(200, {"busy": busy, "networks": nets})
            if u.path == "/api/printers":
                busy = now < MOCK.scan_pr_until
                prs = [] if busy else [{"serial": "01P00A3B1234567", "ip": "192.168.1.42", "model": "C12", "name": "Workshop P1S"},
                                        {"serial": "03919A3B0400123", "ip": "192.168.1.77", "model": "N2S", "name": "A1 mini"}]
                return self.send_json(200, {"busy": busy, "printers": prs})
        self.send_json(404, {"ok": False, "error": "Not found"})

    def do_POST(self):
        """Handles POST requests."""
        u = urlparse(self.path)
        if u.path == "/ota":
            data = self.body()
            if self.headers.get("OTA-Type") != "ota_fw":
                return self.send_json(400, {"ok": False, "error": "Missing OTA-Type ota_fw"})
            if not data or data[0] != 0xE9:
                return self.send_json(400, {"ok": False, "error": "Not an app image"})
            with LOCK:
                MOCK.version, MOCK.build = "1.0.1", f"20261101-{random.randint(2, 99)}"
                MOCK.event("info", f"Firmware update written, {len(data)} bytes")
                MOCK.down_until = time.monotonic() + 5
            return self.send_json(200, {"ok": True, "restart_ms": 1500})
        if self.down():
            return
        try:
            doc = json.loads(self.body() or b"{}")
        except ValueError:
            return self.send_json(400, {"ok": False, "error": "Not JSON"})
        with LOCK:
            try:
                if u.path == "/api/settings":
                    changed = MOCK.apply(doc)
                    return self.send_json(200, {"ok": True, "changed": changed})
                if u.path == "/api/command":
                    MOCK.command(doc)
                    return self.send_json(200, {"ok": True})
            except (ValueError, KeyError, TypeError, AttributeError) as e:
                return self.send_json(400, {"ok": False, "error": str(e)})
        self.send_json(404, {"ok": False, "error": "Not found"})

    def websocket(self):
        """Upgrades to a WebSocket and sends state and log messages until the client goes away."""
        if ARGS.no_ws or time.monotonic() < MOCK.down_until:
            return self.send_json(503, {"ok": False, "error": "WebSocket off"})
        key = self.headers.get("Sec-WebSocket-Key", "")
        acc = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", acc)
        self.end_headers()
        self.wfile.flush()
        sock = self.connection
        alive = threading.Event()
        alive.set()

        def reader():
            """Reads client frames and stops on close or end of stream."""
            try:
                while alive.is_set():
                    if not sock.recv(1024):
                        break
            except OSError:
                pass
            alive.clear()

        threading.Thread(target=reader, daemon=True).start()
        try:
            with LOCK:
                st = MOCK.state()
                sock.sendall(ws_frame(json.dumps({"type": "state", **st})))
                sock.sendall(ws_frame(json.dumps({"type": "log", "seq": MOCK.seq, "events": [{k: e[k] for k in ("t", "level", "msg")} for e in MOCK.log]})))
                sent_seq = MOCK.seq
            while alive.is_set():
                time.sleep(0.5)
                if time.monotonic() < MOCK.down_until:
                    break
                with LOCK:
                    st = MOCK.state()
                    new = [e for e in MOCK.log if e["seq"] > sent_seq]
                    seq = MOCK.seq
                sock.sendall(ws_frame(json.dumps({"type": "state", **st})))
                if new or seq < sent_seq:
                    sock.sendall(ws_frame(json.dumps({"type": "log", "seq": seq, "events": [{k: e[k] for k in ("t", "level", "msg")} for e in new]})))
                    sent_seq = seq
        except OSError:
            pass
        alive.clear()
        try:
            sock.sendall(b"\x88\x00")
            sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.close_connection = True


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--product", choices=list(PRODUCTS), default="status", help="the mock product; jetpack has a ring, a logo light, and no audio")
    ap.add_argument("--setup", action="store_true", help="start as a fresh device that needs setup")
    ap.add_argument("--no-ws", action="store_true", help="refuse WebSocket connections to test polling")
    ap.add_argument("--phase", choices=["idle", "preparing", "printing", "paused", "finished", "failed"], help="hold one printer phase")
    ap.add_argument("--source", choices=list(SOURCES), help="stored light data source before the start-up migration")
    ap.add_argument("--mode", choices=list(MODES), help="stored light mode before the start-up migration")
    ap.add_argument("--follow", action="store_true", help="simulate a device that gets printer data from another Panda device")
    ap.add_argument("--stream", choices=["on"], help="hold the fake DDP stream of source ddp on; without it no sender streams")
    ap.add_argument("--relay", choices=["direct", "follow", "follow_wait", "listen", "claim", "off"], help="hold the sharing role of a bound Bambu printer")
    ap.add_argument("--link", choices=["connecting", "waiting", "stale", "offline", "auth_failed"], help="hold the printer link of a printer source")
    ARGS = ap.parse_args()
    PRODUCT = PRODUCTS[ARGS.product]
    Mock.follow = ARGS.follow
    Mock.stream_hold = ARGS.stream == "on"
    Mock.link_hold = ARGS.link
    Mock.relay_hold = ARGS.relay
    MOCK = Mock(ARGS.setup, ARGS.phase, ARGS.source, ARGS.mode)
    print(f"{PRODUCT['name']} mock on http://127.0.0.1:{ARGS.port}/")
    ThreadingHTTPServer(("127.0.0.1", ARGS.port), Handler).serve_forever()
