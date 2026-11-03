# Panda Status open firmware

This repository holds replacement firmware for the BIGTREETECH Panda Status V1 light bar.
The hardware is an ESP32-C3-MINI-1 with 4 MB flash. The firmware uses ESP-IDF v5.5.5 and has an embedded web UI.
Read `README.md` for the build, tests, and source layout.

## Key documents

| Path | Content |
|---|---|
| `docs/DESIGN.md` | Behavior and decisions. Approach C is chosen. Music is deferred to the next phase. |
| `docs/API.md` | HTTP, WebSocket, settings JSON, and Home Assistant topics. The UI and firmware must match it. |
| `components/pd_common/pd.h` | C contract between the modules |
| `docs/hardware.md` | V1 hardware facts, stock firmware analysis, partition table, and comparisons with other projects |
| `products/status/install/FLASHING.md` | USB install and return to stock |
| `.interface-design/system.md` | Visual design system for every product UI: tokens, type, components, and copy rules. |

## Rules

- Keep the project simple. It is a hobby light bar. Do not add authentication, signing, or encryption.
- Every added or changed declaration in firmware or UI code needs a comment. Its first sentence is a one-line summary that ends with a period. Test files are exempt.
- `PROJECT_VER` in `products/<product>/CMakeLists.txt` is the only version. Increase it for each build that goes on a device.
- Build with `./tools/build.sh <product>` only. Do not use `idf.py flash`: it writes the bootloader and partition table.
- Upload a build with `./tools/ota.sh <product> [host]` after `./tools/build.sh <product>`. It sends `dist/<product>/<project>.bin` to `POST /ota`, the same request as the web page. It refuses a device that runs another project, then waits until `/api/info` reports the new version and build time, and fails after 90 s. The host defaults to `pandastatus.local`.
- Run the host tests after each change: `for t in test/host/*/run.sh; do bash "$t"; done`.
- Test UI flows with `python3 ui/devserver.py`. Keep the mock in step with `docs/API.md`.
- Update `docs/API.md` and `docs/DESIGN.md` when behavior or the wire contract changes.
- Do not copy code from DragonBreath, dragon-core, or PandaStatusOS. Use their patterns only.
- Do not apply P2 or Panda Breath hardware values to V1 without V1 evidence.
- Never write or erase the stock `app_nvs` records, the bootloader, or the partition table.
- Do not commit flash dumps. They hold Wi-Fi and printer credentials. The only exception is `firmware/panda-status-factory-reset.bin`, a factory-reset dump with the stale printer data blanked.
- Before you commit a new dump, check that it holds no Wi-Fi or printer details. A factory reset only marks old NVS records as erased: their data stays in flash.

## Device install facts

- A USB install writes `app0` (`0x10000`) and blank otadata (`0xc000`). The stock V2.0.0 app stays in `app1`.
- A USB update writes only `app0`: `write-flash 0x10000 panda_status_open.bin`. Settings and the boot selection stay. Use it only when the open firmware already boots from `app0`.
- Before any USB write, read otadata (`read-flash 0xc000 0x2000`). The two entries are in separate 4 KiB sectors: sequence at offset `0x0` and at `0x1000`. If the sector at `0x1000` holds sequence 2 (the `stock_otadata.bin` state), the bootloader starts stock `app1`. Then do a USB install, which also writes blank otadata.
- An OTA update from the web page or `./tools/ota.sh` writes the inactive slot, which is `app1`. This overwrites the stock app.
- The stock bootloader has app rollback off. A build that fails at boot needs a USB write to recover.
- Settings live in NVS namespace `psfw`, key `cfg`. The Wi-Fi driver does not use NVS.

## Device access

- Use network updates (OTA from the web page or `./tools/ota.sh`) by default.
- Use USB only when the user asks for direct device access.
- The device is on USB on a remote host. Reach it with `ssh office-mac-mini`.
- Run esptool on that host with `$HOME/.local/bin/uvx esptool --port /dev/cu.wchusbserial11320 <command>`. The port name can change: list `/dev/cu.wchusbserial*` on the host to confirm it.
- Run `ssh office-mac-mini '<command>'` as one non-interactive command. There is no terminal, and a bare `ssh office-mac-mini` is cancelled.
- esptool reads files from the remote host. Copy the image there first, for example with `scp dist/status/panda_status_open.bin office-mac-mini:/tmp/`.
- The write rules in this file apply to remote USB access too.
