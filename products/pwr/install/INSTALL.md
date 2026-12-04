# Install `pwr` firmware (Panda PWR)

**Scope.** These steps apply to the `pwr` product only. The Panda PWR is an ESP32-C2 device with its own
partition table. Do not apply `status` or `jetpack_v2` offsets, files, or USB steps to it. This package
holds no binary file except the app image, and it has no USB files.

## Status

- The firmware runs on the owner's PWR (owner report, 2026-11-16). Gap G2 (relay state during reset) is still
  open, so disconnect every load before an install.
- The firmware has an API, a Home Assistant interface, a Panda Touch link (S3 bench result only), and the shared
  web UI at `/`. It drives the status LED (decoded from the stock image, not seen on a device) and a button on GPIO10 (decoded, pressed level not measured).
- You set up Wi-Fi and Home Assistant in the setup wizard of the UI at the hotspot address, or with
  `POST /api/settings`. Finish the wizard (or send `device.setup_done:true`) so that the hotspot closes after the
  join and the next boot joins without the 30 s hotspot wait.
- The description of the API is in `products/pwr/API.md`.

## Before you start

1. Disconnect every load from the IEC-C13 output and from both USB-A ports.
2. Do not connect a load until the bench check G2 has passed.
3. Get the approval of the device owner for this write. A script that exists is not an approval to run it.
4. Build the image with `./tools/build.sh pwr`. The image must be at most 1310720 bytes (`0x140000`).

**G2 prerequisite.** The firmware drives the relay output off as its first action. Nobody has measured
whether the relay stays open during power-on, an EN reset, a software reset, a watchdog reset, and the boot ROM.
The relay is an SRD-05VDC-SL-B with a 250 VAC contact. If any reset interval closes it, a connected load can
switch on without command. G2 is the measurement of these intervals with the load disconnected. See
gap G2 in [docs/hardware-pwr.md](../../docs/hardware-pwr.md#open-gaps). Until G2 passes, run the PWR with no load only.

## First install from stock

The stock firmware (`panda_pwr` 1.0.0.1 or `espnow_example` 1.0.0) must answer on your network.

1. Find the IPv4 address of the PWR in your router. The stock firmware shows `pwr_<mac12>.local` as a name.
2. Run these commands from the repository:

```bash
./tools/build.sh pwr
./tools/install-from-stock.sh pwr 10.10.20.170   # the IP of the stock PWR
```

3. Wait for the line `upload accepted`.
4. Power-cycle the PWR by hand. Unplug the mains and the USB-C cable, wait 10 seconds, and plug them in again.
5. Find the PWR. If it saved no Wi-Fi settings, it opens the hotspot `PandaPWR-XXXX` (password `987654321`,
   address `192.168.254.1`). Join it from your computer.
6. Open `http://192.168.254.1/api/info`. Check that `project` is `panda_pwr_open` and `chip` is `esp32c2`.
7. Send your Wi-Fi settings with `POST /api/settings` (the example is in `products/pwr/API.md`).

What the install script does:

- It checks the image before any network call. It refuses an image for another project or chip, a chip
  revision above v1.2, a flash setting other than DIO, 4 MB, 60 MHz, a bad checksum, and a size above 1310720 bytes.
- It sends `GET /get_state` and accepts only the stock answer. It refuses a device that answers `/api/info`
  as the open firmware.
- It sends the image as the raw body of `POST /setotadata` with `Content-Type: application/octet-stream`.
  It waits at most 300 seconds. It needs HTTP 200 and the exact text `update succeed`.
- It does not restart the device. It does not check that the new firmware boots. It never repeats an upload.

The stock updater writes the inactive slot and selects it. On the owner's unit, the factory image was in `app0`
(see the [flash layout](../../../docs/hardware-pwr.md#flash-layout-of-the-owners-unit)). The first install therefore overwrites the factory image in `app0`.
The slot that the stock updater writes depends on the otadata of your unit.

If the script stops with an unknown result, do not power-cycle at once. Wait one minute and send
`GET http://<host>/get_state`. Read the message of the script for the next step.

## What the install does not change

- It does not write the bootloader, the partition table, or `otadata` directly.
- It keeps NVS. The stock namespaces `nvs` and `phy` stay. The firmware uses only its own namespace `psfw`.
- It does not mount or write the `spiffs` partition.
- The stock Wi-Fi password and bind record stay in NVS. Do not erase NVS. A flash dump exposes these records.

## Slots and limits

| Item | Value |
|---|---|
| `app0` | `0x10000`, size `0x140000` |
| `app1` | `0x150000`, size `0x140000` |
| `otadata` | `0xe000`, size `0x2000` |
| `nvs` | `0x9000`, size `0x5000` |
| `spiffs` | `0x290000`, size `0x170000` |

- An app image is at most 1310720 bytes.
- The stock bootloader has app rollback off (see
  [`../../../docs/hardware-pwr.md`](../../../docs/hardware-pwr.md#flash-layout-of-the-owners-unit)). It does not replace an image that starts and then crashes.
  Only the firmware boot guard can start safe mode, and only when it runs before the crash.
- Safe mode keeps the output off. It does not start the power owner.
- No rollback exists after an update. The previous firmware stays in the other slot until the next update writes it.

## Update

Run `./tools/ota.sh pwr [host]`. The host defaults to `pandapwr.local`.

The first update from open firmware to open firmware writes over the stock firmware in the other slot.
Check `inactive.is_stock` in `/api/info` before you update, if you want to keep stock.
An update during an active load is not part of this experiment.

## Return to stock

1. Disconnect every load.
2. Run `./tools/restore-stock.sh pwr [host]`.

The script downloads the published stock image `Firmware/1.0.0.1/panda_pwr-v1.0.0.1.bin` from
`https://raw.githubusercontent.com/bigtreetech/PandaPWR/master/Firmware/1.0.0.1/panda_pwr-v1.0.0.1.bin`.
It checks the SHA-256 `0244421e663c5fc0c8251cc2b87692bf366ae99db6e78102baf6a3aa669801ec` and the image header.
It sends the image to `POST /ota` of the open firmware. The open firmware writes the inactive slot and restarts.
The script then waits at most 300 seconds for the stock `/get_state` answer.

- If the wait ends, the script reports that the result is not confirmed. That does not prove a failure.
  The stock firmware keeps its old settings in NVS. It can join the old Wi-Fi network or open its hotspot
  `PandaPWR_XXXXX` (password `987654321`).
- If nothing answers, power-cycle the PWR by hand and check again.
- USB recovery is not part of this package. A USB write needs a separate approval and its own procedure.

## Checks after an install

- `GET /api/info` reports `project` `panda_pwr_open`, `chip` `esp32c2`, and the running slot.
- `GET /api/state` reports `power.relay` `false` after a boot with `relay_boot` `off`.
- The relay stays off until you send a command.
