# Panda Jetpack v2: light firmware

Status: light firmware, version 0.2.0, installed and checked on the owner's unit (see "0.2.0 on the device"). It runs the same light
firmware and embedded UI as `status`. It has a 12-pixel ring, a separate 4-pixel logo light, Home
Assistant over MQTT, printer status, and network and device settings. It has no audio. The speed for
`speed_fan` comes from the local PWM line on GPIO0.

`jetpack_v2` is the product slug for Panda Jetpack v2. The project is `panda_jetpack_open`. The version
is `PROJECT_VER` in `CMakeLists.txt`.

Build it with `./tools/build.sh jetpack_v2`. The image goes to `dist/jetpack_v2/panda_jetpack_open.bin`.
Install and return-to-stock steps are in [`install/INSTALL.md`](install/INSTALL.md).

## Product facts

| Item | Value |
|---|---|
| Entry point | `main/app_main.c` supplies the `pd_product_t` descriptor and calls `pd_start()`. |
| Started modules | Settings, network, light, printer, Home Assistant, web server, button, and fan. Audio does not start. The boot guard runs as in `status`. |
| Main light | 12-pixel ring on GPIO4, GRB, one chain wired anti-clockwise from the top. The firmware maps logical pixel i to physical pixel (n - i) mod n, so effects run clockwise from the top by default. `reverse` gives anti-clockwise. |
| Logo light | 4 pixels on GPIO5, GRB, one chain. Pixel 0 is on the left. |
| Fan input | GPIO0, input with pull-up, any-edge interrupt. The line is a 200 Hz PWM signal, not inverted, with 3.3 V logic. |
| Button | GPIO9 BOOT, active low. It is not reachable while the unit is installed. |
| Audio | None. The firmware has no music mode or music settings. `GET /api/audio` answers 404. |
| Effects | Main string: `static`, `breathing`, `strobe`, `wave`, `marquee`, `color_cycle`, `rainbow`, `temperature`, `thermometer`, `chase`, `twin_chase`, and `rainbow_chase`. No `cylon`. |
| Logo effects | `static`, `breathing`, `strobe`, `color_cycle`, and `rainbow`. |
| Home Assistant | Base topic `panda_jetpack/<id>`. A main light, printer sensors, a `Logo` light, and a `Logo effect speed` number. |
| Hostname | `pandajetpack`, so `pandajetpack.local`. |
| Setup hotspot | `PandaJetpack-XXXX`, password `987654321`, address `192.168.254.1`. |
| Settings | NVS namespace `psfw`, key `cfg`, as in `status`. Stock `app_nvs` stays unchanged. |
| Partition table | `partitions.csv` is the table read from the owner's unit. It serves build size checks only. Installs never write it. |
| Image limit | `app0` is `0x1e0000` (1966080) bytes, the measured slot size. |

## HTTP routes

The full UI is served at `GET /`. The routes are the shared light routes in
[`../../docs/API.md`](../../docs/API.md), with these product values:

| Route | Behavior |
|---|---|
| `GET /api/info` | Reports `"features":{"audio":false,"logo":true,"ring":true,"diagnostics":true}`. It lists the main effects, the logo effects, and `logo_count` 4. |
| `GET /api/state` | The shared state document with `light.logo_frame` and no `light.mic`. |
| `POST /api/settings` | Accepts `light.logo`. It refuses `light.music`, `light.idle_music`, and `light.mode` `music`. |
| `GET /api/audio` | Answers `404` with `this product has no audio`. |
| `GET /api/diagnostics` | Read-only device report. |
| `GET /api/diagnostics/flash?region=` | Raw bytes of `bootloader`, `partition_table`, or `otadata`. |
| `POST /api/command` | The shared commands in `docs/API.md`. There is no `led_test` command. |

`GET /api/hardware`, the maintenance page, and the `led_test` command are removed. Safe mode uses the
shared recovery page. The ring shows the safe-mode pattern. The logo stays dark.

