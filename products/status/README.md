# Panda Status V1 (`status`)

`status` is the supported product in this repository. It replaces the stock firmware on the
BIGTREETECH Panda Status V1 light bar. It shows Bambu Lab printer status on 25 LEDs and works with Home
Assistant over MQTT. It also accepts colors from a WLED or other DDP sender.

V1 facts:

- ESP32-C3-MINI-1 module with 4 MB flash.
- 25 LEDs on GPIO5 with GRB channel order.
- BOOT button on GPIO9.
- ES8311 microphone path on I2C GPIO2/3 and I2S GPIO0/1/4/10.
- Stock firmware V2.0.0 baseline with project name `panda_status`.

The evidence and its limits are in [`../../docs/hardware.md`](../../docs/hardware.md). The hardware
evidence comes from disassembly, a full flash backup, and a bring-up build. It is not a current-version
release check.

## Build

Run the build from the repository root. It uses Docker with ESP-IDF v5.5.5 and Bun for the UI.

```bash
./tools/build.sh status
./tools/build.sh status fullclean
```

The script writes `build/status`, `dist/status/panda_status_open.bin`, and
`dist/status/panda_status_open-<version>.zip`. The ZIP contains `panda_status_open.bin`, the files from
`install/`, and `SHA256SUMS.txt`. The size check uses the V1 `app0` slot.

Product metadata:

- `CMakeLists.txt` defines `project(panda_status_open)` and the only firmware version, `PROJECT_VER`.
  Read the current version there. Do not copy it into another file.
- `product.conf` sets the product default host, `DEFAULT_HOST=pandastatus.local`. The helper reads this
  file as data and does not source it.
- `../../tools/product.sh` resolves the product and sets `PRODUCT`, `PDIR`, `PROJECT`, `VERSION`, and
  `DEFAULT_HOST`. The directory slug is `status`.

Do not use `idf.py flash`. It writes the bootloader and the partition table.

## Install and update

The first install requires a host. A network update and a stock restore use `pandastatus.local` when the
host argument is absent.

```bash
./tools/install-from-stock.sh status 10.10.20.162   # From stock V2.0.0
./tools/ota.sh status 10.10.20.162                  # From this firmware
./tools/restore-stock.sh status 10.10.20.162        # From firmware 0.2.4 or later
```

The root stock wrappers dispatch to `products/status/tools/install-from-stock.sh` and
`products/status/tools/restore-stock.sh`. Those files hold the V1 stock URL, SHA-256, upload protocol,
slot rules, polling, and recovery. The root wrappers refuse an absent implementation before networking.
Before any network request, the stock installer and the OTA script compare the embedded image project with
`PROJECT`. The stock installer also refuses a device that answers `/api/info` or does not serve the stock
Panda Status V1 page. The OTA script also refuses a device whose `/api/info` reports another project.

Follow [`install/FLASHING.md`](install/FLASHING.md) for the USB procedure, the stock return, and recovery.
A first install from stock writes the new app to `app0` and keeps stock V2.0.0 in `app1`.

## V1 flash layout

The firmware uses the stock V1 partition table without changes. Installs write only an app slot and, for
USB installs, OTA selection data. The bootloader, partition table, and stock NVS records stay unchanged.

| Partition | Offset | Size | Use |
|---|---|---|---|
| `nvs` | `0x9000` | 12 KiB | Stock records plus this firmware's `psfw` record |
| `otadata` | `0xC000` | 8 KiB | Which app slot boots |
| `app0` | `0x10000` | 1984 KiB | First USB install target |
| `app1` | `0x200000` | 1984 KiB | Stock V2.0.0 on the owner's unit |

V1 safety rules:

- Never write or erase the stock `app_nvs` records, the bootloader, or the partition table.
- Never erase NVS as an automatic recovery step.
- Before a USB write, read otadata with `read-flash 0xc000 0x2000`.
- A USB install writes `app0` at `0x10000` and blank otadata at `0xc000`.
- A USB update writes only `app0`: `write-flash 0x10000 panda_status_open.bin`.
- Use the USB update only when the open firmware already boots from `app0`.
- The stock bootloader has rollback off. A failed boot can require USB recovery.

