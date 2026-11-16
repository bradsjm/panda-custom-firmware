# Install Panda Jetpack v2 light firmware

**Scope.** These steps apply to `jetpack_v2` only. The Panda Jetpack v2 has no USB access, so every step
uses Wi-Fi. Do not apply V1 offsets or USB steps from `products/status` to this device.

## Risks

The evidence for these risks is in [`../../../docs/hardware-jetpack-v2.md`](../../../docs/hardware-jetpack-v2.md).

- The stock bootloader has app rollback off. An image that starts and then crashes in a loop is not
  replaced by the bootloader. Only the firmware boot guard can select the other slot, and only when it runs
  before the crash.
- No USB recovery exists. A firmware that cannot start its web server or accept an update cannot be
  recovered over the network.
- The first self-update writes over stock v1.0.0 in the other slot. After that, the only return to stock is
  an upload of the stock image.

## First install from stock v1.0.0

Prerequisites:

- The Jetpack runs stock v1.0.0 and answers on your network, or you joined its hotspot
  `Panda_Jetpack_XXXXXXXXXXXX` (password `987654321`, address `192.168.254.1`).
- You built the image with `./tools/build.sh jetpack_v2`.

Steps:

1. Run `./tools/install-from-stock.sh jetpack_v2 <host>`.
2. Join the hotspot `PandaJetpack-XXXX` (password `987654321`) when the script tells you to.
3. Wait for the script to report the running version.
4. Open `http://192.168.254.1/` and complete the setup screen for your Wi-Fi network.
5. Save `GET /api/diagnostics` and the `bootloader`, `partition_table`, and `otadata` regions from `GET /api/diagnostics/flash?region=<name>` before any other update.

The script refuses an image that is larger than the 1966080-byte app slot, has the wrong project, or has the wrong
chip. The stock updater always answers HTTP 200, so the script reads the result from the stock WebSocket.
It never repeats an upload by itself.

## Update

Run `./tools/ota.sh jetpack_v2 [host]`. The host defaults to `pandajetpack.local`.

Before the first update, check that `/api/info` reports `inactive.is_stock` as `true` if you want to keep
stock. The first update writes over it.

## Return to stock

- While stock is still in the other slot, select **Return to stock** in the full UI, or send
  `POST /api/command` with `{"cmd":"boot_inactive"}`.
- Otherwise, run `./tools/restore-stock.sh jetpack_v2 [host]`. It downloads stock v1.0.0, checks its
  SHA-256, and uploads it.

Stock keeps its own settings in NVS `app_nvs`. It may rejoin your Wi-Fi or open its hotspot
`Panda_Jetpack_XXXXXXXXXXXX`.