## Evidence rules

- Record one claim with its source, date, and method, marked observed, inferred, or unknown.
- Do not copy V1, P2, Panda Breath, or PWR values, or add guessed values or a speculative template. A
  match with another device is not evidence.
- Do not claim that shared firmware tests or `status` hardware checks verify `jetpack_v2` hardware behavior.
- Do not extend the lighting behavior or wire contract to PWR or another candidate product.

## Access constraint

The Panda Jetpack v2 has no USB access (owner statement, 2026-11-03). Install, update, recovery, and return
to stock use only the network OTA path. There is no USB backup, USB restore, or USB recovery. The first
install goes through the stock updater described below.

The main board has two tactile switches, one labeled `BOOT`, and edge pads labeled `RX` and `TX` (see
"Board photos"). If these pads reach UART0 and ROM download mode is not disabled, a wired UART connection is
a last-resort recovery path. This path is not verified. Do not plan a normal install or update on it.

## Required evidence

1. **Chip and flash**: chip family, exact part and revision, module marking with a photo or label, flash
   size and bus mode, stock image hash with its method. Secure boot, flash encryption, and eFuse state
   only where the stock boot flow uses them.
2. **Pins and peripherals**: data pins, pixel count, color order, and power limit if the device drives a
   light, button and input pins with stock gestures, and other peripherals with part numbers and buses. Use a
   board measurement or a decoded stock image, not a pin guess.
3. **Stock identity and partitions**: stock project name, version string, SDK or ESP-IDF version, the
   full partition table, the persistent storage layout, the update endpoint, image type, accepted project
   names, and app rollback behavior.
4. **Install and recovery over OTA**: first-install request and write target from stock, stock image URL,
   version, and SHA-256 for return to stock, the slot fallback that works without USB, and a recovery test
   with its result and date. Read the partition table, otadata, and chip revision from the device with the
   first installed image, because no USB flash dump is possible.
5. **Hardware validation**: build version and test date, device identity and stock baseline, functions
   checked with observed results and functions not checked, power and current measurements with the test
   setup.

## Recorded evidence

