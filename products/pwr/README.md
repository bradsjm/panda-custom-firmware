# Panda PWR

Panda PWR (`pwr`) is an experimental ESP32-C2 power product. It is not supported hardware, and the
built firmware has not run on a PWR. This directory holds the phase 3 to 5 implementation, its wire
contract, the design, the install procedure, and the recorded stock research.

Phases 3 and 4 provide the shared core, the AC relay and USB1 outputs, the HLW8110 meter, protection, the
power settings, the HTTP and WebSocket API, Home Assistant, and the Panda Touch ESP-NOW link (bind, unbind,
status replies, and the Touch commands for relay, USB1, follow, auto-off, limits, duration, and energy
reset). Phase 5 serves the shared web UI: a Power page with the protection settings, the shared Wi-Fi, Home
Assistant, and device settings, and a PWR setup wizard. The firmware drives the status LED
(decoded from the stock image, not seen on a device) and counts energy from the free-running meter counter (not
confirmed on a device), reads a button on GPIO10, and runs the Touch countdown control that is decoded from the stock
image (gap G22, bench confirmation pending). The Touch link has an ESP32-S3 bench result only and no ESP32-C2 gate 2 result.

Source map of the phase 4 files in `main/`: `pwr_touch.c` and `pwr_touch.h` (ESP-NOW adapter, vendor keys,
peers, record), `pwr_touch_logic.c` and `pwr_touch_logic.h` (pure link logic). The shared core adds the
power-only network seam in `pd_net.c` and `pd_net_policy.c`, and the atomic credential save in
`pd_settings.c`.

## Documents

| Document | Content |
|---|---|
| [API.md](API.md) | Normative HTTP, WebSocket, settings, command, Touch link, web UI, and Home Assistant contract. |
| [DESIGN.md](DESIGN.md) | Hardware contract, power control, protection, meter, settings, and phase status. |
| [install/INSTALL.md](install/INSTALL.md) | First install from stock, update, stock restore, and the G2 no-load rule. |
| This file | Source map, build and test entry, and the recorded stock firmware research. |

## Source map

| File | Owns |
|---|---|
| `main/app_main.c` | Product descriptor and the first output-safe GPIO calls. |
| `main/pwr_board.h` | Board pin constants. |
| `main/pwr_ext.c` | Startup stages, settings routing, the OTA gate, and the short-press hook. |
| `main/pwr_button.c`, `main/pwr_button_logic.c` | The GPIO10 button: pin and interrupt wake-up, and the pure debounce and gesture classifier. |
| `main/pwr_indicator.c`, `main/pwr_indicator_logic.c` | The status LED on GPIO4 and its pure state and colour logic. |
| `main/pwr_web.c` | The `power` state object, the `features` flags, and the API commands. |
| `main/pwr_ha.c` | Home Assistant discovery, state, command topics, and payload checks. |
| `main/pwr_control.c` | The one power task: relay, USB1, follow, countdown, meter poll, persistence, protection. |
| `main/pwr_control_logic.c` | Pure control state machine, command queue, deadlines, and countdown. |
| `main/pwr_meter.c` | HLW8110 UART driver and the ESP adapter of the meter. |
| `main/pwr_meter_logic.c` | Pure frame codec, conversions, and energy accumulation modes. |
| `main/pwr_protect.c` | Pure P1, P1b, P2, P4, P5, P7, P8 checks, profile, and trip data. |
| `main/pwr_persist.c` | Pure write planning for `relay_last`, `protect_trip`, and energy; the ESP adapter stores the records. |
| `main/pwr_settings.c` | Codec of the `pwr` settings section, family rejection, and the OTA output gate. |
| `main/pwr_types.h` | Pure power types shared by those units and the core seam. |

The shared core lives in `components/pd_common/`. The product `CMakeLists.txt` sets `PD_FAMILY power`.
The core then links the power extension instead of the light extension, and `pd.h` exposes
`pd_settings_t.pwr` instead of `printer` and `light`.

