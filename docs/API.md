# Panda light firmware wire contract

**Scope.** This contract covers the shared light firmware for the `status` and `jetpack_v2` products.
`status` is the Panda Status V1 light bar. `jetpack_v2` is the Panda Jetpack v2 ring and logo light.
The `pd_product_t` descriptor in each product selects the differences. One part is shared by every
product: the core route table in [HTTP endpoints](#http-endpoints) and its [Safe mode](#safe-mode) table
are normative for all families, with the family differences that each row names. Everything else here
is light-only. Panda Breath (heater) and PWR (power) have their own contracts in
[`../products/breath/API.md`](../products/breath/API.md) and [`../products/pwr/API.md`](../products/pwr/API.md),
which add their product routes, settings, commands, and Home Assistant entities. Do not assume that
another product provides the light settings, topics, or lighting behavior.

The two products use these values:

| Item | `status` | `jetpack_v2` |
|---|---|---|
| Main string | 25-pixel bar on GPIO5 | 12-pixel ring on GPIO4 |
| Effects | Common effects plus `cylon` | Common effects plus `chase`, `twin_chase`, `rainbow_chase` |
| Logo light | none | 4 pixels on GPIO5 |
| Audio | microphone and music | none |
| Fan input for `speed_fan` | printer report | local PWM on GPIO0 |
| Diagnostics routes | off | on |

The rest of this document uses `bar` for the main string. On `jetpack_v2`, the main string is the ring.

All JSON is UTF-8. Colors are `"#rrggbb"` lowercase. Unknown numbers are `null`.

## Settings document

`GET /api/settings`, `POST /api/settings`, and export use this shape. The NVS record uses the same shape but keeps
only `version` and fields that differ from the storage base. Loading applies the record to that base, not to the current factory preset.
A `POST` body may contain any subset. Absent fields keep their value.
An empty string or absent value for `password`, `ap_password`, `access_code`, or `ha.password` keeps the stored value. The exception is `wifi.password`: when `wifi.ssid` changes and `wifi.password` is absent or empty, the stored Wi-Fi password is cleared.

```json
{
  "version": 1,
  "device":  { "hostname": "pandastatus", "lang": "en", "setup_done": false },
  "wifi":    { "ssid": "", "password": "", "ap_mode": "auto", "ap_ssid": "PandaStatus-DAF0",
               "ap_password": "987654321", "ap_ip": "192.168.254.1" },
  "ha":      { "enabled": false, "host": "", "port": 1883, "user": "", "password": "", "discovery": true },
  "source":  "bambu",
  "printer": { "name": "", "serial": "", "ip": "", "access_code": "", "model": "", "auto_address": true },
  "light": {
    "power": true, "mode": "printer", "brightness": 50, "reverse": false,
    "standby_min": 120, "finish_hold_min": 15, "finish_until_next": false, "led_count": 25, "color_order": "GRB", "current_ma": 600,
    "manual": { "effect": "static", "color": "#ffffff", "brightness": 100, "speed": 50, "speed_fan": false, "fill": false, "rest": "#000000" },
    "music":  { "effect": "pulse", "color": "#00b0ff", "palette": "fixed", "brightness": 100, "speed": 50, "sensitivity": 50 },
    "idle_music": false,
    "states": {
      "idle": {"effect": "lagoon", "color": "#126cef", "brightness": 35, "speed": 50, "speed_fan": false, "fill": false, "rest": "#000000"},
      "preparing": {"effect": "lagoon", "color": "#126cef", "brightness": 70, "speed": 50, "speed_fan": false, "fill": false, "rest": "#000000"},
      "heating": {"effect": "dual_heat", "color": "#35b5ff", "brightness": 70, "speed": 50, "speed_fan": false, "fill": false, "rest": "#000000"},
      "printing": {"effect": "lagoon", "color": "#126cef", "brightness": 80, "speed": 50, "speed_fan": false, "fill": true, "rest": "#000000"},
      "paused": {"effect": "lagoon", "color": "#126cef", "brightness": 70, "speed": 50, "speed_fan": false, "fill": true, "rest": "#000000"},
      "finished": {"effect": "lagoon", "color": "#126cef", "brightness": 80, "speed": 50, "speed_fan": false, "fill": false, "rest": "#000000"},
      "error": {"effect": "lagoon", "color": "#126cef", "brightness": 100, "speed": 50, "speed_fan": false, "fill": false, "rest": "#000000"}
    }
  }
}
```

The example is the `status` document. A `jetpack_v2` document uses 12 as the default `light.led_count` and has no
`light.music` or `light.idle_music` group. It adds the `light.logo` group.

A product with a logo light writes this group:

```json
"logo": { "power": true, "effect": "match_theme", "color": "#ffffff", "brightness": 50, "speed": 50 }
```

`light.logo` is present only when `features.logo` is true. A `logo` group on a product without a logo
answers `400` with `light.logo is not available: this product has no logo light`.
The logo pixel count is fixed by the product. `logo_count` reports it. `light.led_count` sets the main string only.
`light.logo.effect` must be in `logo_effects`. A name outside the list answers `400` with
`light.logo.effect must be one of: <names>`. A missing `effect` member is refused when the stored effect is
not offered, with `light.logo.effect is not offered by this product`.

The `pwr` settings section belongs to the power family. A light build rejects a root `pwr` member on
`POST /api/settings`, even when the value is null or empty:

```json
{"ok":false,"error":"pwr is not a setting of this product"}
```

The status is `400`, and the patch changes nothing. A stored record with a root `pwr` member is
rejected at load and falls back to the defaults without erasing the record. This is the only new
settings rejection in a light build. Unknown root members other than the absent family members keep
their old behavior.

Values and ranges:

| Field | Values |
|---|---|
| `device.lang` | `"en"`, `"zh"` |
| `wifi.ap_mode` | `"auto"`, `"always"`, `"off"` |
| `source` | `"bambu"`, `"ha"`, `"ddp"`, `"none"` |
| `light.mode` | `"printer"` while a printer source (`bambu` or `ha`) is set. `"manual"` (UI name Custom color) while `source` is `ddp`. `"manual"` or `"music"` while `source` is `none`. See "Source and mode rules". |
| `light.brightness` | 0..100 |
| profile `effect` | A name from `/api/info.effects`. Both products offer `static`, `breathing`, `strobe`, `wave`, `marquee`, `color_cycle`, `rainbow`, `temperature`, `thermometer`, `lagoon`, `sunset`, `arcade`, `prism`, and `dual_heat`. See the product table for additional effects. |
| profile `brightness` | 0..100 |
| profile `speed` | 1..100. With `speed_fan` true, this is the slowest speed. |
| profile `speed_fan` | `true`, `false` (default). True: the speed rises with the part-cooling fan. Every profile stores it. The UI shows it for `preparing`, `printing`, and `paused`. `status` uses the printer report. `jetpack_v2` uses the local PWM measurement on GPIO0. |
| `light.music.effect` | `pulse`, `level`, `beat`, `bloom`, `rings`, `flow`, `spark` |
| `light.music.palette` | `fixed` (the profile color, default), `beat` (the hue steps on each beat), `rainbow` (the hue drifts through the wheel in about 16 s and steps on each beat) |
| `light.idle_music` | `true`, `false` (default). Printer mode with a printer source and a live link: show the music profile instead of the idle light (UI name Between prints). It has no effect with `ddp`. |
| `light.music.brightness` | 0..100 |
| `light.music.speed` | 1..100. How fast the light falls after a sound: about 1.5 s at 1, about 80 ms at 100. |
| `light.music.sensitivity` | 1..100. Scales the level after automatic gain: ×0.25 at 1, ×1 at 50, ×4 at 100. |
| `light.logo.power` | `true` (default), `false` |
| `light.logo.effect` | A name from `/api/info.logo_effects`: `static`, `breathing`, `strobe`, `color_cycle`, `rainbow`, `match_theme`, `sweep`, `reveal` |
| `light.logo.brightness` | 0..100 |
| `light.logo.speed` | 1..100 |
| `light.standby_min` | 0 (off) or 5..240 |
| `light.finish_hold_min` | 0..240. Minutes of the finished light after a print. No effect while `light.finish_until_next` is `true`. |
| `light.finish_until_next` | `true`, `false` (default). True: the finished light shows until the next print. `finish_hold_min` keeps its value. |
| `light.led_count` | 1..100 |
| `light.color_order` | `GRB`, `RGB`, `BRG`, `RBG`, `GBR`, `BGR` |
| `light.current_ma` | 100..1200. On `jetpack_v2`, one budget covers the ring and the logo. One scale factor applies to both strings. |
| `printer.ip`, `wifi.ap_ip` | dotted IPv4 or empty |
| `ha.port` | 1..65535 |

Finished hold: it starts when a job that the device saw active changes to `finished`, in printer mode, if `finish_until_next`
is `true` or `finish_hold_min` is above 0. The time limit counts from that start. A settings change applies to a running hold at
once, but never starts one. The next job, a live printer error, another light mode, or a restart ends it. While it runs, the
light does not go to standby. Older firmware ignores `finish_until_next` and uses `finish_hold_min`.

New devices and lighting resets use Lagoon. Each preset sets seven profiles. Loading an older record keeps
its profiles, including omitted fields. Before downgrading, change all main and logo effects to names the
older firmware accepts. An unknown effect can cause older firmware to reject the entire settings record.

`lagoon`, `sunset`, `arcade` and `prism` use fixed palettes. With `fill` enabled, printing and paused show
job progress when known. Paused uses amber. Finished settles to green after one sweep. Errors pulse red.
The manual profile uses the printing pattern without progress.

`dual_heat` shows bed progress in blue on the left and nozzle progress in orange on the right, regardless
of `reverse`. The bar fills from the ends toward the center. The ring fills from the bottom toward the top.
Each side uses `clamp((actual - 25) / (target - 25), 0, 1)`. A missing reading or a target at or below
25 °C (bed) or 40 °C (nozzle) leaves that side dark. The center or top lights white only when both
heaters reach their targets. During preparation, this effect stays visible while either heater has a valid
reading and active target. Other heating profiles require a gap of more than 5 °C below target.

The logo lights B, I, Q and U in order. `sweep` moves a highlight across the letters. `reveal` lights them
in sequence. Both effects use 78% of the selected brightness except during Idle and Finished, when they
use the full setting. `match_theme` follows the displayed state and uses the printing palette, or Lagoon if the
printing profile has no theme. Selecting a preset does not change the logo settings.

Music effects: `pulse` makes the whole bar follow the sound. `level` is a level bar with a falling peak pixel.
`beat` flashes on each beat. `bloom` is a level bar from the center to both ends. `rings` sends a ring from the
center outward on each beat. `flow` streams loudness colors from the center outward. `spark` shows random
sparks, denser when loud, with a burst on each beat.

`temperature` (UI label Temperature (Hotend)) reads the nozzle (`nozzle`, `nozzle_target`), with cold point
40 °C and fallback top 300 °C. `thermometer` (UI label Thermometer (Bed)) reads the bed (`bed`,
`bed_target`), with cold point 25 °C and fallback top 120 °C. Both draw the same bar from their own source:
the top is the target when it is known and above the cold point, otherwise the fallback top. The lit fraction
is `clamp((actual - cold) / (top - cold), 0, 1)`, and at least one LED lights for a known temperature. The lit
part shows a position gradient from blue at the first pixel to red at the last, not the absolute temperature,
and it always animates with a wave at the profile speed. The boundary pixel blends toward `rest`. An unknown
actual temperature shows the profile `color` with the same wave and the same 25% level floor. Both effects
ignore `fill` and honor `speed` and `speed_fan`.
Firmware older than 0.1.13 rejects these names and loads default settings, so switch profiles off them
before a downgrade. Firmware older than 0.7.0 does not know `heating`: it ignores `light.states.heating`, keeps
the other settings, and drops the `heating` profile at its next save. It draws `temperature` and `thermometer`
with the older nozzle color scale.

When older firmware loads default settings, the Wi-Fi, Home Assistant, and printer values are empty. The device starts its setup hotspot and must be set up again.

`cylon` sweeps one lit head back and forth with a fading tail, in `color`. One `speed` period is one
round trip. It honors `fill` like the other animated effects: with a known progress, the effect runs on the done
part of the bar and `rest` fills the remainder. Firmware older than 0.1.16 rejects
`cylon` and loads default settings, so switch profiles off it before a downgrade.

`chase`, `twin_chase`, and `rainbow_chase` are chase effects. A head moves from pixel 0 to the last
pixel and wraps to 0, one lap per `speed` period. The tail length is `max(2, n / 3)` pixels.
`chase` uses the profile `color`. `twin_chase` adds a second head half a string away, and each pixel
takes the larger level. `rainbow_chase` uses the hue of the period phase for all lit pixels of the frame.
`fill` applies after the effect, as for the other effects. `status` does not offer these effects.
`jetpack_v2` offers them and does not offer `cylon`. A profile patch can use only an effect in
`/api/info.effects`. A name outside the list answers `400` with `<path> must be one of: <names>`.

The microphone runs only while the light shows music: music mode, or idle music while the printer is idle on a live link.
Music mode exists only with source none, so it shows no printer error. Music mode has
no standby and no finished hold. While idle music shows music, standby does not apply and `light.state` reports `idle`.
Preparing, printing, paused, finished, and errors show their profiles.
A record without `light.music` loads its defaults. Firmware older than 0.2.0 rejects `light.mode` `music`,
so switch the mode before a downgrade. Firmware older than 0.3.0 ignores `palette` and `idle_music`, but rejects the
effects `bloom`, `rings`, `flow`, and `spark` and loads default settings, so switch to an older effect before a downgrade.

A product without audio has no music mode. `jetpack_v2` sets `features.audio` false and does not write
`light.music` or `light.idle_music`. These patches answer `400` and change nothing:

- `light.mode` `music`: `light.mode cannot be music: this product has no microphone`
- `light.idle_music` true: `light.idle_music cannot be on: this product has no microphone`
- A `music` group: `light.music is not available: this product has no microphone`

### Source and mode rules

The selected source decides the light mode. Settings validation refuses any other pair.

| `source` | `light.mode` | Music |
|---|---|---|
| `none` | `manual` (Custom color) or `music` | The `music` mode. |
| `bambu` or `ha` | `printer` | Only `light.idle_music` (Between prints). |
| `ddp` | `manual` (Custom color) | None. The microphone stays off. |

A `POST /api/settings` patch whose result holds another pair answers `400` with one of these messages, and it changes nothing:

- `light.mode must be printer while a printer source is set`
- `light.mode must be manual while the source is ddp`
- `light.mode must be manual or music while the source is none`

The check runs on the result of the whole patch, so one patch can set `source` and `light.mode` together.
On a product without audio, the music entries do not apply. `music` and `light.idle_music` true are refused.
A patch that changes `source` and does not set `light.mode` sets the mode:

| New `source` | New `light.mode` |
|---|---|
| `bambu` or `ha` | `printer`. `light.idle_music` stays as it was. |
| `ddp` | `manual`. This includes a change from `none` with `music`. |
| `none` | `manual`, unless the old mode was `music`, which stays `music`. |

The first-run setup page sets `source` this way. It does not need to send `light.mode`.
The `lighting_reset` command resets all light settings to the defaults and then applies the same rule:
`manual` for source `none` and `ddp`, `printer` for a printer source.

At load, the firmware fixes a stored pair that the rules refuse, then saves the migrated record once: a printer source with
`music` becomes `printer` with `light.idle_music` true, a printer source with `manual` becomes `printer`, and source `none`
with `printer` becomes `manual`. Source `ddp` with `printer` or `music` becomes `manual`. Firmware older than 0.5.0 accepts
every pair, so a record that 0.5.0 stores loads there without error. A printer source with `printer` mode, source `none`
with `manual` or `music`, and source `ddp` with `manual` need no change.

Without credentials (`GET /api/settings`, default export), the secret fields are omitted and
replaced by booleans: `wifi.password_set`, `wifi.ap_password_set`, `printer.access_code_set`, `ha.password_set`.
`GET /api/settings?credentials=1` includes them in plain text.

`POST /api/settings` answers `200 {"ok":true,"changed":["wifi","light"]}` or `400 {"ok":false,"error":"..."}`. A save that fails with no memory or a flash error answers `500` with the same body shape and changes no setting.
Change group names: `device`, `wifi`, `source`, `printer`, `ha`, `light`.

## State document

`GET /api/state` and the WebSocket `state` message use this shape.

```json
{
  "uptime_s": 1234,
  "printer": {
    "source": "bambu", "link": "live", "phase": "printing",
    "progress": 47, "remaining_min": 83, "layer": 112, "total_layers": 240,
    "nozzle": 220.0, "nozzle_target": 220.0, "bed": 60.0, "bed_target": 60.0, "fan": 60,
    "stage": 0, "stage_text": "", "error": false, "warning": false, "warning_code": null, "print_error": 0,
    "job": "gridfinity_3x2.3mf", "age_s": 1, "full_wait_s": 0,
    "name": "Workshop P1S", "model": "C12", "serial": "01P00A3B1234567", "ip": "192.168.1.42",
    "relay": "direct", "relay_ip": "", "relay_rssi": null, "rssi_smooth": -52
  },
  "light": {
    "power": true, "standby": false, "state": "printing", "finish_hold": false,
    "preview": null, "color_test": false, "stream": false,
    "mic": "off", "frame": "ffffffffffff..."
  },
  "wifi": {
    "configured": true, "connected": true, "ssid": "Home", "ip": "192.168.1.57", "rssi": -52, "since_s": 48,
    "error": "", "ap_on": false, "ap_ip": "192.168.254.1", "ap_ssid": "PandaStatus-DAF0"
  },
  "ha": { "enabled": false, "connected": false, "error": "", "base": "panda_status/188b0eafdaf0" },
  "setup_done": true,
  "log_seq": 12,
  "cfg_seq": 3
}
```

- `printer.link`: `off`, `connecting`, `live`, `stale`, `offline`, `auth_failed`, `waiting`.
  `connecting` means the bar is connecting to the data source. `waiting` means it is connected and
  waits for the first valid printer report. The first full report can take up to 5 minutes, because
  full-report requests are limited to one per 5 minutes.
- `printer.phase`: `unknown`, `idle`, `preparing`, `printing`, `paused`, `finished`, `failed`.
  With the Bambu source, `preparing` also covers `RUNNING` at `layer_num` 0, the start G-code before layer 1.
- `printer.nozzle`, `printer.nozzle_target`, `printer.bed`, `printer.bed_target`: °C rounded to 0.1, or `null`
  when unknown.
- `printer.warning_code`: the HMS code of the live warning as a string, `attr` then `code` in four groups of four uppercase hex
  digits, for example `"0C00-0100-0003-0001"`. It is the first warning of the report that has both numbers. It is `null` without a
  warning, for a warning without both numbers, with the HA source, and while following a Panda device whose firmware does not send
  it. Only the light family has this field.
- `light.state`: `idle`, `preparing`, `heating`, `printing`, `paused`, `finished`, `error`. A stream, the boot check, and the printer problem light report `idle`. `heating` is a light state only. `printer.phase` stays `preparing`.
- `light.preview`: `null` or `{"state":"error","left_s":12}`.
- `light.stream`: `true` while a received DDP frame drives the bar, else `false`. It is `false` while a sender streams but the
  power is off, or a preview, the color test, or an update shows. It does not report reception. The field is always present.
- `cfg_seq`: a number that changes on every committed settings change and resets on restart. The UI
  refreshes settings only when it differs from the last seen value.
- `light.mic`: `off` (not capturing), `running`, or `failed` (the codec did not start). Present only with
  audio. The field is omitted when `features.audio` is false.
- `light.frame`: the current main-string frame as lowercase hex `rrggbb` per LED, before gamma and channel order.
  For the Now showing kinds preview, state, hold, error, and manual, the UI animates the active settings
  profile locally instead. It draws `light.frame` for every other kind. A changed frame alone sends no message:
  the frame arrives only with state documents, sent on another state change (at most 4 per second), with the
  5 s WebSocket refresh, or by `GET /api/state`.
- `light.logo_frame`: present only with a logo. The logo frame as lowercase hex `rrggbb` per logo pixel,
  before gamma and channel order. It uses the same format and timing as `light.frame`.
- `age_s` is `null` when no report arrived yet.
- `printer.fan`: the part-cooling fan, 0..100 percent, or `null` when unknown. The Bambu source reads `print.cooling_fan_speed` (0..15) and keeps the last known value like other partial-report fields. It is always `null` with the HA source.
- On `jetpack_v2`, the light speed for `speed_fan` uses the local PWM measurement on GPIO0. `printer.fan`
  still reports the printer value.
- `ha.base` uses the product `ha_id`. It is `panda_status/<id>` for `status` and `panda_jetpack/<id>` for `jetpack_v2`.
- `printer.relay`: `off`, `listen`, `claim`, `direct`, or `follow`. See "Panda device data sharing (UDP)".
- `printer.relay_ip`: the IPv4 address of the Panda device whose data this device shows, or `""`.
- `printer.relay_rssi`: the smoothed Wi-Fi signal of that Panda device in dBm, as it reported it, or `null`
  when no device is followed or it did not report one.
- `printer.rssi_smooth`: the smoothed station signal of this device in dBm (average of about 8 s), or `null`
  when unknown. `wifi.rssi` stays the raw reading.
- `wifi.since_s` is the uptime in seconds when the current station link got its IP, or `null` when not connected.
  The UI notes it before a Wi-Fi save and reports a join only for a link with a different value.

Wi-Fi join rules: a saved Wi-Fi change and `wifi_retry` each start one join attempt. An attempt ends after 15 s
with `wifi.error` set. While first-use setup is not done (`setup_done` false) and the hotspot is on, no other
attempt starts. After setup, background attempts wait while a hotspot client is connected and for 30 s after the
last client leaves or the hotspot starts. The UI sends `wifi_retry` when a save changes nothing and the station is not connected.
A settings or command body must arrive within about 5 s. A stalled body ends at the first receive timeout with `400`.

## DDP receiver

Source `ddp` shows colors from a Distributed Display Protocol (DDP) sender such as WLED. The bar is not a
printer source in this mode: the printer link is `off`, and the Bambu adapter, HA printer input, relay, and
SSDP address follow do not run. The receiver owns one UDP socket bound to `INADDR_ANY:4048`, and the socket
exists only while the receiver runs.

### Wire format

Each datagram has a 10-byte header:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | Flags. |
| 1 | 1 | Sequence number. |
| 2 | 1 | Data type. |
| 3 | 1 | Destination. |
| 4 | 4 | Offset in the target buffer, in bytes, big-endian. |
| 8 | 2 | Data length in bytes, big-endian. |

Flag bits: version mask `0xC0`, version 1 `0x40`, push `0x01`, query `0x02`, reply `0x04`, storage `0x08`,
timecode `0x10`. With the timecode flag, 4 more header bytes come before the data.

Data types: RGB24 `0x0B`, RGBW32 `0x1B`, legacy `0x01`, undefined `0x00`. A pixel has 4 channels when
`(data_type & 0x38) >> 3 == 3`, else 3.

Destinations: `1` display, `255` all, `246` control, `250` config, `251` status. The receiver ignores
destinations `246`, `250`, and `251`. Other destinations are accepted.

### Accepted packets

The receiver ignores a packet, with no change, when any of these is true:

- The payload is shorter than 10 bytes.
- The version bits are not `0x40`.
- The query or reply flag is set.
- The storage flag is set without the push flag.
- The destination is `246`, `250`, or `251`.
- The payload is shorter than the header, timecode bytes, and data length together.

The first pixel index is `offset / channels`. The pixel count is `length / channels`. The receiver ignores a
partial last pixel. Pixels at or above the configured LED count are ignored. A packet that writes no pixel
below that count changes nothing.

For RGBW, the receiver adds W to R, G, and B, and caps each channel at 255. A packet with the push flag
publishes a complete frame. Without the push flag, the first packet of a stream publishes its pixels and the
following packets only store them.

Pixels that no packet wrote in the current stream are black.

Stream pixels skip the local gamma. They keep master brightness, the current limit, reverse, and the color
order. Profile brightness does not apply.

### Timeout

A stream ends 2.5 s after the last published frame. The next packet starts a new stream and clears the stored
pixels. `light.stream` is `true` only while such a frame drives the bar, see "State document".

### WLED setup

In WLED, open LED Preferences. Add a `DDP RGB (network)` output with this light bar's IP address, start `0`,
and length equal to the configured LED count. WLED sends frames on UDP port 4048.

## HTTP endpoints

| Method and path | Purpose |
|---|---|
| `GET /` | The UI, `Content-Encoding: gzip`, served from flash. |
| `GET /api/info` | `{"product","version","project","build","idf","elf_sha256","mac","chip","running":"app0","safe_mode":false,"inactive":{"label":"app1","project":"panda_status","version":"V2.0.0","valid":true,"is_stock":true},"web":{"ws_clients":1,"ws_send_fails":0,"work_max_ms":12},"heap":{"free":46000,"min":18000,"largest":38000},"features":{"audio":true,"logo":false,"ring":false,"diagnostics":false,"light":true,"power":false,"touch":false},"effects":["static","breathing","strobe","wave","marquee","color_cycle","rainbow","temperature","thermometer","cylon","lagoon","sunset","arcade","prism","dual_heat"],"logo_effects":[],"logo_count":0}`. `safe_mode` is `true` when the firmware booted into safe mode, see below. `elf_sha256` is the SHA-256 of the running app ELF as 64 lowercase hex digits, the `app_elf_sha256` field of the image app description; it changes with every code change, so `tools/ota.sh` confirms an install with it. `inactive` is `null` when empty or invalid. `heap` reports the free 8-bit heap, its lowest value since boot, and the largest free block, in bytes. `web` reports tracked WebSocket clients, failed WebSocket sends since boot, and the longest WebSocket push pass in ms. A pass runs in the HTTP server task and includes the state and log document builds. |
| `GET /api/state` | State document. |
| `GET /api/settings` | Settings document without credentials. `?credentials=1` includes them. |
| `POST /api/settings` | Partial settings document. |
| `POST /api/command` | Command, see below. |
| `GET /api/wifi/scan` | `{"busy":false,"networks":[{"ssid":"Home","rssi":-52,"secure":true}]}` |
| `GET /api/printers` | `{"busy":false,"printers":[{"serial","ip","model","name"}]}` |
| `GET /api/log` | `{"seq":12,"events":[{"t":123,"level":"info","msg":"Printer moved to 192.168.1.63"}]}` |
| `GET /api/audio` | Audio diagnostics for the music bring-up, see below. `?reset=1` clears the statistics. `?gain_db=N` also queues a microphone gain change (0, 6, … 42 dB). A product without audio answers `404 {"ok":false,"error":"this product has no audio"}`. |
| `GET /api/diagnostics` | Read-only device report. The normal server registers it only when `features.diagnostics` is true. |
| `GET /api/diagnostics/flash?region=` | Raw bytes of `bootloader`, `partition_table`, or `otadata`. Any other region answers `400`. The normal server registers it only when `features.diagnostics` is true. |
| `POST /ota` | Raw app image. Header `OTA-Type: ota_fw`. Same contract as the V1 stock updater. |
| `GET /generate_204`, `/gen_204`, `/hotspot-detect.html`, `/connecttest.txt`, `/ncsi.txt` | `302` to `http://<hotspot address>/` while the hotspot is on, else `302` to `/`. |
| Other unknown non-API paths | `302` to `/` while the hotspot is on, else `404`. |

The rows above show light values. On every family, `GET /api/info` carries the same core keys, and
`features` and the product fields follow the family contract. `POST /ota` accepts the project of the running
product and its stock projects, which each product contract lists.

`GET /api/info` adds these product fields:

- `effects`: the main-string effect names in enum order.
- `logo_effects`: the logo effect names in enum order. It is empty without a logo.
- `logo_count`: the logo pixel count. It is 0 without a logo.
- `features`: the `audio`, `logo`, `ring`, `diagnostics`, `light`, `power`, and `touch` booleans.
  The last three come after `diagnostics` in that order. A light product sends
  `"light":true,"power":false,"touch":false`. The other two values describe the power family and its
  deferred Touch link; see [`../products/pwr/API.md`](../products/pwr/API.md). An older reader keeps
  working because the existing keys and their order do not change.

`GET /api/hardware` is removed. The maintenance page and the `led_test` command are removed.

Unknown `/api/...` paths answer JSON `404`. Errors use `{"ok":false,"error":"plain words"}`.

`POST /ota` answers `200 {"ok":true,"restart_ms":1500}` only after `esp_ota_end` and
`esp_ota_set_boot_partition` succeed, then restarts. A pending restart rejects a new upload with `409`
before it writes to flash. A second upload answers `400`. A Wi-Fi change that prevents the radio hold
answers `503`. Other failures answer `400` or `500`.
A missing or different `OTA-Type` answers `400`.
The first 112 bytes of the image must belong to this device's ESP-IDF project (`panda_status_open`) or to its V1 stock
project (`panda_status`), so the device also accepts a stock image. Other images answer `400` before anything is
written to flash, with `not an application image` or
`image is for "<image project>", this device takes "<project>" or "<stock project>"`.

### Safe mode

After 3 crash or hang resets in a row the firmware boots into safe mode. Only the network, a static LED pattern, and a small web server run. The logo stays dark. Safe mode ends after a successful OTA, a `restart` command, or 10 minutes without an OTA upload in progress. The server answers only these routes:

| Method and path | Safe-mode behavior |
|---|---|
| `GET /` | A small HTML recovery page (about 3 KB, no external files). It shows the product, version, running slot, and the reason, and offers a firmware upload, **Restart**, and **Boot other slot**. |
| `GET /api/info` | The same document as in normal mode, with `"safe_mode":true`. |
| `POST /ota` | Same contract as in normal mode. |
| `POST /api/command` | Only `restart` and `boot_inactive` work. Any other command answers `400 {"ok":false,"error":"not available in safe mode"}`. |
| `GET /generate_204`, `/gen_204`, `/hotspot-detect.html`, `/connecttest.txt`, `/ncsi.txt`, other unknown non-API paths | Same as in normal mode. |

Every other `/api/...` path, such as `/api/state` and `/api/settings`, answers JSON `404`. `/ws` answers like any unknown non-API path.

### Audio diagnostics

`GET /api/audio` reports the ES8311 microphone path. The UI polls it for the music level meter.

```json
{"stage":"running","error":"","i2c_found":["0x18"],"chip_id":"0x8311","chip_ver":1,"gain_db":24,
 "level":142,"beat_seq":57,
 "rate_hz":16000,"window_s":12.5,"rate_measured_hz":16000,"blocks":781,"read_errors":0,
 "proc_us_last":410,"proc_us_max":690,"block_us":16000,
 "channels":[{"slot":"left","dc":-12,"rms":41,"rms_dbfs":-58.0,"rms_min":18,"rms_min_dbfs":-65.2,
              "rms_max":2900,"rms_max_dbfs":-21.1,"peak":160,"peak_max":14100,"clips":0},
             {"slot":"right","dc":0,"rms":0,"rms_dbfs":-96.0,"...":"same fields"}],
 "heap_free":98000,"heap_min":71000,"stack_free":2400}
```

- `stage`: `starting`, `i2c`, `i2s`, `codec`, `idle` (codec ready, not capturing), `running`, or `failed`.
  `error` gives the reason for `failed`. Capture runs only in music mode (see the settings notes).
- `level` is the sound level after automatic gain and the noise gate, on a square-root (perceptual) scale, 0..255. `beat_seq` increments on each beat.
- `i2c_found` lists up to 8 addresses that answered on GPIO2/3. `chip_id` is registers `0xFD`/`0xFE` (`0x8311` for an ES8311), or `null`.
- Capture is 16-bit stereo at 16 kHz, in 256-frame blocks. The statistics window starts after a reset, skipping the first 8 blocks.
- Levels are raw sample units and dB relative to full scale. `rms` and `peak` are the last block. `rms_min` estimates the noise floor.
- `gain_db` is read back from the codec gain register, or `null` when the read fails.
- `rate_measured_hz` is the delivered capture rate between the first and last measured block. It does not verify the I2S clock independently.
- `proc_us_*` is the statistics time per block, not the total audio CPU use. `block_us` is the block period for comparison. `heap_*` are device-wide.
- The response to a reset shows the cleared window. A gain change is applied by the audio task within one block. The same response can still show the old `gain_db`. The task starts a new window after the change. Requests answer `400` for a bad query and `409` when capture is not running.

## Commands

`POST /api/command` with one JSON object. Answers `{"ok":true}` or `{"ok":false,"error":"..."}`.
Every command counts as user activity and wakes the light from standby.

An upload or pending restart blocks `restart`, `boot_inactive`, and `factory_reset` with `409` until the
operation fails or the device restarts. In normal mode, `restart` and `boot_inactive` first save pending
settings. If the save fails, the command returns `500` and keeps the changes in memory. It does not
switch slots or restart. Safe mode skips the save and does not support `factory_reset`.

| Body | Effect |
|---|---|
| `{"cmd":"power","on":true}` | Set master power (saved). |
| `{"cmd":"preview","state":"error","seconds":15}` | Preview one state, 1..60 s. |
| `{"cmd":"preview_stop"}` | Stop preview or color test. |
| `{"cmd":"color_test"}` | Red, green, blue thirds at low brightness for 15 s. |
| `{"cmd":"wifi_scan"}` | Start a Wi-Fi scan. |
| `{"cmd":"wifi_retry"}` | Start one Wi-Fi join attempt with the saved network now. Ignored while an attempt runs or the link is up. Answers an error when no network is saved. |
| `{"cmd":"printer_scan"}` | Start a 6 s SSDP scan with search probes. The device listens on UDP 2021, 1990, and 1910 while Wi-Fi is up, so `GET /api/printers` also lists printers heard in the last 180 s. |
| `{"cmd":"refresh"}` | Request a full printer report, subject to the 5 min rule. |
| `{"cmd":"lighting_reset"}` | Reset light settings to defaults, then set `light.mode` by the source: `manual` for `none` and `ddp`, `printer` for `bambu` and `ha`. |
| `{"cmd":"factory_reset"}` | Erase this firmware's settings and restart. |
| `{"cmd":"restart"}` | Restart. |
| `{"cmd":"boot_inactive"}` | Set the inactive slot as boot partition and restart. Refused when it is not a valid app. |
| `{"cmd":"log_clear"}` | Clear the event log. |

## WebSocket `/ws`

Server to client only. Text frames with one JSON object.

- On connect: `{"type":"state", ...state document}` and `{"type":"log","seq":..,"events":[...]}`.
- On state change: `{"type":"state", ...}`, at most 4 per second, plus one every 5 s.
- On new events: `{"type":"log","seq":..,"events":[only new events]}`.
- After `log_clear`: a full `log` message with a lower `seq`. A client replaces its log on a lower `seq`.

Clients send no messages. A client that reconnects gets the full state again.
The server keeps at most 3 WebSocket clients and closes the oldest on overflow.
A client whose send fails is closed. TCP keep-alive (5 s idle, 3 probes 5 s apart) closes a client that vanished without closing.

## Home Assistant MQTT

Base topic `<ha_id>/<id>`. `<ha_id>` is `panda_status` for `status` and `panda_jetpack` for `jetpack_v2`.
`<id>` is the 12-hex-digit lowercase MAC.

| Topic | Direction | Payload |
|---|---|---|
| `homeassistant/device/<ha_id>_<id>/config` | out, retained, QoS 1 | Device-based discovery. |
| `<base>/availability` | out, retained, QoS 1, LWT `offline` | `online` / `offline` |
| `<base>/printer/availability` | out, retained | `online` when link is `live`, else `offline` |
| `<base>/state` | out, retained | JSON below |
| `<base>/light/set` | in | HA JSON light command |
| `<base>/mode/set` | in | `manual` or `music`, only with source `none` |
| `<base>/speed/set` | in | `1`..`100` (music speed in music mode, otherwise manual profile speed), only with source `none` |
| `<base>/standby/set` | in | `0` or `5`..`240` |
| `<base>/reverse/set` | in | `ON` / `OFF` |
| `<base>/idle_music/set` | in | `ON` / `OFF` (music when idle), only with a printer source |
| `<base>/restart` | in | `PRESS` restarts the bar |
| `<base>/identify` | in | `PRESS` runs the color test |
| `<base>/logo/set` | in | HA JSON light command for the logo, only with a logo |
| `<base>/logo/speed/set` | in | `1`..`100` logo effect speed, only with a logo |
| `<base>/logo/state` | out, retained | Logo state JSON below, only with a logo |
| `<base>/printer/input` | in | HA printer input, below |
| `homeassistant/status` | in | `online` triggers republish of availability, discovery, and state |

After each broker connection, the bar publishes its availability and discovery and subscribes to its inbound topics.
When the client refuses one of these items, the bar tries it again every 5 s while the connection stays up. With
discovery off, the bar publishes an empty retained payload on the discovery topic, which removes the device from
Home Assistant.

State payload:

```json
{"state":"ON","brightness":128,"color":{"r":255,"g":255,"b":255},"color_mode":"rgb","effect":"Static",
 "mode":"manual","speed":50,"standby_min":120,"reverse":"OFF","standby":false,
 "printer":{"phase":"printing","progress":47,"remaining_min":83,"stage":"","link":"live",
            "name":"Workshop P1S","ip":"192.168.1.42","last_event":"Printer moved to 192.168.1.63"},
 "system":{"rssi":-58,"ip":"192.168.1.50","uptime_s":12345}}
```

`system.rssi` is the station signal in dBm, or `null` when the station is not connected.
`system.ip` is the station IPv4 address, or `""` when there is no station IP.
`system.uptime_s` is the seconds since boot. The publish rate and the other fields do not change.

The example is the state with source `none`. With a printer source the state has `"color_mode":"brightness"` and
no `color`, `effect`, `mode`, or `speed`. It has `"idle_music":"ON"` or `"OFF"`, which the state omits with source `none`.
With source `ddp` the state is the same as with a printer source, but it has no `idle_music` field.

In music mode the state reports `"mode":"music"`, the music effect (`Music pulse`, `Music level`, `Music beat`, `Music bloom`,
`Music rings`, `Music flow`, or `Music spark`), `music.color`, and `music.speed`. `brightness` is the master
brightness scaled to 0..255 in every mode.

With a product that has no audio, the state omits `mode`. It has no `idle_music` field for any source.
The main light effect list holds the product effects and, with audio, the music effects.

A product with a logo publishes retained state on `<base>/logo/state`:

```json
{"state":"ON","brightness":128,"color":{"r":255,"g":255,"b":255},"color_mode":"rgb","effect":"Static","speed":50}
```

`state` follows `light.logo.power`. It does not follow the master power, standby, or the printer state.
`brightness` is `light.logo.brightness` scaled to 0..255. `effect` is one of `logo_effects`.
`speed` is `light.logo.speed`.

Light commands on `<base>/light/set` with source `none`:

- An effect whose name starts with `Music` selects music mode and that music effect.
- Any other effect selects manual mode and sets `manual.effect`.
- `brightness` writes the master brightness in every mode.
- In music mode, `color` writes `music.color` and the mode stays music.
- In manual mode, a color writes `manual.color`.

With a printer source or `ddp`, the light takes `state` and `brightness` only, and brightness writes the master brightness.

Logo commands on `<base>/logo/set`:

- `state` `ON` or `OFF` writes `light.logo.power`.
- `brightness` 0..255 maps to `light.logo.brightness` 0..100.
- `color` writes `light.logo.color`.
- An effect in `logo_effects` writes `light.logo.effect`. Another effect makes the device ignore the whole message: `state`, `brightness`, and `color` in the same message are not applied.

`<base>/logo/speed/set` takes `1`..`100` and writes `light.logo.speed`.

A command that the current source does not allow is ignored with one log line and changes nothing:

- With a printer source: a `color` or an `effect` on the light, `manual` or `music` on `<base>/mode/set`, and `<base>/speed/set`.
- With `ddp`: the commands above are ignored, and `<base>/idle_music/set` changes nothing.
- With source `none`: `printer` on `<base>/mode/set`, and `<base>/idle_music/set`.

### Discovery document

The device block has these fields:

| Field | Value |
|---|---|
| `identifiers` | `"<ha_id>_<id>"`, a JSON string. `panda_status` or `panda_jetpack` replaces `<ha_id>`. |
| `connections` | `[["mac","aa:bb:cc:dd:ee:ff"]]`, the station MAC in lowercase with colons |
| `serial_number` | `<id>`, the 12-hex-digit MAC |
| `manufacturer` | `BIGTREETECH` |
| `name`, `model`, `sw_version`, `configuration_url` | Unchanged |

The origin block has `url` `https://github.com/bradsjm/panda-custom-firmware`.
The root of the document sets `"availability":[{"topic":"<base>/availability"}]`.
No component sets `availability_topic`.
The printer-data components `printer_state`, `progress`, `remaining`, and `stage` add
`{"topic":"<base>/printer/availability"}` and set `"availability_mode":"all"`.
With source `ddp` that topic reports `offline`, the same as with source `none`, because the printer link is `off`.
Every component keeps its own `state_topic` `<base>/state`.

Components. The document depends on the source:

| Key | Platform | Name | Entity category | Source |
|---|---|---|---|---|
| `light` | `light` | `null`, so the entity uses the device name | none | all |
| `logo_light` | `light` | `Logo` | none | product with a logo, all sources |
| `logo_speed` | `number` | `Logo effect speed` | `config` | product with a logo, all sources |
| `mode` | `select` | Mode | none | `none` only, with audio |
| `speed` | `number` | Effect speed | `config` | `none` only |
| `standby` | `number` | Standby timeout | `config` | all |
| `reverse` | `switch` | Reverse | `config` | all |
| `idle_music` | `switch` | Music when idle | `config` | `bambu` or `ha`, with audio |
| `printer_state` | `sensor` | Printer state | none | all |
| `progress` | `sensor` | Progress | none | all |
| `remaining` | `sensor` | Remaining time | none | all |
| `stage` | `sensor` | Stage | none | all |
| `printer_link` | `binary_sensor` | Printer connection | `diagnostic` | all |
| `restart` | `button` | Restart | `config` | all |
| `identify` | `button` | Identify | `config` | all |
| `rssi` | `sensor` | Wi-Fi signal | `diagnostic` | all |
| `ip` | `sensor` | IP address | `diagnostic` | all |
| `last_restart` | `sensor` | Last restart | `diagnostic` | all |

Unique IDs are `<ha_id>_<id>_<key>`. With source `none`, the light has `supported_color_modes` `["rgb"]` and lists its
product effects. `status` lists `Static`, `Breathing`, `Strobe`, `Wave`, `Marquee`, `Color cycle`, `Rainbow`,
`Temperature (Hotend)`, `Thermometer (Bed)`, `Cylon`, `Lagoon`, `Sunset`, `Arcade`, `Prism`, `Dual heat`, `Music pulse`, `Music level`, `Music beat`, `Music bloom`,
`Music rings`, `Music flow`, and `Music spark`. `jetpack_v2` lists `Static`, `Breathing`, `Strobe`, `Wave`,
`Marquee`, `Color cycle`, `Rainbow`, `Temperature (Hotend)`, `Thermometer (Bed)`, `Chase`, `Twin chase`,
`Rainbow chase`, `Lagoon`, `Sunset`, `Arcade`, `Prism`, and `Dual heat`. It has no `Cylon` and no music effects, so it has no `Music pulse` to `Music spark` entries.
Firmware older than 0.7.0 names the two temperature effects `Temperature` and `Thermometer`. An HA automation
that sends the old names must change to the new names.

A product with a logo adds a second `light` named `Logo`. Its effect list is the product `logo_effects`:
`Static`, `Breathing`, `Strobe`, `Color cycle`, `Rainbow`, `Match theme`, `Sweep`, and `Reveal` on `jetpack_v2`. It also adds the number
`Logo effect speed` with range 1..100. Both entities exist for every source. The logo light is independent
of the main light.
With a printer source, the light has `supported_color_modes` `["brightness"]` and no effect list.
Source `ddp` is the same: brightness only and no effect list. It has no Mode select and no Music when idle switch.
The Mode select (source `none` only, with audio) shows `My color` and `Music`. Its commands send `manual` or `music` on
`<base>/mode/set`. The Effect speed number follows the active profile: the music speed in music mode, otherwise the manual speed.
A product without audio has no Mode select and no Music when idle switch.

The firmware publishes the discovery document again when `source` changes, with the components of the new source. HA removes a single
component of the device when the document lists it with its `platform` alone. So the firmware first publishes a document
that lists the components the source does not have with their `platform` only. On a product with audio, these are
`mode` and `speed` with a printer source or `ddp`, and `idle_music` with source `none` or `ddp`. It then publishes
the document without them, which stays retained. It does the same at each broker connection.
Standby timeout uses the unit `min` and the device class `duration`.
Printer state uses the device class `enum` with the options `idle`, `preparing`, `printing`,
`paused`, `finished`, and `failed`. Its value template returns `printer.phase`, or `None` when
the phase is `unknown`.
It has no JSON attributes.
Printer connection uses the device class `connectivity`. Its attributes are the `printer` object.
It is `ON` only when `printer.link` is `live`.
Wi-Fi signal uses the unit `dBm`, the device class `signal_strength`, and the state class
`measurement`. Its value is `system.rssi`. It is disabled by default.
IP address uses the value `system.ip`.
Last restart uses the device class `timestamp`. It reports `now() - uptime_s` rounded to the
nearest minute, so the value is stable between state publishes.

### Commands

Light command rules: with source `none`, an `effect` or a `color` selects manual mode and sets the
manual profile. `state` and `brightness` alone do not change the mode. Brightness 0..255 maps to
master brightness 0..100. An empty command is ignored and wakes nothing.
HA changes apply at once in RAM. The first change schedules a flash save 2 s later. Further changes
before that save share the same deadline.

`<base>/restart` is ignored during an upload or a pending restart. Otherwise it first saves pending
HA changes. If the save fails, the bar does not restart and the scheduled HA save can still run.
On success it logs `Restart requested from Home Assistant` and restarts the bar after 1 s. `<base>/identify`
counts as activity and runs the low-brightness color test for
15 s. It shows nothing while the light power is off. Retained command deliveries and other
payloads are ignored.

## HA printer input

Topic `<base>/printer/input`, non-retained, sent by an HA automation on change and every 30 s.

```json
{"version":1,"online":true,"phase":"printing","progress":42,"remaining_min":20,"stage":0,"error":false,"warning":false}
```

`version`, `online`, `phase`, `error`, and `warning` are required. `progress`, `remaining_min`,
and `stage` may be `null` or absent. Unknown `phase` names reject the document.
The bar marks the HA source stale after 60 s without a valid document.

## Panda device data sharing (UDP)

Bambu P1S and A-series printers accept only a few LAN MQTT clients. Each device that runs the printer
client opens one connection.
A build that includes the shared relay code joins one connection per printer. One device (the relay)
holds the Bambu LAN connection and broadcasts the normalized snapshot. The other devices (followers)
apply it and do not connect. The relay sends to `255.255.255.255` on UDP port `47474`.
Every packet names the printer serial, and a device drops every packet for another serial, so several
printers work side by side. The protocol has no product field, so compatible builds can be the relay or a
follower for one another. This sharing covers printer data only. It does not add product data to this
light, settings, HTTP, WebSocket, or Home Assistant contract.

All multi-byte values are little-endian.

### Header

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | Magic ASCII `PDSR`. |
| 4 | 1 | Protocol major version, `1`. A packet with another major version is dropped. |
| 5 | 1 | Protocol revision of the sender. A higher revision ranks higher. Revision `2` adds the RSSI field. Revision `3` adds field 19 to CLAIM. Revision `4` adds field 20 to SNAPSHOT. Builds in this repository send revision `4`. The optional field 21 needs no revision. |
| 6 | 1 | Type: `1` CLAIM, `2` SNAPSHOT, `3` REQUEST_FULL. |
| 7 | 24 | Printer serial, zero-padded. The field must contain a zero byte and must not be empty. |
| 31 | 6 | Station MAC of the sender. |
| 37 | … | Body. SNAPSHOT has the fields below. CLAIM carries field 18 (RSSI) then field 19. REQUEST_FULL carries only field 18. A revision 1 device sends no body for CLAIM and REQUEST_FULL and ignores the extra bytes. |

### SNAPSHOT body

The body is a list of fields: `id` (1 byte), `len` (1 byte), `value` (`len` bytes). The relay writes
every field below in this order and uses the unknown sentinel for a value that it does not know. A
device skips an unknown id by its length.

| Id | Name | Len | Value |
|---|---|---|---|
| 1 | LINK | 1 | `pd_link_t` number, 0..6. |
| 2 | PHASE | 1 | `pd_phase_t` number, 0..6. |
| 3 | PROGRESS | 1 | int8, `-1` when unknown. |
| 4 | FAN | 1 | int8, `-1` when unknown. |
| 5 | REMAINING_MIN | 4 | int32, `-1` when unknown. |
| 6 | LAYER | 4 | int32, `-1` when unknown. |
| 7 | TOTAL_LAYERS | 4 | int32, `-1` when unknown. |
| 8 | NOZZLE | 4 | binary32, NaN when unknown. |
| 9 | NOZZLE_TARGET | 4 | binary32, NaN when unknown. |
| 10 | BED | 4 | binary32, NaN when unknown. |
| 11 | BED_TARGET | 4 | binary32, NaN when unknown. |
| 12 | STAGE | 2 | int16, `-1` when unknown. |
| 13 | FLAGS | 1 | Bit 0 error, bit 1 warning. |
| 14 | PRINT_ERROR | 4 | uint32, `0` when none. |
| 15 | JOB_GEN | 4 | Job counter of the sender. |
| 16 | JOB | 0..63 | Job name bytes, no terminator. |
| 18 | RSSI | 1 | int8, the smoothed station RSSI of the sender in dBm, `-128` when unknown. Revision 2 and later. Written just before AGE_S. |
| 17 | AGE_S | 2 | Seconds since the last valid report, `0xFFFF` when none. Always the last field. |
| 20 | MATERIAL | 14 + string | Heater metadata, revision 4 only, written after JOB and before RSSI: flags byte, tray kind, AMS unit and slot, chamber temperature in deci-degrees, four age fields, and the resolved material string. An older receiver skips it as an unknown id. |
| 21 | WARNING_CODE | 8 | The HMS warning: uint32 `attr`, then uint32 `code`. Written just before RSSI, only for a live warning with both numbers. Any revision. An older receiver skips it and shows a warning without a code. |

MATERIAL flag bits 0 through 3 mark the chamber, tray, material, and external spool. Bit 4 (`0x10`) marks a
retained bed measurement: the latest report omitted the reading, but the sender confirmed it in this session.
The four uint16 ages are phase, bed, tray, and material in seconds, capped at 65534. The bed slot carries the
measurement age in whole seconds minus `AGE_S`. The receiver adds `AGE_S` once. A retained bed still displays
as `missing` with age 0. A bed age of `0xFFFF`, an unknown `AGE_S`, or an invalid BED gives no confirmation.

A device rejects the whole packet when a field runs past the end, a known fixed-length field has
another length (RSSI and WARNING_CODE included), WARNING_CODE appears twice, JOB is longer than 63 bytes, LINK or PHASE is above 6, or LINK is absent.

A receiver ignores field 21 when FLAGS has no warning bit.

A device reads field 18 from the body of every packet type. A missing field, a field whose length is
not 1, or the value `-128` means the RSSI is unknown. An unknown RSSI ranks below every real value.
A malformed field 18 rejects a SNAPSHOT but not a CLAIM or a REQUEST_FULL.

### CLAIM body

A CLAIM carries field 18 (RSSI), then field 19.

| Id | Name | Len | Value |
|---|---|---|---|
| 19 | ELECT | 2 | Byte 0: flags. Bit 0 `incumbent`; other bits are `0` when sent and ignored when received. Byte 1: int8 election RSSI in dBm, `-128` when unknown. |

A revision 3 CLAIM always carries exactly one field 19. A revision 3 or later device rejects a CLAIM
without exactly one valid field 19 of length 2. A `direct` device sets `incumbent` while its own link
is connecting or waiting; every other CLAIM clears it. The election RSSI is the frozen score of the
sender. SNAPSHOT and REQUEST_FULL do not carry field 19.

A revision 1 or 2 CLAIM still decodes, with `incumbent` false and the election RSSI equal to its
field 18 value. A SNAPSHOT always counts as incumbent evidence. An older build skips field 19 as an
unknown id.

### Roles

| Role | Behavior |
|---|---|
| `off` | No printer is bound, the station is down, or the sharing socket is not open. |
| `listen` | Waits 3 s plus up to 2 s of jitter after it becomes active, then claims or follows. |
| `claim` | Sends CLAIM every 1 s and holds for at least 2 s. It connects after 5 s without a SNAPSHOT. |
| `direct` | Holds the printer connection. It sends SNAPSHOT every 2 s and on each change, at most every 0.5 s. While its own link is connecting or waiting it sends CLAIM every 1 s instead, marked `incumbent`. |
| `follow` | Applies the snapshot of the relay it follows and does not connect. |

Leader choice uses two fixed orders. Neither order consults the live signal of a working relay, so a
small signal difference never changes the relay.

- Candidate order C, for devices without a fresh incumbent: the higher protocol revision, then the
  higher frozen election RSSI (unknown ranks lowest), then the lower MAC. A device freezes its score
  from the current smoothed RSSI when its listen interval expires, and keeps it unchanged in
  `follow`, `claim`, and `direct`. It refreshes and freezes the score again only at three events:
  when a follower starts a qualified signal takeover, when a leader yields for signal, or when a
  leader withdraws for health. The score clears on `off` and on a serial change.
- Incumbent order I, for a heard SNAPSHOT or `incumbent` CLAIM: the higher protocol revision, then
  the lower MAC. RSSI never takes part. A `direct` device that hears an incumbent above itself by
  this order yields before any other record filtering, whatever its own link state. Two leaders
  therefore keep the same one.
- A device keeps two records: the best fresh (10 s) candidate by order C and the best fresh (10 s)
  incumbent by order I, each with its IP and receive time. The same MAC refreshes its own record, and
  a different MAC replaces a fresh record only when it ranks higher in that order. An incumbent
  record also says whether its last packet was a SNAPSHOT (`working`) or a CLAIM (`connecting`).
- At the end of `listen`, a device that is auth-locked or in hold-off follows. Otherwise it follows a
  fresh incumbent unless signal takeover qualifies, or a fresh candidate that beats it by order C;
  with neither it claims.
- A `claim` device follows on an auth lock, on a fresh incumbent unless signal takeover qualifies, or
  on a fresh candidate that beats it by order C. It connects after the 2 s hold and 5 s without any
  SNAPSHOT.
- A follower claims only when it is not auth-locked, not in hold-off, and either a fresh working
  incumbent exists and signal takeover qualifies, or no fresh incumbent exists and no fresh
  candidate beats it by order C. A follower never claims against a connecting incumbent.
- A candidate never displaces a connecting or working incumbent by order C, and a higher revision
  alone does not displace it either.
- A follower starts a signal takeover only when the followed working relay is present, both current
  RSSIs are known, the relay RSSI is strictly below `PD_RELAY_WEAK_DBM` (-75 dBm), and the own RSSI
  is at least 6 dB above it. The margin must hold for 60 s without a break and the relay must have
  led for 10 min (`PD_RELAY_MIN_LEAD_US`); one failing sample restarts the 60 s. The takeover also
  requires that no fresh candidate beats the follower by candidate order C, using the follower's
  current RSSI as the would-be score.
- A `direct` device yields for signal on a fresh non-incumbent CLAIM of the same revision when both
  current RSSIs are known, its own RSSI is strictly below -75 dBm, the claimant is at least 6 dB
  above it, its own link is working (`live`, `stale`, or `offline`), and it has led for 10 min. It
  then follows and refreshes its score.
- Healthy means the own link is `live` or `waiting`; an established session can need up to 5 min for
  its first full report. `connecting`, `stale`, `offline`, and `off` are unhealthy. A `direct` device
  starts one timer at the first unhealthy sample and clears it on any healthy sample. At
  min(`PD_RELAY_UNHEALTHY_US` (120 s) doubled once per earlier failure, `PD_RELAY_UNHEALTHY_MAX_US`
  (1 h)) of continuous unhealthy time it follows, refreshes its score, sets a hold-off until 20 s
  later (`PD_RELAY_HOLDOFF_US`), and adds one to its failure count, which saturates. An own `live`
  link resets the failure count. The count and the hold-off survive an `off` caused by station or
  socket loss and clear on a serial change or a retry.

The rules cannot guarantee one printer session at every instant. A partition or lost broadcast can
leave two devices connected for a short time; they converge after the packets arrive. A fleet with
revision 2 and revision 3 devices gets the full rules only after every device runs revision 3.

A device with a rejected access code follows and never claims. When the relay stops, the best
remaining device by candidate order claims within a few seconds and the other devices keep their last
data until its first SNAPSHOT arrives.

A device counts a peer as gone 10 s after its last CLAIM or SNAPSHOT. Wi-Fi power save is off on every
device, because modem sleep drops broadcast frames. A device that starts a printer session keeps the
phase it already has when that phase came from a report younger than 60 s, from this device or from the
relay it followed. The link then becomes `live` on the first report, so a takeover or a short reconnect
does not wait up to 5 minutes for a pushall.

Each device samples its station RSSI once per second and smooths it with an exponential average
(weight 1/8). The first sample starts the average, and it restarts when the station goes down.

`REQUEST_FULL` asks the relay for a fresh full report. The 5 minute rule of the printer still applies.

To add a field, use the next unused id, write it just before AGE_S, and increase
`PD_RELAY_PROTO_REV` by one. The field ids are not in write order: id 18 (RSSI) comes before id 17
(AGE_S), which stays the last field. Older devices skip the new field. A newer device treats a field that an
older relay does not send as unknown. Increase `PD_RELAY_PROTO_MAJOR` only for a change that older
devices cannot parse.
