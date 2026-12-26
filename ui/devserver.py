#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Local mock of the Panda Status device API for testing the web UI in a browser.

Usage: python3 ui/devserver.py [--port 8080] [--product status|jetpack|pwr|breath] [--setup] [--no-ws] [--phase printing] [--source none]
                               [--mode music] [--stream on] [--link offline] [--relay follow] [--warning 0C00-0100-0003-0001]
                               [--pwr-scenario tripped] [--pwr-safe-mode] [--touch-pair-after 8] [--ap-clients 0] [--manual-clock]

It serves the UI bundle of the product family (run `bun run build` in ui/ first): components/pd_common/www/light/index.html.gz
for the light products, components/pd_common/www/power/index.html.gz for --product pwr, and
components/pd_common/www/heater/index.html.gz for --product breath. It fakes the HTTP API, the WebSocket
/ws, and POST /ota from docs/API.md. It keeps all data in memory.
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
--product pwr serves the Panda PWR power family of products/pwr/API.md: the power state and settings, the power commands with their
200, 202, 400, 404, 409, and 503 answers, the 60 s power history, the Touch link, and the setup flow, with no light or printer
documents. The light options do not apply to it, and the light products answer 404 for the power history.
--pwr-scenario selects a development fixture: normal, meter-unavailable, meter-stale, meter-zero, tripped, alerts,
persist-failed, touch-binding, touch-lost, channel-conflict, touch-http, ota, pending, busy, expired, owner-unavailable, trip-first, or
unbind-persist-failed. touch-http holds the ESP-NOW link lost with a channel conflict while the fake Touch sends its HTTP poll every
60 s, so the Touch stays reachable. The fixtures are not API routes. --pwr-safe-mode serves the recovery page and the restricted
safe-mode route table. --touch-pair-after sets when the fake Touch answers a bind window. --ap-clients sets the clients on the hotspot,
which hold an auto hotspot open after setup. The mock models the status codes and the route table, not the radio, the meter, or
hardware timing. A valid POST /cmd frame and GET /get_power record an HTTP contact of the Touch, which keeps power.touch.reachable true
for 180 s. --manual-clock runs the power timers on a clock that only POST /__test/advance moves, by a JSON body of the form
{"seconds": 1}, so a host test can pass a timer without a wait. That route exists only with this flag.
--product breath serves the Panda Breath native heater firmware of products/breath/API.md: the heater and printer state members, the
heater settings member and printer section, GET /api/heater/history and /api/heater/faults, the heater commands, setup, and OTA. It
refuses the power commands and the power routes. --breath-scenario selects a heater fixture (UI contract 14), for
example auto-heating, hold-pause, relay-rev3, fault-driver, or dry-running; it is refused for the other products.
Power test hooks: Wi-Fi password "wrongpass" fails to join, "hangpass" never answers, and broker host "bad" is not reachable.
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