## Build, test, and package

Run commands from the repository root. The build uses the Docker image
`espressif/idf:v5.5.5`. The power build embeds the shared gzip UI, so `build.sh` runs the Bun UI build first.

```bash
./tools/build.sh pwr                 # Firmware and install ZIP
./tools/build.sh pwr fullclean       # Clean firmware build
for t in test/host/pwr_*/run.sh; do bash "$t"; done
bash test/tools/run.sh
python3 -m unittest discover -s ui -p 'test_devserver.py'   # Mock of the power API
python3 ui/devserver.py --product pwr                        # Browser mock; run bun run build in ui/ first
```

`build.sh` writes `build/pwr` and `dist/pwr/panda_pwr_open.bin`, then assembles the install ZIP from
`install/` and the app image. The app must fit `0x140000` bytes (1,310,720 bytes). A docs-only
`install/` directory is supported: the package then has no auxiliary binary.

The install directory holds no binary and no USB recovery file. [`install/INSTALL.md`](install/INSTALL.md)
describes the stock `/setotadata` first install, the manual power cycle, the `/ota` update, and the
stock restore. Device writes need the owner's approval.

## API and Home Assistant

[API.md](API.md) is the normative contract. The normal build registers `/`, `/ws`, `/ota`,
`/api/settings`, `/api/info`, `/api/state`, `/api/command`, `/api/wifi/scan`, `/api/log`, the
Panda Touch fallback routes `POST /cmd` and `GET /get_power`, the stock monitoring route `GET /update_ele_data`, and the captive probes. In normal mode `/` is the shared gzip web UI with the Power page and the PWR setup wizard;
safe mode keeps the small recovery page. Wi-Fi and Home Assistant are set in that UI or with `POST /api/settings`. The light-only printers, audio, and
diagnostics routes, and the stock `/set` route, are absent.

Home Assistant uses the device discovery topic and the base topic `panda_pwr/<mac12>`. The entity
names, topics, payloads, and units are in [API.md](API.md).

## Phase 5 software status

Checks that ran in this worktree. No check ran on a device.

| Check | Observed result |
|---|---|
| Shared UI | 77,577 B gzip at phase 5, gate 98,304 B (`ui/pack.cjs` fails above it; 81,920 B until D8 was revised). |
| PWR build | `./tools/build.sh pwr fullclean`: no warning. Image 1,071,984 B of 1,310,720 B (238,736 B free), with the status LED, the button, and the Touch countdown. DIRAM 96,972 B used, 94,372 B free. |
| Light builds | `status` 1,288,464 B and `jetpack_v2` 1,288,496 B: growth equals the gzip growth within padding. Light preprocessor output of the changed core files is identical to `HEAD`. |
| Tests | 18 host suites (the new `pwr_indicator` and `pwr_button` among them), 743 offline tool checks, 49 mock tests, and 7 UI unit tests pass. |
| Not run | Any PWR or ESP32-C2 check, including the device HTTP socket budget with the UI page. |

## Phase 4 software status

Checks that ran in this worktree. No check ran on a device. Gate 2 is deferred: no ESP32-C2 board exists.

| Check | Observed result |
|---|---|
| Host suites | All 16 pass, including `pwr_touch`, `pwr_netpolicy`, and `pwr_credentials`. |
| Offline tool tests | `bash test/tools/run.sh`: 741 passed. |
| PWR build | No warning. Image 962,448 B of 1,310,720 B (+35,072 B). DIRAM 93,434 B used, 97,910 B free. |
| Light builds | `status` and `jetpack_v2` pass with no warning and no Touch or ESP-NOW application object. |
| S3 bench | Observed on an ESP32-S3 with the scratch bench application (not the C2, no load): bind in both modes with one accept, Touch commands, restart reconnect with the access point on the Touch channel chosen out of two, remote and local unbind (the Touch removes the PWR itself after a local unbind), link loss at 10 s with recovery, the OTA gate, and credentials ignored on a Touch resend. The owner task kept at least 896 B of its 4096 B stack free. Details: [DESIGN.md](DESIGN.md) section 14. |
| Not run | Gate 2 (C2), G22, conflict, hold, and roam on a real network, and any check on a PWR. |

