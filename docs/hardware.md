# Panda Status V1 hardware and stock firmware

**Scope.** This file records V1 evidence for the supported `status` product only. It is not evidence for
`jetpack_v2`, Panda Breath, PWR, or any other device. The P2 and Panda Breath sections compare external
projects and their values do not apply here. Recorded checks are historical observations, not current-version
validation.

This file records what is known about the BIGTREETECH Panda Status V1 light bar and its stock firmware.
The `status` light firmware relies on these facts.

The V1 findings come from static analysis of the stock V2.0.0 image `panda_status_v1.0.3.bin` from
[bigtreetech/Panda_Status](https://github.com/bigtreetech/Panda_Status) (folder `Firmware/v2.0.0/`), read-only
HTTP checks, and the owner's full flash backup. External P2 findings are in a separate section.
The official manual is at https://github.com/bigtreetech/docs/raw/refs/heads/master/docs/Panda_Status.md.

Include only directly supported findings. Keep unresolved items separate from confirmed facts.
Do not apply P2 hardware values or partition offsets to V1 without V1 evidence.

## Image summary

Source: `esptool image-info` (esptool v5.5.0).

| Field | V2.0.0 value |
|---|---|
| Chip | ESP32-C3 (RISC-V). Minimum revision v0.3, maximum revision v1.99. The manual names the ESP32-C3-MINI module. |
| Flash | 4 MB, DIO, 80 MHz |
| Image type | Application image only. The file has no bootloader and no partition table. Do not flash it at offset `0x0`. Use the web OTA page or an app slot offset from the device partition table below. |
| Project name | `panda_status` |
| Internal version string | `V2.0.0` |
| App version (git) | `c2286761-dirty` |
| Compile time | May 28 2026 18:25:43 |
| ESP-IDF | v5.3.1-dirty. ESP-ADF source paths are present, including the Windows-style path `E:/esp-idf/esp-adf`. |
| File SHA-256 | `e77549a31714cfa14e3632713e10232c93604eb4a84d0ce37434c7fab08e6c9a` |
| ELF SHA-256 | `237dfcf58991bca56b41a069115e5534a38f00c04481f23be21237f04b4d45c8` |
| Checksum and hash | Both valid |
| Secure version | 0 |
| Release image signature | No secure-boot signature in this file |
| Release image encryption | This file is plaintext. It does not establish the device's eFuse or flash-encryption settings. |

### Segments

| Segment | Length | Load address | Type |
|---|---|---|---|
| 0 | `0x3dd1c` | `0x3c0f0020` | DROM |
| 1 | `0x022d4` | `0x3fc8f400` | DRAM |
| 2 | `0xe03e8` | `0x42000020` | IROM |
| 3 | `0x00fdc` | `0x3fc916d4` | DRAM |
| 4 | `0x0f220` | `0x40380000` | IRAM |

### Release comparison

All four releases use the same chip, flash settings, and ESP-IDF v5.3.1-dirty.

| Release | Size (bytes) | App version | Compile time |
|---|---|---|---|
| V1.0.0 | 1446384 | `36fcdf1-dirty` | Jun 28 2025 |
| V1.0.1 | 1447808 | `6dee466-dirty` | Sep 20 2025 |
| V1.0.2 | 1452224 | `844d025-dirty` | Nov 27 2025 |
| V2.0.0 | 1246784 | `c2286761-dirty` | May 28 2026 |

V2.0.0 is 205440 bytes smaller than V1.0.2. Its web UI is gzip-compressed, while V1.0.2 stored HTML without compression.

## Hardware map

Source: IROM disassembly. The pin assignments below were decoded using ESP-ADF configuration layouts. They were not measured on the board.

| Function | GPIO | Details |
|---|---|---|
| WS2812 LED data | GPIO5 | One RMT TX channel, 10 MHz resolution, 64 memory symbols, queue depth 4 |
| Button | GPIO9 | BOOT strapping pin. A `button_tick` esp_timer polls it every 10 ms. |
| I2C SDA (ES8311 codec) | GPIO2 | I2C port 0, master, 100 kHz, internal pull-ups |
| I2C SCL (ES8311 codec) | GPIO3 | Same bus as SDA |
| I2S MCLK | GPIO0 | ESP-ADF board `MY_BOARD_V1_0` |
| I2S BCLK | GPIO1 | |
| I2S WS | GPIO4 | |
| I2S DOUT | GPIO7 | |
| I2S DIN | GPIO10 | Input pin in the decoded I2S configuration |

GPIO2 and GPIO9 are ESP32-C3 strapping pins. GPIO9 low at reset can select ROM download mode.

The audio path was confirmed with the replacement firmware's bring-up build on 2026-11-03. One I2C device answers
on GPIO2/3, at 0x18. Registers `0xFD`/`0xFE`/`0xFF` read `0x83`/`0x11`/`0x01`: an ES8311, version 1. I2S capture
with MCLK on GPIO0, BCLK on GPIO1, WS on GPIO4, and DIN on GPIO10 delivers 16 kHz audio that follows room sound.
Both I2S slots carry the same microphone signal. GPIO7 (DOUT) was not driven or tested.
With no music playing, the room noise floor was about -66 dBFS at 24 dB microphone gain and rose about 6 dB per 6 dB gain step.

The V1 bar has 25 LEDs. The owner counted them on 2026-10-11. The channel order is GRB, confirmed with the replacement firmware color test on 2026-11-01.

## Firmware components

- FreeRTOS tasks: `wifi`, `bambu_mqtt`, `bambu_udp`, `btt_mqtt`, `web`, `dns_server`, `rgb_stream`.
- NVS namespace `app_nvs`. The keys are listed in the next section.
- The image contains ES8311 codec, I2S stream, and FFT identifiers. The manual documents a built-in microphone and sound-reactive music mode.
- Light effects: `static`, `breathing`, `strobing`, `wave`, `marquee`, `color_cycle`, `rainbow`.
- Device modes: `music` and `h2d style`.

### NVS records

Source: disassembly of the V2.0.0 save routine at `0x4200c1b0` to `0x4200c490`. Each size is the length argument passed with the key.

| Key | Size (bytes) |
|---|---|
| `sign` | 4. The value is the magic number `0x20250411`. |
| `wifi_info` | 228 (`0xE4`) |
| `bambu_mqtt_info` | 57 (`0x39`) |
| `ui_info` | 4 |
| `sys_rgb_mode` | 244 (`0xF4`) |
| `rgb_sundry` | 3 |
| `ha_mqtt_info` | 146 (`0x92`) |

The field offsets inside the V1 records were not decoded.

## Network behavior

### Access point and captive portal

| Item | Value |
|---|---|
| SSID | `Panda_Status_V1_` followed by the MAC address |
| Password | `987654321` (also published in the manual) |
| AP IP address | `192.168.254.1` |
| Default hostname | `PandaStatusV1` |
| mDNS service | `_http._tcp` |
| Captive portal | DNS server, plus `302` redirects. `/generate_204` is handled. |

### Bambu printer discovery

- The `bambu_udp` task receives SSDP `NOTIFY` messages.
- The task parses `Location:`, `USN:`, `DevModel.bambu.com:`, and `DevName.bambu.com:`.
- The model strings in the firmware are `C11`, `P1P`, `C12`, `P1S`, `3DPrinter-X1-Carbon`, `X1C`, `BL-P001`, `A1 mini`, `N2S`, `BL-P002`, `C13`, `X1E`, `P2S`, `X2D`.

### Bambu printer MQTT

| Item | Value |
|---|---|
| Transport | MQTT over TLS |
| Port | 8883 |
| Username | `bblp` |
| Password | Printer access code |
| Client ID | `Panda_STATUS_` followed by the MAC address |
| Subscribe topic | `device/<SN>/report` |
| Request topic | `device/<SN>/request` |
| Startup request | `{"pushing": {"sequence_id": "0", "command": "pushall"}}` |
| Keepalive | 30 s |

Report fields that the firmware reads: `gcode_state` (`PREPARE`, `RUNNING`, `PAUSE`, `FINISH`), `mc_percent`, `mc_remaining_time`, `layer_num`, `stg_cur`, `print_error`, `hms`, `ams_status`, `nozzle_temper`, `bed_temper`, `big_fan2_speed`.

### Home Assistant MQTT

| Item | Value |
|---|---|
| Transport | Plain MQTT over TCP |
| Settings from the web UI | Broker IP address, port, user, password |
| Topics | `<prefix>/<id>/state`, `<prefix>/<id>/command`, `<prefix>/<id>/availability` |
| Last will | `offline`, QoS 1, retained |
| Discovery prefix | `homeassistant/` |
| Device identity | `manufacturer: BTT`, `model: Panda Status V1`, `sw_version` from the firmware |

Discovery entities:

- `switch`: Light On/Off, LED Reverse.
- `select`: RGB Mode (`music`, `h2d style`).
- `number`: Simple Brightness.
- `select`, `number`, `light` for each print state: H2D Effect, H2D Brightness, H2D Speed, H2D Color. The print states are preparing, printing, and finish.
- `sensor`: Printer Bind, Printer SN, Printer Name, Printer IP.

### Web UI

- The firmware embeds `index.html` as gzip: 62952 bytes compressed, 313255 bytes uncompressed. The gzip timestamp is 2026-05-11 06:37:14 UTC.
- The page title is `Panda Status V1`. The UI has English and Chinese text. It includes the iro.js color picker and loads no external resources.
- The UI sends JSON over a WebSocket at `ws://<host>/ws`.
- Each message has one root key. The UI sends these messages. Each line in the Message sets column is one message.

| Root key | Message sets |
|---|---|
| `wifi` | `scan`<br>`ssid`, `password` |
| `sta` | `hostname` |
| `ap` | `on`<br>`ssid`, `password`, `ip` |
| `printer` | `scan`<br>`name`, `sn`, `access_code`, `ip`<br>`disconnect` |
| `ha` | `ip`, `port`, `user`, `password`<br>`disconnect` |
| `rgb_mode` | Effect, brightness, speed, and color data<br>`reset` |
| `rgb_switch` | `total_switch`, `reverse_light`, `current_light_mode` |
| `settings` | `language`, `reset`, `factory_reset` |

### OTA update

Source: extracted UI and disassembly of the V1 handler at `0x4200d8c2` and writer at `0x4200d7b8`.

- The UI sends a raw application image to `POST /ota` with `Content-Type: application/octet-stream`.
- The handler writes firmware only when the header is `OTA-Type: ota_fw`.
- Other header values do not reach the firmware writer. An ignored request can still receive HTTP 200.
- The writer selects a partition with `esp_ota_get_next_update_partition(NULL)`.
- The writer checks that HTTP Content-Length does not exceed the selected partition's size before writing.
- The writer calls `esp_ota_begin`, `esp_ota_write`, `esp_ota_end`, and `esp_ota_set_boot_partition`.
- No vendor project-name, version, or custom-signature comparison was observed on the traced handler and writer path.
- The UI's `0x480000`-byte limit is not an OTA slot measurement. The application image contains no partition table.
- A successful HTTP response does not prove installation. The running firmware must be identified after reboot.

### Live HTTP observations

- `GET http://10.10.20.162/` returned HTTP 200 with `Content-Type: text/html` and `Content-Encoding: gzip`.
- Its decoded body matched the embedded V2.0.0 UI byte for byte: 313255 bytes.
- `GET /generate_204` returned HTTP 302 with `Location: /`.
- These checks establish the served UI, not the complete flash contents or the bootloader configuration.

## Security observations

- No web-login flow was found in the extracted UI. No authentication check was observed on the traced OTA path.
- The Bambu MQTT client configuration supplies no CA certificate or certificate-bundle callback. Certificate-verification behavior was not tested.
- The Home Assistant MQTT configuration selects plain TCP and supports a broker user name and password.
- The default AP password `987654321` is public in the manual. The UI exposes an AP on/off control.
- The app and ESP-IDF version strings contain `-dirty`. Error-level log strings and assertion messages remain in the image.
- The release file does not establish device secure-boot, flash-encryption, USB readout, or rollback settings.

## Differences from the official manual

| Item | Manual | V2.0.0 firmware |
|---|---|---|
| AP IP address | `192.168.4.1` in the setup pages | `192.168.254.1`. The manual changelog for V1.0.1 records this change. |
| Default hostname | `PandaStatus` | `PandaStatusV1` |
| Firmware history | Stops at V1.0.1 | V1.0.2 and V2.0.0 exist in this repository |

## PandaStatusOS comparison: P2 only

Reviewed [PandaStatusOS](https://github.com/jeremykenedy/PandaStatusOS) at revision `42809e68c594992ffd0bc9a5c9961aa0118aac15`.
It targets Panda Status P2. Its documented stock app is `panda_status_p2`, not this repository's `panda_status`.

The values below are recorded in its [hardware-facts document](https://github.com/jeremykenedy/PandaStatusOS/blob/42809e68c594992ffd0bc9a5c9961aa0118aac15/docs/HARDWARE-FACTS.md).
Its [LED driver](https://github.com/jeremykenedy/PandaStatusOS/blob/42809e68c594992ffd0bc9a5c9961aa0118aac15/firmware/main/ps_led.c)
and [Kconfig](https://github.com/jeremykenedy/PandaStatusOS/blob/42809e68c594992ffd0bc9a5c9961aa0118aac15/firmware/main/Kconfig.projbuild)
use defaults of 25 LEDs on GPIO5 and transmit GRB bytes.

| P2 value | Evidence in PandaStatusOS |
|---|---|
| ESP32-C3, 4 MB flash | Documented stock dump and build configuration |
| GPIO5 LED data | Documented RMT configuration and driver default |
| 25 pixels | Documented 75-byte transmissions and loops over pixels 0 through 24 |
| GRB channel order | Driver writes green, red, then blue for each pixel |
| 10 MHz RMT resolution | Documented stock configuration and LED driver |
| Two OTA slots of `0x1F0000` bytes each | Committed partition table marked as extracted from the P2 dump |

The P2 [partition table](https://github.com/jeremykenedy/PandaStatusOS/blob/42809e68c594992ffd0bc9a5c9961aa0118aac15/firmware/partitions.csv) contains:

| Partition | Offset | Size |
|---|---|---|
| `nvs` | `0x9000` | `0x3000` |
| `otadata` | `0xC000` | `0x2000` |
| `app0` / `ota_0` | `0x10000` | `0x1F0000` |
| `app1` / `ota_1` | `0x200000` | `0x1F0000` |
| `coredump` | `0x3F0000` | `0x1000` |

The owner's V1 backup has the same partition table as this P2 table. The V1 owner counted 25 LEDs and confirmed GRB order, both matching P2.

- Its [OTA installer](https://github.com/jeremykenedy/PandaStatusOS/blob/42809e68c594992ffd0bc9a5c9961aa0118aac15/tools/fw/ota-install.sh) uses raw `POST /ota` with `OTA-Type: ota_fw`.
- The installer checks image size against the smallest application slot in a saved flash dump.
- Its [installation guide](https://github.com/jeremykenedy/PandaStatusOS/blob/42809e68c594992ffd0bc9a5c9961aa0118aac15/docs/FLASHING.md) requires a USB stock backup before installation.
- Its [network backup endpoint](https://github.com/jeremykenedy/PandaStatusOS/blob/42809e68c594992ffd0bc9a5c9961aa0118aac15/firmware/main/ps_backup.c) exists in the replacement firmware. It does not provide a stock-device backup before installation.
- Its upload verification depends on replacement-specific `X-Build` headers and an embedded page hash.
- It does not implement sound-reactive music mode.
- Documentation is inconsistent: some comments still call LED values provisional, and the flashing guide refers to an absent `images` partition.
- Pin-walk and multi-pin fan-out diagnostics remain in the source but default to disabled. GPIO5 is independently established for V1.

## Confirmed ESPHome support

Reviewed ESPHome documentation identified itself as version 2026.9.1.

- [ESP32-C3 and ESP-IDF](https://esphome.io/components/esp32/) are supported.
- [RMT LED strips](https://esphome.io/components/light/esp32_rmt_led_strip/) support WS2812 on ESP32-C3. Pixel count and channel order are configurable.
- [Light effects](https://esphome.io/components/light/) include pulse, strobe, rainbow, and addressable lambda effects.
- Home Assistant [sensors](https://esphome.io/components/sensor/homeassistant/) import numeric entity states through the native API.
- [Text sensors](https://esphome.io/components/text_sensor/homeassistant/) import text entity states through the native API.
- [Web OTA](https://esphome.io/components/ota/web_server/) uses app-only `firmware.bin` or `firmware.ota.bin`, not `firmware.factory.bin`.
- [Safe mode](https://esphome.io/components/safe_mode/) retains network and OTA components during recovery from repeated boot failures.
- No ESPHome replacement was compiled, uploaded, or tested on this device.

## Panda Breath comparison: separate product

Reviewed [DragonBreath](https://github.com/fbriceno97/DragonBreath) at revision `71fe267d6700db8e96de07c9c7ef657a641431e1`.
Also reviewed its shared library [dragon-core](https://github.com/justinh-rahb/dragon-core) at tag `v0.35.2` (commit `13fb3dba9f9f2ee8edf97e9d92dbafd3b9ee447b`).
Panda Breath is a BTT chamber heater on ESP32-C3 with 4 MB flash. Its stock project name is `panda_breath`.

Shared with Panda Status V1:

- Both use the NVS namespace `app_nvs` with the keys `wifi_info`, `ha_mqtt_info`, and `bambu_mqtt_info`.
- `wifi_info` is 228 bytes in both products. `ha_mqtt_info` is 146 bytes in both products.
- `bambu_mqtt_info` differs: 169 bytes on Panda Breath and 57 bytes on Panda Status V1.
- Both use the default AP password `987654321`.
- Both connect to the Bambu LAN broker over TLS as `bblp` with the printer access code.

Panda Breath record layouts from [`dc_wifi.c`](https://github.com/justinh-rahb/dragon-core/blob/13fb3dba9f9f2ee8edf97e9d92dbafd3b9ee447b/components/dc_wifi/dc_wifi.c#L128-L229):

| Key | Panda Breath layout |
|---|---|
| `wifi_info` | `ssid[33]@0`, `password[64]@33`, `ap_ssid[33]@97`, then more fields |
| `ha_mqtt_info` | `host[16]@0`, `user[64]@16`, `pass[64]@80`, `uint16 port@144` |
| `bambu_mqtt_info` | `ip[16]@0`, `access_code[9]@16`, `serial[16]@25`, `name[128]@41` |
| `moonraker_info` | `host[64]@0`, `uint32 port@64`, `name@68`. This key is not in Panda Status V1. |

The matching sizes suggest the same `wifi_info` and `ha_mqtt_info` layouts on V1. This is not confirmed for V1.

The Panda Breath stock [partition table](https://github.com/fbriceno97/DragonBreath/blob/71fe267d6700db8e96de07c9c7ef657a641431e1/partitions.csv) is below. DragonBreath documents it as the same on stock 1.0.3 and 1.0.4.

| Partition | Offset | Size |
|---|---|---|
| `nvs` | `0x9000` | `0x5000` |
| `otadata` | `0xE000` | `0x2000` |
| `app0` / `ota_0` | `0x10000` | `0x1E0000` |
| `app1` / `ota_1` | `0x1F0000` | `0x1E0000` |
| `spiffs` | `0x3D0000` | `0x2F000` |
| `coredump` | `0x3FF000` | `0x1000` |

This layout differs from the P2 layout. Partition layouts are product-specific. Do not apply this layout to V1.

Install and revert evidence from the DragonBreath [changelog](https://github.com/fbriceno97/DragonBreath/blob/71fe267d6700db8e96de07c9c7ef657a641431e1/CHANGELOG.md), version 1.0.0:

- The stock Panda Breath web updater accepted the non-BTT `dragonbreath` app image. This was validated on stock 1.0.3 and 1.0.4.
- The stock bootloader, partition table, and `spiffs` stay in place. The stock app stays in the other OTA slot.
- DragonBreath release builds use ESP-IDF v5.3.5 and boot under the retained stock bootloader.
- DragonBreath can switch the boot pointer back to the stock app in the inactive slot. This works only until a later OTA update overwrites that slot.
- DragonBreath copies stock Wi-Fi and Home Assistant settings from the `app_nvs` records on first boot. It leaves the stock records unchanged.
- The sources do not show that the stock Panda Breath bootloader performs app rollback.

## Owner device backup

The owner read the full flash of one V1 unit with esptool v5.6.0 on 2026-11-01. Analysis was read-only. Stored values in NVS were not read.

The first backup held the Wi-Fi password and the printer access code in plaintext. It was deleted. On 2026-11-02 the unit was restored from it, reset to factory defaults, and read again. The current backup holds only factory defaults in the NVS records. The factory reset only marks the old printer record as erased, so the 64 bytes of its stale data at `0xa400` were set to `0xFF` in the file. The bootloader, partition table, otadata, and both apps are unchanged.

### Device identity

| Item | Value |
|---|---|
| Chip | ESP32-C3 AZ (QFN32), revision v1.1, single core, 160 MHz, 40 MHz crystal |
| Flash | 4 MB embedded, XMC |
| Module | ESP32-C3-MINI-1 V1.1, date code 2430, from the board photo |
| Board | Silkscreen and label "Panda Status V1.0", label code 2526 |
| USB-serial bridge | A WCH device. The host named the port `wchusbserial`. The 10-pin package is probably a CH340K. |
| Backup file | `firmware/panda-status-factory-reset.bin`, 4194304 bytes, SHA-256 `95d18ba6cb23e0fb178d2006744ab37deb71cf23ceaac19a47b553b032ac4161` |

The front photo also shows the BOOT button, a 3.3 V LED, and a microphone capsule. It also shows two 2-pin connectors and a 3-pin RGB connector marked 5V and GND. The back shows a small QFN chip, probably the ES8311 codec. The purpose of the two 2-pin connectors is not established.

### Flash layout

The partition table is at `0x8000`. Its MD5 entry is valid.

| Partition | Type | Offset | Size |
|---|---|---|---|
| `nvs` | data, nvs | `0x9000` | `0x3000` (12 KiB) |
| `otadata` | data, ota | `0xC000` | `0x2000` |
| `app0` | app, ota_0 | `0x10000` | `0x1F0000` (1984 KiB) |
| `app1` | app, ota_1 | `0x200000` | `0x1F0000` (1984 KiB) |
| `coredump` | data, coredump | `0x3F0000` | `0x1000`. It is empty. |

This table is the same as the P2 table in PandaStatusOS. It differs from the Panda Breath table.

### Bootloader and app slots

| Region | Content |
|---|---|
| Bootloader at `0x0` | ESP-IDF v5.3.1-dirty, compiled Jun 28 2025 17:17:45. DIO, 80 MHz, 4 MB. Checksum and hash valid. No secure-boot signature block. |
| `app0` | Factory V1.0.0. The ELF SHA-256 matches the upstream `Firmware/v1.0.0` image. |
| `app1` | V2.0.0. The ELF SHA-256 matches the upstream `Firmware/v2.0.0` image. |
| `otadata[0]` | Sequence 1, state VALID (2). The bootloader writes this on the first boot. |
| `otadata[1]` | Sequence 2, state `0xFFFFFFFF`. The bootloader boots `app1`. |

- ESP-IDF v5.3.1 writes state `0xFFFFFFFF` for a new image only when `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` is off.
- The V1.0.0 app wrote `otadata[1]` when it installed V2.0.0. So V1.0.0 was built without app rollback.
- The bootloader was built in the same session as V1.0.0. Bootloader rollback is therefore very likely off. This is a strong inference, not a direct eFuse or config read.
- The raw dump holds plaintext app images, so flash encryption is off on this unit.
- The bootloader has no signature block, so secure boot is very likely off.
- An OTA upload from the running V2.0.0 app writes `app0`. That overwrites factory V1.0.0. V2.0.0 stays in `app1`.

### NVS keys

Namespace `app_nvs`: `sign`, `wifi_info` (228), `bambu_mqtt_info` (57), `ui_info` (4), `sys_rgb_mode` (244), `rgb_sundry` (3), `ha_mqtt_info` (146), `rgb_data` (23), `hotspot_ip` (4), `music_bg_data` (1).

The V2.0.0 save routine does not write `rgb_data`, `hotspot_ip`, or `music_bg_data`. They are probably left from V1.0.0.

Namespace `phy`: `cal_data` (1904), `cal_mac` (6), `cal_version`. This is the Wi-Fi radio calibration.

NVS space, measured with ESP-IDF `nvs_tool.py` on `firmware/panda-status-factory-reset.bin` (2026-11-03): 3 pages
of 126 slots of 32 bytes, one page kept empty for compaction. The stock and calibration records use 118 slots, and
101 erased slots are reclaimable. About 134 slots (4.2 KB) remain for the status firmware's `psfw` record. NVS writes a
new copy before it erases the old one, so a save needs room for two copies.
The stock V1 record layouts are not decoded, and their fields are probably shorter than the status firmware's settings
(the Panda Breath layout has a 16-byte broker host), so the status firmware does not reuse them.

## Not established for V1

- Field offsets inside the V1 `app_nvs` records.
- Direct eFuse reads. Flash encryption is off by observation. Secure boot and bootloader rollback are off by strong inference.
- Whether the WebSocket sends stored credentials back to a browser.
- Printer TLS certificate-verification behavior.
- ESPHome image size, boot compatibility, audio capture, and an OTA-only return to stock.

## Analysis procedure

Use this procedure to repeat or extend the analysis on a new release.

1. Install esptool with `uv tool install esptool`.
2. Run `esptool image-info <file>.bin` to get the header, segments, and app description.
3. Run `strings -n 4 -t x <file>.bin` to get strings with file offsets.
4. Find the gzip header `1f 8b 08` in the image and decompress it to get the web UI.
5. Disassemble the IROM and IRAM segments with Capstone (`CS_ARCH_RISCV`, `CS_MODE_RISCV32 | CS_MODE_RISCVC`).
6. Resolve `lui` and `addi` pairs to find code references to strings.

Notes for the procedure:

- Segment data starts 8 bytes after the segment header offset that `esptool image-info` reports. Add 8 to the reported file offset before you map an address.
- For DROM data, the virtual address is `0x3c0f0000` plus the file offset.
- In V2.0.0, the startup code sets `gp` to `0x3fc8fc00`. The LED channel table is at `gp - 0x4a0` (`0x3fc8f760`). The GPIO number is at offset `0x10` of each 28-byte table entry.
