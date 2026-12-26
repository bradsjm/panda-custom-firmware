# Panda Breath hardware and stock firmware

**Scope.** This file records evidence for the BIQU (BIGTREETECH) Panda Breath chamber heater and filter. The
`products/breath` firmware controls the heater and filter in Auto, On, and Dry modes and follows a Bambu Lab printer.
This file and that directory are not a support claim for another device. Do not apply Panda Status V1 values to Panda
Breath, or Panda Breath values to V1, without evidence for the target device. Shared evidence rules and the analysis
method are in [`hardware.md`](hardware.md).

Sources:

- Stock app images V1.0.1 to V1.0.4 from the vendor repository `bigtreetech/Panda_Breath` at revision `76642ab`
  (`Firmware/1.0.X/panda_breath_v1.0.X.bin`). Static analysis on 2026-11-16 with esptool v5.5.0, `strings`, zlib,
  and Capstone 5.0.9 (RV32IMC). This file labels these findings **decoded** (from disassembly or binary data) or
  **observed** (from esptool output, strings, or the extracted UI).
- [DragonBreath](https://github.com/fbriceno97/DragonBreath) at revision `e42fdc39530359eb2261e81b2d325c2857ba825b`
  (release `1.1.19-r12`). It pins [dragon-core](https://github.com/justinh-rahb/dragon-core) tag `v0.35.2`
  (commit `13fb3dba9f9f2ee8edf97e9d92dbafd3b9ee447b`) and vendors a patched copy of `dc_wifi`. This file labels
  facts from its source code **DragonBreath code** and claims from its prose **DragonBreath docs**.
- The vendor `readme.md` at `76642ab` states a 300 W PTC heater, a maximum chamber temperature of 60 °C, an ESP32
  Wi-Fi module, and automatic start and stop from the bed temperature.
- The [vendor wiki](https://global.bttwiki.com/Panda_Breath.html) (fetched 2026-11-16) lists: ESP32-C3-MINI, AC 110 to 220 V input, 300 W PTC heater power, 330 W
  operating power, 0.45 W standby power, two 75×75×30 mm fans (7.8 W rated, 5000 RPM), 105 °C PTC temperature limit,
  60 °C maximum chamber temperature, and 15 °C minimum ambient temperature.

Links below use this prefix:

- `DB` = `https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b`

The vendor repository also holds product CAD mockups (`Panda Breath V1.0 Mockup.STEP`, `Panda Breath V1.1 Mockup.STEP`)
and printer mounting parts. It holds no schematic, pin, or partition data.

## Image summary

Source: `esptool image-info` (observed). All four releases share these values: ESP32-C3, minimum chip revision v0.3,
maximum revision v1.99, flash DIO at 80 MHz, 4 MB, project name `panda_breath`, ESP-IDF `v5.1.4-dirty`, secure
version 0, six segments, valid checksum and hash, and no secure-boot signature block. The files are application
images only, with no bootloader or partition table.

| Release | Size (bytes) | App version field | Compile time | File SHA-256 | ELF SHA-256 |
|---|---|---|---|---|---|
| V1.0.1 | 1123136 | `1` | Dec 10 2025 18:11:15 | `300d798202ad8a984eada982b4515780bb7b0d64c58eea0048f026e0771c6a36` | `adff1e666943081c090f8141729412a53d5595ce44d7eb12904b1bfd270486b8` |
| V1.0.2 | 1122560 | `2f5dab0` | Jan 22 2026 11:18:24 | `04e10fc7560f4384a06ea216112426ecdbf65876f7c2e8dba9ffa275eb5c6a73` | `840bf48af416d8896b9ccde2a5fe78a4a0ffab01527f9c2cba441c23a4778f26` |
| V1.0.3 | 1318176 | `1` | Feb 25 2026 15:46:18 | `dff7b17f1366da40e551246ea4813b050d7d0753bf4688a18e9c0c6db8efd79a` | `64574dd51373c0dcda3c4fca8fda3677a39f64707d4354f20043b09943fc54e6` |
| V1.0.4 | 1347680 | `1` | May 28 2026 17:47:48 | `8123e670122723dd5b9596526923dcaa22b881553d1212be8f6d018f692fd694` | `bf05a3b7c3c1e4891985a4a4c55dd7566ba23399f7eacd538da829ace962d1a0` |

The app version field is not the user version. The user version is the DROM string `V1.0.X`, which the UI shows as
`fw_version`.

V1.0.4 segments:

| Segment | Length | Load address | Type |
|---|---|---|---|
| 0 | `0x5ff60` | `0x3c0e0020` | DROM |
| 1 | `0x00090` | `0x3fc8da00` | DRAM |
| 2 | `0xd8af4` | `0x42000020` | IROM |
| 3 | `0x02b34` | `0x3fc8da90` | DRAM |
| 4 | `0x0d9cc` | `0x40380000` | IRAM |
| 5 | `0x00004` | `0x50000010` | RTC memory |

DROM data starts at file offset `0x20`, so a DROM virtual address is `0x3c0e0000` plus the file offset.

## Hardware map

DragonBreath docs place the board on an ESP32-C3-MINI-1-H4X module with 4 MB flash
([`DB/docs/HARDWARE.md#L10-L20`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/docs/HARDWARE.md#L10-L20)).
The DragonBreath pin header is
[`DB/components/pb_board/include/pb_board.h`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/components/pb_board/include/pb_board.h).
It credits the pin map to board and schematic reverse engineering by Justin Hayes.

| Function | GPIO | DragonBreath | Stock V1.0.4 decode |
|---|---|---|---|
| Heater SSR | 18 | Drives an NPN transistor and an MGR GJ-5-L DC-controlled zero-cross SSR. On and off only. Observed 2026-11-21: GPIO18 high drew about 170 to 250 W at the PWR meter and low stopped it, so high is on (bench test; [Device observations](#device-observations-2026-11-21)). | Output, no pulls (`gpio_config` table at DROM `0x3c0e6850`). Role and active level not decoded. |
| Blower TRIAC gate | 3 | MOC3021 opto-triac and BT136-800E TRIAC. DragonBreath holds the gate level: high is on, low is off. It never uses phase control. Labeled CONFIRMED. Observed 2026-11-21: high runs the blower, low stops it (owner report). | Output (table at `0x3c0e6838`). Drive timing not decoded. |
| Mains zero-cross input | 7 | MB6S bridge and TLP785 optocoupler. Input with pull-up and a rising-edge interrupt. DragonBreath rejects edges closer than 4000 µs. Labeled CONFIRMED. | Input with pull-up and a rising-edge interrupt. The ISR at `0x40381f0c` times the interval between edges and rejects intervals above 18180 µs. |
| PTC element NTC | GPIO0 by default, GPIO1 on Blue (inferred below) | ADC1 one-shot, 12-bit, 12 dB attenuation, curve-fit calibration. Observed 2026-11-21 on GPIO0: the 82 kΩ estimate rose about 4 °C on a 5 s heater pulse, so this channel watches the element. | ADC1 channel 0, 12 dB, 12-bit. The stock code names it `WAREHOUSE_ADC_CHAN`. |
| Chamber NTC | GPIO1 by default, GPIO0 on Blue (inferred below) | Same configuration. Observed 2026-11-21 on GPIO1: it rose under 0.5 °C on the same pulse, so this channel watches the chamber. | Channel 1 is configured with the same settings. Its read site was not decoded. |
| Reference-resistor strap | 19 | Read once at boot. Low selects 82 kΩ, high selects 33 kΩ. A floating pin falls back to 33 kΩ. Observed 2026-11-21: the owner's unit reads low with either pull, an 82 kΩ board. | Input with pull-up, read once. Low stores 82, high stores 33. |
| Mode LEDs Auto, On, Dry | 6, 5, 4 | Plain active-high GPIO outputs. Labeled CONFIRMED. | Outputs. The pin-to-LED assignment was not decoded. Observed 2026-11-21 (bench LED test, high for 4 s each): GPIO4 Dry (blue), GPIO5 forced On (yellow), GPIO6 Auto (green). |
| Power LED | 21 | Shares the pin with UART0 TX. | Output. Observed 2026-11-21: GPIO21 high lights the red Power LED. |
| Buttons Power, Auto, On, Dry | 9, 8, 10, 2 | Active low with internal pull-ups. DragonBreath docs record a bench probe on 2026-07-23. | `button_init` with GPIO 8, 10, 2, and 9, input with pull-up. The pin-to-button assignment was not decoded. Observed 2026-11-21 (bench press counts, 1 to 4 presses per button): GPIO9 Power, GPIO8 Auto, GPIO10 On, GPIO2 Dry. Each press gave exactly one falling and one rising edge. Physical order left to right: Auto, On, Dry, Power (owner report 2026-11-21). |
| UART0 TX, RX | 21, 20 | Connected to an on-board CH340K USB-C bridge. | Not decoded. |

Stock V1.0.4 contains no `ledc_channel_config`, `rmt_*`, or `mcpwm` strings (observed). The LEDs are discrete GPIOs, not an addressable strip.
DragonBreath lists no buzzer, I2C device, or display. That is an absence from its map, not a board audit.

Strapping pins: GPIO9 (Power button) selects ROM download mode when low at reset. GPIO8 (Auto) and GPIO2 (Dry)
must be high at reset. DragonBreath ignores a button that is held at power-on
([`DB/docs/HARDWARE.md#L39-L44`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/docs/HARDWARE.md#L39-L44)).
GPIO18 and GPIO19 are the ESP32-C3 native USB pins. Here they carry the SSR and the strap, so USB Serial/JTAG is not
available and flashing uses the CH340K UART bridge.

DragonBreath docs record an earlier pin map that put buttons on GPIO7 and GPIO0. That map was wrong. Use the table
above. The DragonBreath pin header says that INFERRED pins should be continuity-tested before a first flash.

### Mains parts

DragonBreath docs list these parts
([`DB/docs/HARDWARE.md#L10-L20`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/docs/HARDWARE.md#L10-L20)):

- HLK-PM01 mains power supply to 5 V, then an AMS1117-3.3 regulator.
- 5 A, 24 to 380 VAC, DC-controlled SSR for the PTC heater.
- T6.3A 250 V fuse. It protects against overcurrent only, not overtemperature.
- ST7530B220H blower, about 220 VAC, 0.054 A (about 12 W), two wires.
- A thermal cutoff bonded in the PTC mains lead, upstream of the SSR
  ([`DB/docs/SAFETY.md#L8-L21`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/docs/SAFETY.md#L8-L21)).
- The vendor wiki lists two fans. DragonBreath lists one blower. The fan count on the GPIO3 TRIAC output is not
  established.

DragonBreath states no heater wattage or element resistance.

### Temperature sensing

- Both NTCs are on the low side of a divider from 3.3 V: `Rntc = Rref * V / (3.3 - V)`
  ([`DB/components/pb_ntc/include/pb_ntc.h#L1-L41`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/components/pb_ntc/include/pb_ntc.h#L1-L41)).
- The stock image holds a table of 116 descending float32 values (decoded), probably in kΩ (inferred). The code that
  converts readings with it was not decoded.
  The first values are 198.7, 189.4, 180.7. The last values are 3.4, 3.3, 3.2. The table address is
  `0x3c0e6570` in V1.0.1 and V1.0.2, `0x3c0e65e8` in V1.0.3, and `0x3c0e6638` in V1.0.4.
- DragonBreath copies the first 114 values, from 198.7 to 3.4, and maps index 0 to 12 °C in 1 °C steps. It
  interpolates linearly. DragonBreath code says the stock firmware uses the nearest entry
  ([`DB/components/pb_ntc/pb_ntc.c#L186-L231`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/components/pb_ntc/pb_ntc.c#L186-L231)).
  The stock index-to-temperature mapping was not decoded.
- The NTC pin sits near 1.6 V at room temperature, so 12 dB attenuation is needed. DragonBreath
  `docs/NTC_CONVERSION.md` still recommends 0 dB. Do not follow it.
- No thermistor part number or beta value is known.
- Board revisions: V1.0.1 has an 82 kΩ reference resistor and V1.0 has 33 kΩ. The two are otherwise the same
  (DragonBreath docs,
  [`DB/README.md#L13-L20`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/README.md#L13-L20)).
  The GPIO19 strap selects the value. A wrong value biases both readings. DragonBreath code records a V1.0 board that
  read 27 °C after a cold flash and 12 °C after an OTA reboot before it added floating-pin detection.
- The stock firmware also stores a 4-byte NVS key `ntc_bit`. Its meaning was not decoded.

### Fan drive

DragonBreath switches the blower fully on or fully off at a zero crossing. Any non-zero fan request means full on
([`DB/components/pb_fan/pb_fan.c#L1-L99`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/components/pb_fan/pb_fan.c#L1-L99)).
DragonBreath code states that the hardware permits phase-angle control. Whether the stock firmware uses phase-angle
control was not decoded.

## Stock firmware

### Tasks and components

FreeRTOS tasks in V1.0.4 (decoded from `xTaskCreatePinnedToCore` calls): `wifi`, `bambu_mqtt`, `bambu_udp`,
`moonraker_websocket`, `moonraker_scan`, `web`, `dns_server`, `temp_task`, `ptc_task`, `button_task`, `btt_mqtt`.

### NVS records

Namespace `app_nvs`. Sizes are the length arguments decoded at the V1.0.4 init function `0x4200d4e6`. The same
pattern is present in all four releases.

| Key | V1.0.1 | V1.0.2 | V1.0.3 | V1.0.4 |
|---|---|---|---|---|
| `sign` | 4 | 4 | 4 | 4 |
| `ntc_bit` | 4 | 4 | 4 | 4 |
| `wifi_info` | 228 | 228 | 228 | 228 |
| `bambu_mqtt_info` | 169 | 169 | 169 | 169 |
| `ui_info` | 4 | 4 | 4 | 4 |
| `hotspot_ip` | 4 | 4 | 4 | 4 |
| `panda_breath` | 16 | 16 | 20 | 20 |
| `moonraker_info` | absent | absent | 132 | 132 |
| `ha_mqtt_info` | absent | absent | absent | 146 |

The init code holds two `sign` constants per release, the second one more than the first: `0x20260116`/`0x20260117`
(V1.0.1), `0x20260127`/`0x20260128` (V1.0.2), `0x20260122`/`0x20260123` (V1.0.3), `0x20260421`/`0x20260422` (V1.0.4)
(decoded). Their use as a settings-schema stamp is inferred.

Record layouts. DragonBreath code states that they were recovered from stock V1.0.4 NVS with dummy values
([`DB/components/dc_wifi/dc_wifi.c#L128-L226`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/components/dc_wifi/dc_wifi.c#L128-L226)).
The stock decode confirms the parts marked (decoded).

| Key | Layout |
|---|---|
| `wifi_info` | `ssid[33]@0`, `password[64]@33`, `ap_ssid[33]@97` (decoded), `ap_password[64]@130` (decoded), flag byte `@194` set to 1 by defaults (decoded, meaning not known), `hostname[33]@195` (decoded) |
| `ha_mqtt_info` | `host[16]@0`, `user[64]@16`, `pass[64]@80`, `uint16 port@144` (all decoded). Port 0 means 1883. No topic field. |
| `bambu_mqtt_info` | `ip[16]@0`, `access_code[9]@16`, `serial[16]@25`, `name[128]@41`. Stock writes it only after a successful printer bind. |
| `moonraker_info` | `host[64]@0`, `uint32 port@64`, `name@68`. Stock stores port 80. |

### Access point and portal

| Item | Value |
|---|---|
| AP SSID | `Panda_Breath_` followed by the 12-digit uppercase MAC (decoded default) |
| AP password | `987654321` (decoded default) |
| AP IP address | `192.168.254.1` (decoded default, stored in `hotspot_ip`) |
| Default hostname | `PandaBreath` |
| mDNS | `_http._tcp`, port 80, instance name `board`, TXT `path=/` |
| Captive portal | `dns_server` task and `GET /generate_204` with a `302` redirect |

### HTTP routes and web UI

Routes in V1.0.4 (decoded from the `httpd_uri_t` table): `GET /`, `POST /ota`, `GET /generate_204`, and the WebSocket
`GET /ws` with subprotocol `chat`.

Stock `/ws` push without a client frame (observed 2026-12-06, V1.0.4 on `panda-breath-blue.iot`). Method: a raw
WebSocket handshake with no `Sec-WebSocket-Protocol` header; the client sent no frame for 6 s. The server accepted
the handshake, sent one snapshot with the `wifi`, `sta`, `ap`, and `settings` roots at once, then sent
`{"settings":{"warehouse_temper":<number>}}` about every 0.5 s. Stock firmware therefore needs neither the `chat`
subprotocol nor a client frame to push readings.

| Release | UI storage | Decoded size (bytes) |
|---|---|---|
| V1.0.1 | gzip, served with `Content-Encoding: gzip`. Gzip time 2025-12-15 08:33:51 UTC. | 124980 |
| V1.0.2 | gzip. Gzip time 2026-01-26 01:27:36 UTC. | 125301 |
| V1.0.3 | Plain HTML | 194404 |
| V1.0.4 | Plain HTML | 212139 |

### Stock HTTP identity (observed 2026-11-21)

Method: HTTP `GET` requests from a workstation on the same network to the stock device `panda-breath-red.iot`. No
redirect was followed, and no credential value was recorded.

| Request | Observed answer |
|---|---|
| `GET /api/info` | HTTP `302`. The redirect target was not followed. |
| `GET /` | HTTP `200`, plain HTML, 212141 bytes. The body holds `<!DOCTYPE`, `Panda Breath`, `ota_fw`, `warehouse_temper`, `ptc_sensor_status`, and `fw_version`. |

- The stock server redirects `/api/info`. A client that follows the redirect reaches the stock UI or the captive
  portal, so stock recognition must not read a project from that route (observed).
- The four recognition markers `Panda Breath`, `ota_fw`, `warehouse_temper`, and `ptc_sensor_status` are present in
  the served page (observed). `fw_version` is present too, but the page does not name its own release.
- Plain HTML matches the V1.0.3 and V1.0.4 UI storage in the table above. Gzip HTML matches V1.0.1 and V1.0.2
  (decoded). Plain HTML therefore means V1.0.3 or later (inferred).
- The observed size is 2 bytes above the decoded V1.0.4 UI resource. The exact release of the answering device was
  not identified (observed).

WebSocket messages from the V1.0.4 UI have the form `{"<root>": {"<key>": value}}`:

| Root key | Message keys sent by the UI |
|---|---|
| `settings` | `set_temp` (0 to 60), `filtertemp` (0 to 120), `hotbedtemp` (0 to 120), `filament_temp` (40 to 60), `filament_timer` (0 to 99), `filament_drying_mode` (1 PLA, 2 PETG, 3 custom), `isrunning`, `work_mode` (1 to 3), `work_on`, `language`, `printer_type` (1 Bambu Lab, 2 Klipper), `factory_reset`, `reset` |
| `wifi` | `scan`<br>`ssid`, `password` |
| `sta` | `hostname` |
| `ap` | `on`<br>`ssid`, `password`, `ip` |
| `printer` | `scan`, `scan_port`, `disconnect`<br>`name`, `sn`, `access_code`, `ip`, `port` |
| `ha` | `ip`, `port`, `user`, `password`<br>`disconnect` |

The V1.0.4 UI reads these `settings` keys from the device: `custom_temp`, `custom_timer`, `filament_button`, `filtertemp`,
`fw_version`, `hotbedtemp`, `isrunning`, `language`, `printer_type`, `ptc_heater_status`, `ptc_sensor_status`,
`remaining_seconds`, `set_temp`, `warehouse_sensor_status`, `warehouse_temper`, `work_mode`, `work_on`. It also reads
`wifi`, `sta`, `ap`, `printer`, `ha`, and `response` objects. `warehouse` probably means chamber (inferred from the HA
`chamber_temp` entity).

### Stock `/ws` wire evidence (V1.0.4, exact types)

Source: the pinned image `panda_breath_v1.0.4.bin` (SHA-256
`8123e670122723dd5b9596526923dcaa22b881553d1212be8f6d018f692fd694`). The plain-HTML UI starts at file offset
`32140` (`0x7D8C`, the only `<!DOCTYPE`) and ends at `244279`; its length is 212140 bytes. The UI JavaScript below is
the fixture consumer, so these values are observed, not inferred. UI line numbers refer to that extracted file.
Minimal fixtures live in `test/host/breath_legacy/fixtures/`.

All numeric settings are JSON numbers. `work_on` is a JSON boolean. `language` is the JSON string `en` or `zh`
(`ui.html:3011`, `3014`).

| Root | Member | Scalar type and accepted values | Evidence |
|---|---|---|---|
| `settings` | `set_temp` | number, integer 0 to 60 | `ui.html:1518`, `4420-4448` |
| `settings` | `filtertemp` | number, integer 0 to 120 | `ui.html:1550` |
| `settings` | `hotbedtemp` | number, integer 0 to 120 (the UI clamps 40 to 120) | `ui.html:1582`, `4460-4488` |
| `settings` | `filament_temp` | number, integer 40 to 60 | `ui.html:1637` |
| `settings` | `filament_timer` | number, integer 0 to 99 | `ui.html:1689` |
| `settings` | `filament_drying_mode` | number: 1 PLA, 2 PETG, 3 custom | `ui.html:1638`, `1690`, `1822-1844` |
| `settings` | `isrunning` | number 0 or 1, never a boolean | `ui.html:1728` |
| `settings` | `work_mode` | number: 1 Auto, 2 On, 3 Dry | `ui.html:1822-1844` |
| `settings` | `work_on` | boolean `true`/`false` | `ui.html:4306-4318` |
| `settings` | `language` | string `en` or `zh` | `ui.html:3011` |
| `settings` | `printer_type` | number: 1 BambuLab, 2 Klipper | `ui.html:3018-3030` |
| `settings` | `reset` | number 1 | `ui.html:3660` |
| `settings` | `factory_reset` | number 1 | `ui.html:2917` |

Read-only settings and their exact values:

| Member | Scalar type and value | Evidence |
|---|---|---|
| `custom_temp` | number, 40 to 60 | `ui.html:4489-4510` |
| `custom_timer` | number, 0 to 99 | `ui.html:4512-4538` |
| `filament_button` | number: 1 PLA, 2 PETG, 3 custom; 0 means unset | `ui.html:4541-4596` |
| `fw_version` | string; V1.0.4 sends `V1.0.4` (image offset `0x6348`) | `ui.html:3300` |
| `ptc_heater_status` | any presence triggers the "PTC Heater Abnormal" dialog; the UI does not read the value | `ui.html:3399-3401`, `2431-2434` |
| `ptc_sensor_status` | number: 0 normal, 1 short circuit, 2 open circuit | `ui.html:3383-3391`, `2415-2425` |
| `warehouse_sensor_status` | number: 0 normal, 1 short circuit, 2 open circuit | `ui.html:3393-3403`, `2427-2430` |
| `remaining_seconds` | number, seconds | `ui.html:3362-3377` |
| `warehouse_temper` | number, degrees C; below 15 shows `<15°C` | `ui.html:3379-3382`, `4401-4418` |

The sensor-status polarity is therefore 0 = healthy, 1 = short, 2 = open. A non-zero value opens a dialog for the
matching channel; it is not a boolean. `ptc_heater_status` is the exception: the stock UI treats the key's presence,
not its value, as an abnormal-heater signal.

`response` envelope:

- `response.type` is a string and `response.ok` is a boolean (`ui.html:4433-4436`).
- The UI branches on these type strings: `set_hostname`, `set_ap`, `set_hotspot_ip`, `factory_reset`, `printer_type`,
  `ota_fw`, `ota_img`, `ota_get_img`, and `ota_unknown` (`ui.html:4441-4474`). The image also holds `ota_gif`
  (offset `0x63a4`), which this UI version does not branch on.
- `set_hostname`, `set_hotspot_ip`, and `factory_reset` offer a restart handler when `ok` is true
  (`ui.html:4450-4456`). Settings writes that stock accepts without a dialog need no response.

Other roots:

| Root | Request shape and reply shape |
|---|---|
| `wifi` | `{"scan":1}`. Reply `wifi.scan` number: 0 idle, 1 scanning, 2 done; `wifi.list` is an array of objects with at least string `ssid` (the UI reads only `ssid`) (`ui.html:3237-3262`, `3677`). Save is `{"ssid":string,"password":string}` (`ui.html:3723`). |
| `sta` | `{"hostname":string}` (`ui.html:3770`). Reply `sta.ip` string, `sta.hostname` string, `sta.state` number: 1 no SSID, 2 connecting, 3 connected, 4 reconnecting, 5 password error (`ui.html:3266-3290`, `3736-3760`). |
| `ap` | `{"on":0\|1}`; `{"ssid":string,"password":string,"ip":string}` (`ui.html:3793-3818`). Reply `ap.ssid`, `ap.password`, `ap.ip` strings and `ap.on` number 0 or 1 (`ui.html:3292-3304`). |
| `printer` | `{"scan":1}`. Reply `printer.scan` number: 0 idle, 1 scanning, 2 done (Klipper adds 3 to 6 for IP-change states); `printer.list` array; `printer.state` number 1 to 7 (see below) (`ui.html:3444-3490`, `4199-4270`). |
| `printer` (bind) | `{"name":string,"sn":string,"access_code":string,"ip":string}` for Bambu; `{"name":string,"ip":string,"port":number}` for Klipper (`ui.html:3853-3870`). |
| `printer` (disconnect) | `{"disconnect":1}` (`ui.html:3109`). |
| `printer` (scan port) | `{"scan_port":number}` for Klipper only (`ui.html:3705-3709`). Unsupported by this firmware. |
| `ha` | `{"ip":string,"port":number,"user":string,"password":string}`; the UI maps port 0 to 1883 before it sends (`ui.html:3908-3918`). `{"disconnect":1}` (`ui.html:3919-3930`). |
| `ha` (status) | `ha.ip`, `ha.port`, `ha.user`, `ha.password`, and `ha.state` number: 1 invalid, 2 connecting, 3 connected, 4 IP error, 5 serial error, 6 access-code error, 7 unknown error (`ui.html:3922-3936`, `3938-4000`). The firmware also holds the string `auth_err_reason` (offset `0x629c`). |

`wifi.list` entries are `{"ssid":string}`-shaped for the UI. `printer.list` entries are
`{"name":string,"sn":string,"ip":string,"access_code":string}` for Bambu and
`{"name":string,"ip":string,"port":number}` for Klipper (`ui.html:3494-3556`). `printer.state` values: 1 unbound,
2 binding, 3 bound, 4 IP error, 5 serial error, 6 access-code error, 7 unknown error (`ui.html:4199-4267`).

### Home Assistant discovery identifiers (V1.0.4 strings)

Source: image strings at these offsets, cross-checked against the UI field names. The firmware formats the discovery
path as `homeassistant/<component>/%s/<state key>/config`, and the same substitution fills `unique_id` as
`%s_<state key>` and the device `identifiers` array. The `%s` value is built by `%s_%s` (offset `0x6b00`) from the
literal `panda_breath` and a 12-digit MAC string. The app-level MAC formatters use uppercase `%02X`
(`Panda_Breath_%02X...` at `0x6114` for the AP SSID and `Panda_Breath__%02X...` at `0x69b4` for the MQTT client
ID), so the discovery prefix is `panda_breath_<MAC12>` with an uppercase MAC (inferred from the shared formatter;
the discovery call site itself was not disassembled).

| State key | Component | Discovery path |
|---|---|---|
| `chamber_temp` | sensor | `homeassistant/sensor/panda_breath_<MAC12>/chamber_temp/config` |
| `work_on` | switch | `homeassistant/switch/panda_breath_<MAC12>/work_on/config` |
| `mode` | select | `homeassistant/select/panda_breath_<MAC12>/mode/config` |
| `filament_drying_mode` | select | `homeassistant/select/panda_breath_<MAC12>/filament_drying_mode/config` |
| `target_temp` | number | `homeassistant/number/panda_breath_<MAC12>/target_temp/config` |
| `filter_temp` | number | `homeassistant/number/panda_breath_<MAC12>/filter_temp/config` |
| `heater_temp` | number | `homeassistant/number/panda_breath_<MAC12>/heater_temp/config` |
| `custom_temp` | number | `homeassistant/number/panda_breath_<MAC12>/custom_temp/config` |
| `custom_timer` | number | `homeassistant/number/panda_breath_<MAC12>/custom_timer/config` |
| `drying_remaining_min` | sensor | `homeassistant/sensor/panda_breath_<MAC12>/drying_remaining_min/config` |
| `drying_running` | switch | `homeassistant/switch/panda_breath_<MAC12>/drying_running/config` |
| `printer_sn` | sensor | `homeassistant/sensor/panda_breath_<MAC12>/printer_sn/config` |
| `printer_bind` | sensor | `homeassistant/sensor/panda_breath_<MAC12>/printer_bind/config` |
| `printer_ip` | sensor | `homeassistant/sensor/panda_breath_<MAC12>/printer_ip/config` |
| `printer_name` | sensor | `homeassistant/sensor/panda_breath_<MAC12>/printer_name/config` |

The device block is `{"identifiers":["%s"],"name":"%s","manufacturer":"BTT","model":"Panda Breath",
"sw_version":"%s"}`, appended to every discovery document together with
`"availability_topic":"%s/%s/availability"` and `"payload_available":"online"`,
`"payload_not_available":"offline"` (offset `0x6bb0`). The state and command topics use `%s/%s/state` and
`%s/%s/command` (offsets `0x6b08`, `0x6b14`), that is `panda_breath/<MAC12>/state` and `/command`.

Exact ranges and options in the discovery documents: `target_temp` 0 to 60 °C, `filter_temp` 0 to 120 °C,
`heater_temp` 40 to 120 °C, `custom_temp` 40 to 60 °C, `custom_timer` 1 to 99 h, `mode` options
`["auto mode","power on","filament drying"]`, `filament_drying_mode` options `["pla","petg","custom"]`.
`work_on` and `drying_running` commands are quoted strings with `payload_on:"ON"` and `payload_off:"OFF"`.
The tag `%s` at the end of each template is where the availability and device members are appended.

### Temperature limits

- The chamber target is 0 to 60 °C in the UI and in the Home Assistant `target_temp` entity (observed). A
  firmware-side clamp was not decoded. DragonBreath docs also record the stock 60 °C cap.
- No stock overtemperature cutoff value was decoded. The vendor wiki states a 105 °C PTC temperature limit, which
  matches the DragonBreath value that it calls stock parity.
- V1.0.1 contains PTC heating-detection messages, for example `PTC heating abnormal: temp rise too low` and
  `ntc sensor installation error`. V1.0.2 and later do not contain them. Whether later releases removed the check or
  only its log text was not decoded.

### Bambu printer link

Decoded from the `bambu_mqtt` and `bambu_udp` tasks in V1.0.4:

| Item | Value |
|---|---|
| Transport | MQTT over TLS, port 8883 |
| Username and password | `bblp`, printer access code |
| Client ID | `Panda_Breath__` (two underscores) followed by the 12-digit MAC |
| Topics | `device/<SN>/report`, `device/<SN>/request` |
| Startup request | `{"pushing": {"sequence_id": "0", "command": "pushall"}}` |
| Discovery | SSDP `M-SEARCH`, reading `Location:`, `USN:`, `DevName.bambu.com:` |

Report fields read: `gcode_state` (`PREPARE`, `RUNNING`, `PAUSE`, `FINISH`), `mc_percent`, `mc_remaining_time`,
`layer_num`, `stg_cur`, `print_error`, `ams_status`, `nozzle_temper`, `bed_temper`, `bed_target_temper`,
`chamber_light`.

The vendor README states that automatic start and stop follow the bed temperature. DragonBreath docs state that stock
runs fan-only filtration, on by default, triggered by the measured bed temperature while a print runs
([`DB/docs/OEM_PARITY.md#L64`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/docs/OEM_PARITY.md#L64)).
The UI and HA fields `hotbedtemp` (heater trigger) and `filtertemp` (filter trigger) agree with this.

### Klipper link (V1.0.3 and later)

The `moonraker_websocket` task connects to `ws://<host>:<port>/websocket`, reads `/printer/info`, and subscribes to
`webhooks`, `virtual_sdcard`, `print_stats`, `extruder`, `heater_bed`, and `gcode_macro _KNOMI_STATUS`. The
`moonraker_scan` task scans for a printer. The default port was not decoded.

### Home Assistant MQTT (V1.0.4 only)

Decoded from the `btt_mqtt` task:

| Item | Value |
|---|---|
| Transport | MQTT, port 1883 when the stored port is 0. TLS use was not decoded. |
| Unique ID prefix | `panda_breath_<MAC12>`, uppercase MAC; entity ID is `<prefix>_<state key>` |
| Topics | `panda_breath/<MAC12>/state`, `/command`, `/availability` |
| Availability | `online`, `offline` |
| Discovery | `homeassistant/<component>/<unique ID>/<state key>/config`, for example `homeassistant/sensor/panda_breath_<MAC12>/chamber_temp/config` |
| Device | `manufacturer: BTT`, `model: Panda Breath`, `sw_version` from the firmware, name from the AP SSID |

| Entity | Platform | State key | Range or options |
|---|---|---|---|
| Chamber Temperature | sensor | `chamber_temp` | °C |
| Work On | switch | `work_on` | ON, OFF |
| Working Mode | select | `mode` | `auto mode`, `power on`, `filament drying` |
| Filament Drying Mode | select | `filament_drying_mode` | `pla`, `petg`, `custom` |
| Target Temperature | number | `target_temp` | 0 to 60 °C |
| Filter Trigger Temperature | number | `filter_temp` | 0 to 120 °C |
| Heater Trigger Temperature | number | `heater_temp` | 40 to 120 °C |
| Custom Temperature | number | `custom_temp` | 40 to 60 °C |
| Custom Timer | number | `custom_timer` | 1 to 99 h |
| Drying Remaining Time | sensor | `drying_remaining_min` | min |
| Drying Timer Running | switch | `drying_running` | ON, OFF |
| Printer SN, Bind Status, IP, Name | sensor | `printer_sn`, `printer_bind`, `printer_ip`, `printer_name` | text |

Commands use the state key as the JSON key, for example `{"target_temp": 45}`. QoS and retain values were not decoded.

### OTA update

Decoded from the V1.0.4 handler at `0x4200c540` and writer at `0x4200c43a`. The path is the same as on Panda Status V1:

- The UI sends a raw application image to `POST /ota` with `Content-Type: application/octet-stream` and
  `OTA-Type: ota_fw`. Other header values write nothing and return `ota_unknown` to the UI.
- The writer uses `esp_ota_get_next_update_partition(NULL)` and rejects a Content-Length larger than the partition.
  It then calls `esp_ota_begin`, `esp_ota_write`, `esp_ota_end`, and `esp_ota_set_boot_partition`.
- The handler checks no project name, version, or signature. The ESP-IDF image magic and hash checks still apply.
- The UI's `0x480000`-byte size limit is a client-side value, not a slot size.
- The stock app contains no `esp_ota_mark_app_valid_cancel_rollback` symbol name (observed in strings only).

### Release differences

| Release | Change (observed from strings, UI, and NVS sizes) |
|---|---|
| V1.0.2 | Removes the V1.0.1 PTC heating-detection messages. |
| V1.0.3 | Adds the Klipper link, `moonraker_info`, `printer_type`, the HTTP and WebSocket client components, and the 20-byte `panda_breath` record. Moves the UI to plain HTML. Removes ADC calibration log messages. |
| V1.0.4 | Adds Home Assistant MQTT (`btt_mqtt`, `ha_mqtt_info`, `ha` UI messages) and `filament_button`. |

The ESP-IDF version, `OTA-Type`/`ota_fw` strings, AP defaults, and Bambu topics are the same in all four releases
(observed). The GPIO setup matches in V1.0.1 and V1.0.4, the only releases whose GPIO call sites were decoded.

## Flash layout and install path

### Partition table

DragonBreath docs state that this table is the stock table, byte for byte, on stock V1.0.3 and V1.0.4
([`DB/partitions.csv#L1-L15`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/partitions.csv#L1-L15)).
The stock repository holds app images only, so this was not checked against a stock flash dump here.

| Partition | Offset | Size |
|---|---|---|
| `nvs` | `0x9000` | `0x5000` |
| `otadata` | `0xE000` | `0x2000` |
| `app0` / `ota_0` | `0x10000` | `0x1E0000` |
| `app1` / `ota_1` | `0x1F0000` | `0x1E0000` |
| `spiffs` | `0x3D0000` | `0x2F000` |
| `coredump` | `0x3FF000` | `0x1000` |

The table has no `phy_init` partition. The app slots are `0x10000` bytes smaller than on Panda Status V1, and the NVS
partition is `0x2000` bytes larger. The largest stock image (V1.0.4, 1347680 bytes) uses about 69% of a slot.

### DragonBreath install and revert

DragonBreath docs, changelog, and code
([`DB/README.md#L54-L104`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/README.md#L54-L104),
[`DB/CHANGELOG.md#L606-L630`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/CHANGELOG.md#L606-L630)):

- The stock web updater accepted the `dragonbreath` app image on stock V1.0.3 and V1.0.4. The decoded stock OTA
  handler agrees: it checks no project name.
- The stock bootloader, partition table, and `spiffs` stay in place. The stock app stays in the other OTA slot.
- Release builds use ESP-IDF v5.3.5 and boot under the retained stock bootloader. DragonBreath docs require ESP-IDF
  v5.3.2 or later because of an async HTTP socket defect in v5.3.1.
- On first boot, DragonBreath copies four stock records if its own keys are absent: `wifi_info`, `ha_mqtt_info`,
  `bambu_mqtt_info`, and `moonraker_info`. It changes the Moonraker port from the stock value 80 to 7125. It leaves the
  stock records unchanged
  ([`DB/components/dc_wifi/dc_wifi.c#L128-L226`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/components/dc_wifi/dc_wifi.c#L128-L226)).
- `POST /api/v2/boot-inactive` moves the boot pointer to the other slot without a flash write. This returns to stock
  only until a later OTA update overwrites that slot.
- DragonBreath's own `POST /update` accepts a `dragonbreath` or a `panda_breath` image and rejects others
  ([`DB/docs/api-v2.md#L303-L327`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/docs/api-v2.md#L303-L327)).
- `tools/flash.py` is a USB recovery path. It writes the bootloader, partition table, otadata, and app, and it
  erases the stock firmware
  ([`DB/tools/flash.py#L5-L58`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/tools/flash.py#L5-L58)).
  DragonBreath docs state that BTT does not publish complete stock flash images.

DragonBreath builds with `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` and marks itself valid after init. Its docs claim
that a bad image rolls back. That requires the retained stock bootloader to support rollback. No source here shows
the stock bootloader's version or rollback setting.

## Safety values in DragonBreath

These are DragonBreath design values, not stock values. They show what a replacement must handle on this hardware.
Source:
[`DB/components/pb_heater/include/pb_heater.h#L97-L204`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/components/pb_heater/include/pb_heater.h#L97-L204)
and [`DB/docs/SAFETY.md`](https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/docs/SAFETY.md).

| Item | DragonBreath value |
|---|---|
| PTC element cutoff | 105 °C, fixed. Described as stock parity. |
| Chamber cutoff | 85 °C, fixed |
| Element foldback | 82 kΩ board: off at 102 °C, on at 99 °C. 33 kΩ board: off at 99 °C, on at 96 °C. |
| Chamber target | 30 to 70 °C, compile-time maximum 70 °C (stock maximum is 60 °C) |
| Communication deadman | 5 min default, 10 s to 5 min |
| Task watchdog | 10 s, panic on timeout. If the control task cannot subscribe, heating stays disabled until reboot. |
| Sensor faults | Raw ADC above `0xFFD` is open, at or below `0x14` is short. A fault turns the heater off while armed. |
| Calibration offset | ±5 °C maximum per channel |
| Airflow interlock | The blower runs while heating, while a fault is active, and during cooldown. Cooldown ends at 40 °C by default (adjustable 30 to 65 °C). |
| Heater control | On-off by default. Optional PID uses a 30 s time-proportioning window with 2 s minimum segments. |
| Boot | SSR off before any request. Hazard faults persist in NVS. This fork restores a persisted AUTO mode at boot, so a configured device can start heating without a new command. |

DragonBreath has no thermal-runaway check (a rise that is too slow or too fast). It relies on the cutoffs, the
bonded thermal cutoff, and the self-limiting PTC.

## Device observations (2026-11-21)

Source: the owner's unit `panda-breath-red.iot`, running a temporary diagnostic build installed with the stock
`POST /ota` (observed). Method: read-only status documents, one pin test per output, the PWR meter, and an owner
thermometer. The default mapping assigns GPIO0 to the element and GPIO1 to the chamber, and drives GPIO18 high for heat.

- An ESP-IDF v5.5.5 app boots under the retained stock bootloader from `app1`. The stock app stays valid in `app0`.
- Bootloader header at `0x0` (24 bytes, plain): magic `0xE9`, chip ID 5, minimum revision 3, maximum revision 199.
  eFuses: no secure boot, no flash encryption, download mode enabled.
- The partition table at `0x8000` matches the table in [Partition table](#partition-table) row for row.
- `app_nvs` holds nine records with the sizes of the V1.0.4 column. `sign` is `0x20260421`, the V1.0.4 stamp, so the
  unit ran stock V1.0.4 (inferred from the stamp). `ntc_bit` is 1, `ui_info` 0, `hotspot_ip` 192.168.254.1.
  Credential records were read by length only.
- GPIO19 strap reads low with pull-up and pull-down: an 82 kΩ board. Both NTC channels read about 1850 mV, which
  gives about 26 °C with 82 kΩ (cold unit at room temperature) and 47.9 °C with 33 kΩ. This agrees with the strap.
  Whether `ntc_bit` 1 marks the 82 kΩ board is inferred, not shown.
- Zero-cross on GPIO7: accepted edges every 8334 µs on average, so 60 Hz mains. About a third of the raw edges came
  closer than 4 ms and were rejected as noise.
- Buttons on GPIO 2, 8, 9, 10 idle high and read low while pressed. The pin assignment is in the
  [Hardware map](#hardware-map) table.
- GPIO18 read low after the firmware enabled its input path. Input sensing was off at app entry, so the earlier raw
  bit is not a measurement.
- LED pins: GPIO4 Dry (blue), GPIO5 On (yellow), GPIO6 Auto (green), and GPIO21 Power (red), each high for its test.
- Blower: GPIO3 held high for 10 s ran the blower, and it stopped when the pin went low (owner report). The heater
  stayed off and both NTCs stayed near 26 °C. The number of fans on that output could not be told by ear.
- Heater pulse: GPIO18 high for 5 s with the blower on. The PWR meter upstream of the Breath read 9 W idle, about
  19 W with the blower alone, and 171 to 252 W while GPIO18 was high (observed; the meter reports about once per
  second and lags by up to 2 s). So **GPIO18 high turns the heater on** and low turns it off. The 82 kΩ estimate
  on ADC channel 0 (GPIO0) rose from 26.0 to 30.2 °C within 17 s after the pulse, while channel 1 (GPIO1) rose only
  0.4 °C. So **GPIO0 is the PTC element sensor** and GPIO1 the chamber sensor (observed, inferred from the rise).
  This is the reverse of the DragonBreath map. A second 5 s pulse gave the same readings: 179 to 241 W, channel 0
  +4.2 °C, channel 1 +0.3 °C. The diagnostic build of that day stopped a pulse at 80 °C on either channel. The
  current firmware has no software temperature cutoff: the bonded thermal cutoff, the self-limiting PTC, and the
  fuse limit the element. The firmware stops the heater on a sensor fault or a stale sample on either channel.
- Ambient check: with room air at 22.3 to 23.2 °C (owner thermometer, 72.2 to 73.8 °F), 11 minutes after the
  pulses, the 82 kΩ estimates read 27.2 °C (element) and 26.9 °C (chamber). The 33 kΩ estimates read 49 °C. This
  confirms the 82 kΩ reference. The 82 kΩ estimate reads about 4 °C high; whether the table or a housing warmer than
  the room causes it is not established. The firmware uses the strap-selected reference for both temperature
  estimates. The blower postrun after heater off is a fixed 60 s; temperature does not change it.
- Heat run (heater on for up to 120 s, target 60 °C, unit open on the bench, 22 to 23 °C room air): the heater ran
  33 s until the element estimate reached 61.3 °C. The element rose at up to about 1.6 °C/s and kept rising for about
  8 s after heater off, to a peak of 65.5 °C (+4.2 °C overshoot). With the blower on it fell back to 40 °C 48 s after
  heater off. The chamber estimate rose from 27.0 to 30.6 °C. The PWR meter read up to 390 W while heating, falling
  to about 350 W as the element warmed (PTC behavior; the vendor states 300 W), about 33 W with the blower alone in
  this run, and 23 W idle. The short tests read 9 W idle and 19 W with the blower; the 14 W shift in both values is
  another load on the same PWR relay (inferred: the printer). The blower adds about 10 W over idle in both runs.
- Fan count is not established. The vendor wiki lists two 75×75×30 mm fans; DragonBreath lists one ST7530B220H
  blower. The stock firmware configures one fan output (GPIO3). Two fans would be wired in parallel on GPIO3, or one
  would be hardwired to the heater circuit. The owner recalls two fans in push-pull (owner memory, not checked).
  A 220 VAC fan on 120 VAC mains draws well below its rating, so the 10 W rise cannot count the fans. Opening the
  case is the check.
- Blower phase control (heater off, 10 s per step): at 75, 50, and 35 % a temporary build fired one 1 ms TRIAC gate
  pulse per half-cycle (1200 pulses per 10 s, 0 untrusted edges, half-cycle 8328 to 8332 us). The PWR meter read
  19.0 W at 100 %, 19.1 W at 75 %, 22.7 W at 50 %, and 21.5 W at 35 % (idle 9.2 W). The owner heard no clear speed
  change and no hum or stall. So phase firing did not slow the blower in a useful way (observed). The cause is not
  established: the timing of the GPIO7 edge against the true zero cross, the TRIAC staying on into the next
  half-cycle with this inductive load, or a fan that holds its speed at reduced voltage. An oscilloscope on the
  TRIAC and the zero-cross signal is the check. The phase firing code was not kept; the firmware runs the blower at
  full speed only, as stock and DragonBreath do.

## Device observations (2026-12-26)

Source: the owner's unit `panda-breath-blue.iot`, running diagnostic firmware (observed). Method: `GET /api/log`
after an OTA restart and again after a reboot (owner report; whether that reboot was a cold power cycle is not
established), followed by simultaneous `GET /api/state` reads on `panda-breath-blue.iot` and `panda-breath-red.iot`.

- GPIO19 strap: on both boots, the pin read `111` with pull-up and `000` with pull-down (observed; floating).
- NTC readings: on the first boot, GPIO0 read 2521 mV and GPIO1 read 2519 mV; on the
  second boot, both channels read 2519 mV (observed). On the second boot, both channels read 25.6 °C with the
  33 kΩ estimate and 12 °C (the cold table bound) with the 82 kΩ estimate (observed).
- Simultaneous `GET /api/state` after the second boot with both heaters off: `panda-breath-blue.iot` reported
  25.6 °C on GPIO1 and 25.5 °C on GPIO0, and `panda-breath-red.iot` reported 25.7 °C chamber and 25.6 °C element
  (observed).
- Reference resistor: `panda-breath-blue.iot` uses a 33 kΩ reference resistor (inferred). The idle check did
  not measure the resistor directly.

Matched pulse test (2026-12-26): the two units above used the default channel labels. Method: read
`GET /api/heater/history` and `GET /api/state` during separate brief pulses (30 °C target, about 5 s), then
switch Off. Times below are relative to heater shutdown.

- Blue (observed): GPIO1 rose from 25.6 to 28.0 °C at +12 s. GPIO0 rose from 25.6 to 26.4 °C at +40 s.
- Red (observed): GPIO0 rose from 25.6 to 29.2 °C at +15 s. GPIO1 rose from 25.9 to 26.6 °C at +32 s.
- Sensor roles (inferred from the faster, larger rise): Blue uses GPIO1 for the element and GPIO0 for the chamber.
  Red uses GPIO0 for the element and GPIO1 for the chamber. These observations do not establish a rule by strap
  level or board revision.

## Shared with Panda Status V1

V1 evidence is in [`hardware-status.md`](hardware-status.md).

- NVS namespace `app_nvs` with `sign`, `wifi_info` (228 bytes), `ui_info`, `hotspot_ip`, `bambu_mqtt_info`, and
  `ha_mqtt_info` (146 bytes). `bambu_mqtt_info` is 169 bytes on Panda Breath and 57 bytes on Panda Status V1.
  The matching sizes suggest the same `wifi_info` and `ha_mqtt_info` layouts on V1. This is not confirmed for V1.
- AP password `987654321`, AP IP address `192.168.254.1`, captive portal with `/generate_204`, mDNS `_http._tcp`.
- Bambu MQTT over TLS as `bblp` on port 8883, with the same topics and `pushall` request.
- Home Assistant topic pattern `<prefix>/<id>/state|command|availability` and manufacturer `BTT`.
- The `POST /ota` handler with `OTA-Type: ota_fw` and no project check in the handler.
- Different: ESP-IDF version (v5.1.4 on Panda Breath, v5.3.1 on V1), partition table, UI storage (plain HTML in Panda Breath V1.0.3 and later), and all
  board hardware.

## Not established

- The stock bootloader version and its rollback setting.
- The stock TRIAC drive timing, and whether stock uses phase-angle fan control.
- The stock NTC index-to-temperature mapping, the thermistor part, and any stock overtemperature cutoff.
- The firmware-side clamp on the 60 °C target.
- The meaning of `ntc_bit`, `ui_info`, the `panda_breath` record, the `wifi_info` flag byte at 194, and the `sign`
  values.
- The Moonraker default port, MQTT QoS and retain values, and Bambu TLS certificate verification.
- Whether `esp_ota_end` or `esp_ota_set_boot_partition` in the stock build checks the app descriptor (call at
  `0x420a2cfe` not followed). DragonBreath's install on V1.0.3 and V1.0.4 suggests it does not.
- PTC element resistance. The vendor states 300 W heater power and 330 W operating power.
- The number of fans on the GPIO3 blower output.
- Whether the 82 kΩ estimate reads about 4 °C high because of the table or a housing warmer than the room.
- The cause of the blower phase-control result: zero-cross timing, TRIAC behavior, or a fan that holds its speed.

## Analysis notes for V1.0.4

These notes extend the shared [analysis procedure](hardware.md#analysis-procedure).

- V1.0.3 and V1.0.4 store the web UI as plain HTML, so the gzip search finds nothing. Search for `<!DOCTYPE` instead.