## Phase 3 status

The software gate is recorded only for checks that ran in this worktree. No check ran on a device.

| Check | Observed result |
|---|---|
| Power host suites | `pwr_settings`, `pwr_control`, `pwr_meter`, `pwr_persist`, and `pwr_protect` pass. |
| Existing host suites | The eight light suites pass. |
| Offline tool tests | `bash test/tools/run.sh` passes, including the PWR metadata, install, and restore cases. |
| Light products | `./tools/build.sh status` and `./tools/build.sh jetpack_v2` pass on a clean build. |
| PWR build | `./tools/build.sh pwr fullclean` passes with no warning. The image is 927,376 B of the 1,310,720 B slot (70.7%). DIRAM uses 89,746 B and leaves 101,598 B. The ELF has no light, printer, Bambu, SSDP, DDP, audio, or LED-strip symbol. |
| Light wire differential | Settings and HA documents are unchanged. `/api/info` only appends the three `features` flags. |
| Feasibility gate 1 | Not run. It needs an authorized device session with no mains load. |
| Meter energy (G16) | Phase 3: gated off, energy null. Since the meter follow-up the production mode is the free-running 24-bit counter (datasheet EMUCON2 bit 10); the bench confirmation is open. |

The gate 1 procedure is in [DESIGN.md](DESIGN.md) section 10.2. A build, a host test, or an offline
script test does not prove that the firmware boots, that the relay or USB1 output behaves, or that
the meter wiring is correct.

The sections below record the stock firmware analysis and the device checks from 2026-11-04 and
2026-11-05. They are historical evidence from the vendor images and the owner's unit. They are not
results of this firmware. Each finding states whether it was observed on the owner's unit, read from
a vendor image, or inferred.

## Sources