# The directory of the built UI bundles, one subdirectory per product family: light and power.
WWW = Path(__file__).resolve().parent.parent / "components" / "pd_common" / "www"
# Lock for all mock data.
LOCK = threading.RLock()
# Commands that cannot overlap a pending restart or firmware upload.
RESTART_COMMANDS = ("restart", "boot_inactive", "factory_reset")
# Start time for up time.
T0 = time.monotonic()
# Default light profiles from API.md.
DEFAULT_LIGHT = {
    "power": True, "mode": "printer", "idle_music": False, "brightness": 50, "reverse": False,
    "standby_min": 120, "finish_hold_min": 15, "finish_until_next": False, "led_count": 25, "color_order": "GRB", "current_ma": 600,
    "manual": {"effect": "static", "color": "#ffffff", "brightness": 100, "speed": 50, "speed_fan": False, "fill": False, "rest": "#000000"},
    "music": {"effect": "pulse", "palette": "fixed", "color": "#00b0ff", "brightness": 100, "speed": 50, "sensitivity": 50},
    "states": {
        "idle": {"effect": "lagoon", "color": "#126cef", "brightness": 35, "speed": 50, "speed_fan": False, "fill": False, "rest": "#000000"},
        "preparing": {"effect": "lagoon", "color": "#126cef", "brightness": 70, "speed": 50, "speed_fan": False, "fill": False, "rest": "#000000"},
        "heating": {"effect": "dual_heat", "color": "#35b5ff", "brightness": 70, "speed": 50, "speed_fan": False, "fill": False, "rest": "#000000"},
        "printing": {"effect": "lagoon", "color": "#126cef", "brightness": 80, "speed": 50, "speed_fan": False, "fill": True, "rest": "#000000"},
        "paused": {"effect": "lagoon", "color": "#126cef", "brightness": 70, "speed": 50, "speed_fan": False, "fill": True, "rest": "#000000"},
        "finished": {"effect": "lagoon", "color": "#126cef", "brightness": 80, "speed": 50, "speed_fan": False, "fill": False, "rest": "#000000"},
        "error": {"effect": "lagoon", "color": "#126cef", "brightness": 100, "speed": 50, "speed_fan": False, "fill": False, "rest": "#000000"},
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
# Theme palettes in firmware order.
PALETTES = {
    "lagoon": [(18, 108, 239), (0, 230, 221), (135, 255, 206)],
    "sunset": [(190, 52, 137), (255, 113, 80), (255, 218, 141)],
    "arcade": [(170, 80, 255), (80, 100, 255), (0, 238, 255)],
    "prism": [(252, 84, 137), (255, 204, 57), (64, 255, 199), (33, 136, 255), (193, 103, 255)],
}
# New effects available on both products.
THEME_FXS = [*PALETTES, "dual_heat"]
# Original main-string effects of Panda Status.
STATUS_FXS = ["static", "breathing", "strobe", "wave", "marquee", "color_cycle", "rainbow", "temperature", "thermometer", "cylon"]
# The chase effects that only the ring product offers, in wire order after cylon.
CHASE_FXS = ("chase", "twin_chase", "rainbow_chase")
# The mock products: the /api/info identity and features, the effect lists, and the device defaults, like the product descriptors.
PRODUCTS = {
    "status": {"name": "Panda Status", "project": "panda_status_open", "hostname": "pandastatus", "ap_ssid": "PandaStatus-DAF0",
               "ha_id": "panda_status", "led_count": 25,
               "features": {"audio": True, "logo": False, "ring": False, "diagnostics": False, "light": True, "power": False, "touch": False},
               "effects": STATUS_FXS + THEME_FXS, "logo_effects": [], "logo_count": 0},
    "jetpack": {"name": "Panda Jetpack", "project": "panda_jetpack_open", "hostname": "pandajetpack", "ap_ssid": "PandaJetpack-DAF0",
                "ha_id": "panda_jetpack", "led_count": 12,
                "features": {"audio": False, "logo": True, "ring": True, "diagnostics": True, "light": True, "power": False, "touch": False},
                "effects": [fx for fx in STATUS_FXS if fx != "cylon"] + list(CHASE_FXS) + THEME_FXS,
                "logo_effects": ["static", "breathing", "strobe", "color_cycle", "rainbow", "match_theme", "sweep", "reveal"], "logo_count": 4},
    # The power family has no light members: /api/info carries the core identity and the family flags only (see PowerMock.info()).
    "pwr": {"name": "Panda PWR", "project": "panda_pwr_open", "hostname": "pandapwr", "ap_ssid": "PandaPWR-DAF0",
            "ha_id": "panda_pwr", "led_count": 0,
            "features": {"diagnostics": False, "light": False, "power": True, "touch": True},
            "effects": [], "logo_effects": [], "logo_count": 0},
    # The heater family has core documents only: /api/info carries the core identity and the family flags.
    "breath": {"name": "Panda Breath", "project": "panda_breath_open", "hostname": "pandabreath", "ap_ssid": "PandaBreath-DAF0",
               "ha_id": "panda_breath", "led_count": 0,
               "features": {"audio": False, "logo": False, "ring": False, "diagnostics": False, "light": False, "power": False,
                            "touch": False, "heater": True},
               "effects": [], "logo_effects": [], "logo_count": 0},
}
# The served product, set from --product at start.
PRODUCT = PRODUCTS["status"]


def page_path(family: str) -> Path:
    """Returns the built UI bundle of a product family, light, power, or heater, like the firmware embeds www/<family>/index.html.gz."""
    return WWW / family / "index.html.gz"


# Default logo light settings of a product with a logo.
DEFAULT_LOGO = {"power": True, "effect": "match_theme", "color": "#ffffff", "brightness": 50, "speed": 50}
# Logo number fields and their ranges, as the firmware checks them.
LOGO_RANGES = {"brightness": (0, 100), "speed": (1, 100)}
# Top-level light number fields and their ranges, as docs/API.md lists them. standby_min also refuses 1 to 4 (see Mock.merge).
LIGHT_RANGES = {"brightness": (0, 100), "standby_min": (0, 240), "finish_hold_min": (0, 240), "led_count": (1, 100), "current_ma": (100, 1200)}
# Profile number fields and their ranges, as docs/API.md lists them.
PROFILE_RANGES = {"brightness": (0, 100), "speed": (1, 100)}
# The light.color_order names of docs/API.md.
COLOR_ORDERS = ("GRB", "RGB", "BRG", "RBG", "GBR", "BGR")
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


def check_whole(name: str, v, lo: int, hi: int) -> None:
    """Raises ValueError unless v is a whole number from lo to hi; a boolean or a string is refused."""
    if isinstance(v, bool) or not isinstance(v, (int, float)) or v != int(v) or not lo <= v <= hi:
        raise ValueError(f"{name} must be a whole number from {lo} to {hi}")


def check_profile(p: dict) -> None:
    """Checks a partial light profile from a settings patch. Raises ValueError on a non-object profile, a non-boolean speed_fan, an
    effect that the product does not offer, or a brightness or speed out of range; like the firmware, it ignores extra keys."""
    if not isinstance(p, dict):
        raise ValueError("A light profile must be an object")
    if "speed_fan" in p and not isinstance(p["speed_fan"], bool):
        raise ValueError("speed_fan must be true or false")
    if "effect" in p and p["effect"] not in PRODUCT["effects"]:
        raise ValueError(f"Effect {p['effect']} is not available on this device")
    for k, (lo, hi) in PROFILE_RANGES.items():
        if k in p:
            check_whole(f"profile {k}", p[k], lo, hi)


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
    A printer source needs mode printer; source ddp needs manual (Custom color); source none needs manual or music."""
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


def heat_fraction(pr: dict, key: str) -> float | None:
    """Return progress for one live heater with an active target."""
    actual, target = pr[key], pr[key + "_target"]  # Current and requested temperatures.
    if (pr["link"] != "live" or actual is None or target is None or not math.isfinite(actual)
            or not math.isfinite(target) or target <= (25 if key == "bed" else 40)):
        return None
    return max(0, min(1, (actual - 25) / (target - 25)))


def dual_heat(pr: dict, n: int, ring: bool, x: float) -> list:
    """Fill from the ends or bottom toward the white ready marker."""
    sides = (heat_fraction(pr, "bed"), heat_fraction(pr, "nozzle"))  # Independent heater ratios.
    width = (n - 1) // 2  # Pixels per heater.
    off = (18, 25, 33)  # Dim track behind the heater progress.
    pixels = [off] * n  # Missing channels show only the track.
    for side, color in enumerate(((53, 181, 255), (255, 135, 51))):
        if sides[side] is None:
            continue
        for i in range(width):
            remaining = sides[side] * width - i  # Fill at the current pixel.
            level = max(.25 if not i else 0, min(1, remaining))  # Keep a cold heater visible.
            edge = 0 if sides[side] == 1 else max(0, 1 - abs(remaining - 1)) * (.54 - .24 * math.cos(x * math.tau))  # Moving tip.
            pos = (width - i if side else n - width + i) if ring else (n - 1 - i if side else i)  # Logical LED.
            pixels[pos] = [bg + level * (v + (255 - v) * edge - bg) for bg, v in zip(off, color)]
    if ring and n % 2 == 0:
        pixels[n // 2] = (69, 83, 105)
    for i in ([0] if ring else range(width, n - width)):
        pixels[i] = (244, 255, 254) if sides == (1, 1) else (21, 28, 36)
    return pixels


def theme_pixel(effect: str, state: str, i: int, n: int, x: float, age: float) -> list:
    """Approximate the palette and state animation on the mock device."""
    palette = PALETTES[effect]  # Gradient stops.
    u = i / max(1, n - 1)  # Position on the bar or ring.
    wave = .5 - .5 * math.cos(math.tau * (x - u * (2 if effect == "arcade" else 1)))  # Moving highlight.
    if state == "paused":
        return [v * (.74 - .26 * math.cos(math.tau * x)) for v in (255, 167, 33)]
    if state == "error":
        return [v * (.675 + .325 * math.cos(math.tau * x)) for v in (255, 35, 35)]
    if state == "finished":
        d = u if PRODUCT["features"]["ring"] else abs(2 * u - 1)  # Distance from the sweep origin.
        return [v + (w - v) * max(0, 1 - abs(age * 1.1 - d - .15) * 4) for v, w in zip((24, 212, 117), palette[-1])]
    if state == "idle":
        u = .5 + .44 * math.sin(x + (0 if PRODUCT["features"]["ring"] else u * 3))
    stop = (u - x / 7) % 1 * len(palette) if effect == "prism" else u * (len(palette) - 1)  # Gradient position.
    if effect == "arcade" and state == "printing":
        stop = i % 3
    a, b = palette[int(stop)], palette[(int(stop) + 1) % len(palette)]  # Adjacent colors.
    level = .12 + .88 * wave ** 3 if state in ("preparing", "heating") else .8 + .2 * wave  # Animation intensity.
    if state == "idle":
        level = .365 - .145 * math.cos(math.tau * x / 2.5)
    return [(v + (w - v) * (stop % 1)) * level for v, w in zip(a, b)]


def grad_rgb(k: float) -> list:
    """Returns the temperature bar gradient at position k: pure blue at the first pixel toward pure red at the last, on the 256-step hue wheel."""
    return [v * 255 for v in colorsys.hsv_to_rgb(172 / 256 * (1 - max(0, min(1, k))), 1, 1)]


def clear_log(m) -> None:
    """Keep the counter for the next append and send a zero cursor to clients with old events."""
    if m.seq:
        m.cleared_seq, m.seq = m.seq, 0
        m.log.clear()


def reset_cfg_seq(m) -> None:
    """Starts the settings sequence of a mock at 0 for its current settings, as a firmware boot does."""
    m.cfg_seq = 0  # The state member cfg_seq.
    m.cfg_text = json.dumps(m.cfg, sort_keys=True)  # The settings that the sequence last counted.


def track_cfg_seq(m) -> int:
    """Returns the cfg_seq member of a state document. It increases once when the stored settings changed since the last state
    document, whatever path changed them: a settings save, a command, or a fixture. A restart starts it at 0 again."""
    text = json.dumps(m.cfg, sort_keys=True)  # The settings now.
    if text != m.cfg_text:
        m.cfg_text = text
        m.cfg_seq += 1
    return m.cfg_seq


def core_defaults(setup: bool, product: str) -> dict:
    """Returns the core settings members (version, device, wifi, ha) of a power or heater mock with the API.md defaults and the
    hostname and hotspot name of the product. setup=True gives a fresh device; otherwise it has a saved network and a broker."""
    p = PRODUCTS[product]  # The product descriptor.
    return {
        "version": 1,
        "device": {"hostname": p["hostname"], "lang": "en", "setup_done": not setup},
        "wifi": {"ssid": "" if setup else "Workshop-2G", "password": "" if setup else "secret123", "ap_mode": "auto",
                 "ap_ssid": p["ap_ssid"], "ap_password": "987654321", "ap_ip": "192.168.254.1"},
        "ha": {"enabled": not setup, "host": "" if setup else "192.168.1.10", "port": 1883, "user": "" if setup else "panda",
               "password": "" if setup else "mqttpass", "discovery": True},
    }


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
    warning_hold = None  # An HMS code to report as a live warning, "" for a warning without a code, or None for no warning.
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
        reset_cfg_seq(self)
        self.fixed_phase = phase  # Phase to hold, or None to cycle.
        self.log = []  # Event log entries.
        self.seq = 0  # Newest log sequence number.
        self.cleared_seq = 0  # Highest sequence removed by log_clear.
        self.preview = None  # (state, end time) or None.
        self.color_test_until = 0.0  # End time of the color test.
        self.hold_at = None  # Start time of the running finished hold, or None.
        self.hold_prev = ""  # Printer phase of the previous hold update.
        self.job_seen = False  # True after an active job, which a finished hold needs.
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
        self.display_state = None  # Last displayed state, including previews.
        self.state_at = self.fx_at  # Start of the finish animation.
        self.beat_seq = 0  # Fake beat counter for GET /api/audio. It only grows.
        self.logo_pos = 0.0  # Logo effect position: the time integral of the logo speed rate.
        self.logo_at = time.monotonic()  # Time of the last logo effect position update.
        self.event("info", f"Started {PRODUCT['name']} 1.0.0")
        if not setup:
            self.event("info", "Connected to Workshop-2G, IP 192.168.1.57")
            self.event("info", "Connected to Workshop P1S at 192.168.1.42")

    def event(self, level: str, msg: str) -> None:
        """Adds one event to the log."""
        self.seq = max(self.seq, self.cleared_seq) + 1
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
        for key in doc:
            if key not in LIGHT_SETTING_ROOTS:
                raise ValueError(f"{key} is not a setting of this product")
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
            if g == "light" and not PRODUCT["features"]["audio"]:
                # Firmware order: mode music, then idle_music on, then a music group. idle_music false is accepted.
                if v.get("mode") == "music":
                    raise ValueError("light.mode cannot be music: this product has no microphone")
                if v.get("idle_music", False) is not False:
                    raise ValueError("light.idle_music cannot be on: this product has no microphone")
                if "music" in v:
                    raise ValueError("light.music is not available: this product has no microphone")
            for k, val in v.items():
                if k.endswith("_set"):
                    continue
                if g == "light" and k == "idle_music" and not PRODUCT["features"]["audio"]:
                    continue  # Only false reaches here; the product has no idle_music setting to store.
                if g == "light" and k == "logo" and not PRODUCT["features"]["logo"]:
                    raise ValueError("This device has no logo light")
                if k not in self.cfg[g]:
                    raise ValueError(f"Unknown setting {g}.{k}")
                if k in SECRETS.get(g, []) and val == "":
                    continue
                if g == "light" and k == "mode" and val not in MODES:
                    raise ValueError("light.mode must be one of: " + ", ".join(MODES))
                if g == "light" and k in ("idle_music", "finish_until_next") and not isinstance(val, bool):
                    raise ValueError(f"light.{k} must be true or false")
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
                    if g == "light" and k in LIGHT_RANGES:
                        check_whole(f"light.{k}", val, *LIGHT_RANGES[k])
                        if k == "standby_min" and 0 < val < 5:
                            raise ValueError("light.standby_min must be 0 (off) or 5 to 240")
                    if g == "light" and k == "color_order" and val not in COLOR_ORDERS:
                        raise ValueError("light.color_order must be one of: " + ", ".join(COLOR_ORDERS))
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
                self.event("warn", "Printer rejected the access code. Check Printer access code")
            else:
                self.link = "live"
                self.event("info", "Connected to printer" if self.cfg["source"] == "bambu" else "First status from Home Assistant")
        if self.ha["at"] and now >= self.ha["at"]:
            self.ha["at"] = 0
            if not self.cfg["ha"]["enabled"]:
                self.ha["connected"] = False
            elif self.cfg["ha"]["host"] == "bad":
                self.ha["error"] = "Broker refused the connection"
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
            bed, bed_target = 28 + 32 * min(1, ct / 9), 60.0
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
            "error": phase == "failed", "warning": self.warning_hold is not None,
            "warning_code": (self.warning_hold or None) if src == "bambu" else None, "print_error": 0x0300800A if phase == "failed" else 0,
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

    def update_hold(self, pr: dict, now: float) -> None:
        """Tracks the finished hold like the firmware: it starts on the change to finished after an active job and ends on the next
        job, an error, another light mode, or the time limit of the current settings. A phase held by --phase finished always holds."""
        L = self.cfg["light"]
        phase = pr["phase"]
        if self.fixed_phase:
            self.hold_at = (self.hold_at or now) if phase == "finished" else None
            return
        until_next, limit = L["finish_until_next"], L["finish_hold_min"] * 60
        if phase in ("preparing", "printing", "paused"):
            self.job_seen, self.hold_at = True, None
        elif L["mode"] != "printer" or pr["error"]:
            self.hold_at = None
        elif self.hold_at is not None and not until_next and now - self.hold_at >= limit:
            self.hold_at = None
        elif self.hold_at is None and self.hold_prev != "finished" and phase == "finished" and self.job_seen and (until_next or limit > 0):
            self.hold_at = now
        self.hold_prev = phase

    def light_state(self, pr: dict) -> str:
        """Keep dual heat visible through readiness."""
        if pr["link"] != "live":
            return "idle"
        if self.hold_at is not None:
            return "finished"
        state = {"preparing": "preparing", "printing": "printing", "paused": "paused", "failed": "error"}.get(pr["phase"], "idle")
        if state == "preparing":
            dual = self.cfg["light"]["states"]["heating"]["effect"] == "dual_heat"  # Show readiness at target.
            for key in ("bed", "nozzle"):
                if heat_fraction(pr, key) is not None and (dual or pr[key + "_target"] - pr[key] > 5):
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
        # Custom color (manual) and Music exist only without a printer source, so no printer error can show over them.
        if L["mode"] == "music" and not self.preview:
            return self.music_frame(n, t)
        # A received DDP stream drives the bar with source ddp. Between streams the bar shows the custom color.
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
            manual = not self.preview and L["mode"] == "manual"  # The custom color, unless a preview shows.
            prof = L["manual"] if manual else L["states"][state]
        base = [int(prof["color"][i:i + 2], 16) for i in (1, 3, 5)]
        k = prof["brightness"] / 100 * L["brightness"] / 100
        # The effect position grows by the time step times the rate of the effective speed, so a speed change does not jump.
        self.fx_pos += (t - self.fx_at) * fx_rate(prof["effect"], eff_speed(prof, pr["fan"] if pr["link"] == "live" else None))
        self.fx_at = t
        x = self.fx_pos
        pct = pr["progress"] if pr["link"] == "live" and state in ("printing", "paused") and pr["progress"] is not None else -1
        # The temperature effects draw the same bar from their own heater and ignore the progress fill.
        e = prof["effect"]  # Effect of the selected profile.
        heat = dual_heat(pr, n, PRODUCT["features"]["ring"], x) if e == "dual_heat" else None  # Both heater readings.
        if e in PALETTES and prof is L["manual"]:
            state = "printing"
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
        if e in PALETTES:
            rest = (39, 29, 18) if state == "paused" else [v * .19 for v in PALETTES[e][0]]
        chase = chase_frame(e, base, x % 1, n) if e in CHASE_FXS else None  # The chase colors, only for a chase effect.
        out = []
        for i in range(n):
            if heat:
                c = heat[i]
            elif e in PALETTES:
                c = theme_pixel(e, state, i, n, x, t - self.state_at)
            elif chase:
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
            if prof["fill"] and pct >= 0 and e not in ("temperature", "thermometer", "dual_heat"):
                fraction = max(0, min(1, n * pct / 100 - i))  # Partial boundary pixel.
                c = [v * fraction + w * (1 - fraction) for v, w in zip(c, rest)]
            out.append("".join(f"{max(0, min(255, int(v * k))):02x}" for v in c))
        # The firmware publishes the logical frame before reverse; the status mock keeps its old reversed frame.
        if e != "dual_heat" and L["reverse"] and not PRODUCT["features"]["ring"]:
            out.reverse()
        return "".join(out)

    def logo_frame(self) -> str:
        """Render the four letters, including the current printer state in Match theme."""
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
        if e == "match_theme":
            theme = self.cfg["light"]["states"]["printing"]["effect"]  # Custom profiles fall back to Lagoon.
            base = PALETTES.get(theme, PALETTES["lagoon"])[1]
            e = {"sunset": "sunset", "arcade": "reveal", "prism": "rainbow"}.get(theme, "sweep")
            if self.display_state == "heating":
                e, k = "static", k * (.445 - .045 * math.cos(math.tau * x))
            elif self.display_state == "paused":
                e, base, k = "static", (255, 175, 50), k * (.52 - .12 * math.cos(math.tau * x))
            elif self.display_state == "error":
                e, base = "static", (142, 28, 28)
            elif self.display_state == "finished":
                e, base = "finished", (76, 255, 170)
            elif self.display_state != "idle":
                k *= .78
        elif e in ("sweep", "reveal") and self.display_state not in ("idle", "finished"):
            k *= .78
        out = []
        for i in range(n):
            if e == "finished":
                c = [v * (1 if t - self.state_at > (i + 1) * .18 else .12) for v in base]
            elif e == "sunset":
                c = theme_pixel("sunset", "idle", 0, 1, x, 0)
            elif e in ("sweep", "reveal"):
                pos = x % 1 * 4  # Position in the letter sequence.
                level = .55 + .45 * max(0, 1 - abs(pos * 1.55 - 1 - i))  # Moving highlight.
                if e == "reveal":
                    level = .24 + .76 * max(0, min(1, (pos - .31 * i) * 6)) * min(1, (4 - pos) * 2)
                c = [v * level for v in base]
            elif e == "breathing":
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
        self.update_hold(pr, now)
        state = self.preview[0] if self.preview else self.light_state(pr)  # Displayed printer profile.
        if state != self.display_state:
            self.display_state, self.state_at = state, now
        light = {"power": L["power"], "standby": False, "state": state, "finish_hold": self.hold_at is not None,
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
            "cfg_seq": track_cfg_seq(self),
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
            migrate_light(self.cfg)  # The default mode is printer; source none and source ddp need the custom color (manual).
            self.event("info", "Light settings reset")
        elif name == "factory_reset":
            self.__init__(True, self.fixed_phase)
            self.down_until = now + 5
        elif name in ("restart", "boot_inactive"):
            self.event("info", "Restart")
            self.down_until = now + 5
            reset_cfg_seq(self)
        elif name == "log_clear":
            clear_log(self)
        else:
            raise ValueError("Unknown command")


# ---------------------------------------------------------------------------------------------------------------------
# Power family mock (--product pwr): products/pwr/API.md. It shares no light or printer document with the light Mock.
# ---------------------------------------------------------------------------------------------------------------------

# The wire text of the three persistence failures of a command, as pwr_result_text() words them.
PWR_PERSIST_TEXT = "persist_failed: the output changed but the record was not saved, retrying"
# The text of a Touch unbind that left the stored peer record in place.
PWR_ERASE_TEXT = "the Touch is unbound at runtime, but removing its stored record is pending; a restart can restore it"
# The Touch error text that goes with a pending record erase.
PWR_TOUCH_ERASE_ERROR = "Touch unbound; record removal pending, a reboot can restore the old peer"
# The Touch error text of a lost ESP-NOW link (pwr_touch_error_text, PWR_TOUCH_ERR_LOST).
PWR_TOUCH_LOST_ERROR = "Touch link lost"
# The Touch error text of a channel conflict (pwr_touch_error_text, PWR_TOUCH_ERR_CONFLICT).
PWR_TOUCH_CONFLICT_ERROR = "Touch channel differs from Wi-Fi"
# Seconds that one HTTP contact of the Touch keeps it reachable (PWR_TOUCH_HTTP_PRESENT_US): three times its 1-minute HTTP cadence.
PWR_TOUCH_HTTP_PRESENT = 180.0
# Client address of the fake Touch of the touch-http fixture, as the device learns it from a valid POST /cmd.
PWR_TOUCH_HTTP_FIXTURE_IP = "10.0.0.9"
# Seconds between the HTTP polls of the fake Touch of the touch-http fixture: the observed cadence of POST /cmd and GET /get_power.
PWR_TOUCH_HTTP_EVERY = 60.0
# The highest AA command number that the frame parser accepts; the stock parser rejects the numbers above it.
PWR_AA_CMD_MAX = 8
# The commands with a stock HTTP handler. Cmd 1, 6, and 7 have no HTTP node, so POST /cmd answers pwr_failed.
PWR_HTTP_CMDS = (2, 3, 4, 5, 8)
# The largest countdown duration and explicit start duration in seconds: the full u32 of the stock config field.
PWR_DUR_MAX = 4294967295
# The stock bind window in seconds: one advertisement every 200 ms while the radio visits the country channels.
PWR_TOUCH_BIND_WINDOW = 20.0
# The largest app image of the PWR slots in bytes.
PWR_APP_MAX = 0x140000
# The synthetic Touch peer address of the fixtures. It is a locally administered address, not a real device.
PWR_PEER = "02:50:41:4e:44:41"
# The cmd 3 auto power-off limits that the fake Touch sends once it links: bed 25 °C with its switch off, nozzle 50 °C with it on.
PWR_TOUCH_LIMITS = {"bed": {"c": 25, "on": False}, "nozzle": {"c": 50, "on": True}}
# Seconds that the hotspot of an auto setup waits before it comes on after the station went down (AP_ON_DELAY_US).
PWR_AP_ON_DELAY = 15.0
# Seconds of quiet that the hotspot keeps after an IP address or a client (AP_OFF_DELAY_US).
PWR_AP_OFF_DELAY = 30.0
# Entries of the power history ring: one per second for the last 60 s (GET /api/power/history).
PWR_HISTORY_LEN = 60
# The deterministic fixtures of --pwr-scenario, in help order.
PWR_SCENARIOS = ("normal", "meter-unavailable", "meter-stale", "meter-zero", "tripped", "alerts", "persist-failed", "touch-binding",
                 "touch-lost", "channel-conflict", "touch-http", "ota", "pending", "busy", "expired", "owner-unavailable",
                 "trip-first", "unbind-persist-failed")
# The commands that the power owner runs, as the HTTP layer admits them.
PWR_OWNER_COMMANDS = ("relay_set", "usb1_set", "follow_set", "auto_off_set", "countdown_start", "countdown_pause",
                      "countdown_cancel", "energy_reset", "protect_trip", "protect_profile_reset", "touch_bind_start",
                      "touch_unbind")
# The commands that need a boolean "on" member.
PWR_ON_COMMANDS = ("relay_set", "usb1_set", "follow_set", "auto_off_set")
# Root settings members of the light family, which a power build refuses by key presence.
LIGHT_SETTING_ROOTS = ("version", "device", "wifi", "ha", "source", "printer", "light")
PWR_SETTING_ROOTS = ("version", "device", "wifi", "ha", "pwr")
# The small recovery page of the safe-mode fixture. It is not the shared UI.
PWR_SAFE_PAGE = ("<!doctype html><html><head><meta charset=utf-8><title>Panda PWR recovery</title></head><body><h1>Recovery mode</h1>"
                 "<p>The power switch started in safe mode (mock fixture). Upload a firmware file to repair it.</p>"
                 "<input type=file id=f accept=.bin> <button id=u>Upload</button> <button id=r>Restart</button> "
                 "<button id=b>Boot other slot</button></body></html>")


class MockHttpError(Exception):
    """An HTTP error answer of the power mock: the status and the plain message that the firmware sends."""

    def __init__(self, status: int, message: str):
        """Creates the error from an HTTP status and its message."""
        super().__init__(message)
        self.status = status  # The HTTP status code.
        self.message = message  # The text of the error member.


def pwr_crc16(data: bytes) -> int:
    """Returns the CRC-16/MODBUS (init FFFF, reflected A001) of data, as the Panda Touch AA frame uses it."""
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def pwr_aa_frame(cmd: int, payload: bytes) -> bytes:
    """Builds one AA frame: head, cmd, length, payload, CRC low byte first, tail 5A A5."""
    crc = pwr_crc16(bytes([cmd, len(payload)]) + payload)
    return bytes([0xAA, cmd, len(payload)]) + payload + bytes([crc & 0xFF, crc >> 8, 0x5A, 0xA5])


def pwr_aa_http_buffer(raw: bytes) -> bytes:
    """Returns the body with the stock zero backing bytes after it. POST /cmd zeroes its 4096-byte buffer before the read, so a
    declared CRC position beyond a short body reads zero, not undefined memory (U2)."""
    return raw + bytes(260 - len(raw)) if len(raw) < 260 else raw


def pwr_aa_http_decode(raw: bytes) -> int:
    """Returns the AA command number of a body that the stock HTTP parser accepts, or -1. The parser uses the body length modulo
    256 (stock 0x42005efa), reads the tail at that length, and checks the CRC at the declared payload length (0x42007e64).
    It does not require the body length to equal the declared frame length."""
    n = len(raw) & 0xFF  # The truncated parser length.
    buf = pwr_aa_http_buffer(raw)  # Body plus the zeroed stock backing bytes.
    if n <= 6 or buf[0] != 0xAA:
        return -1
    if buf[n - 2] != 0x5A or buf[n - 1] != 0xA5:
        return -1
    cmd = buf[1]
    if cmd > PWR_AA_CMD_MAX:
        return -1
    plen = buf[2]
    crc = pwr_crc16(buf[1:plen + 3])
    if buf[plen + 3] != (crc & 0xFF) or buf[plen + 4] != (crc >> 8):
        return -1
    return cmd


def pwr_http_handler_result(cmd: int, raw: bytes) -> int:
    """Returns the stock HTTP handler result for an accepted frame: 0 success, -1 refusal. The payload checks are those of the
    stock HTTP table: cmd 2 and 3 need a 2-byte payload, cmd 4 a 4-byte payload, cmd 5 the actual length 7, and cmd 8 the
    declared length 103. Commands without an HTTP node answer -1."""
    if cmd not in PWR_HTTP_CMDS:
        return -1
    buf = pwr_aa_http_buffer(raw)  # Body plus the zeroed stock backing bytes.
    plen = buf[2]
    if cmd == 2 or cmd == 3:
        if plen != 2:
            return -1
        sel, val = buf[3], buf[4]
        if cmd == 3:
            return 0 if sel <= 1 else -1
        if sel > 4:
            return 0 if val <= 1 else -1
        return 0 if sel == 2 or val <= 1 else -1
    if cmd == 4:
        return 0 if plen == 4 else -1
    if cmd == 5:
        return 0 if (len(raw) & 0xFF) == 7 else -1
    if cmd == 8:
        return 0 if plen == 0x67 else -1
    return -1


def pwr_reject_constant(name: str):
    """Refuses the NaN and Infinity literals that Python accepts and the firmware JSON parser does not."""
    raise ValueError(name)


def pwr_defaults(setup: bool) -> dict:
    """Returns the settings document of a power device with the API.md defaults. setup=True gives a fresh device; otherwise the
    device has a saved network and a broker, as a configured unit, and keeps every pwr default. The document has no pwr.touch
    member: the firmware validates and ignores it in a patch and no longer reports it."""
    return {
        **core_defaults(setup, "pwr"),
        "pwr": {"relay_boot": "last", "usb1_follow": False, "auto_off": False, "countdown_s": 60,
                "protect": {"limit_w": None, "limit_s": 30, "sustained_w": None, "sustained_min": 20, "meter_fail_off": True}},
    }


def pwr_section(parent: dict, key: str):
    """Returns the object member key of parent, or None when it is absent. Raises ValueError for a member that is not an object."""
    if key not in parent:
        return None
    if not isinstance(parent[key], dict):
        raise ValueError(f'"{key}" must be an object')
    return parent[key]


def pwr_is_number(v) -> bool:
    """Returns True for a finite JSON number. A boolean is not a number."""
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v)


def pwr_whole(v):
    """Returns a whole-valued number as an int, so JSON shows 5 and not 5.0."""
    return int(v) if isinstance(v, float) and v == math.floor(v) else v


def pwr_bool(sec: dict, pre: str, key: str, cur):
    """Returns the boolean member key of sec, or cur when absent. Raises ValueError for another type."""
    if key not in sec:
        return cur
    if not isinstance(sec[key], bool):
        raise ValueError(f"{pre}{key} must be true or false")
    return sec[key]


def pwr_uint(sec: dict, pre: str, key: str, lo: int, hi: int, cur):
    """Returns the whole number member key of sec in lo..hi, or cur when absent. Raises ValueError for a fraction, a non-number, or a
    value out of range, like the firmware rd_uint."""
    if key not in sec:
        return cur
    v = sec[key]
    if not pwr_is_number(v) or v != math.floor(v) or not lo <= v <= hi:
        raise ValueError(f"{pre}{key} must be a whole number from {lo} to {hi}")
    return int(v)


def pwr_limit(sec: dict, pre: str, key: str, cur):
    """Returns the protection power member key of sec: None (off) or a finite number 10..3000, or cur when absent."""
    if key not in sec:
        return cur
    v = sec[key]
    if v is None:
        return None
    if not pwr_is_number(v) or not 10 <= v <= 3000:
        raise ValueError(f"{pre}{key} must be null or a number from 10 to 3000")
    return pwr_whole(v)


def pwr_enum(sec: dict, pre: str, key: str, names: tuple, cur):
    """Returns the member key of sec when it is one of names, or cur when absent. Raises ValueError otherwise."""
    if key not in sec:
        return cur
    if not isinstance(sec[key], str) or sec[key] not in names:
        raise ValueError(f"{pre}{key} must be one of: " + ", ".join(names))
    return sec[key]


def pwr_text(sec: dict, pre: str, key: str, cap: int, minlen: int, cur, allow_empty: bool = False, secret: bool = False):
    """Returns the text member key of sec, or cur when absent. cap is the buffer size, so the text holds at most cap - 1 characters.
    A secret keeps cur for an empty text. Raises ValueError for the firmware codec reasons."""
    if key not in sec:
        return cur
    v = sec[key]
    if not isinstance(v, str):
        raise ValueError(f"{pre}{key} must be text")
    if secret and v == "":
        return cur
    if len(v.encode()) >= cap:
        raise ValueError(f"{pre}{key} is too long (at most {cap - 1} characters)")
    if v == "" and allow_empty:
        return ""
    if len(v) < minlen:
        raise ValueError(f"{pre}{key} needs at least {minlen} characters")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in v):
        raise ValueError(f"{pre}{key} contains a control character")
    return v


def pwr_ipv4(sec: dict, pre: str, key: str, cur):
    """Returns the IPv4 member key of sec (empty allowed), or cur when absent. Raises ValueError for another text."""
    v = pwr_text(sec, pre, key, 16, 0, cur, allow_empty=True)
    if v and (v.count(".") != 3 or any(not p.isdigit() or int(p) > 255 or (len(p) > 1 and p[0] == "0") for p in v.split("."))):
        raise ValueError(f"{pre}{key} must be an IPv4 address such as 192.168.1.20")
    return v


def core_patch(cfg: dict, doc, roots: tuple) -> None:
    """Applies the core members of a settings patch (version, device, wifi, ha) to cfg in place, in the order and with the rules of
    the firmware, and refuses a root member outside roots. Raises ValueError with the firmware message on the first bad member. The
    caller passes a copy, because cfg can be partly changed on failure."""
    if not isinstance(doc, dict):
        raise ValueError("Settings must be a JSON object")
    if "version" in doc:
        ver = doc["version"]
        if not pwr_is_number(ver) or ver != math.floor(ver) or not 0 <= ver <= 100000:
            raise ValueError("version must be a whole number from 0 to 100000")
        if ver != 1:
            raise ValueError(f"This settings file version ({int(ver)}) is not supported")
    sec = pwr_section(doc, "device")
    if sec is not None:
        d = cfg["device"]  # The device group of the candidate.
        d["hostname"] = pwr_text(sec, "device.", "hostname", 32, 1, d["hostname"])
        if not d["hostname"] or any(not (ch.isascii() and (ch.isalnum() or ch == "-")) for ch in d["hostname"]):
            raise ValueError("device.hostname may use letters, digits, and hyphens only")
        d["lang"] = pwr_enum(sec, "device.", "lang", ("en", "zh"), d["lang"])
        d["setup_done"] = pwr_bool(sec, "device.", "setup_done", d["setup_done"])
    sec = pwr_section(doc, "wifi")
    if sec is not None:
        w = cfg["wifi"]  # The Wi-Fi group of the candidate.
        old = w["ssid"]  # The station network before the patch.
        w["ssid"] = pwr_text(sec, "wifi.", "ssid", 33, 0, w["ssid"], allow_empty=True)
        if w["ssid"] != old and not (isinstance(sec.get("password"), str) and sec["password"]):
            w["password"] = ""  # A new network without a new password is an open network.
        w["password"] = pwr_text(sec, "wifi.", "password", 65, 8, w["password"], secret=True)
        w["ap_mode"] = pwr_enum(sec, "wifi.", "ap_mode", ("auto", "always", "off"), w["ap_mode"])
        w["ap_ssid"] = pwr_text(sec, "wifi.", "ap_ssid", 33, 1, w["ap_ssid"])
        w["ap_password"] = pwr_text(sec, "wifi.", "ap_password", 64, 8, w["ap_password"], secret=True)
        w["ap_ip"] = pwr_ipv4(sec, "wifi.", "ap_ip", w["ap_ip"]) or "192.168.254.1"
    for key in doc:
        if key not in roots:  # Key presence decides, even for null or an empty value.
            raise ValueError(f"{key} is not a setting of this product")
    sec = pwr_section(doc, "ha")
    if sec is not None:
        h = cfg["ha"]  # The broker group of the candidate.
        h["enabled"] = pwr_bool(sec, "ha.", "enabled", h["enabled"])
        h["host"] = pwr_text(sec, "ha.", "host", 64, 0, h["host"], allow_empty=True)
        h["port"] = pwr_uint(sec, "ha.", "port", 1, 65535, h["port"])
        h["user"] = pwr_text(sec, "ha.", "user", 64, 0, h["user"], allow_empty=True)
        h["password"] = pwr_text(sec, "ha.", "password", 65, 1, h["password"], secret=True)
        h["discovery"] = pwr_bool(sec, "ha.", "discovery", h["discovery"])
    if cfg["ha"]["enabled"] and not cfg["ha"]["host"]:
        raise ValueError("ha.host is needed when Home Assistant is enabled")
    cfg["version"] = 1


def pwr_patch(cfg: dict, doc) -> None:
    """Applies a power settings patch to cfg in place: the core members, then the pwr member. pwr.touch.link_priority is checked
    and ignored, as the firmware does. Raises ValueError with the firmware message on the first bad member."""
    core_patch(cfg, doc, PWR_SETTING_ROOTS)
    sec = pwr_section(doc, "pwr")
    if sec is not None:
        p = cfg["pwr"]  # The power group of the candidate.
        p["relay_boot"] = pwr_enum(sec, "pwr.", "relay_boot", ("off", "on", "last"), p["relay_boot"])
        p["usb1_follow"] = pwr_bool(sec, "pwr.", "usb1_follow", p["usb1_follow"])
        p["auto_off"] = pwr_bool(sec, "pwr.", "auto_off", p["auto_off"])
        p["countdown_s"] = pwr_uint(sec, "pwr.", "countdown_s", 0, PWR_DUR_MAX, p["countdown_s"])
        t = pwr_section(sec, "touch")
        if t is not None:
            pwr_enum(t, "pwr.touch.", "link_priority", ("wifi", "touch"), "wifi")  # Checked, then ignored.
        r = pwr_section(sec, "protect")
        if r is not None:
            q = p["protect"]  # The protection group of the candidate.
            q["limit_w"] = pwr_limit(r, "pwr.protect.", "limit_w", q["limit_w"])
            q["limit_s"] = pwr_uint(r, "pwr.protect.", "limit_s", 5, 600, q["limit_s"])
            q["sustained_w"] = pwr_limit(r, "pwr.protect.", "sustained_w", q["sustained_w"])
            q["sustained_min"] = pwr_uint(r, "pwr.protect.", "sustained_min", 1, 240, q["sustained_min"])
            q["meter_fail_off"] = pwr_bool(r, "pwr.protect.", "meter_fail_off", q["meter_fail_off"])
            # meter_fail_min is a removed member: the firmware ignores it in a patch with any value, so the mock leaves it alone.


def core_changed_groups(old: dict, new: dict) -> list:
    """Returns the core change groups between two settings documents, in the firmware order: device, wifi, ha."""
    return [g for g in ("device", "wifi", "ha") if old[g] != new[g]]


def pwr_changed_groups(old: dict, new: dict) -> list:
    """Returns the change groups between two power settings documents, in the firmware order: device, wifi, ha, power."""
    return core_changed_groups(old, new) + (["power"] if old["pwr"] != new["pwr"] else [])


def pwr_num(v, scale: float):
    """Rounds a wire number to a scale (10, 100, 1000, ...) like the firmware, or passes None through."""
    return None if v is None else pwr_whole(round(v * scale) / scale)


class TestClock:
    """A manual clock of the power mock that only a test request moves, so a host test passes a timer without a wait."""

    def __init__(self):
        self.t = 0.0  # The current manual time in seconds.

    def __call__(self) -> float:
        """Returns the current manual time."""
        return self.t

    def advance(self, seconds: float) -> None:
        """Moves the manual time forward by seconds."""
        self.t += seconds


class CoreMock:
    """Shared core of the power and heater mocks: the clock, the log, the Wi-Fi station and hotspot, the broker, the core settings
    members, the core commands, the restart, the settings sequence, and the manual test clock. A family mock adds its settings
    member, its state members, its commands, and its restart work through the family hooks."""

    FAMILY = ""  # The UI bundle family that / serves; each family mock sets it.
    APP_MAX = 0  # The largest app image that POST /ota accepts; each family mock sets it.
    PRODUCT_KEY = ""  # The PRODUCTS key of the family mock, for the product name and the defaults.
    HA_BASE = ""  # The Home Assistant topic base of the state document, as the firmware writes it.
    SECRETS = (("wifi", ("password", "ap_password")), ("ha", ("password",)))  # Secret members per group, *_set without credentials.

    def __init__(self, setup: bool, clock, safe_mode: bool = False):
        """Creates the core of a fake device with the defaults of its family. setup=True gives a fresh device; clock is a monotonic
        clock in seconds that a test can replace; safe_mode serves the recovery fixture."""
        self.clock = clock  # The monotonic clock of every timer.
        self.t0 = clock()  # Start time for the up time.
        self.safe_mode = safe_mode  # True serves the recovery page and the restricted route table.
        self.cfg = self.defaults(setup)  # Settings with credentials.
        reset_cfg_seq(self)
        self.log = []  # Event log entries.
        self.seq = 0  # Newest log sequence number.
        self.cleared_seq = 0  # Highest sequence removed by log_clear.
        self.version = "1.0.0"  # Running firmware version.
        self.build = "20261101-1"  # Running build id.
        self.down_until = 0.0  # The fake device is "restarting" until this time.
        self.scan_wifi_until = 0.0  # End time of a Wi-Fi scan.
        self.wifi = {"connected": False, "error": "", "join_at": 0.0, "drop_at": 0.0, "since": self.t0, "down_since": self.t0,
                     "ip_since": self.t0, "background": False}  # Station state.
        self.ha = {"connected": False, "error": "", "at": 0.0}  # Broker state.
        self.ap_on = False  # True while the hotspot runs.
        self.ap_clients = 1 if setup else 0  # Clients on the hotspot: a phone runs the setup of a fresh device.
        self.quiet_since = self.t0  # Time of the last hotspot change or client.
        self.ota = False  # True while a firmware upload runs, which gates the extension commands.
        self.event("info", f"Started {PRODUCTS[self.PRODUCT_KEY]['name']} {self.version}")
        if not setup:
            self.wifi.update(connected=True, ip_since=self.t0 - 3600)
            self.ha["connected"] = True
            self.event("info", "Connected to Workshop-2G, IP 192.168.1.57")
        self.update_ap(clock())

    @staticmethod
    def defaults(setup: bool) -> dict:
        """Returns the settings record of the family with its defaults. Each family mock defines it."""
        raise NotImplementedError

    def now(self) -> float:
        """Returns the mock clock time."""
        return self.clock()

    def uptime(self) -> int:
        """Returns the whole seconds since the start."""
        return int(self.now() - self.t0)

    def event(self, level: str, msg: str) -> None:
        """Adds one event to the log."""
        self.seq = max(self.seq, self.cleared_seq) + 1
        self.log.append({"t": self.uptime(), "level": level, "msg": msg, "seq": self.seq})
        del self.log[:-32]

    def settings(self, creds: bool) -> dict:
        """Returns the settings document, with or without credentials. Without them each secret becomes a *_set boolean in its place."""
        d = copy.deepcopy(self.cfg)
        if not creds:
            for g, keys in self.SECRETS:
                out = {}
                for k, v in d[g].items():
                    if k in keys:
                        out[k + "_set"] = bool(v)
                    else:
                        out[k] = v
                d[g] = out
        return d

    def state(self) -> dict:
        """Returns the state document: the core members and the members of the family. HTTP and WebSocket both call it, so they agree."""
        self.tick()
        w = self.cfg["wifi"]
        return {
            "uptime_s": self.uptime(),
            **self.family_state(),
            "wifi": {"configured": bool(w["ssid"]), "connected": self.wifi["connected"], "ssid": w["ssid"] if self.wifi["connected"] else "",
                     "ip": "192.168.1.57" if self.wifi["connected"] else "", "rssi": -52 if self.wifi["connected"] else 0,
                     "since_s": int(self.wifi["since"] - self.t0) if self.wifi["connected"] else None,
                     "error": self.wifi["error"], "ap_on": self.ap_on, "ap_ip": w["ap_ip"], "ap_ssid": w["ap_ssid"]},
            "ha": {"enabled": self.cfg["ha"]["enabled"], "connected": self.ha["connected"] and self.cfg["ha"]["enabled"],
                   "error": self.ha["error"], "base": self.HA_BASE},
            "setup_done": self.cfg["device"]["setup_done"],
            "log_seq": self.seq,
            "cfg_seq": track_cfg_seq(self),
        }

    def family_state(self) -> dict:
        """Returns the state members of the family. Each family mock defines it."""
        raise NotImplementedError

    def update_ap(self, now: float) -> None:
        """Applies the hotspot rules of pd_net.c ap_wanted(): always and off are fixed; an auto hotspot stays on while the setup or the
        station is missing, and after an address for 30 s or while a client is on it."""
        w = self.cfg["wifi"]
        if w["ap_mode"] == "always":
            want = True
        elif w["ap_mode"] == "off":
            want = False
        elif not w["ssid"] or not self.cfg["device"]["setup_done"]:
            want = True
        elif not self.wifi["connected"]:
            want = self.ap_on or now - self.wifi["down_since"] >= PWR_AP_ON_DELAY
        else:
            want = self.ap_on and (self.ap_clients > 0 or now - self.wifi["ip_since"] < PWR_AP_OFF_DELAY)
        if want and not self.ap_on:
            self.quiet_since = now
        if self.ap_clients > 0:
            self.quiet_since = now
        self.ap_on = want

    def tick(self) -> None:
        """Advances the core timers (Wi-Fi join, hotspot, broker connect), then the timers of the family."""
        now = self.now()
        wf = self.wifi
        if wf["drop_at"] and now >= wf["drop_at"]:
            wf["drop_at"] = 0.0
            wf.update(connected=False, down_since=now)
        if wf["join_at"] and now >= wf["join_at"]:
            # A background join waits for a quiet hotspot, like pd_netpol_background_join_ok().
            held = wf["background"] and self.ap_on and (self.ap_clients > 0 or now - self.quiet_since < PWR_AP_OFF_DELAY)
            if not held:
                wf["join_at"] = 0.0
                if self.cfg["wifi"]["password"] == "hangpass":
                    pass  # A hanging network: no address and no error, so only the page deadline ends the wait.
                elif self.cfg["wifi"]["password"] == "wrongpass":
                    wf["error"] = "Wrong password"
                    self.event("warn", f"Could not join {self.cfg['wifi']['ssid']}: wrong password")
                else:
                    wf.update(connected=True, since=now, ip_since=now)
                    self.event("info", f"Connected to {self.cfg['wifi']['ssid']}, IP 192.168.1.57")
        self.update_ap(now)
        if self.ha["at"] and now >= self.ha["at"]:
            self.ha["at"] = 0.0
            if not self.cfg["ha"]["enabled"]:
                self.ha["connected"] = False
            elif self.cfg["ha"]["host"] == "bad":
                self.ha["error"] = "Broker refused the connection"
            else:
                self.ha["connected"] = True
                self.event("info", f"Connected to MQTT broker {self.cfg['ha']['host']}")
        self.tick_family(now)

    def tick_family(self, now: float) -> None:
        """Advances the timers of the family. Each family mock defines it."""
        raise NotImplementedError

    def commit(self, cand: dict, changed: list) -> None:
        """Commits a checked settings candidate and starts the Wi-Fi join and the broker reconnect that a changed core group needs."""
        self.cfg = cand
        now = self.now()
        if "wifi" in changed and self.cfg["wifi"]["ssid"]:
            # Like the device, the old link stays up for about a second after the save, and an explicit join starts at once.
            self.wifi.update(error="", join_at=now + 4, drop_at=now + 1, background=False)
            self.event("info", f"Joining {self.cfg['wifi']['ssid']}")
        if "ha" in changed:
            self.ha = {"connected": False, "error": "", "at": now + 2}
        self.update_ap(now)

    def command(self, doc) -> tuple:
        """Runs one core command of POST /api/command: restart, boot_inactive, wifi_scan, wifi_retry, factory_reset, or log_clear.
        Returns (status, body) and raises MockHttpError for every error status. Each family mock runs its own commands first."""
        if not isinstance(doc, dict) or not isinstance(doc.get("cmd"), str):
            raise MockHttpError(400, "missing cmd field")
        name = doc["cmd"]
        now = self.now()
        if self.safe_mode and name not in ("restart", "boot_inactive"):
            raise MockHttpError(400, "not available in safe mode")
        if name in RESTART_COMMANDS and (self.ota or now < self.down_until):
            raise MockHttpError(409, "a firmware update or restart is in progress")
        if name in ("restart", "boot_inactive"):
            self.event("info", "Restart" if name == "restart" else "Boot slot set to app1")
            self.restart()
            return 200, {"ok": True}
        if name == "wifi_scan":
            self.scan_wifi_until = now + 2.5
            return 200, {"ok": True}
        if name == "wifi_retry":
            if not self.cfg["wifi"]["ssid"]:
                raise MockHttpError(400, "no Wi-Fi network is saved")
            if not self.wifi["connected"] and not self.wifi["join_at"]:
                self.wifi.update(error="", join_at=now + 4, background=False)
                self.event("info", f"Joining {self.cfg['wifi']['ssid']} (retry)")
            return 200, {"ok": True}
        if name == "factory_reset":
            self.cfg = self.defaults(True)
            self.ap_clients = 1
            self.event("info", "Factory reset requested")
            self.restart()
            return 200, {"ok": True}
        if name == "log_clear":
            clear_log(self)
            return 200, {"ok": True}
        raise MockHttpError(404, "unknown command")

    def restart(self) -> None:
        """Simulates a restart: the device is down for 5 s, the family restart work runs, and the boot recomputes the hotspot, the
        join, and the broker from the stored settings. The settings sequence starts at 0 again."""
        now = self.now()
        self.down_until = now + 5
        self.ota = False
        self.restart_family(now)
        # Network: a saved network of a completed auto setup skips the hotspot-first start and its quiet wait.
        w = self.cfg["wifi"]
        self.ha.update(connected=False, error="", at=now + 8 if self.cfg["ha"]["enabled"] else 0.0)
        self.wifi.update(connected=False, error="", drop_at=0.0, down_since=now, join_at=0.0, background=False)
        self.ap_on = w["ap_mode"] == "always" or (w["ap_mode"] == "auto" and (not w["ssid"] or not self.cfg["device"]["setup_done"]))
        self.quiet_since = now
        if w["ssid"]:
            self.wifi.update(join_at=now + 6.0, background=True)
        reset_cfg_seq(self)

    def restart_family(self, now: float) -> None:
        """Runs the restart work of the family. Each family mock defines it."""
        raise NotImplementedError

    def advance_test_clock(self, seconds: float) -> None:
        """Moves the manual test clock forward and runs the owner ticks that come due, one tick per whole second and one for the
        remaining fraction. Every timer of the mock reads this clock, so the countdown and the restart delay pass without a wait."""
        clock = self.clock
        if not isinstance(clock, TestClock):
            raise ValueError("the mock has no manual test clock")
        for _ in range(int(seconds)):
            clock.advance(1.0)
            self.tick()
        if seconds - int(seconds):
            clock.advance(seconds - int(seconds))
            self.tick()


class PowerMock(CoreMock):
    """Fake power device: settings, outputs, countdown, meter, protection, Touch link, and fixtures on the shared core.
    It models the route and status semantics of products/pwr/API.md, not hardware timing or the radio."""

    FAMILY = "power"  # The UI bundle family that / serves.
    APP_MAX = PWR_APP_MAX  # The largest app image that POST /ota accepts.
    PRODUCT_KEY = "pwr"  # The power product.
    HA_BASE = "panda_pwr/188b0eafdaf0"  # The power firmware writes the MAC in lower case.

    def __init__(self, setup: bool = False, scenario: str = "normal", safe_mode: bool = False, clock=time.monotonic,
                 pair_after: float = 8.0):
        """Creates the fake device. scenario selects a fixture of PWR_SCENARIOS, safe_mode starts the recovery fixture, clock is a
        monotonic clock in seconds that a test can replace, and pair_after is the seconds into a bind window after which a fake
        Touch answers (0 never answers, so the window ends without a reply)."""
        super().__init__(setup, clock, safe_mode)
        self.pair_after = pair_after  # Seconds until the fake Touch answers a bind window, or 0.
        self.fault = None  # An owner fault that every owner command meets: pending, busy, expired, owner-unavailable, or trip-first.
        self.persist_fail = False  # True makes every record write fail, so the persistence flags stay false.
        self.unbind_persist_fail = False  # True keeps the stored peer record until an erase retry succeeds.
        self.meter_mode = "normal"  # The meter fixture: normal, unavailable, stale, zero, or welded.
        self.deferred = []  # Pending owner commands as [due time, name, on, seconds, trip generation]; a 202 answer left them running.
        self.relay = False  # The relay level.
        self.usb1 = False  # The USB1 level.
        self.relay_last = False  # The stored relay_last record.
        self.relay_persist_ok = True  # False while a failed relay_last write is retried.
        self.cd = {"control": 0, "left": int(self.cfg["pwr"]["countdown_s"]), "at": self.t0}  # Raw control, stored left, last service.
        self.lockout = False  # True while a trip is latched.
        self.trip_info = None  # The latched trip as {"check","value","unit","uptime_s"}, or None.
        self.trip_record = None  # The stored lockout record, or None.
        self.protect_persist_ok = True  # False while a lockout write or delete is retried.
        self.alerts = []  # The active protection alerts.
        self.profile = self.blank_profile()  # The RAM profile.
        self.above = {"limit": None, "sustained": None}  # Start times of the current runs above each limit: the safety timers of P1 and P1b.
        self.prof_above = {"limit": None, "sustained": None}  # Start times of the runs that the RAM profile measures, apart from the safety timers.
        self.energy_ram_mwh = 0.0  # The RAM energy total in mWh, which the fake meter counts while power flows.
        self.energy_mwh = 0.0  # Persisted energy in mWh, restored on restart.
        self.energy_valid = True  # False when the stored energy record is unreadable; energy_kwh is null until an explicit reset.
        self.energy_at = clock()  # Time of the last energy integration.
        self.epoch = 0  # Trip generation: a trip advances it, and an ON command admitted before the trip is discarded.
        self.touch = {"state": "disabled", "peer": None, "stored_peer": None, "channel": None, "wifi_channel": 6, "conflict": False,
                      "persist_ok": True, "error": "", "bind_at": 0.0, "bind_until": 0.0, "link_at": 0.0, "last_rx_at": None,
                      "http_at": None, "http_ip": None}  # Touch link; http_at and http_ip are the last HTTP contact and the learned client address, or None.
        self.touch_limits = {}  # Each limit stays unknown until its own cmd 3 arrives.
        self.touch_http_poll = False  # True makes the fake Touch send its HTTP poll every PWR_TOUCH_HTTP_EVERY s (touch-http fixture).
        self.history = []  # The power history ring, oldest first: power_w of a valid meter reading, else None. RAM only, like the firmware.
        self.history_at = self.t0 + 1.0  # The time of the next history entry: one entry per second after the boot.
        if scenario != "normal":
            self.apply_scenario(scenario)

    # ----- helpers -----

    @staticmethod
    def defaults(setup: bool) -> dict:
        """Returns the power settings record with its defaults."""
        return pwr_defaults(setup)

    @staticmethod
    def blank_profile() -> dict:
        """Returns an empty RAM profile."""
        return {"peak_w": None, "above_limit_s": 0.0, "above_sustained_min": 0.0, "avg_1m_w": None}

    # ----- fixtures -----

    def apply_scenario(self, name: str) -> None:
        """Puts the device into the named development fixture. Unknown names raise ValueError."""
        if name not in PWR_SCENARIOS:
            raise ValueError(f"Unknown scenario {name}")
        now = self.now()
        t = self.touch
        if name in ("meter-unavailable", "meter-stale", "meter-zero"):
            self.meter_mode = name.split("-")[1]
            self.set_relay(True)
        elif name in ("tripped", "persist-failed"):
            self.cfg["pwr"]["protect"].update(limit_w=1500, limit_s=30)
            self.profile.update(peak_w=1520.3, above_limit_s=31.0, avg_1m_w=1498.2)
            self.trip("P1", 1520.3, "W")
            if name == "persist-failed":
                self.persist_fail = True
                self.relay_persist_ok = False
                self.protect_persist_ok = False
                self.trip_record = None
                self.link_peer(now)
                t.update(state="linked")
        elif name == "alerts":
            self.meter_mode = "welded"
            self.alerts = ["welded_relay"]
        elif name == "touch-binding":
            t.update(state="binding", bind_at=now, bind_until=now + PWR_TOUCH_BIND_WINDOW)
        elif name in ("touch-lost", "channel-conflict"):
            self.link_peer(now)
            t.update(state="lost", last_rx_at=now - 31.4, error=PWR_TOUCH_LOST_ERROR)
            if name == "channel-conflict":
                t.update(wifi_channel=11, conflict=True, error=PWR_TOUCH_CONFLICT_ERROR)
        elif name == "touch-http":
            # ESP-NOW is lost on a conflicting channel, and the fake Touch reaches the device over HTTP only.
            self.link_peer(now)
            t.update(state="lost", last_rx_at=now - 31.4, wifi_channel=11, conflict=True, error=PWR_TOUCH_CONFLICT_ERROR)
            self.touch_http_poll = True
            t["http_ip"] = PWR_TOUCH_HTTP_FIXTURE_IP  # The fixture Touch is the learned client of this scenario.
            self.touch_http(now, PWR_TOUCH_HTTP_FIXTURE_IP)
        elif name == "ota":
            self.set_relay(True)
            self.cfg["pwr"]["auto_off"] = True
            self.cd = {"control": 1, "left": 600, "at": now}  # Control 1 with auto power-off on, frozen by the upload.
            self.ota = True
        elif name == "unbind-persist-failed":
            self.link_peer(now)
            t["state"] = "linked"
            self.unbind_persist_fail = True
        elif name in ("pending", "busy", "expired", "owner-unavailable", "trip-first"):
            self.fault = name
        self.event("info", f"Fixture {name}")

    def set_fixture(self, **kw) -> None:
        """Sets named development fixtures for tests: meter_mode, fault, ota, persist_fail, unbind_persist_fail, energy_valid, and ap_clients. Unknown
        names or values raise ValueError, so a typo cannot pass silently."""
        known = {"meter_mode": ("normal", "unavailable", "stale", "zero", "welded"),
                 "fault": (None, "pending", "busy", "expired", "owner-unavailable", "trip-first"),
                 "ota": (True, False), "persist_fail": (True, False), "unbind_persist_fail": (True, False),
                 "energy_valid": (True, False)}
        for k, v in kw.items():
            if k == "ap_clients":
                if not isinstance(v, int) or isinstance(v, bool) or v < 0:
                    raise ValueError("ap_clients must be a whole number of 0 or more")
            elif k not in known or v not in known[k]:
                raise ValueError(f"Unknown fixture {k}={v!r}")
            setattr(self, k, v)

    def link_peer(self, now: float) -> None:
        """Installs the peer now. A failed save leaves the previous boot record intact."""
        t = self.touch
        t.update(peer=PWR_PEER, channel=6, wifi_channel=6 if self.wifi["connected"] else None, state="hello",
                 link_at=now + 1.0, last_rx_at=None, conflict=False, error="Touch peer not saved" if self.persist_fail else "",
                 persist_ok=not self.persist_fail)
        if not self.persist_fail:
            t["stored_peer"] = PWR_PEER

    # ----- outputs, countdown, protection -----

    def set_relay(self, on: bool, follow: bool = True) -> bool:
        """Switches the relay and, with follow on, USB1. It never changes the countdown. follow=False is a Touch relay write,
        which the stock handler does not mirror to USB1. Returns False when the relay_last write failed; the output has
        changed anyway and the write is retried, like the firmware."""
        self.relay = on
        if follow and self.cfg["pwr"]["usb1_follow"]:
            self.usb1 = on
        if self.persist_fail:
            self.relay_persist_ok = False
            return False
        self.relay_last = on
        self.relay_persist_ok = True
        return True

    def countdown_name(self) -> str:
        """Returns the presentation word of the raw control: idle for 0, running for 1, paused for 2 or 3."""
        return "running" if self.cd["control"] == 1 else "paused" if self.cd["control"] in (2, 3) else "idle"

    def countdown_ticking(self) -> bool:
        """Returns True while the countdown decreases: auto power-off on, control 1, and no firmware upload."""
        return self.cfg["pwr"]["auto_off"] and self.cd["control"] == 1 and not self.ota

    def set_countdown(self, control: int) -> None:
        """Applies one stock control value: 0 reloads the stored left from the duration; 1..3 keep it; above 3 is a no-op."""
        if control == 0:
            self.cd.update(control=0, left=int(self.cfg["pwr"]["countdown_s"]))
        elif control <= 3:
            self.cd["control"] = control

    def set_duration(self, seconds: int) -> None:
        """Writes the duration and the stored left, even for an unchanged value, and leaves the control and the tick phase."""
        self.cfg["pwr"]["countdown_s"] = seconds
        self.cd["left"] = seconds

    def expire_countdown(self) -> None:
        """Ends a countdown at zero: relay off, control 0 with the duration reloaded, auto power-off cleared and saved."""
        self.set_relay(False)
        self.set_countdown(0)
        self.cfg["pwr"]["auto_off"] = False
        self.event("info", "Countdown ended: relay off, auto power-off cleared")

    def tick_countdown(self, now: float) -> None:
        """Services at most one countdown second per pass. Only auto power-off on, control 1, and no upload permit a
        decrement. A late pass does not subtract every missed second."""
        cd = self.cd
        if not self.countdown_ticking():
            cd["at"] = now  # A frozen countdown does not accumulate missed seconds.
            return
        if now - cd["at"] < 1.0:
            return
        cd["at"] = now
        if cd["left"] <= 0 or cd["left"] - 1 == 0:
            self.expire_countdown()
        else:
            cd["left"] -= 1

    def trip(self, check: str, value, unit: str) -> None:
        """Latches a trip: the relay goes off, the countdown ends, and the lockout and its record are set. A failed record write keeps
        protect.persist_ok false."""
        self.set_relay(False)
        self.set_countdown(0)
        self.epoch += 1
        self.lockout = True
        self.trip_info = {"check": check, "value": value, "unit": unit, "uptime_s": self.uptime()}
        if self.persist_fail:
            self.protect_persist_ok = False
        else:
            self.trip_record = dict(self.trip_info)
            self.protect_persist_ok = True
        self.event("warn", f"Protection trip {check}: relay off, lockout set")

    def clear_trip(self, source: str) -> None:
        """Clears the lockout and its record. The source goes to the event log."""
        self.lockout = False
        self.trip_info = None
        if self.persist_fail:
            self.protect_persist_ok = False
        else:
            self.trip_record = None
            self.protect_persist_ok = True
        self.event("info", f"Lockout cleared by relay on ({source})")

    def load_w(self, now: float) -> float:
        """Returns the fake load of the relay output in watts: a steady 118 W with a slow wobble."""
        return 118.4 + 2.0 * math.sin(now - self.t0)

    def meter(self, now: float) -> dict:
        """Returns the meter object of the fixture, rounded like the wire: scale 10 V, 1000 A, 10 W, 10 Hz, 10 age. Energy is the
        live total in kWh, or null while the meter is unavailable or the stored record is unreadable."""
        mode = self.meter_mode
        if mode == "unavailable":
            vals = dict(valid=False, age_s=None, voltage_v=None, current_a=None, power_w=None, frequency_hz=None)
        elif mode == "stale":
            # A fresh voltage and frequency next to a stale current and power: the aggregate is invalid and the age is the oldest value.
            vals = dict(valid=False, age_s=4.2, voltage_v=229.8, current_a=None, power_w=None, frequency_hz=50.0)
        elif mode == "zero":
            vals = dict(valid=True, age_s=0.4, voltage_v=230.1, current_a=0.0, power_w=0.0, frequency_hz=50.0)
        elif mode == "welded":
            vals = dict(valid=True, age_s=0.4, voltage_v=230.2, current_a=0.158, power_w=36.2, frequency_hz=50.01)
        else:
            watts = self.load_w(now) if self.relay else 0.0  # The load; a relay that is off measures zero.
            vals = dict(valid=True, age_s=0.4, voltage_v=230.2, current_a=watts / 230.2, power_w=watts, frequency_hz=50.01)
        return {"valid": vals["valid"], "age_s": pwr_num(vals["age_s"], 10), "voltage_v": pwr_num(vals["voltage_v"], 10),
                "current_a": pwr_num(vals["current_a"], 1000), "power_w": pwr_num(vals["power_w"], 10),
                "energy_kwh": pwr_num(self.energy_ram_mwh / 1e6, 1e6) if self.energy_valid and mode != "unavailable" else None,
                "frequency_hz": pwr_num(vals["frequency_hz"], 10)}

    def touch_doc(self, now: float) -> dict:
        """Returns the power.touch object. The age of the last frame cycles while the link is up. reachable is true while ESP-NOW is
        linked or the last HTTP contact is under PWR_TOUCH_HTTP_PRESENT s old; while it is true, error holds no lost or conflict text."""
        t = self.touch
        age = None if t["last_rx_at"] is None else round(now - t["last_rx_at"], 1)  # A replacement keeps the previous receive time.
        if t["state"] == "linked":
            age = round(now % 1.0, 1)
        wifi_ch = t["wifi_channel"] if self.wifi["connected"] else None
        http_age = None if t["http_at"] is None else max(0.0, now - t["http_at"])  # Seconds since the last HTTP contact, or None.
        reachable = t["state"] == "linked" or (http_age is not None and http_age < PWR_TOUCH_HTTP_PRESENT)  # A path to the Touch works.
        err = "" if reachable and t["error"] in (PWR_TOUCH_LOST_ERROR, PWR_TOUCH_CONFLICT_ERROR) else t["error"]  # The wire error text.
        return {"state": t["state"], "peer": t["peer"], "last_rx_s": age, "channel": t["channel"] if t["peer"] else None,
                "wifi_channel": wifi_ch, "channel_conflict": t["conflict"], "persist_ok": t["persist_ok"], "error": err,
                "reachable": reachable, "http_last_s": pwr_num(http_age, 10)}

    def indicator(self, touch: dict) -> str:
        """Returns power.indicator: the status LED state in the priority of products/pwr/main/pwr_indicator_logic.c. touch is the
        power.touch object of the same document, so the link rule reads the same reachable value."""
        if self.lockout:
            return "trip"
        if self.alerts:
            return "alert"
        if self.ota:
            return "ota"
        if touch["state"] == "binding":
            return "bind"
        if self.ap_on and not self.wifi["connected"]:
            return "hotspot"
        if (touch["state"] == "lost" or touch["channel_conflict"]) and not touch["reachable"]:
            return "link_error"
        return "relay_on" if self.relay else "off"

    def power_doc(self, now: float) -> dict:
        """Returns the power member of the state document: the one snapshot of HTTP and WebSocket."""
        p = self.cfg["pwr"]
        pr = self.profile
        touch = self.touch_doc(now)  # The power.touch object, which the indicator also reads.
        trip = None
        if self.trip_info:
            ti = self.trip_info
            trip = {"check": ti["check"], "value": pwr_num(ti["value"], 1000), "unit": ti["unit"], "uptime_s": ti["uptime_s"]}
        return {"relay": self.relay, "usb1": self.usb1, "usb1_follow": p["usb1_follow"], "auto_off": p["auto_off"],
                "countdown": self.countdown_name(), "countdown_ctl": self.cd["control"],
                "countdown_ticking": self.countdown_ticking(), "countdown_left_s": self.cd["left"],
                "meter": self.meter(now), "touch": touch,
                "touch_limits": {k: self.touch_limits.get(k) for k in PWR_TOUCH_LIMITS},
                "protect": {"lockout": self.lockout, "trip": trip, "alerts": list(self.alerts), "persist_ok": self.protect_persist_ok,
                            "profile": {"peak_w": pwr_num(pr["peak_w"], 10), "above_limit_s": pwr_num(pr["above_limit_s"], 10),
                                        "above_sustained_min": pwr_num(pr["above_sustained_min"], 100),
                                        "avg_1m_w": pwr_num(pr["avg_1m_w"], 10)}},
                "relay_persist_ok": self.relay_persist_ok, "indicator": self.indicator(touch)}

    def family_state(self) -> dict:
        """Returns the power member of the state document."""
        return {"power": self.power_doc(self.now())}

    def info(self) -> dict:
        """Returns the /api/info document: the core members, no light members, and the power features."""
        return {"product": PRODUCTS["pwr"]["name"], "version": self.version, "project": PRODUCTS["pwr"]["project"], "build": self.build,
                "idf": "v5.5.5", "elf_sha256": "0" * 64, "mac": "18:8b:0e:af:da:f0", "chip": "ESP32-C2 rev 2.0", "running": "app0", "safe_mode": self.safe_mode,
                "inactive": {"label": "app1", "project": "panda_pwr", "version": "V1.0.0", "valid": True, "is_stock": True},
                "web": {"ws_clients": 1, "ws_send_fails": 0, "work_max_ms": 12}, "heap": {"free": 46000, "min": 18000, "largest": 38000}, "features": dict(PRODUCTS["pwr"]["features"])}

    # ----- timers -----

    def tick_family(self, now: float) -> None:
        """Advances the power timers: countdown, deferred commands, protection, history, the Touch link, and the record retries."""
        self.tick_outputs(now)
        self.tick_history(now)
        self.tick_touch(now)
        if not self.persist_fail:  # A retry of a failed write succeeds once the fault is gone, and it writes the runtime state.
            if not self.relay_persist_ok:
                self.relay_last = self.relay  # The stored relay_last follows the relay as it is now, not as it was at the failure.
                self.relay_persist_ok = True
            if not self.protect_persist_ok:
                self.trip_record = dict(self.trip_info) if self.lockout else None  # The lockout record follows the lockout.
                self.protect_persist_ok = True
            t = self.touch  # Retry the current record or erase, never a superseded peer.
            if not t["persist_ok"] and (t["peer"] or not self.unbind_persist_fail):
                t.update(stored_peer=t["peer"], persist_ok=True, error="")

    def true_power_w(self, now: float) -> float:
        """Returns the power that the fake chip pulses count in watts: the fixture load, even when the UART readings are unavailable."""
        if self.meter_mode == "welded":
            return 36.2
        return self.load_w(now) if self.relay and self.meter_mode != "zero" else 0.0

    def tick_energy(self, now: float) -> None:
        """Integrates the RAM energy total and commits it like the persistence rule: when it is 10 Wh above the committed total and the
        write works. The 60 s and 30 min intervals of the firmware are not modeled. A failed write keeps the old boot value."""
        dt = max(0.0, now - self.energy_at)
        self.energy_at = now
        if self.meter_mode == "unavailable":
            return  # Recovery starts at a new counter baseline.
        self.energy_ram_mwh += self.true_power_w(now) * dt / 3.6
        if self.energy_valid and not self.persist_fail and self.energy_ram_mwh - self.energy_mwh >= 10000.0:
            self.energy_mwh = self.energy_ram_mwh

    def tick_outputs(self, now: float) -> None:
        """Runs the deferred owner commands, the countdown, the energy total, the meter profile, and the stored P1 and P1b checks."""
        self.tick_energy(now)
        for item in [d for d in self.deferred if now >= d[0]]:
            self.deferred.remove(item)
            try:
                self.owner_run(item[1], item[2], item[3], item[4])
            except MockHttpError as e:
                self.event("warn", f"Command {item[1]} refused: {e.message}")
        self.tick_countdown(now)
        m = self.meter(now)
        if not (self.relay and m["valid"]):
            self.above.update(limit=None, sustained=None)
            self.prof_above.update(limit=None, sustained=None)
            return
        w = m["power_w"]
        pr = self.profile
        pr["peak_w"] = w if pr["peak_w"] is None else max(pr["peak_w"], w)
        pr["avg_1m_w"] = w  # The mock keeps the current reading as the one-minute average.
        prot = self.cfg["pwr"]["protect"]
        for key, wkey, field in (("limit", "limit_w", "above_limit_s"), ("sustained", "sustained_w", "above_sustained_min")):
            if prot[wkey] is None or w < prot[wkey]:
                self.above[key] = self.prof_above[key] = None
                continue
            if self.above[key] is None:
                self.above[key] = now
            if self.prof_above[key] is None:
                self.prof_above[key] = now
            run = now - self.prof_above[key]  # Seconds in the profile run above the limit.
            pr[field] = max(pr[field], run if key == "limit" else run / 60.0)
            safety = now - self.above[key]  # Seconds on the safety timer, which a profile reset does not touch.
            if safety >= (prot["limit_s"] if key == "limit" else prot["sustained_min"] * 60.0) and not self.lockout:
                self.trip("P1" if key == "limit" else "P1b", w, "W")

    def tick_history(self, now: float) -> None:
        """Adds one history entry for each whole second since the boot up to now: the meter power at that second with the current
        outputs, or None while the meter is invalid. A long gap without a tick, such as a fake clock jump, samples only the last
        PWR_HISTORY_LEN seconds."""
        due = math.floor(now - self.history_at) + 1  # The entries due up to now.
        if due > PWR_HISTORY_LEN:
            self.history_at += due - PWR_HISTORY_LEN
        while self.history_at <= now:
            m = self.meter(self.history_at)  # The meter at that second.
            self.history.append(m["power_w"] if m["valid"] else None)
            self.history_at += 1.0
        del self.history[:-PWR_HISTORY_LEN]

    def tick_touch(self, now: float) -> None:
        """Advances the Touch fixture: a bind window ends or a fake Touch answers, a hello becomes linked, and the fake Touch of the
        touch-http fixture sends its HTTP poll."""
        t = self.touch
        if self.touch_http_poll and (t["http_at"] is None or now - t["http_at"] >= PWR_TOUCH_HTTP_EVERY):
            self.touch_http(now, PWR_TOUCH_HTTP_FIXTURE_IP)
        if t["state"] == "binding":
            if 0 < self.pair_after < PWR_TOUCH_BIND_WINDOW and now >= t["bind_at"] + self.pair_after:
                self.link_peer(now)
                t["channel"] = t["wifi_channel"] if self.wifi["connected"] and t["wifi_channel"] else 6
                self.event("info", "Touch bound")
            elif now >= t["bind_until"]:
                if t["peer"]:
                    # The sweep outlasted supervision. Installing the previous peer does not establish contact.
                    t.update(state="lost", error=PWR_TOUCH_LOST_ERROR if t["persist_ok"] else "Touch peer not saved")
                else:
                    t["state"] = "disabled"
                self.event("info", "Touch bind window ended without a reply")
        if t["state"] == "hello" and now >= t["link_at"]:
            t["state"] = "linked"
        if t["peer"] and t["state"] in ("linked", "lost"):
            for key, limit in PWR_TOUCH_LIMITS.items():  # A paired fixture sends both limits unless already supplied.
                self.touch_limits.setdefault(key, limit)

    def touch_http(self, now: float, ip: str) -> None:
        """Records one HTTP contact of the Touch from the learned client address. It changes no ESP-NOW state, no last_rx_s,
        and no peer."""
        if self.touch["http_ip"] is None or ip != self.touch["http_ip"]:
            return
        self.touch["http_at"] = now

    def touch_http_frame(self, raw: bytes, ip: str) -> int:
        """Applies one POST /cmd body with the stock decode, table, and handler rules, and returns the stock handler result.
        A body whose handler result is 0 teaches the Touch HTTP address and is an HTTP contact from that address."""
        cmd = pwr_aa_http_decode(raw)
        if cmd < 0:
            return -1
        result = pwr_http_handler_result(cmd, raw)
        if result != 0:
            return result
        buf = pwr_aa_http_buffer(raw)  # Body plus the zeroed stock backing bytes.
        if self.ota and cmd != 8 and (cmd != 2 or buf[3] <= 4):
            return -1  # Command 8 maps to an action only if both fields terminate.
        if cmd == 2:
            sel, val = buf[3], buf[4]
            if sel == 0:
                if self.lockout and val == 1:
                    return -1
                self.set_relay(bool(val), follow=False)  # A Touch relay write never mirrors to USB1.
            elif sel == 1:
                self.cfg["pwr"]["auto_off"] = bool(val)
            elif sel == 2:
                self.set_countdown(val)
            elif sel == 3:
                self.usb1 = bool(val)
            elif sel == 4:
                self.cfg["pwr"]["usb1_follow"] = bool(val)
        elif cmd == 3:
            key = "bed" if buf[3] == 0 else "nozzle"  # Limit index 0 or 1.
            self.touch_limits[key] = {"c": buf[4] >> 1, "on": bool(buf[4] & 1)}
        elif cmd == 4:
            self.set_duration(int.from_bytes(buf[3:7], "little"))
        elif cmd == 5:
            self.energy_ram_mwh = self.energy_mwh = 0.0
            self.energy_valid = True
        elif cmd == 8:
            record = buf[3:3 + 103]  # SSID 33 bytes, password 65 bytes, five ignored bytes.
            ssid = record[:33].split(b"\0", 1)[0]
            password = record[33:98].split(b"\0", 1)[0]
            if self.ota and len(ssid) < 33 and len(password) < 65:
                return -1
            if not self.cfg["wifi"]["ssid"] and 0 < len(ssid) < 33 and 0 < len(password) < 65:
                self.cfg["wifi"]["ssid"] = ssid.decode("utf-8", "replace")
                self.cfg["wifi"]["password"] = password.decode("utf-8", "replace")
                self.event("info", "Touch supplied the station credentials")
        self.touch["http_ip"] = ip  # The owner accepted the action: the address is learned now.
        self.touch_http(self.now(), ip)
        return 0

    def touch_status_frame(self) -> bytes:
        """Returns the 67-byte cmd 1 status frame from the fake state. The meter status bits of byte 0 and the UART timing are
        not modelled; every other byte follows the documented payload offsets, including the raw control in byte 42."""
        p = self.cfg["pwr"]
        m = self.meter(self.now())
        payload = bytearray(60)
        ip = b"192.168.1.57" if self.wifi["connected"] else b""  # Current IP only; all zero while disconnected.
        payload[1:1 + len(ip)] = ip
        struct.pack_into("<5f", payload, 20, m["voltage_v"] or 0.0, m["current_a"] or 0.0, m["power_w"] or 0.0,
                         m["energy_kwh"] or 0.0, m["frequency_hz"] or 0.0)
        payload[40] = 1 if self.relay else 0
        payload[41] = 1 if p["auto_off"] else 0
        payload[42] = self.cd["control"]
        payload[43] = 1 if self.usb1 else 0
        payload[44] = 1 if p["usb1_follow"] else 0
        bed = self.touch_limits.get("bed", {"c": 0, "on": False})  # Unseen limits encode as zero.
        nozzle = self.touch_limits.get("nozzle", {"c": 0, "on": False})
        payload[48] = ((bed["c"] & 0x7F) << 1) | (1 if bed["on"] else 0)
        payload[49] = ((nozzle["c"] & 0x7F) << 1) | (1 if nozzle["on"] else 0)
        struct.pack_into("<I", payload, 52, int(p["countdown_s"]))
        struct.pack_into("<I", payload, 56, int(self.cd["left"]))
        return pwr_aa_frame(1, bytes(payload))

    # ----- settings -----

    def apply(self, doc) -> list:
        """Validates a settings patch on a deep copy, then commits it. Returns the changed groups. Raises ValueError (400) for a bad
        member and MockHttpError (409) for an output setting during an OTA; a rejected patch changes nothing."""
        cand = copy.deepcopy(self.cfg)
        pwr_patch(cand, doc)
        old = self.cfg["pwr"]
        new = cand["pwr"]
        if self.ota and any(old[k] != new[k] for k in ("usb1_follow", "auto_off", "relay_boot", "countdown_s")):
            raise MockHttpError(409, "ota: output settings cannot change during an update")
        changed = pwr_changed_groups(self.cfg, cand)
        self.commit(cand, changed)
        sec = doc.get("pwr") if isinstance(doc, dict) else None  # The submitted pwr patch, or None.
        if isinstance(sec, dict) and "countdown_s" in sec:
            # An explicit duration write also sets the stored time left, even when the value did not change.
            self.set_duration(self.cfg["pwr"]["countdown_s"])
        if "power" in changed and new["usb1_follow"]:
            self.usb1 = self.relay
        return changed

    # ----- commands -----

    def command(self, doc) -> tuple:
        """Runs one POST /api/command body: a power owner command, else a core command. Returns (status, body) for 200 and 202 and
        raises MockHttpError for every error status."""
        if not isinstance(doc, dict) or not isinstance(doc.get("cmd"), str):
            raise MockHttpError(400, "missing cmd field")
        name = doc["cmd"]
        if name in PWR_OWNER_COMMANDS and not self.safe_mode:
            return self.owner_command(name, doc)
        return super().command(doc)
        raise MockHttpError(404, "unknown command")

    def owner_command(self, name: str, doc: dict) -> tuple:
        """Parses the payload of an owner command (400), then admits it as the power owner does: a fault fixture, an immediate answer
        or a 202 with a deferred run. protect_trip bypasses the queue and the OTA gate."""
        on = False
        seconds = None  # None means a start without a duration write.
        if name in PWR_ON_COMMANDS:
            if not isinstance(doc.get("on"), bool):
                raise MockHttpError(400, "on must be true or false")
            on = doc["on"]
        if name == "countdown_start" and "seconds" in doc:
            s = doc["seconds"]
            if not pwr_is_number(s) or s != math.floor(s) or not 0 <= s <= PWR_DUR_MAX:
                raise MockHttpError(400, "seconds must be a whole number from 0 to 4294967295")
            seconds = int(s)
        fault = self.fault
        if fault == "owner-unavailable":
            raise MockHttpError(503, "power control is not running")
        if name != "protect_trip":
            if fault == "busy":
                raise MockHttpError(503, "busy, nothing changed")
            if fault == "expired":
                raise MockHttpError(503, "busy, the command expired before it started, nothing changed")
            if fault == "trip-first" and name in ("relay_set", "usb1_set") and on:
                raise MockHttpError(503, "a protection trip came first, nothing changed")
            if fault == "pending":
                self.owner_check(name)  # A conflict is known at once; only an accepted command stays pending.
                self.deferred.append([self.now() + 1.5, name, on, seconds, self.epoch])
                return 202, {"ok": True, "pending": True}
        self.owner_run(name, on, seconds)
        return 200, {"ok": True}

    def owner_check(self, name: str) -> None:
        """Raises the 409 conflicts of a native owner command: the OTA gate and a USB1 write under follow. The countdown
        start has no relay or auto power-off refusal."""
        if name in ("protect_trip", "protect_profile_reset"):
            return
        if self.ota:
            raise MockHttpError(409, "a firmware update is running")
        if name == "usb1_set" and self.cfg["pwr"]["usb1_follow"]:
            raise MockHttpError(409, "USB1 follows the relay (usb1_follow is on)")

    def owner_run(self, name: str, on: bool, seconds: int | None, epoch: int | None = None) -> None:
        """Executes an admitted owner command. epoch is the trip generation at admission (None for a command that runs at once).
        Raises MockHttpError for a 409, for a 503 when a trip came first (an output ON admitted before a trip is discarded), or for a 503 after
        the output has already changed."""
        now = self.now()
        if name in ("relay_set", "usb1_set") and on and epoch is not None and epoch != self.epoch:
            raise MockHttpError(503, "a protection trip came first, nothing changed")
        self.owner_check(name)
        p = self.cfg["pwr"]
        if name == "relay_set":
            if on and self.lockout:
                self.clear_trip("web")
            if not self.set_relay(on) and not on:
                raise MockHttpError(503, PWR_PERSIST_TEXT)
        elif name == "usb1_set":
            self.usb1 = on
        elif name == "follow_set":
            p["usb1_follow"] = on
            if on:
                self.usb1 = self.relay
        elif name == "auto_off_set":
            p["auto_off"] = on
        elif name == "countdown_start":
            if seconds is not None:
                self.set_duration(seconds)
            self.set_countdown(1)
        elif name == "countdown_pause":
            self.set_countdown(3)
        elif name == "countdown_cancel":
            self.set_countdown(0)
        elif name == "energy_reset":
            if self.persist_fail:
                raise MockHttpError(503, PWR_PERSIST_TEXT)  # The old committed value stays.
            self.energy_ram_mwh = self.energy_mwh = 0.0
            self.energy_valid = True  # An explicit reset repairs an unreadable record.
        elif name == "protect_trip":
            self.trip("P7", None, "none")
        elif name == "protect_profile_reset":
            self.profile = self.blank_profile()  # The profile only; the safety timers in self.above keep running.
            self.prof_above.update(limit=None, sustained=None)
        elif name == "touch_bind_start":
            self.touch_bind(now)
        elif name == "touch_unbind":
            self.touch_unbind()

    def touch_bind(self, now: float) -> None:
        """Opens or renews the 20 s stock bind window, except during a hello round."""
        t = self.touch
        if t["state"] == "hello":
            raise MockHttpError(503, "the Touch link is not available")
        if t["state"] == "linked":
            t["last_rx_at"] = math.floor(now)  # The fixture last received a poll on the whole second.
        t.update(state="binding", bind_at=now, bind_until=now + PWR_TOUCH_BIND_WINDOW, error="")
        self.event("info", f"Touch bind window open for {int(PWR_TOUCH_BIND_WINDOW)} s")

    def touch_unbind(self) -> None:
        """Unbinds the Touch at runtime. A failed record erase keeps the stored peer, so a restart brings it back; it answers 503."""
        t = self.touch
        t.update(state="disabled", peer=None, channel=None, conflict=False, last_rx_at=None, bind_until=0.0, error="")
        if (self.unbind_persist_fail or self.persist_fail) and t["stored_peer"]:
            t.update(persist_ok=False, error=PWR_TOUCH_ERASE_ERROR)
            self.event("warn", "Touch unbound; the stored record was not erased")
            raise MockHttpError(503, PWR_ERASE_TEXT)
        t.update(stored_peer=None, persist_ok=True)
        self.event("info", "Touch unbound")

    # ----- restart -----

    def restart_family(self, now: float) -> None:
        """Recomputes the outputs and the Touch link at a restart from the stored settings and records. Settings, relay_last, the
        lockout record, and the Touch peer record survive."""
        p = self.cfg["pwr"]
        self.lockout = self.trip_record is not None
        self.trip_info = dict(self.trip_record) if self.trip_record else None
        self.protect_persist_ok = True
        self.relay_persist_ok = True
        self.alerts = []
        self.deferred = []
        self.cd = {"control": 0, "left": int(p["countdown_s"]), "at": now}
        self.profile = self.blank_profile()
        self.above.update(limit=None, sustained=None)
        self.prof_above.update(limit=None, sustained=None)
        self.energy_ram_mwh = self.energy_mwh  # A restart loses the uncommitted energy and boots from the record.
        self.energy_at = now
        boot = p["relay_boot"]
        self.relay = False if self.lockout else (boot == "on" or (boot == "last" and self.relay_last))
        self.usb1 = self.relay if p["usb1_follow"] else False
        t = self.touch
        t.update(peer=t["stored_peer"], conflict=False, error="", persist_ok=True, last_rx_at=None, bind_until=0.0,
                 http_at=None, http_ip=None)  # The learned HTTP address is boot-local, like the firmware state.
        self.touch_limits.clear()  # The limits are RAM only; the Touch sends them again after it links.
        self.history = []  # The history ring is RAM only: it starts empty with the boot after the restart.
        self.history_at = self.down_until + 1.0
        if t["peer"]:
            t.update(state="hello", link_at=now + 6.0, channel=t["channel"] or 6)
        else:
            t.update(state="disabled", channel=None)


# The fake device.
MOCK: Mock | CoreMock


def mock_now() -> float:
    """Returns the clock of the running mock. The power and heater mocks own a clock that --manual-clock can hold; the light mock
    has none and uses the real monotonic clock."""
    return MOCK.now() if isinstance(MOCK, CoreMock) else time.monotonic()


def ws_frame(text: str) -> bytes:
    """Encodes one unmasked WebSocket text frame."""
    data = text.encode()
    n = len(data)
    head = bytes([0x81]) + (bytes([n]) if n < 126 else bytes([126]) + struct.pack(">H", n) if n < 65536 else bytes([127]) + struct.pack(">Q", n))
    return head + data


# Root settings members that a heater device refuses, checked by key presence. The heater and printer members are its own.
HEATER_SETTING_ROOTS = ("version", "device", "wifi", "ha", "source", "printer", "heater")
# The heater change groups in the firmware order (breath_ext.c k_change_groups).
HEATER_GROUPS = ("device", "wifi", "source", "printer", "ha", "heater")
# The material class policy defaults (system contract 2.2).
HEATER_CLASSES = {"pla": (False, 35), "petg": (False, 40), "tpu": (False, 35), "abs": (True, 45), "asa": (True, 45), "pc": (True, 55),
                  "pa": (True, 50), "other": (False, 40)}
# The fault codes of products/breath/API.md.
HEATER_FAULTS = ("sensor_open", "sensor_short", "sensor_adc", "stale", "lease", "driver", "owner")
# The --breath-scenario fixtures: name -> (op, reason, inhibit, mode, extra). extra names further changes that apply_scenario makes.
HEATER_SCENARIOS = {
    "auto-heating": ("heating", "rising", None, "auto", ""), "auto-no-printer": ("auto_wait", "no_printer", "no_printer", "auto", "unbind"),
    "auto-idle": ("auto_wait", "idle", None, "auto", "idle"), "auto-bed-low": ("auto_wait", "bed_low", None, "auto", "bedlow"),
    "auto-filter-pla": ("filter", "material_off", "material_off", "auto", "pla"),
    "auto-filter-unknown": ("filter", "material_unknown", "material_unknown", "auto", "unknown"),
    "auto-job-lock": ("filter", "job_lock", "job_lock", "auto", "joblock"), "auto-unconfirmed": ("filter", "unconfirmed", "unconfirmed", "auto", "unconf"),
    "relay-rev3": ("filter", "old_relay", "old_relay", "auto", "rev3"), "relay-direct": ("heating", "rising", None, "auto", "direct"),
    "relay-listen": ("auto_wait", "link", "link", "auto", "listen"), "relay-claim": ("auto_wait", "link", "link", "auto", "claim"),
    "relay-follow-wait": ("auto_wait", "link", "link", "auto", "fwait"),
    "target-zero": ("hold", "target_zero", "target_zero", "on", "zero"),
    "hold-pause": ("hold", "pause", "pause", "auto", "pause"), "hold-link": ("hold", "link", "link", "auto", "offline"),
    "hold-stale": ("hold", "stale", "stale", "auto", "stale"), "hold-reconnect": ("hold", "reconnect", "reconnect", "auto", ""),
    "hold-error": ("hold", "error", "error", "auto", "err"), "rearm": ("hold", "rearm", "rearm", "auto", ""),
    "link-offline": ("hold", "link", "link", "auto", "offline"), "link-auth": ("hold", "link", "link", "auto", "auth"),
    "link-connecting": ("auto_wait", "link", "link", "auto", "conn"),
    "on-heating": ("heating", "rising", None, "on", ""), "on-standalone": ("heating", "rising", None, "on", "unbind"),
    "dry-ready": ("hold", "dry_ready", None, "dry", ""), "dry-running": ("heating", "rising", None, "dry", "dryrun"),
    "dry-done": ("hold", "dry_done", "dry_done", "dry", ""), "purge": ("purge", "purge", None, "auto", "purge"),
    "cooldown": ("cooldown", "cooldown", None, "off", "cool"), "off": ("off", "user", None, "off", ""),
    "off-cooling": ("cooldown", "cooldown", None, "off", "cool"),
    "ota": ("update", "update", "update", "off", ""),
    **{f"fault-{c}": ("fault", c, None, "off", "fault") for c in HEATER_FAULTS},
    "inhibit-sensor": ("auto_wait", "idle", "sensor", "auto", "sensor"), "inhibit-strap": ("auto_wait", "idle", "strap", "auto", ""),
    "inhibit-timer": ("auto_wait", "idle", "timer", "auto", ""),
    "owner-down": ("fault", "owner", None, "off", "owner"),
    "filter-due": ("heating", "rising", None, "auto", "fdue"), "filter-unknown": ("heating", "rising", None, "auto", "funk"),
    "filter-persist": ("heating", "rising", None, "auto", "fper"),
    "history-gaps": ("heating", "rising", None, "auto", "gaps"), "history-lost": ("heating", "rising", None, "auto", "lost"),
    "reboot": ("heating", "rising", None, "on", "reboot"),
    "faults-10": ("off", "user", None, "off", "f10"), "faults-empty": ("off", "user", None, "off", "f0"),
    "faults-fail": ("off", "user", None, "off", "ffail"),
}
# The history ring size of the mock, in seconds.
HEATER_RING = 900


class HeaterMock(CoreMock):
    """Fake Panda Breath (--product breath): the shared core of the mocks with the native heater documents of products/breath/API.md:
    the heater and printer state members, the heater settings member, the history and fault routes, and the heater commands. It
    models documents and status codes, not thermal physics: temperatures follow simple ramps."""

    FAMILY = "heater"  # The UI bundle family that / serves.
    APP_MAX = 0x1E0000  # The heater app slot, products/breath/partitions.csv.
    PRODUCT_KEY = "breath"  # The heater product.
    HA_BASE = "panda_breath/188B0EAFDAF0"  # The heater firmware writes the MAC in upper case (pd_ha.c).
    SECRETS = CoreMock.SECRETS + (("printer", ("access_code",)),)  # The printer access code is a secret too.

    def __init__(self, setup: bool = False, scenario: str = "auto-heating", clock=time.monotonic):
        """Creates the fake heater device. setup=True gives a fresh device without a saved network or printer; scenario selects one
        of HEATER_SCENARIOS."""
        if scenario not in HEATER_SCENARIOS:
            raise ValueError(f"Unknown scenario {scenario}")
        super().__init__(setup, clock)
        self.scenario = scenario
        self.boot_id = 17
        self.pending = False  # True answers each heater command with 202.
        self.element_gpio = 0  # Device calibration survives fixture and settings resets.
        self.h = {}  # The heater state fields that the scenario sets.
        self.p = {}  # The printer state fields that the scenario sets.
        self.ring = []  # The history ring: points, oldest first.
        self.hseq = 1000  # The newest history sequence.
        self.h_at = self.now()  # The time of the newest history point.
        self.lost = False  # True answers history with lost true.
        self.faults = []  # The fault history, newest first.
        self.faults_fail = False  # True answers the fault route with 500.
        self.reboot_at = None  # The time a reboot fixture changes boot_id.
        self.scan_pr_until = 0.0  # End time of a printer scan.
        self.full_at = 0.0  # The time from which the printer takes the next full-report request.
        self.apply_breath(scenario)
        # A heater history of 10 minutes with heater cycles before the start.
        for i in range(600):
            self.push(self.hseq - 600 + i + 1, i)

    @staticmethod
    def defaults(setup: bool) -> dict:
        """Returns the heater settings record with its defaults: the core members with Home Assistant off, the source, the printer
        section, and the heater member."""
        cfg = core_defaults(setup, "breath")  # The core members.
        cfg["ha"]["enabled"] = False
        return {
            **cfg,
            "source": "none" if setup else "bambu",
            "printer": {"name": "" if setup else "Workshop P1S", "serial": "" if setup else "01P00A3B1234567",
                        "ip": "" if setup else "192.168.1.42", "model": "" if setup else "C12", "auto_address": True,
                        "access_code": "" if setup else "12345678"},
            "heater": {"target_c": 55, "filter_trig_c": 30, "heat_trig_c": 70,
                       "dry": {"preset": "pla", "custom_c": 55, "custom_h": 12},
                       "classes": {k: {"heat": v[0], "target_c": v[1]} for k, v in HEATER_CLASSES.items()},
                       "purge_s": 300, "filter_life_h": 300, "off_chamber_c": 0, "off_element_c": 0},
        }

    def apply_breath(self, name: str) -> None:
        """Puts the device into one --breath-scenario fixture."""
        op, reason, inhibit, mode, x = HEATER_SCENARIOS[name]
        self.ota = op == "update"
        self.h = {"op": op, "reason": reason, "inhibit": inhibit, "mode": mode, "selected": "auto" if mode == "off" else mode,
                  "fault": reason if op == "fault" else None, "x": x}
        self.p = {"link": "live", "relay": "follow", "relay_ip": "192.168.1.50", "relay_rev": 4, "phase": "printing", "bed": 71.5,
                  "material": "ABS", "cls": "abs", "meta": "ok", "job": ["abs"]}
        if x == "unbind":
            self.cfg["source"] = "none"
            self.cfg["printer"].update(name="", serial="", ip="", model="")
            self.p.update(link="offline", relay="off", relay_ip="", relay_rev=None, phase="unknown", bed=None, material="", cls="other", meta="none", job=[])
        elif x in ("idle", "bedlow"):
            self.p.update(phase="idle" if x == "idle" else "preparing", bed=24.0 if x == "idle" else 28.0)
        elif x == "pla":
            self.p.update(material="PLA", cls="pla", job=["pla"])
        elif x == "unknown":
            self.p.update(material="", cls="other", meta="unknown", job=[])
        elif x == "joblock":
            self.p.update(material="ABS", cls="abs", job=["pla", "abs"])
        elif x == "unconf":
            self.p.update(meta="unconfirmed")
        elif x == "rev3":
            self.p.update(relay_rev=3, meta="old_relay", material="", cls="other", job=[])
        elif x == "direct":
            self.p.update(relay="direct", relay_ip="", relay_rev=None)
        elif x in ("listen", "claim"):
            self.p.update(relay=x, relay_ip="", relay_rev=None, link="waiting")
        elif x == "fwait":
            self.p.update(relay="follow", relay_ip="", relay_rev=None, link="waiting")
        elif x == "pause":
            self.p.update(phase="paused")
        elif x == "offline":
            self.p.update(link="offline")
        elif x == "stale":
            self.p.update(link="stale")
        elif x == "auth":
            self.p.update(link="auth_failed")
        elif x == "conn":
            self.p.update(link="connecting")
        elif x == "err":
            self.p.update(phase="failed")
        elif x == "zero":
            self.cfg["heater"]["target_c"] = 0
        elif x in ("f10", "fault"):
            self.faults = [self.fault_entry(42 - i, HEATER_FAULTS[i % len(HEATER_FAULTS)], 17 if i < 3 else 16) for i in range(10 if x == "f10" else 2)]
        if op == "fault":
            self.faults.insert(0, self.fault_entry(43, reason, self.boot_id))
        self.lost = x == "lost"
        self.faults_fail = x == "ffail"
        self.reboot_at = self.now() + 20 if x == "reboot" else None
        self.event("info", f"Fixture {name}")

    def fault_entry(self, seq: int, code: str, boot: int) -> dict:
        """Returns one fault history record."""
        return {"seq": seq, "code": code, "boot": boot, "up_s": 5421 - seq, "mode": "auto", "target_c": 45, "ch_c": 38.1, "el_c": 71.9,
                "ch_ok": True, "el_ok": True, "heat": False, "air": True}

    def temps(self, i: float) -> tuple:
        """Returns the chamber °C, element °C, target, and output bits of second i: a heater cycle with a 40 s period."""
        op = self.h["op"]
        heat = op == "heating" and int(i) % 40 < 18
        air = op in ("heating", "filter", "hold", "purge", "cooldown", "fault")
        ch = 41.0 + 3.0 * math.sin(i / 60.0) if op != "off" else 24.0
        el = ch + (25.0 if heat else 12.0) if air else ch + 1.0
        tgt = self.eff_target()
        return round(ch, 1), round(el, 1), tgt, (1 if heat else 0) | (2 if air else 0)

    def push(self, s: int, i: float) -> None:
        """Adds one history point with sequence s."""
        c, e, tgt, f = self.temps(i)
        gap = self.h["x"] == "gaps" and s % 97 < 6
        self.ring.append({"s": s, "c": None if gap else c, "e": None if gap else e, "t": tgt, "f": f})
        del self.ring[:-HEATER_RING]

    def dry_c(self):
        """Returns the Dry target of the selected preset in degrees C (breath_dry_target_c)."""
        D = self.cfg["heater"]["dry"]
        return 55 if D["preset"] == "pla" else 60 if D["preset"] == "petg" else D["custom_c"]

    def dry_h(self):
        """Returns the Dry hours of the selected preset (breath_dry_hours): 12 for PLA and PETG, the custom hours for custom."""
        D = self.cfg["heater"]["dry"]
        return 12 if D["preset"] in ("pla", "petg") else D["custom_h"]

    def eff_target(self):
        """Returns the effective target of the fixture, or None."""
        H = self.cfg["heater"]
        if self.h["op"] in ("off", "fault", "update", "auto_wait"):
            return None
        if self.h["mode"] == "dry":
            return self.dry_c()
        if self.h["mode"] == "on":
            return H["target_c"] or None
        # Auto heats to the material temperature only; the On target does not limit it (breath_policy.c class_target).
        cl = H["classes"][self.p["cls"]]
        return cl["target_c"] if cl["heat"] and self.h["op"] != "filter" else None

    def tick_family(self, now: float) -> None:
        """Advances the history ring at one point per second and the reboot fixture."""
        while now - self.h_at >= 1.0:
            self.h_at += 1.0
            self.hseq += 1
            self.push(self.hseq, self.hseq)
        if self.reboot_at is not None and now >= self.reboot_at:
            self.reboot_at = None
            self.boot_id += 1
            self.h.update(op="auto_wait", reason="idle", mode="auto", selected="auto")
            self.ring = []

    def restart_family(self, now: float) -> None:
        """Keeps the heater fixture over a restart: the mock models no heater boot."""

    def heater_doc(self) -> dict:
        """Returns the heater member of the state document."""
        H, h, x = self.cfg["heater"], self.h, self.h["x"]
        pt = self.ring[-1] if self.ring else None
        c, e, tgt, f = self.temps(self.hseq)
        sensor = h["inhibit"] == "sensor" or h["reason"] in ("sensor_open", "sensor_short", "sensor_adc")
        cl = H["classes"][self.p["cls"]]
        used = None if x == "funk" else 312.0 if x == "fdue" else 12.4
        life = H["filter_life_h"]
        fc = h["fault"]
        led = lambda m: ("blink1" if fc else "on") if h["mode"] == m else "off"
        dry_run = x == "dryrun"
        return {
            "mode": h["mode"], "selected": h["selected"], "enabled": h["mode"] != "off", "op": h["op"], "reason": h["reason"],
            "inhibit": h["inhibit"],
            "target": {"eff_c": self.eff_target(), "src": "dry" if h["mode"] == "dry" else "shared" if h["mode"] == "on" else "class" if self.eff_target() else "none",
                       "shared_c": H["target_c"], "class_c": cl["target_c"]},
            "chamber": {"c": None if sensor else c, "raw_c": None if sensor else round(c + 0.6, 1), "valid": not sensor, "age_ms": 40, "fault": "open" if sensor else None},
            "element": {"c": e, "raw_c": round(e + 0.4, 1), "valid": True, "age_ms": 40, "fault": None},
            "element_gpio": self.element_gpio,
            "heater_on": bool(f & 1), "blower_on": bool(f & 2),
            "dry": {"preset": H["dry"]["preset"], "target_c": self.dry_c(), "hours": self.dry_h(), "running": dry_run, "left_s": 27000 if dry_run else None,
                    "total_s": 43200 if dry_run else None},
            "purge_left_s": 214 if h["op"] == "purge" else None,
            "cool_left_s": 18 if h["op"] == "cooldown" else None,
            "material": {"name": self.p["material"], "cls": self.p["cls"], "heat": cl["heat"], "cls_target_c": cl["target_c"], "job": self.p["job"],
                         "job_lock": x == "joblock", "meta": self.p["meta"]},
            "filter": {"used_h": used, "left_h": None if used is None else max(0.0, life - used), "life_h": life, "due": used is not None and used >= life,
                       "persist_ok": x != "fper"},
            "fault": {"code": fc, "seq": 43 if fc else None},
            "leds": {"auto": led("auto"), "on": led("on"), "dry": led("dry"), "power": "off" if h["mode"] == "off" else "on"},
            "boot_id": self.boot_id, "seq": pt["s"] if pt else self.hseq, "point": pt,
        }

    def printer_doc(self) -> dict:
        """Returns the printer member of the state document."""
        P, C = self.p, self.cfg["printer"]
        fresh = {"state": "fresh", "age_s": 2}
        stale = {"state": "stale", "age_s": 75}
        f = stale if P["link"] == "stale" else {"state": "missing", "age_s": None} if P["link"] != "live" else fresh
        return {"source": self.cfg["source"], "link": P["link"], "phase": P["phase"], "progress": 42, "remaining_min": 63, "layer": 120,
                "total_layers": 300, "nozzle": 230.1, "nozzle_target": 230, "bed": P["bed"], "bed_target": 70 if P["bed"] else None,
                "fan": 40, "stage": 0 if P["phase"] == "printing" else None,
                "stage_text": "Printing" if P["phase"] == "printing" else "", "error": P["phase"] == "failed",
                "warning": False, "print_error": 50348044 if P["phase"] == "failed" else 0, "job": "bracket.3mf" if P["link"] == "live" else "",
                "age_s": 75 if P["link"] == "stale" else 2, "full_wait_s": max(0, math.ceil(self.full_at - self.now())),
                "name": C["name"], "model": C["model"], "serial": C["serial"], "ip": C["ip"],
                "relay": P["relay"], "relay_ip": P["relay_ip"], "relay_rssi": -54 if P["relay_ip"] else None, "rssi_smooth": -55,
                "tray": {"kind": "ams", "ams": 0, "slot": 2} if P["material"] else {"kind": "none", "ams": None, "slot": None},
                "material": P["material"], "chamber": 38.5 if P["link"] == "live" else None, "relay_rev": P["relay_rev"],
                "fields": {"phase": f, "bed": f, "tray": dict(f, state="unconfirmed") if P["meta"] == "unconfirmed" else f,
                           "material": dict(f, state="unconfirmed") if P["meta"] == "unconfirmed" else f}}

    def family_state(self) -> dict:
        """Returns the heater and printer members of the state document."""
        return {"heater": self.heater_doc(), "printer": self.printer_doc()}

    def hist_page(self, after, limit) -> dict:
        """Returns one GET /api/heater/history page: points after the cursor, at most limit (1 to 120)."""
        pts = [p for p in self.ring if after is None or p["s"] > after][:limit]
        first = self.ring[0]["s"] if self.ring else 0
        return {"boot_id": self.boot_id, "interval_s": 1, "next": pts[-1]["s"] if pts else (after or 0),
                "lost": self.lost or (after is not None and 0 < after < first - 1), "points": pts}

    def info(self) -> dict:
        """Returns the /api/info document of the heater firmware."""
        return {"product": PRODUCTS["breath"]["name"], "version": self.version, "project": PRODUCTS["breath"]["project"],
                "build": self.build, "idf": "v5.5.5", "elf_sha256": "0" * 64, "mac": "18:8b:0e:af:da:f0", "chip": "ESP32-C3 rev 0.4", "running": "app1",
                "safe_mode": False,
                "inactive": {"label": "app0", "project": "panda_breath", "version": "V1.0.4", "valid": True, "is_stock": True},
                "web": {"ws_clients": 1, "ws_send_fails": 0, "work_max_ms": 12}, "heap": {"free": 46000, "min": 18000, "largest": 38000}, "features": dict(PRODUCTS["breath"]["features"]),
                "family": "heater"}

    def set_fixture(self, **kw) -> None:
        """Sets test fixtures: scenario (a HEATER_SCENARIOS name) and pending (202 answers). Unknown names raise ValueError."""
        for k, v in kw.items():
            if k == "scenario" and v in HEATER_SCENARIOS:
                self.apply_breath(v)
            elif k == "pending" and v in (True, False):
                self.pending = v
            else:
                raise ValueError(f"Unknown fixture {k}={v!r}")

    def apply(self, doc) -> list:
        """Refuses a foreign root member (400), checks and applies the heater, printer, and source members, then the core members.
        Returns each changed group once, in the firmware order: device, wifi, source, printer, ha, heater."""
        if not isinstance(doc, dict):
            raise ValueError("settings must be an object")
        for key in doc:
            if key not in HEATER_SETTING_ROOTS:
                raise ValueError(f"{key} is not a setting of this product")
        cand = copy.deepcopy(self.cfg)
        if "heater" in doc:
            hp = doc["heater"]
            H = cand["heater"]
            rng = {"target_c": (0, 60), "filter_trig_c": (0, 120), "heat_trig_c": (0, 120), "purge_s": (0, 1800),
                   "filter_life_h": (1, 5000)}
            for k, v in hp.items():
                if k in rng:
                    if not isinstance(v, int) or isinstance(v, bool) or not rng[k][0] <= v <= rng[k][1]:
                        raise ValueError(f"heater.{k} must be a whole number from {rng[k][0]} to {rng[k][1]}")
                    H[k] = v
                elif k in ("off_chamber_c", "off_element_c"):
                    if not pwr_is_number(v) or not -5 <= v <= 5:
                        raise ValueError(f"heater.{k} must be a number from -5 to 5")
                    H[k] = v
                elif k == "dry":
                    for dk, dv in v.items():
                        if dk == "preset" and dv in ("pla", "petg", "custom"):
                            H["dry"]["preset"] = dv
                        elif dk == "custom_c" and isinstance(dv, int) and 40 <= dv <= 60:
                            H["dry"]["custom_c"] = dv
                        elif dk == "custom_h" and isinstance(dv, int) and 0 <= dv <= 99:
                            H["dry"]["custom_h"] = dv
                        else:
                            raise ValueError(f"heater.dry.{dk} is not valid")
                elif k == "classes":
                    for ck, cv in v.items():
                        if ck not in HEATER_CLASSES:
                            raise ValueError(f"heater.classes.{ck} is not a class")
                        if "heat" in cv:
                            H["classes"][ck]["heat"] = bool(cv["heat"])
                        if "target_c" in cv:
                            if not isinstance(cv["target_c"], int) or not 30 <= cv["target_c"] <= 60:
                                raise ValueError(f"heater.classes.{ck}.target_c must be from 30 to 60")
                            H["classes"][ck]["target_c"] = cv["target_c"]
                else:
                    raise ValueError(f"heater.{k} is not a setting")
        if "source" in doc:
            if doc["source"] not in ("bambu", "none"):
                raise ValueError("source must be bambu or none")
            cand["source"] = doc["source"]
        pr = doc.get("printer")
        if isinstance(pr, dict):
            if pr.get("source") == "none":
                cand["source"] = "none"
                cand["printer"].update(name="", serial="", ip="", model="", access_code="")
            else:
                for k in ("name", "serial", "ip", "model", "auto_address", "access_code"):
                    if k in pr:
                        cand["printer"][k] = pr[k]
        core_patch(cand, {k: v for k, v in doc.items() if k not in ("heater", "printer", "source")}, HEATER_SETTING_ROOTS)
        changed = [g for g in HEATER_GROUPS if self.cfg[g] != cand[g]]
        self.commit(cand, changed)
        if "source" in changed or "printer" in changed:
            if self.cfg["source"] == "none":
                self.apply_breath("auto-no-printer" if self.h["mode"] != "on" else "link-offline")
            else:
                self.apply_breath("link-auth" if self.cfg["printer"]["access_code"] == "00000000" else "auto-heating")
        return changed

    def command(self, doc) -> tuple:
        """Runs a heater command, the shared printer_scan and refresh, or a core command. A power owner command is unknown here."""
        if not isinstance(doc, dict) or not isinstance(doc.get("cmd"), str):
            raise MockHttpError(400, "missing cmd field")
        name, h = doc["cmd"], self.h
        if name in ("heater_mode", "heater_enable", "drying_start", "drying_stop", "filter_reset", "heater_sensor_map"):
            if h["x"] == "owner":
                raise MockHttpError(503, "heater control is not running")
            if name in ("heater_mode", "heater_enable") and h["op"] == "update":
                raise MockHttpError(409, "a firmware update is running")
            out = self.heater_command(name, doc)
            return (202, {"ok": True, "pending": True}) if self.pending else out
        if name == "printer_scan":
            self.scan_pr_until = self.now() + 3
            return 200, {"ok": True}
        if name == "refresh":
            # The shared full-report request: one each 5 min per printer (pd_bambu.c PUSH_INTERVAL_US); a failure is a 400.
            wait = math.ceil(self.full_at - self.now())  # Seconds until the next full report is allowed.
            if self.cfg["source"] != "bambu":
                raise MockHttpError(400, "cannot request a full report: ESP_ERR_INVALID_STATE")
            if wait > 0:
                raise MockHttpError(400, f"full report not due for {wait} s")
            self.full_at = self.now() + 300
            self.event("info", "Asked the printer for a full report")
            return 200, {"ok": True}
        return super().command(doc)

    def heater_command(self, name: str, doc: dict) -> tuple:
        """Runs one heater command on the fixture state."""
        h = self.h
        if name == "heater_mode":
            m = doc.get("mode")
            if m not in ("auto", "on", "dry", "off"):
                raise MockHttpError(400, "mode must be auto, on, dry, or off")
            if m == "off":
                return self.heater_command("heater_enable", {"on": False})  # Mode off only disables (breath_change.c).
            if h["fault"]:
                raise MockHttpError(409, "a fault is latched: turn the heater off first")
            if m == "dry" and h["x"] == "dryrun":
                return 200, {"ok": True}  # Repeating the mode keeps the running timer.
            h.update(mode=m, selected=m, inhibit=None, x="")
            h.update({"auto": {"op": "heating", "reason": "rising"}, "on": {"op": "heating", "reason": "rising"},
                      "dry": {"op": "hold", "reason": "dry_ready"}}[m] if self.cfg["source"] == "bambu" or m != "auto" else {"op": "auto_wait", "reason": "no_printer"})
        elif name == "heater_enable":
            if not isinstance(doc.get("on"), bool):
                raise MockHttpError(400, "on must be true or false")
            if doc["on"]:
                if h["fault"]:
                    raise MockHttpError(409, "a fault is latched: turn the heater off first")
                return self.heater_command("heater_mode", {"mode": h["selected"]})
            h.update(mode="off", op="off", reason="user", fault=None, x="")
        elif name == "drying_start":
            if h["mode"] != "dry":
                raise MockHttpError(409, "drying needs Dry mode")
            h.update(op="heating", reason="rising", x="dryrun")
        elif name == "drying_stop":
            h.update(op="cooldown", reason="dry_done", x="")
        elif name == "heater_sensor_map":
            gpio = doc.get("element_gpio")  # Physical pin for the element.
            if set(doc) != {"cmd", "element_gpio"} or not pwr_is_number(gpio) or gpio not in (0, 1):
                raise MockHttpError(400, "element_gpio must be 0 or 1")
            if h["mode"] != "off" or h["op"] == "update" or self.temps(self.hseq)[3]:
                raise MockHttpError(409, "Sensor mapping blocked while active. Turn off the heater and wait for the blower to stop.")
            self.element_gpio = int(gpio)
        elif name == "filter_reset":
            # The baseline needs the blower, the heater, and the postrun off (breath_control.c execute_filter_reset).
            if self.temps(self.hseq)[3] or h["op"] in ("purge", "cooldown"):
                raise MockHttpError(503, "the output owner is not available")
            self.h["x"] = "" if self.h["x"] in ("fdue", "funk") else self.h["x"]
        return 200, {"ok": True}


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

    def down(self, command=None) -> bool:
        """Rejects competing restarts with 409 and other requests with 503 during the restart interval."""
        if mock_now() < MOCK.down_until:
            conflict = isinstance(command, dict) and command.get("cmd") in RESTART_COMMANDS  # Another restart request.
            self.send_json(409 if conflict else 503, {"ok": False, "error": "restarting"})
            return True
        return False

    def body(self) -> bytes:
        """Reads the request body."""
        return self.rfile.read(int(self.headers.get("Content-Length") or 0))

    def send_text(self, code: int, text: str, headers: dict | None = None, ctype: str = "text/html; charset=utf-8") -> None:
        """Sends a plain or HTML text answer with optional extra headers and content type."""
        body = text.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def send_stock_text(self, code: int, text: str, ctype: str) -> None:
        """Sends one of the two Touch replies with only Content-Type and Content-Length, as the stock routes do: no
        Cache-Control and no other extension header."""
        body = text.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def send_redirect(self) -> None:
        """Answers 302 like the captive handlers of the power firmware: to the hotspot address while the hotspot runs, else to /."""
        w = MOCK.cfg["wifi"]
        self.send_text(302, "", {"Location": f"http://{w['ap_ip']}/" if MOCK.ap_on else "/"})

    def power_get(self, u) -> None:
        """Serves a GET of the power mock: the power UI bundle or the safe-mode recovery page at /, the API of the normal route table or
        the restricted safe-mode table, the captive probes, and JSON 404 for an absent API path."""
        m = MOCK  # The power mock.
        if u.path == "/":
            if m.safe_mode:
                return self.send_text(200, PWR_SAFE_PAGE)
            page = page_path(m.FAMILY)  # The UI bundle of the mock family.
            if not page.exists():
                return self.send_text(503, "UI not built: run bun run build in ui/")
            data = page.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Encoding", "gzip")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            self.wfile.write(data)
            return
        if u.path == "/ws" and not m.safe_mode:
            return self.websocket()
        if self.down():
            return
        with LOCK:
            m.tick()
            if u.path in ("/generate_204", "/gen_204", "/hotspot-detect.html", "/connecttest.txt", "/ncsi.txt"):
                return self.send_redirect()
            if u.path == "/api/info":
                return self.send_json(200, m.info())
            if not m.safe_mode:
                if u.path == "/api/state":
                    return self.send_json(200, m.state())
                if u.path == "/api/settings":
                    return self.send_json(200, m.settings(parse_qs(u.query).get("credentials") == ["1"]))
                if m.FAMILY == "heater":
                    if u.path == "/api/heater/history":
                        q = {}  # Firmware accepts only unsigned decimal fields in the raw query.
                        for field in u.query.split("&") if u.query else ():
                            key, _, value = field.partition("=")  # One name and its digits.
                            if (key not in ("after", "limit") or key in q or len(value) > 10
                                    or not value.isascii() or not value.isdecimal()):
                                return self.send_json(400, {"ok": False, "error": "invalid history query"})
                            q[key] = int(value)
                        after, limit = q.get("after", 0), q.get("limit", 120)  # Defaults apply only to absent fields.
                        if after > 0xFFFFFFFF:
                            return self.send_json(400, {"ok": False, "error": "invalid history cursor"})
                        if not 1 <= limit <= 120:
                            return self.send_json(400, {"ok": False, "error": "limit must be from 1 to 120"})
                        if m.h["x"] == "owner":
                            return self.send_json(503, {"ok": False, "error": "heater control is not running"})
                        return self.send_json(200, m.hist_page(after, limit))
                    if u.path == "/api/heater/faults":
                        if m.faults_fail:
                            return self.send_json(500, {"ok": False, "error": "fault records unreadable"})
                        return self.send_json(200, {"boot_id": m.boot_id, "faults": m.faults[:10]})
                    if u.path == "/api/printers":
                        busy = m.now() < m.scan_pr_until
                        prs = [] if busy else [{"serial": "01P00A3B1234567", "ip": "192.168.1.42", "model": "C12", "name": "Workshop P1S"},
                                                {"serial": "03919A3B0400123", "ip": "192.168.1.77", "model": "N2S", "name": "A1"}]
                        return self.send_json(200, {"busy": busy, "printers": prs})
                elif u.path == "/api/power/history":
                    return self.send_json(200, {"interval_s": 1, "power_w": list(m.history)})
                elif u.path == "/cmd":
                    # The stock 405 bytes for the wrong method on the POST-only Touch route.
                    return self.send_stock_text(405, "Specified method is invalid for this resource", "text/plain")
                elif u.path == "/get_power":
                    # The Panda Touch HTTP fallback status: the 67-byte cmd 1 frame from the fake state, with no cache header.
                    # The request is an HTTP contact only from the learned Touch address. The mock does not model the UART or
                    # the meter status bits.
                    m.touch_http(m.now(), self.client_address[0])
                    data = m.touch_status_frame()
                    self.send_response(200)
                    self.send_header("Content-Type", "application/octet-stream")
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    return self.wfile.write(data)
                elif u.path == "/update_ele_data":
                    # The stock power JSON that monitoring tools poll (BIGTREETECH pwr_api.md): string auto_poweroff and countdown.
                    p = m.power_doc(m.now())
                    mt = p["meter"]
                    left = p["countdown_left_s"] if p["countdown_left_s"] is not None else m.cfg["pwr"]["countdown_s"]
                    return self.send_json(200, {"countdown_state": p["countdown_ctl"],
                                                "auto_poweroff": "1" if p["auto_off"] else "0", "countdown": str(left),
                                                "voltage": mt["voltage_v"] or 0, "current": mt["current_a"] or 0, "power": mt["power_w"] or 0,
                                                "power_state": int(p["relay"]), "usb_state": int(p["usb1"]), "ele": mt["energy_kwh"] or 0})
                if u.path == "/api/log":
                    return self.send_json(200, {"seq": m.seq, "events": [{k: e[k] for k in ("t", "level", "msg")} for e in m.log]})
                if u.path == "/api/wifi/scan":
                    busy = m.now() < m.scan_wifi_until
                    nets = [] if busy else [{"ssid": "Workshop-2G", "rssi": -48, "secure": True}, {"ssid": "HomeNet", "rssi": -61, "secure": True},
                                            {"ssid": "Garage_IoT", "rssi": -70, "secure": True}, {"ssid": "Guest", "rssi": -74, "secure": False},
                                            {"ssid": "HomeNet", "rssi": -80, "secure": True}, {"ssid": "", "rssi": -85, "secure": True}]
                    return self.send_json(200, {"busy": busy, "networks": nets})
            if u.path.startswith("/api/"):
                # /api/printers, /api/audio, /api/diagnostics, and every other absent route answer a JSON 404; so does the whole
                # state, settings, and log API of the safe-mode table.
                return self.send_json(404, {"ok": False, "error": "unknown API path"})
            if m.ap_on:
                return self.send_redirect()
        self.send_text(404, "Not found")

    def advance_clock(self, raw: bytes) -> None:
        """Advances the manual clock of the power mock and runs the owner ticks that come due. power_post calls it only for a
        power mock started with --manual-clock."""
        m = MOCK  # The power mock.
        try:
            seconds = float(json.loads(raw, parse_constant=pwr_reject_constant)["seconds"])
        except (ValueError, TypeError, KeyError):
            return self.send_json(400, {"ok": False, "error": "seconds is required as a number"})
        if not math.isfinite(seconds) or seconds < 0:
            return self.send_json(400, {"ok": False, "error": "seconds must be a number of 0 or more"})
        with LOCK:
            m.advance_test_clock(seconds)
            now = m.now()
        return self.send_json(200, {"ok": True, "now": now})

    def power_post(self, u) -> None:
        """Serves a POST of the power mock: settings and commands, with the firmware status codes. Everything else is a JSON 404."""
        m = MOCK  # The power mock.
        raw = self.body()
        if u.path == "/__test/advance" and isinstance(m.clock, TestClock):
            # The test clock route answers during a restart, so a test can pass the restart delay. Without --manual-clock
            # the path is an ordinary unknown path.
            return self.advance_clock(raw)
        if u.path != "/api/command" and self.down():
            return
        if not m.safe_mode and m.FAMILY == "power" and u.path == "/get_power":
            # The stock 405 bytes for the wrong method on the GET-only Touch status route.
            return self.send_stock_text(405, "Specified method is invalid for this resource", "text/plain")
        if u.path == "/cmd" and not m.safe_mode and m.FAMILY == "power":
            # The Panda Touch HTTP fallback: the stock decode, the five HTTP handlers, and pwr_ok only for a handler result of 0.
            # Both bodies use text/html and carry no cache header.
            with LOCK:
                m.tick()
                result = m.touch_http_frame(raw, self.client_address[0])
            return self.send_stock_text(200, "pwr_ok" if result == 0 else "pwr_failed", "text/html")
        if u.path in ("/api/settings", "/api/command") and not (m.safe_mode and u.path == "/api/settings"):
            settings = u.path == "/api/settings"  # True for the settings route.
            try:
                doc = json.loads(raw, parse_constant=pwr_reject_constant)
            except ValueError:
                return self.send_json(400, {"ok": False, "error": "Settings are not valid JSON" if settings else "invalid JSON"})
            with LOCK:
                if self.down(None if settings else doc):
                    return
                try:
                    if settings:
                        return self.send_json(200, {"ok": True, "changed": m.apply(doc)})
                    status, body = m.command(doc)
                    return self.send_json(status, body)
                except MockHttpError as e:
                    return self.send_json(e.status, {"ok": False, "error": e.message})
                except ValueError as e:
                    return self.send_json(400, {"ok": False, "error": str(e)})
        self.send_json(404, {"ok": False, "error": "unknown API path"})

    def do_GET(self):
        """Handles GET requests."""
        u = urlparse(self.path)
        if isinstance(MOCK, CoreMock):
            return self.power_get(u)
        if u.path == "/":
            data = page_path("light").read_bytes()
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
                                            "build": MOCK.build, "idf": "v5.5.5", "elf_sha256": "0" * 64, "mac": "18:8b:0e:af:da:f0", "chip": "ESP32-C3 rev 0.4",
                                            "running": "app0", "safe_mode": False, "inactive": {"label": "app1", "project": "panda_status", "version": "V2.0.0",
                                                                            "valid": True, "is_stock": True},
                                            "web": {"ws_clients": 1, "ws_send_fails": 0, "work_max_ms": 12}, "heap": {"free": 46000, "min": 18000, "largest": 38000}})
            if u.path == "/api/log":
                return self.send_json(200, {"seq": MOCK.seq, "events": [{k: e[k] for k in ("t", "level", "msg")} for e in MOCK.log]})
            if u.path == "/api/audio" and not PRODUCT["features"]["audio"]:
                return self.send_json(404, {"ok": False, "error": "this product has no audio"})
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
                                        {"serial": "03919A3B0400123", "ip": "192.168.1.77", "model": "N2S", "name": "A1"}]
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
            if isinstance(MOCK, CoreMock) and len(data) > MOCK.APP_MAX:
                return self.send_json(400, {"ok": False, "error": "The image is larger than the app slot"})
            with LOCK:
                if mock_now() < MOCK.down_until:
                    return self.send_json(409, {"ok": False, "error": "restart pending"})
                if isinstance(MOCK, CoreMock) and MOCK.ota:
                    return self.send_json(400, {"ok": False, "error": "a firmware update is running"})
                MOCK.version, MOCK.build = "1.0.1", f"20261101-{random.randint(2, 99)}"
                MOCK.event("info", f"Firmware update written, {len(data)} bytes")
                MOCK.down_until = mock_now() + 5
                if isinstance(MOCK, CoreMock):
                    MOCK.restart()  # The new boot recomputes the outputs from the stored records.
                else:
                    reset_cfg_seq(MOCK)  # The new boot starts the settings sequence at 0.
            return self.send_json(200, {"ok": True, "restart_ms": 1500})
        if isinstance(MOCK, CoreMock):
            return self.power_post(u)
        try:
            doc = json.loads(self.body() or b"{}")
        except ValueError:
            return self.send_json(400, {"ok": False, "error": "Not JSON"})
        with LOCK:
            if self.down(doc if u.path == "/api/command" else None):
                return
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
        if ARGS.no_ws or mock_now() < MOCK.down_until:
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
                if mock_now() < MOCK.down_until:
                    break
                with LOCK:
                    st = MOCK.state()
                    new = [e for e in MOCK.log if e["seq"] > sent_seq]
                    seq = MOCK.seq  # Newest retained event, or zero while empty.
                    cleared = 0 < sent_seq <= MOCK.cleared_seq  # A clear can precede an append in the same tick.
                sock.sendall(ws_frame(json.dumps({"type": "state", **st})))
                if cleared:
                    sock.sendall(ws_frame(json.dumps({"type": "log", "seq": 0, "events": []})))
                    sent_seq = 0
                if new:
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
    ap.add_argument("--warning", nargs="?", const="", help="report a live printer warning, with an HMS code such as 0C00-0100-0003-0001 or without one")
    ap.add_argument("--link", choices=["connecting", "waiting", "stale", "offline", "auth_failed"], help="hold the printer link of a printer source")
    ap.add_argument("--pwr-scenario", choices=PWR_SCENARIOS, default="normal",
                    help="power fixture of --product pwr, for example tripped, touch-lost, or touch-http")
    ap.add_argument("--breath-scenario", choices=list(HEATER_SCENARIOS), default="auto-heating",
                    help="heater fixture of --product breath, for example fault-driver, hold-pause, or relay-rev3")
    ap.add_argument("--pwr-safe-mode", action="store_true", help="serve the safe-mode recovery fixture of --product pwr")
    ap.add_argument("--touch-pair-after", type=float, default=8.0, help="seconds into a Touch bind window after which the fake Touch answers; 0 never")
    ap.add_argument("--ap-clients", type=int, help="clients on the hotspot of --product pwr; the default is 1 with --setup, else 0")
    ap.add_argument("--manual-clock", action="store_true",
                    help="move the power timers only when POST /__test/advance moves a manual clock; for host tests")
    ARGS = ap.parse_args()
    if ARGS.manual_clock and ARGS.product != "pwr":
        ap.error("--manual-clock applies to --product pwr only")
    PRODUCT = PRODUCTS[ARGS.product]
    if ARGS.product in ("pwr", "breath"):
        light_args = [a for a in ("phase", "source", "mode", "stream", "relay", "link") if getattr(ARGS, a)] + (["follow"] if ARGS.follow else [])
        if light_args:
            ap.error("--" + ", --".join(light_args) + f" are light options and do not apply to --product {ARGS.product}")
        if ARGS.product == "breath":
            if ARGS.pwr_scenario != "normal" or ARGS.pwr_safe_mode:
                ap.error("--pwr-scenario and --pwr-safe-mode apply to --product pwr only")
            MOCK = HeaterMock(ARGS.setup, ARGS.breath_scenario)
        else:
            if ARGS.breath_scenario != "auto-heating":
                ap.error("--breath-scenario applies to --product breath only")
            clock = TestClock() if ARGS.manual_clock else time.monotonic  # The clock of every power timer.
            MOCK = PowerMock(ARGS.setup, ARGS.pwr_scenario, ARGS.pwr_safe_mode, clock=clock, pair_after=ARGS.touch_pair_after)
        if ARGS.ap_clients is not None:
            MOCK.ap_clients = ARGS.ap_clients
    else:
        if ARGS.pwr_scenario != "normal" or ARGS.pwr_safe_mode:
            ap.error("--pwr-scenario and --pwr-safe-mode apply to --product pwr only")
        if ARGS.breath_scenario != "auto-heating":
            ap.error("--breath-scenario applies to --product breath only")
        Mock.follow = ARGS.follow
        Mock.stream_hold = ARGS.stream == "on"
        Mock.link_hold = ARGS.link
        Mock.warning_hold = ARGS.warning
        Mock.relay_hold = ARGS.relay
        MOCK = Mock(ARGS.setup, ARGS.phase, ARGS.source, ARGS.mode)
    server = ThreadingHTTPServer(("127.0.0.1", ARGS.port), Handler)  # The socket listens before the address is printed.
    print(f"{PRODUCT['name']} mock on http://127.0.0.1:{ARGS.port}/", flush=True)
    server.serve_forever()