Source: the stock image `panda_jetpack_v1.0.0.bin` from
[bigtreetech/PandaJetpackV2](https://github.com/bigtreetech/PandaJetpackV2/tree/master/Firmware/v1.0.0), the
[BTT wiki](https://global.bttwiki.com/Panda_Jetpack_V2.html) (revision v1.00, Sept 6 2025), and the
[ESP-IDF](https://github.com/espressif/esp-idf) sources at tags v5.1.4 and v5.5.5. Date: 2026-11-03.

Methods: `esptool image-info` (esptool v5.5.0), a strings pass, extraction of the gzip web UI at file
offset `0x6970`, and Capstone 5.0.9 disassembly (`CS_ARCH_RISCV`, `CS_MODE_RISCV32 | CS_MODE_RISCVC`) with
`lui`/`addi` and branch-target resolution. No device was read or written. Addresses are virtual addresses in
the stock image.

### Stock image

| Field | Value | Label |
|---|---|---|
| File SHA-256 | `05d3fe408dc59e1279ae1bc4fb3b97cb88714f8068fd3cb5eb5a426f3231588e`, 1152912 bytes | observed |
| Image type | Application image only. No bootloader and no partition table. | observed |
| Chip | ESP32-C3, chip ID 5. Minimum revision v0.3, maximum revision v1.99. | observed |
| Flash header | 4 MB, DIO, 80 MHz | observed |
| Project name | `panda_jetpack` | observed |
| App version (git) | `b33f507-dirty`, compiled Jul 29 2025 11:14:04 | observed |
| ESP-IDF | v5.1.4-dirty | observed |
| ELF SHA-256 | `87160f50e98a09bd6c554dc30b6f80763d7eb6b3d51d7c5d7f596083333f977a` | observed |
| Checksum and hash | Both valid. Secure version 0. | observed |
| Signature block | None. The image ends with padding, the SHA-256, and the checksum, and its size is not 4 KiB-aligned. Secure boot is therefore very likely off. | observed. Device state inferred. |
| Release image encryption | This file is plaintext. It does not establish the device's flash-encryption setting. | observed |
| App rollback | Off in the app build. `set_new_state_otadata` returns `ESP_OTA_IMG_UNDEFINED` (`0x42023b0c`), and no rollback function is linked. | observed |

### Pins and peripherals

| Function | GPIO | Details | Label |
|---|---|---|---|
| LED string 0 | GPIO4 | RMT TX, 12 pixels (36-byte buffer) | observed |
| LED string 1 | GPIO5 | RMT TX, 4 pixels (12-byte buffer) | observed |
| Button | GPIO9 | Input with pull-up, polled every 10 ms by the `button_tick` esp_timer | observed |
| Fan signal | GPIO0 | Input with pull-up, any-edge interrupt | observed |

- `rgb_init` (`0x4200c3a2`) creates both RMT channels with 10 MHz resolution, 48 memory symbols, and queue
  depth 4. `rgb_task` can recreate channel 0 with 96 memory symbols and queue depth 2.
- All 13 calls of the dual-channel transmit function `0x420098ac` pass lengths 36 and 12.
- The pixel buffer holds green, then red, then blue. The byte encoder does not reorder bytes, so the wire
  order is GRB (inferred). The LED part number is unknown.
- GPIO9 is an ESP32-C3 strapping pin. GPIO0 is not a strapping pin.
- The GPIO0 interrupt (`0x40381e9c`) runs only in light mode 8 (Fan_Speed). It times the high interval and
  scales it with 5000.0 and 100.0. The firmware has no MQTT fan key. The fan speed is therefore a local
  measurement (observed). The live probe below shows that GPIO0 carries the fan PWM line.
- The PCBA sits between the toolhead fan port and the part-cooling fan (wiki installation steps). Its power
  source and current limit are unknown.
- No ADC read, LEDC, PCNT, MCPWM, audio codec, or I2S code is linked (observed).

### Board photos

Sources: the owner photos [`panda_jetpack_1.jpeg`](../../docs/images/panda_jetpack_1.jpeg) (front of the main
board and the LED ring) and [`panda_jetpack_2.jpeg`](../../docs/images/panda_jetpack_2.jpeg) (back of the main
board and the LED ring), dated 2026-11-04. Earlier sources: an owner photo of the assembled unit
(2026-11-03) and the wiki photos `install_16.jpg`, `install_19.webp`, and `install_20.webp`. Module and IC
part markings are not readable in any of them.

- The main PCB holds a metal-can Espressif module with a PCB antenna, a `FAN` connector, and the toolhead
  cable (observed).
- The main board silkscreen reads `BIGTREETECH Panda Jetpack V2.0` on its back (observed).
- Two tactile switches sit next to the module. The lower one is labeled `BOOT` (observed). It is probably
  GPIO9, and the unlabeled one is probably RESET on EN (inferred). The stock firmware reads only GPIO9 as a
  button.
- A round board labeled `Jetpack LED V2.0` carries 12 LEDs in a circle for the animations (observed, owner
  statement). Two wires from the main-board connector `5V RGB` and two wires from a second 2-pin connector
  reach its pads. The pads `VCC` and `GND` are readable. The stock image has exactly one 12-pixel string, on
  GPIO4, so this ring is that string. The live LED test below confirms it.
- The back of the main board carries 4 LEDs, numbered 1 to 4. They light the logo through the light cover
  (observed, owner statement). The stock image has exactly one 4-pixel string, on GPIO5, so these LEDs are
  that string. The live LED test below confirms it.
- The left edge of the board back has pads labeled `RX` and `TX`, and an outline labeled `Clear` (observed).
  Whether `RX` and `TX` reach GPIO20 and GPIO21, and whether `Clear` is a fitted switch, are unknown.
- The front has three fan connectors with the silkscreen orders `PWM S VCC GND`, `PWM S GND VCC`, and
  `VCC GND S PWM`, a `3.3V` indicator, and an inductor marked `150` (observed). The fan cable therefore
  carries both a PWM line and a sense line (`S`). Which of them reaches GPIO0 is unknown.
- No USB connector is fitted (observed).
- On ESP32-C3, ROM download mode starts when GPIO9 is low at reset. It accepts UART0 (GPIO20 RX, GPIO21 TX)
  and USB Serial/JTAG (GPIO18, GPIO19). The stock image has no download-mode lockout string. That does not
  prove the eFuse state.

### Stock firmware behavior

- Tasks and services: `bambu_mqtt`, `bambu_udp`, `rgb_task`, `main_task`, `dns_server`, mDNS, and an HTTP
  server with one WebSocket at `/ws`. The captive portal answers `/generate_204`.
- Bambu MQTT topics: `device/%s/report` and `device/%s/request`, with a `pushall` request.
- `bambu_udp` handles SSDP `NOTIFY` and `M-SEARCH`. The image has no printer-model string table.
- Parsed report fields: `gcode_state`, `stg_cur`, `print_error`, `mc_percent`, `mc_remaining_time`,
  `layer_num`, `nozzle_temper`, `bed_temper`, `bed_target_temper`, `ams_status`, and `lights_report` with
  `chamber_light`.
- The image has no Home Assistant or BTT MQTT client.
- NVS namespace `app_nvs`. Keys found: `wifi_info`, `bambu_mqtt_info`, `ui_info`, `rgb_data`, `rgb_sundry`,
  `rgb_h2d`, and `rgb_rgba`. Record sizes and field offsets are unknown.
- Defaults: AP `Panda_Jetpack_<MAC>` with password `987654321` at `192.168.254.1`, and hostname
  `PandaJetpack`. The default host for this product is probably `pandajetpack.local` (inferred).
- WebSocket messages have the form `{"<root>":{key:value}}`. The roots are `wifi`, `sta`, `ap`, `printer`,
  `settings`, `block`, and `response`.
- The WebSocket sends the stored Wi-Fi password (`wifi.password`) and the printer `access_code` to the
  browser.
- Light effects with UI index 0-9: `Static`, `Breathing`, `Strobing`, `Wave`, `Marquee`, `Color_Cycle`,
  `Rainbow`, `Warning_Hot`, `Fan_Speed`, `H2D`. The safe and danger effects are `Static` or `Strobing`.
- The UI limits a `.bin` upload to `0x480000` bytes. That limit is larger than the flash. The UI also holds
  commented-out `.gif` and `.img` upload paths. The limit therefore gives no partition information.

### Stock updater

The handler `0x4200e706` serves `POST /ota`. The decoded behavior:

1. It reads the `OTA-Type` header. Only the exact value `ota_fw` writes firmware. Any other value or a
   missing header writes nothing and still returns HTTP 200.
2. It selects the slot with `esp_ota_get_next_update_partition(NULL)`. It refuses a `Content-Length` larger
   than that slot before it writes anything.
3. It calls `esp_ota_begin`, `esp_ota_write` in 4 KiB pieces, `esp_ota_end`, and
   `esp_ota_set_boot_partition`.
4. It does not compare the project name, version, or app description, and it checks no signature.
5. The ESP-IDF calls check the magic byte `0xE9`, chip ID 5, the chip revision range, the segments, the
   checksum, and the appended SHA-256. `esp_ota_end` and `esp_ota_set_boot_partition` both verify the image,
   so a corrupt upload cannot become the boot slot.
6. It always answers `200 OK` with an empty body, also after a failed write. A second upload while one is
   in progress gets no answer.
7. It does not call `esp_restart`.

Inferred from the UI: the upload result arrives on the WebSocket as
`{"response":{"type":"ota_fw","ok":1}}` or `ok:0`. The UI then reports that the device restarts. The task
that restarts the device was not located. The UI restart command is `{"settings":{"reset":1}}`.

The stock image does not use partition labels. It needs at least one OTA app slot, otadata, and NVS. The slot
count and sizes are unknown.

### Boot compatibility and recovery limits

Source: ESP-IDF v5.1.4 and v5.5.5 documentation and source.

- The stock bootloader is not in the release file. Its ESP-IDF version is probably v5.1.4, the version of
  the app (inferred).
- The [bootloader guide](https://github.com/espressif/esp-idf/blob/v5.5.5/docs/en/api-guides/bootloader.rst#L17-L30)
  states that a bootloader boots apps built with a newer ESP-IDF. The image header has the same layout in both
  versions. The v5.1.4 bootloader ignores the new `esp_app_desc` fields. The ESP32-C3 MMU page size is fixed.
- The v5.1.4 bootloader rejects an image whose minimum chip revision is above the device revision. The stock
  app requires v0.3 and runs, so the device is at least v0.3 (inferred). The actual revision is unknown.
- A replacement image must keep rollback off, anti-rollback off, secure version 0, secure boot off, and flash
  encryption off unless the device shows otherwise.
- The bootloader selects the valid otadata entry with the highest sequence number. If that image fails
  verification, the bootloader boots the other slot on that boot. The fallback repeats on each boot.
- If an image passes verification but crashes in a loop, the v5.1.4 bootloader never changes the slot. Only
  the running app can change the boot slot with `esp_ota_set_boot_partition`, and only before the crash.
- With no USB access, an app that crashes before its boot guard runs cannot be recovered. An app that boots
  but cannot take an OTA update also cannot be recovered.
- After the first install, stock v1.0.0 stays in the other slot. The first self-update overwrites it. After
  that, the only return to stock is an OTA upload of `panda_jetpack_v1.0.0.bin`.

### First install and device readout

Device: the owner's unit `panda-jetpack-blue.iot`, stock `V1.0.0` (WebSocket `settings.fw_version`), on the home
Wi-Fi. Date: 2026-11-04. Image: `panda_jetpack_open` 0.1.0, 905552 bytes, SHA-256
`82e2fd425aa010b80d1fb6d150b68ca1d161c63ea38fc72be44a949c7827ab24`.

Install, observed:

1. Stock answers `GET /api/info` with `302` and the body `Redirect to the captive portal`.
2. The stock `/ws` handshake returns 101 with a valid accept key. Stock first sends one 2862-byte text frame with
   the roots `wifi`, `sta`, `ap`, `printer`, `settings`, and `block`.
3. `./tools/install-from-stock.sh jetpack_v2 panda-jetpack-blue.iot` uploaded the image. Stock reported
   `{"response":{"type":"ota_fw","ok":1}}`, and the script sent `{"settings":{"reset":1}}`.
4. The maintenance firmware started under the stock bootloader and opened its setup hotspot. Its page reported
   running slot `app1` and inactive slot `app0` with `panda_jetpack` `b33f507-dirty` (owner report).

Stock therefore ran from `app0`, and the stock updater wrote `app1`. Whether stock restarts by itself after an
upload is still unknown, because the script sends the restart.

Defect found in 0.1.0: the maintenance page script did not parse, so none of its buttons worked. The shared
upload handler ends without a semicolon, and the Wi-Fi script followed it directly. Version 0.1.1 fixes the join.

Return to stock and second install, observed on 2026-11-04:

1. `POST /api/command` with `{"cmd":"boot_inactive"}` on 0.1.0 restarted the device into stock in `app0`. Stock
   rejoined the home Wi-Fi with its own `app_nvs` settings (owner report, then the stock page title on
   `panda-jetpack-blue.iot`).
2. `./tools/install-from-stock.sh jetpack_v2 panda-jetpack-blue.iot` installed 0.1.1 into `app1`. Stock
   reported `ok:1`.
3. The owner saved Wi-Fi on the 0.1.1 page. The script then confirmed `panda_jetpack_open` 0.1.1 on `app1` at
   `panda-jetpack-blue.iot`. `/api/info` reported `inactive` as `panda_jetpack` `b33f507-dirty` with
   `is_stock` true.
4. `/api/settings` reported SSID `IOT` and `setup_done` true without the password value. `region=nvs` answered
   HTTP 400.

Update cycle, observed on 2026-11-04 with 0.1.2 (905552 bytes, SHA-256
`04e021ac0c5f5efe839d4960f4b4a9d2753c5eb695243102ec33c7c724f08237`), built against the measured table:

1. `./tools/ota.sh jetpack_v2 panda-jetpack-blue.iot` updated 0.1.1 in `app1` to 0.1.2 in `app0`. This
   overwrote stock. The Wi-Fi settings stayed. otadata entry 0 then held sequence 5.
2. `./tools/restore-stock.sh jetpack_v2 panda-jetpack-blue.iot` wrote the hash-checked stock image to `app1`.
   Stock started and rejoined the home Wi-Fi.
3. `./tools/install-from-stock.sh jetpack_v2 panda-jetpack-blue.iot` wrote 0.1.2 to `app0`. The firmware rejoined
   the home Wi-Fi with the `psfw` settings saved before, so no hotspot step was needed.

End state: 0.1.2 runs from `app0`, and stock v1.0.0 is the valid inactive image in `app1`.

### Hardware probe

These ring and logo readings are earlier results from firmware 0.1.3 and 0.1.4. They are not 0.2.0 tests.
Those versions had `GET /api/hardware` and the `led_test` command, which 0.2.0 removes.

Device: the owner's unit, installed in the printer, on 24 V from the toolhead fan port. Date: 2026-11-04.
Firmware: 0.1.3 and 0.1.4 with `GET /api/hardware` and the `led_test` command. Method: probe readings over
the network and the owner's view from the front, outside the printer.

| Item | Result | Label |
|---|---|---|
| Power | 24 V supply. The part-cooling fan draws 0.22 A. | owner report |
| GPIO0, fan off | Constant low against the internal pull-up | observed |
| GPIO0, fan at 50% | 200.0 Hz, 40% high, in three readings of 0.5 s at 4.6 MHz sampling | observed |
| GPIO0, fan at 100% | Constant high | observed |
| GPIO0 signal | The fan PWM line, not inverted, 200 Hz. It reads as 3.3 V logic. The printer maps 50% to 40% duty. The `S` sense line does not reach GPIO0. | inferred from the readings |
| Stock fan formula | The stock interrupt divides the high time by 5000 µs, which is one period at 200 Hz. It therefore reports the PWM duty as the fan percent. | inferred |
| Ring on GPIO4 | 12 pixels in one chain. Pixel 0 is at the top. The chain runs anti-clockwise in the front view. The 4 spare steps stayed dark. | observed with the 1 s walk |
| Wire order | GRB on both strings: the commanded red, green, and blue showed in that order. | observed |
| Logo on GPIO5 | 4 pixels in one chain, lit after the ring. Pixel 0 is on the left in the front view. The 4 spare steps stayed dark. | observed with the 1 s walk |
| Button on GPIO9 | Not tested: the button cannot be reached while the Jetpack is installed. Not pressed in all readings. | unknown |

A 300 ms walk step was too short to count the small ring pixels. That test used 1 s per step.

### 0.2.0 on the device

Device: the owner's unit, installed in the printer. Date: 2026-11-04. Image: `panda_jetpack_open` 0.2.0, 1267824
bytes, SHA-256 `69542e041e2b2ffbe20974ded371330e7d6ea4f9acc7feeabcde8ab033ae8ef9`, installed with
`./tools/ota.sh jetpack_v2 panda-jetpack-blue.iot` from 0.1.4. It runs from `app1`, and 0.1.4 stays in `app0`.

| Check | Result | Label |
|---|---|---|
| Start | Not in safe mode. It kept the 0.1.x Wi-Fi settings and rejoined the home Wi-Fi. | observed |
| `/api/info` | `features`: audio false, logo true, ring true, diagnostics true. 12 ring effects without `cylon`. 5 logo effects. `logo_count` 4. | observed |
| Audio | `GET /api/audio` answered 404. The settings have no `music` or `idle_music`. | observed |
| Diagnostics | `GET /api/diagnostics` answered 200. | observed |
| Ring direction | A red `chase` at speed 20 runs clockwise from the top in the front view. | owner report |
| Logo | `rainbow` on the 4 logo pixels changes color. | owner report |
| Fan follow | With `speed_fan` on, the chase speeds up at fan 100% and slows down at fan off. | owner report |

After the check, the settings went back to source `bambu`, printer mode, a static white My color profile, and a
static white logo. Home Assistant, a printer connection, and the button were not checked on 0.2.0.

`GET /api/diagnostics` with 0.1.x, observed:

| Field | Value |
|---|---|
| Chip | ESP32-C3, revision 101 (v1.1), one core |
| Flash | 4194304 bytes |
| Security | Secure boot, flash encryption, `DIS_DOWNLOAD_MODE`, `ENABLE_SECURITY_DOWNLOAD`, and `DIS_USB_SERIAL_JTAG` all off |
| Boot slots | Running `app1`, boot `app1`, next update `app0` |
| Bootloader | ESP-IDF v5.1.4-dirty, compiled Jul 29 2025 11:14:27, 23 s after the stock app. Checksum and hash valid. Minimum chip revision v0.3. No rollback or anti-rollback strings (rollback off, inferred). |
| otadata | Entry 0: sequence 1, state 2 (VALID). Entry 1: sequence 2, state `0xFFFFFFFF` (UNDEFINED). Both valid. |
| NVS | 630 entries: 114 used, 516 free, 390 available, 2 namespaces |

Partition table in use:

| Name | Type | Offset | Size |
|---|---|---|---|
| `nvs` | data, nvs | `0x9000` | `0x5000` |
| `otadata` | data, ota | `0xe000` | `0x2000` |
| `app0` | app, ota_0 | `0x10000` | `0x1e0000` (1920 KiB) |
| `app1` | app, ota_1 | `0x1f0000` | `0x1e0000` (1920 KiB) |
| `spiffs` | data, spiffs | `0x3d0000` | `0x2f000` |
| `coredump` | data, coredump | `0x3ff000` | `0x1000` |

- The otadata state `UNDEFINED` for the new image confirms that the stock updater runs without app rollback.
- The eFuse flags leave ROM download mode and USB Serial/JTAG enabled. A wired UART recovery is therefore
  possible if the `RX` and `TX` pads reach UART0 (inferred).
- This table has the same offsets and sizes as the Panda Breath table in `docs/hardware.md`. This is a match on
  one unit, not evidence for another device.
- `partitions.csv` now holds this table, so builds check the image against the measured slot size.

## Current gaps

These items remain unknown:

- Home Assistant with a broker, a printer connection, and the button on 0.2.0.
- The module marking and the LED part numbers.
- The switch functions and whether the `RX` and `TX` pads reach UART0. The button cannot be reached while the
  Jetpack is installed.
- The current limit of the PCBA. The board takes 24 V from the toolhead fan port, and the fan draws 0.22 A (owner
  report, 2026-11-04).
- The GPIO0 signal voltage at the connector, and the cause of the 50% to 40% duty mapping.
- The `app_nvs` record layouts.
- Whether stock restarts by itself after an OTA upload.
- The crash-loop fallback on the device.
- The ring and logo power draw against the combined current limit.

## Related documents

- [`../status/README.md`](../status/README.md): supported V1 onboarding and build.
- [`../../docs/hardware.md`](../../docs/hardware.md): V1 evidence method and limits. It is not Panda
  Jetpack v2 evidence.
- [`../../README.md`](../../README.md): multi-product entry point and product metadata model.