| Source | Content |
|---|---|
| [bigtreetech/PandaPWR](https://github.com/bigtreetech/PandaPWR) | Firmware images, `pwr_api.md`, user manual, MQTT variant notes |
| [bigtreetech/PandaTouch](https://github.com/bigtreetech/PandaTouch) | Panda Touch firmware images, used for the other side of the link |
| [BTT wiki: Panda PWR](https://global.bttwiki.com/Panda%20PWR.html) | Product specification and bind procedure |

No vendor source code is published. The firmware findings come from image headers, strings, the HTTP URI
table, and disassembly of stripped images.

## Hardware

| Item | Value | Evidence |
|---|---|---|
| Module | ESP8684-MINI-1-H4 | Manual, wiki |
| Chip | ESP32-C2 (ESP8684H), revision v1.2 | `esptool chip-id` on the owner's unit |
| Flash | 4 MB, GigaDevice (`c8`/`4016`) | `esptool flash-id` |
| Radio in use | 2.4 GHz Wi-Fi only | Manual, wiki, firmware |

The chip supports BLE. No published or installed PWR firmware enables it.

### Board, from FCC ID `2BAS6-PANDAPWR`

The FCC filing (granted Aug 20 2024, test report BCTC2406762225E) has internal photos and ratings.
Part markings below are read from those photos.

| Function | Part or value | Evidence |
|---|---|---|
| Rating | Input AC 100–240 V. IEC-C13 output 100–220 VAC, rated load current 9 A. USB-A 5 V 1.5 A, two ports. USB-C input 5 V. The FCC test report states "AC 100-240V 50/60Hz 3A"; the manual's 9 A is the load rating. | Manual v1.01, test report |
| AC inlet | IEC panel socket | Photo |
| AC switching | Songle `SRD-05VDC-SL-B` relay, 5 V coil, contacts 10 A 250 VAC | Photo |
| Protection | Glass fuse, `T2A 250V` fuse, X capacitor, Y capacitor, common-mode choke | Photo |
| 5 V supply | Hi-Link `HLK-20M05`, 100-240 VAC in, 5 V 4 A (20 W) out | Photo |
| Voltage sensing | `ZMPT107-1` voltage transformer | Photo |
| Current sensing | Not identified. A yellow EE-core transformer sits next to the inlet. | Photo |
| Metering IC | HLW8110 command set and register map. See [Power metering](#power-metering). The part marking is not read. | Disassembly |
| USB serial | WCH bridge. The host shows `/dev/cu.wchusbserial*`. A 10-pin package next to the USB-C port fits a CH340K. | Host port name, photo |
| USB-C | 5 V input, firmware flashing, factory reset | Manual, test report |
| USB1 | USB-A 5 V, switched by firmware | Manual |
| USB2 | USB-A 5 V, always on. It can power a Panda Touch. | Manual |
| Button | One `Bind` key | Manual |
| Indicator | One multicolor LED: blue, green, red | Manual |
| Expansion | 4-pin header next to the module, function not known | Photo |
| Antenna | PCB antenna on the module, 1 dBi peak | Test report |

Decoded from `gpio_config` in the 1.0.0.1 image: relay GPIO7 (active low), USB1 GPIO18 (active high),
button GPIO6 (input). This first decode of GPIO6 as the button was wrong: a later decode (phase 5) found the user button on
GPIO10 (input with the internal pull-up, active low) and the status LED on GPIO4 (one WS2812-style pixel on SPI2). GPIO6
is probably a mains zero-cross or feedback input that synchronizes the stock relay write (inferred).

Button actions from the manual:

- Hold about 3 s: bind mode, blue pulse.
- Double-click: switch the 220 V output on.
- Hold about 8 s: factory reset, red pulse.

LED states from the manual: blue for LAN standalone, blue pulse for bind search, green for a working
Touch link, green flashing for a Touch link error, red pulse for factory reset.

### Power metering

Decoded from the 1.0.0.1 image. Register names follow the HLW8110 register map. The map was not
checked against a datasheet in this repository.

UART1 runs at 9600 baud, 8 data bits, even parity, 1 stop bit. TX is GPIO2 and RX is GPIO3. Each write
frame is `A5`, the register address with bit 7 set, the data, and a checksum that is the inverted byte
sum. The driver uses these special commands: `E5` to enable writes, `DC` to disable writes, `5A` to
select current channel A, and `96` to reset the chip.

Initialization writes these values, then reads them back:

| Register | Value |
|---|---|
| `0x00` SYSCON | `0x0A04` |
| `0x01` EMUCON | `0x0181` |
| `0x13` EMUCON2 | `0x046D` |
| `0x1D` | `0x3219` |
| `0x40` IE | `0x4680` |

The driver reads each factory coefficient once and keeps it in RAM. The coefficients are `0x70`
RmsIAC, `0x72` RmsUC, `0x73` PowerPAC, and `0x76` EnergyAC. The firmware has no user calibration
value in NVS or in an HTTP route.

Conversion as executed:

| Quantity | Formula | Unit |
|---|---|---|
| Voltage | `RmsU(0x26) × RmsUC / 2^22 / 0.51 / 100` | V |
| Current | `RmsIA(0x24) × RmsIAC / 2^23 / 1000` | A |
| Active power | `PowerPA(0x2C) × PowerPAC / 2^31 / 0.51` | W |
| Energy step | `Energy_PA(0x28) × EnergyAC / 2^29 / 0.51` | kWh |
| Frequency | `3579545 / (8 × Ufreq(0x23))` | Hz |

Notes:

- `0.51` is the only board constant. It scales the voltage channel, so it also scales power and energy.
  The current formula has no board constant.
- A 24-bit reading with bit 23 set returns 0 V or 0 A. Power uses the absolute value of the signed
  32-bit register.
- The code also multiplies by 1000 and divides by 1000 in each path. These steps cancel.
- The energy formula has no HFConst factor. It is correct only when HFConst is the chip default. The open firmware
  reads register 0x02 at init and turns energy counting off for any other value.
- The decode says the driver adds an energy step to a running total when the step is at least 0.001 kWh, then
  clears the chip counter. This conflicts with the datasheet: the stock EMUCON2 `0x046D` has `EPA_CA` set, so
  reading `Energy_PA` does not clear it, and the register is read-only. The decoded "clear" probably refers to the
  stock RAM accounting or to `PFCnt_PA`; that is an inference. The open firmware treats the counter as free-running
  (datasheet EMUCON2 bit 10). A bench read of register 0x28 twice settles it (gap G16).
- The NVS key `power` holds a 4-byte float. The observed value 0.00213 matches an energy total in kWh.
  This is inferred.

### Panda PWR V2

FCC ID `2BAS6-PANDAPWRV2` (granted Jul 3 2026) is a different board. It has a separate small control
PCB with an Espressif module, USB-C, USB-A, and an 8-pin connector to the power board. Its test report
covers BLE and 2.4 GHz Wi-Fi. The declaration letter says that `BIQU Panda PWR V2`, `BIQU Panda PWR`,
and `BIQU PopPWR` are the same hardware under this ID. These notes do not apply to V2. A V2 firmware
can use BLE.

## Firmware images

| Image | Project | Build | IDF | Notes |
|---|---|---|---|---|
| `Firmware/1.0.0` | `espnow_example` | Oct 15 2024 | v5.1.1 | ESP-NOW, mDNS, `/get_power`, `/cmd` |
| `Firmware/1.0.0.1` | `panda_pwr`, `V1.0.0.1` | Jan 13 2025 | v5.1.1 | Fixes Wi-Fi scan retry and the NVS magic check. |
| `Beta/1.0.1_beta1` | `panda_pwr`, `V1.0.1 beta1` | Jan 14 2025 | v5.1.1 | Same code line as 1.0.0.1 |
| `pwr_mqtt_broker/01.00.02.05` | `panda_pwr` | not set | v5.3.3 | MQTT client. No ESP-NOW, no mDNS, no `/cmd`. Do not assume Panda Touch support. |

## Flash layout of the owner's unit

Observed on 2026-11-04 with read-only `esptool` commands.

| Name | Offset | Size | Content |
|---|---|---|---|
| `nvs` | `0x9000` | `0x5000` | Settings, bind record, PHY calibration |
| `otadata` | `0xe000` | `0x2000` | Sequence 2 in the second sector, so `app1` boots |
| `app0` | `0x10000` | `0x140000` | Factory V1.0.0 (`espnow_example`, Aug 20 2024). It is not the repository 1.0.0 image. |
| `app1` | `0x150000` | `0x140000` | V1.0.0.1. The first 794,624 bytes equal the published image. |
| `spiffs` | `0x290000` | `0x170000` | Not read |

The PWR offsets differ from V1. Do not apply the V1 procedures in `products/status/install/FLASHING.md`.

## Network interfaces

### SoftAP and captive portal

The SoftAP SSID is `PandaPWR_` plus five random capital letters. The default password is `987654321`
in every image. A captive portal redirects to `/config`.

### mDNS

Version 1.0.0.1 advertises `pwr_<mac12>.local` with service `_http._tcp`. `<mac12>` is the STA MAC in
lowercase hex without separators. The factory `app0` build of Aug 20 2024 has no mDNS.

### HTTP

URI table in the 1.0.0.1 image:

| Method | Path | Purpose |
|---|---|---|
| GET | `/` | Web UI |
| GET | `/config` | Network setup page |
| GET | `/generate_204` | Captive portal probe |
| GET | `/getaplist` | Wi-Fi scan list |
| GET | `/get_state` | JSON: firmware version, SoftAP, STA IP |
| GET | `/update_ele_data` | JSON: voltage, current, power, energy, switch and countdown state |
| GET | `/get_power` | Binary status frame |
| POST | `/set` | Form body, for example `power=1&usb=0` |
| POST | `/setotadata` | OTA upload |
| POST | `/cmd` | Binary command frame. The reply is `pwr_ok` or `pwr_failed`. |

`pwr_api.md` documents `/set`, `/update_ele_data`, and the `/get_power` frame. `/cmd` is not documented.

### Binary frame

Confirmed in the frame builder and parser:

```
AA | cmd | len | data[len] | CRC16 lo | CRC16 hi | 5A | A5
```

- The total length is `len + 7`.
- The CRC16 covers `cmd`, `len`, and `data`.
- The parser rejects a bad head, bad tail, bad CRC, or `cmd > 8`.
- `cmd = 1`, `len = 0x3C` is the status frame described in `pwr_api.md`: IP string, voltage, current,
  power, energy, and frequency as 32-bit floats, then switch and auto-off state.
- The CRC is CRC-16/MODBUS (init `FFFF`, reflected polynomial `A001`), sent low byte first. It
  reproduces the `pwr_api.md` example, and all 141 Touch frames in the emulator test used this order.
  The stock code computes a byte-swapped value and writes its high byte first; the wire result is the same.
- Commands 2 to 5 and 8 are decoded. See [DESIGN.md](DESIGN.md#81-protocol-summary).

## Panda Touch link

### Summary

The Panda Touch link uses ESP-NOW over Wi-Fi. It does not use Bluetooth, BLE pairing, or NFC.

- The installed images, the published PWR images, and Panda Touch 1.0.7.3 contain no BLE host stack.
  NimBLE, Bluedroid, GAP, GATT, and HCI strings are all absent.
- The `bt_*` strings in these images are RF PHY calibration names. Every ESP32 image has them.
- The bind captures on 2026-11-05 show only ESP-NOW frames between the two devices.

"Place the Touch on the casing" is a user instruction. Neither firmware has a proximity or RSSI check
that this analysis found.

### Keys

Both firmwares contain the same fixed 16-byte ESP-NOW keys as strings:

- The PMK goes to `esp_now_set_pmk()` at startup.
- The LMK is copied into the peer entry when a peer is added.

Every PWR and every Panda Touch uses the same values. The link is encrypted with CCMP. It is not
authenticated per device: a device that knows the constants can join.

### Bind sequence

Observed on 2026-11-05 with a passive ESP32-S3 sniffer.

| Step | Frame | Protected | Size |
|---|---|---|---|
| 1 | PWR to broadcast: bind advertisement, about every 2.2 s for about 5 s after the Bind button | No | 132 B frame, 89 B ESP-NOW body |
| 2 | Touch to broadcast: reply | No | 55 B frame, 12 B body |
| 3 | PWR to Touch | Yes | 71 B |
| 4 | Touch to PWR | Yes | 174 B, the largest frame seen |
| 5 | Periodic traffic starts | Yes | See below |

Plaintext bodies:

- Advertisement: `01 01 e1 ce 0f`, six `ff` bytes, `4d`, then zeros. The `ff` bytes match an empty peer MAC.
- Reply: `00 01 e0 d8 01`, the PWR STA MAC, `00`. The reply names the PWR that it accepts.

Both bodies use a 12-byte header: type, state, recipient magic (`E0` PWR, `E1` Touch), sender class
(`CE` PWR, `D8` Touch), flags, destination MAC, body length. The advertisement body is 77 zero bytes.
The full message sequence is in [DESIGN.md](DESIGN.md#81-protocol-summary). A clean-room emulator
confirmed it against the owner's Touch on 2026-11-05.

After step 2, the CCMP packet number of both devices restarts at 1. Before the bind they were at 143 and
597. A packet number restart occurs when a new peer security association is created, so the bind
recreates the encrypted link.

The 174 B frame carries the Touch Wi-Fi details: a 12-byte header and a 103-byte body (SSID 33,
password 65, u32, flag). Decoded from the Touch image, and confirmed by size in the emulator test.

### Steady-state traffic

| Direction | Size | Interval | Probable content |
|---|---|---|---|
| PWR to Touch | 138 B | 1.01 s | Status frame (`cmd = 1`, 60 data bytes) |
| PWR to Touch | 71 B | about 5 s | Keepalive: header type `08`, empty body |
| Touch to PWR | 78 B | 1.01 s | Status poll: cmd 1 frame |
| Touch to PWR | 71 B | about 6.7 s | Keepalive: header type `08`, empty body |

Encrypted messages add 16 bytes to the 43 bytes of plaintext overhead.

All steady-state frames are CCMP-protected. The PWR advertisement appeared on channel 3 in one capture
and on channel 1 in the successful capture. The `esp_bind` record stores a channel value, so the link
probably follows the Touch Wi-Fi channel. This is not verified.

## NVS records

Namespace `nvs`, observed on the owner's unit. Wi-Fi driver settings are not stored (`WIFI_STORAGE_RAM`).

| Key | Size | Content |
|---|---|---|
| `esp_bind` | 109 B | Peer MAC (0-5), 32 B string (6-37), 64 B string (38-101), 32-bit value at 104 (channel), byte 108 (state) |
| `pwr_config` | 20 B | Switch and mode settings, then two 32-bit countdown values (60 s default) |
| `power` | 4 B | Relay or energy state |
| `wifi_ap` | 98 B | SoftAP SSID and password |
| `magic` | 4 B | `0xbeaf5aa5` NVS format marker. Written by the 1.0.0.1 code. Not seen in the dump. |

Notes:

- The `esp_bind` strings are the Wi-Fi SSID and password from the Touch, as inferred from the layout.
- The default `esp_bind` has MAC `ff:ff:ff:ff:ff:ff` and state 1.
- Byte 108 is not a reliable bind flag. It was 2 on a bound unit and 1 after an unbind. A successful
  re-bind on 2026-11-05 then left `esp_bind` unchanged at state 1.
- `pwr_config` byte 2 changed from 1 to 2 at that bind. The phase 5 decode shows that this byte is the stock countdown
  control (1 run, 2 pause by the Touch, 3 pause by the web), set by cmd 2 selector 2. The earlier reading as a work mode
  was an inference; the Touch showed no difference for it.
- NVS keeps erased copies of older records. A flash dump can expose earlier Wi-Fi passwords.

## Device access on the owner's setup

- The PWR USB serial adapter appears on the remote USB host as `/dev/cu.wchusbserial11320`. The V1
  Status unit used the same port name. Run `esptool chip-id` before any other command. ESP32-C2 is PWR.
  ESP32-C3 is V1.
- The PWR prints no serial console output at 74880 or 115200 baud after a reset.
- The development ESP32-S3 sniffer was on `/dev/cu.usbmodem111401`. The sniffer source is not in this
  repository.
- All PWR checks used read commands only: `chip-id`, `flash-id`, and `read-flash`.
- Do not commit PWR flash dumps. They contain Wi-Fi credentials and bind records.

## Sniffer method

To repeat the capture:

1. Put a spare ESP32 in Wi-Fi promiscuous mode with the management-frame filter.
2. Keep action frames (`0xd0`) whose source or destination is the PWR or Touch MAC. Count other ESP-NOW
   frames without logging them.
3. Keep protected frames of the two devices. In a protected frame, the ESP-NOW header is encrypted and
   is not at offset 24.
4. Hop channels 1 to 13 at 250 ms until the first match, then hold the channel. The link channel is not
   known in advance.
5. Unbind on the Touch, open Add Panda PWR, then hold Bind on the PWR for about 3 s.

Keep the sniffer near both devices. A capture held on channel 3 saw the advertisement but no Touch
reply, and that bind did not complete. The cause was not isolated.

## Open questions

- Header byte 4 (flags). The cmd 3 bit 0 is the Touch switch next to that temperature; the open firmware echoes it unchanged.
- Meaning of `esp_bind` byte 108 and the full `pwr_config` layout.
