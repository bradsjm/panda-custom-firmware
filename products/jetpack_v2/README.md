# Panda Jetpack v2: maintenance firmware

Status: buildable maintenance target, not yet installed on a device. The firmware gives Wi-Fi setup, app
OTA, a return to stock, and read-only device diagnostics. It has no light, fan, button, printer, or Home
Assistant function. It does not share the status light API.

`jetpack_v2` is the product slug for Panda Jetpack v2. The project is `panda_jetpack_open`. The version is
`PROJECT_VER` in `CMakeLists.txt`.

## Maintenance firmware

Build it with `./tools/build.sh jetpack_v2`. The image goes to `dist/jetpack_v2/panda_jetpack_open.bin`.
Install and return-to-stock steps are in [`install/INSTALL.md`](install/INSTALL.md).

| Item | Value |
|---|---|
| Entry point | `main/app_main.c` calls `pd_start_maintenance()`. |
| Started modules | Settings, network, and the maintenance web server. The boot guard runs as in `status`. |
| Pins | None driven. The descriptor records GPIO4, 12 pixels, and GPIO9 from the stock image only. |
| Hostname | `pandajetpack`, so `pandajetpack.local`. |
| Setup hotspot | `PandaJetpack-XXXX`, password `987654321`, address `192.168.254.1`. |
| Settings | NVS namespace `psfw`, key `cfg`, as in `status`. Only the `device` and `wifi` groups take effect. Stock `app_nvs` stays unchanged. |
| Partition table | `partitions.csv` is synthetic and serves build size checks only. Installs never write it. |
| Image limit | `app0` is `0x119000` (1150976) bytes, the largest 4 KiB multiple not above the stock image size. |

HTTP routes:

| Route | Behavior |
|---|---|
| `GET /` | Maintenance page, title `Panda Jetpack maintenance`. It has Wi-Fi setup, firmware upload, restart, boot of the other slot, and diagnostics links. |
| `GET /api/info` | Product, project, version, build, running slot, inactive slot, and safe mode, as in `status`. |
| `POST /ota` | Header `OTA-Type: ota_fw` and a raw app image. Accepts project `panda_jetpack_open` or stock `panda_jetpack`. On success it answers `{"ok":true,"restart_ms":1500}` and restarts. |
| `POST /api/command` | `restart`, `boot_inactive`, `wifi_scan`, or `wifi_retry`. Other names answer HTTP 400. |
| `GET`/`POST /api/settings`, `GET /api/wifi/scan` | The `status` settings JSON and scan results from `docs/API.md`. |
| `GET /api/diagnostics` | Chip and revision, flash size, security flags, the partition table in use, boot slots, both otadata entries, and NVS statistics. No credential or key data. |
| `GET /api/diagnostics/flash?region=` | Raw bytes of `bootloader`, `partition_table`, or `otadata`. Any other region answers HTTP 400. NVS and app slots are never served. |

Safe mode starts the network and the `status` safe-mode server. It accepts only `restart` and `boot_inactive`.

## Evidence rules

- Record one claim with its source, date, and method, marked observed, inferred, or unknown.
- Do not copy V1, P2, Panda Breath, or PWR values, or add guessed values or a speculative template. A
  match with another device is not evidence.
- Do not claim that `jetpack_v2` shares the status light API, settings, or hardware behavior.

## Access constraint

The Panda Jetpack v2 has no USB access (owner statement, 2026-11-03). Install, update, recovery, and return
to stock use only the network OTA path. There is no USB backup, USB restore, or USB recovery. The first
install goes through the stock updater described below.

The board has two tactile switches and may have UART pads (see "Board photos"). If the pads exist and ROM
download mode is not disabled, a wired UART connection is a last-resort recovery path. This path is not
verified. Do not plan a normal install or update on it.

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
  measurement (observed). Whether GPIO0 carries the fan tach or the fan PWM line is unknown.
- The PCBA sits between the toolhead fan port and the part-cooling fan (wiki installation steps). Its power
  source and current limit are unknown.
- No ADC read, LEDC, PCNT, MCPWM, audio codec, or I2S code is linked (observed).

### Board photos

Sources: an owner photo of the assembled unit (2026-11-03) and the wiki photos `install_16.jpg`,
`install_19.webp`, and `install_20.webp`. All images are 500 to 643 pixels wide. Part markings are not
readable at that resolution.

- The main PCB holds a metal-can Espressif module with a PCB antenna, a `FAN` connector, and the toolhead
  cable (observed).
- Two tactile switches sit next to the module (observed). They are probably BOOT on GPIO9 and RESET on EN
  (inferred). The stock firmware reads only GPIO9 as a button.
- A round LED board with about 12 LED positions sits behind the fan. It probably carries the 12-pixel string
  on GPIO4 (inferred).
- A separate light-cover strip has a cable at each end. It probably carries the 4-pixel string on GPIO5
  (inferred).
- UART pads, a USB data connection, and the module part number are not identified.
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

## Current gaps

These items remain unknown. The diagnostics routes are meant to close the first three items after the first
install:

- The partition table, the slot sizes, the otadata state, and the bootloader version and settings.
- The chip revision, the module marking, and the eFuse state.
- The switch functions, the location of UART pads, and whether ROM download mode works.
- The LED part number, the power source, and the current limit of the PCBA.
- The GPIO0 signal type and voltage.
- The `app_nvs` record layouts and the free NVS space.
- The task that restarts the device after a stock OTA upload.
- A tested install, self-update, return to stock, and crash-loop fallback.

Light, fan, and printer functions need the open evidence above and a separate scope approval.

## Related documents

- [`../status/README.md`](../status/README.md): supported V1 onboarding and build.
- [`../../docs/hardware.md`](../../docs/hardware.md): V1 evidence method and limits. It is not Panda
  Jetpack v2 evidence.
- [`../../README.md`](../../README.md): multi-product entry point and product metadata model.
