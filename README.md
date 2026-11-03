# Panda Status replacement firmware

Community firmware for the BIGTREETECH Panda Status V1 light bar (ESP32-C3-MINI-1, 4 MB flash).
It shows Bambu Lab printer status on the 25-LED strip and works with Home Assistant over MQTT.

- Install over USB and return to stock: [`products/status/install/FLASHING.md`](products/status/install/FLASHING.md)
- Design: [`docs/DESIGN.md`](docs/DESIGN.md)
- Wire contract (API, WebSocket, settings JSON, HA topics): [`docs/API.md`](docs/API.md)
- C module contract: [`components/pd_common/pd.h`](components/pd_common/pd.h)
- V1 hardware facts and stock firmware analysis: [`docs/hardware.md`](docs/hardware.md)

Status: version 0.1.6 runs on the owner's V1 unit (2026-11-01) from `app0` under the stock bootloader.
Checked on hardware: setup over the hotspot, 25 LEDs, GRB channel order, joining Wi-Fi, rejoining Wi-Fi after a
reboot, rejoining after a host-name change, and recovery from a wrong Wi-Fi password over the hotspot.
Not yet checked: a printer connection and Home Assistant.

## Build

The build uses Docker and the official ESP-IDF v5.5.5 image, plus Bun on the host for the web UI.

```bash
./tools/build.sh status            # builds the UI, then the Panda Status firmware
./tools/build.sh status fullclean  # clean build
```

The script writes `dist/status/panda_status_open.bin`, checks that it fits the 1984 KiB app slot, and assembles the
install package `dist/status/panda_status_open-<version>.zip` with the files from `products/status/install/` and
`SHA256SUMS.txt`. The version comes from `PROJECT_VER` in `products/status/CMakeLists.txt`. It is the only version.
A new product needs only a new `products/<name>/` directory with the same layout.

```bash
./tools/install-from-stock.sh 10.10.20.162   # one-time install over Wi-Fi on a device that still runs stock V2.0.0
./tools/ota.sh status 10.10.20.162   # network update of a device that already runs this firmware
./tools/restore-stock.sh 10.10.20.162   # return to stock V2.0.0 over Wi-Fi, from firmware 0.2.4 or later
```

`install-from-stock.sh` sends `dist/status/panda_status_open.bin` to the stock updater. The stock app writes `app0`
and keeps stock V2.0.0 in `app1`. The new firmware then opens its setup hotspot, and the script waits for
`/api/info` on the old host or on `192.168.254.1`. It refuses a device that already runs this firmware.

`ota.sh` uploads `dist/status/panda_status_open.bin` to `POST /ota`, the same request as the web page. It refuses a
device that runs another project, then waits until `/api/info` reports the uploaded version and build time.
The host defaults to `pandastatus.local`.

`restore-stock.sh` downloads the stock V2.0.0 image, checks its SHA-256, and sends it to `POST /ota`, which writes
the inactive app slot and restarts into stock. Stock keeps its own old settings in `app_nvs`, so it may rejoin the home Wi-Fi or open its hotspot.

## Host tests

```bash
bash test/host/fx/run.sh        # light effects, music effects, progress fill, gamma, current limit
bash test/host/audio/run.sh     # sound level, noise gate, automatic gain, beat detection
bash test/host/printer/run.sh   # Bambu report merge, phases, HMS, HA input, SSDP parser
bash test/host/relay/run.sh     # relay packets, serial filter, relay choice, handover
bash test/host/settings/run.sh  # settings validation, secrets, NVS save, size limit
bash test/host/ota/run.sh       # wrong-product check of the OTA image head
bash test/host/bootguard/run.sh # crash-loop fallback rules
```

The UI has a local mock server for browser testing: `python3 ui/devserver.py` (not part of the firmware image).

## Source layout

| File | Owner and purpose |
|---|---|
| `products/status/main/app_main.c` | Panda Status V1 product descriptor and the call into the shared firmware |
| `components/pd_common/pd_app.c` | Boot order and settings-change routing |
| `components/pd_common/pd_state.c` | Name tables, state version, event log, restart helper |
| `components/pd_common/pd_settings.c` | Settings JSON in NVS namespace `psfw` (stock `app_nvs` is never touched) |
| `components/pd_common/pd_net.c` | Wi-Fi station and hotspot, captive DNS, mDNS, Wi-Fi scan |
| `components/pd_common/pd_button.c` | BOOT button: short press toggles light, 5 s hold opens the hotspot |
| `components/pd_common/pd_fx.c`, `pd_light.c` | Effect engine and 30 fps LED renderer on GPIO5 |
| `components/pd_common/pd_printer.c` | Printer snapshot, source selection, stale rule, HA printer input |
| `components/pd_common/pd_bambu.c`, `pd_bambu_parse.c` | Bambu LAN MQTT client and report parser |
| `components/pd_common/pd_ssdp.c` | Printer discovery and printer address follow (UDP 2021) |
| `components/pd_common/pd_relay.c` | Printer-data sharing task: UDP socket, role changes, PKT send and receive |
| `components/pd_common/pd_relay_logic.c` | Relay packet codec, serial filter, and role rules. Pure C, host-tested |
| `components/pd_common/pd_ha.c` | Home Assistant MQTT discovery, state, and commands |
| `components/pd_common/pd_web.c` | Web server, REST API, WebSocket, OTA upload, captive redirects |
| `components/pd_common/pd_ota_check.c` | Project-name check of an uploaded app image |
| `components/pd_common/pd_bootguard.c`, `pd_bootguard_esp.c` | Crash-loop fallback: counts crash resets and boots the other slot after 3 |
| `ui/` | Web UI source in Preact and TSX. `bun run build` writes `components/pd_common/www/index.html.gz`. |

## Flash layout

The firmware uses the stock V1 partition table without changes. Installs write only an app slot
and, for USB installs, the OTA selection data. The bootloader, partition table, and NVS stay stock.

| Partition | Offset | Size | Use |
|---|---|---|---|
| `nvs` | `0x9000` | 12 KiB | Stock records plus this firmware's `psfw` record |
| `otadata` | `0xC000` | 8 KiB | Which app slot boots |
| `app0` | `0x10000` | 1984 KiB | First USB install target |
| `app1` | `0x200000` | 1984 KiB | Stock V2.0.0 on the owner's unit |

The stock bootloader has app rollback off. A build that crashes at boot does not switch back by itself.
Recovery is a USB write (see `products/status/install/FLASHING.md`).

Do not use the `idf.py flash` command that the build prints. It writes the bootloader and partition table.

## History

This project started as an analysis of the stock firmware in the BIGTREETECH repository
[bigtreetech/Panda_Status](https://github.com/bigtreetech/Panda_Status). The stock release images and the
controller housing STL files stay there. `products/status/install/stock_otadata.bin` is the only stock-derived file here.