These offsets and sizes are V1 facts. Do not apply them to `jetpack_v2`, Panda Breath, PWR, or another
device.

## Source map

| Path | Purpose |
|---|---|
| `main/app_main.c` | V1 product descriptor and the call into the shared firmware |
| `../../components/pd_common/pd_app.c` | Boot order and settings-change routing |
| `../../components/pd_common/pd_state.c` | State version, event log, activity, restart helper |
| `../../components/pd_common/pd_printer_names.c` | Printer wire-name tables and stage texts |
| `../../components/pd_common/pd_settings.c` | Settings JSON in NVS namespace `psfw` (stock `app_nvs` is never touched) |
| `../../components/pd_common/pd_net.c` | Wi-Fi station and hotspot, captive DNS (only while the hotspot runs), mDNS, Wi-Fi scan |
| `../../components/pd_common/pd_button.c` | BOOT button: short press toggles light, 5 s hold opens the hotspot |
| `../../components/pd_common/pd_fx.c`, `../../components/pd_common/pd_light.c` | Effect engine and 30 fps LED renderer on GPIO5 |
| `../../components/pd_common/pd_printer.c` | Printer snapshot, source selection, stale rule, HA printer input |
| `../../components/pd_common/pd_bambu.c`, `../../components/pd_common/pd_bambu_parse.c` | Bambu LAN MQTT client and report parser |
| `../../components/pd_common/pd_ssdp.c` | Printer discovery and printer address follow (UDP 2021) |
| `../../components/pd_common/pd_relay.c` | Printer-data sharing task: UDP socket, role changes, PKT send and receive |
| `../../components/pd_common/pd_relay_logic.c` | Relay packet codec, serial filter, and role rules. Pure C, host-tested |
| `../../components/pd_common/pd_ddp.c`, `../../components/pd_common/pd_ddp_parse.c` | DDP receiver on UDP 4048 and the pure packet parser |
| `../../components/pd_common/pd_ha.c` | Home Assistant MQTT discovery, state, and commands |
| `../../components/pd_common/pd_web.c` | Web server, REST API, WebSocket, OTA upload, captive redirects |
| `../../components/pd_common/pd_ota_check.c` | Project-name check of an uploaded app image |
| `../../components/pd_common/pd_bootguard.c`, `../../components/pd_common/pd_bootguard_esp.c` | Crash-loop fallback: counts crash resets and boots the other slot after 3 |
| `../../ui/` | Web UI source in Preact and TSX. `bun run build` writes `components/pd_common/www/index.html.gz` |

## Recorded hardware checks

A recorded hardware run used version 0.1.6 on 2026-11-01. It started from `app0` under the stock
bootloader. The checks covered setup over the hotspot, 25 LEDs, GRB order, joining Wi-Fi, rejoining Wi-Fi
after a reboot, rejoining after a host-name change, and recovery from a wrong Wi-Fi password over the
hotspot. A printer connection and Home Assistant were not checked.

The audio path was checked on 2026-11-03 with a bring-up build. The ES8311 answered at 0x18, and 16 kHz
capture followed room sound. GPIO7 was not tested.

These are historical observations of those builds. They are not evidence for the current version. Run the
hardware checks again before a release that depends on them.

## Stock source

The project started as analysis of the stock firmware in
[bigtreetech/Panda_Status](https://github.com/bigtreetech/Panda_Status). The stock release images and the
controller housing STL files stay there. `install/stock_otadata.bin` is the only stock-derived file here.

Do not commit flash dumps. They contain Wi-Fi and printer credentials. The only exception is
`firmware/panda-status-factory-reset.bin`, a factory-reset dump with the stale printer data blanked.

## Related documents

- [`../../README.md`](../../README.md): multi-product entry point and root commands.
- [`../../docs/DESIGN.md`](../../docs/DESIGN.md): status light behavior and decisions.
- [`../../docs/API.md`](../../docs/API.md): status light wire contract.
- [`../../docs/hardware.md`](../../docs/hardware.md): V1 evidence and stock analysis.
- [`install/FLASHING.md`](install/FLASHING.md): install, stock return, and recovery.
