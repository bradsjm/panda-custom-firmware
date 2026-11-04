# Install `status` firmware (Panda Status V1)

**Scope.** These steps apply to the supported `status` product only. They use V1 offsets, V1 app slots, and
the V1 stock baseline. Do not apply them to `jetpack_v2` or to another device. The product argument is
required. For `status`, `product.conf` sets `DEFAULT_HOST=pandastatus.local`.

## Over Wi-Fi from stock

A light bar that runs stock V2.0.0 on your network accepts the new app through its own updater.
From the repository, build and send it once:

```bash
./tools/build.sh status
./tools/install-from-stock.sh status 10.10.20.162   # the IP of the stock light bar
```

The stock app writes the new app into `app0` and keeps V2.0.0 in `app1`, so **Return to stock** works later.
This overwrites the factory V1.0.0 app in `app0`. A build that does not start can only be recovered over USB,
so a full USB backup (`read-flash 0 0x400000`) first is useful but not required.
After the restart, the bar opens the hotspot. Join it from the same computer and the script confirms the version.
Then continue with [First use](#first-use).

## Over USB

These steps write the new app into slot `app0` and make the stock bootloader start it.
They do not touch the bootloader, the partition table, NVS, or the stock V2.0.0 app in `app1`.

## Files

| File | Write at |
|---|---|
| `panda_status_open.bin` | `0x10000` |
| `ota_data_initial.bin` | `0xc000` |
| `stock_otadata.bin` | `0xc000` (return to stock only) |

`ota_data_initial.bin` is 8 KiB of `0xFF`. A blank OTA selection makes the stock bootloader start `app0`.
`stock_otadata.bin` is the OTA selection from your backup. It starts stock V2.0.0 in `app1` again.

Check the files on your Mac before you flash. Compare the result with `SHA256SUMS.txt` in the package:

```bash
shasum -a 256 panda_status_open.bin ota_data_initial.bin stock_otadata.bin
```

## Flash

The commands use esptool v5 and your port `/dev/cu.wchusbserial11320`. Change the port if it differs.

1. Connect the controller to the Mac with the USB-C cable.
2. Check the connection:

   ```bash
   esptool --chip esp32c3 --port /dev/cu.wchusbserial11320 chip-id
   ```

   If it cannot connect, unplug the cable, hold the BOOT button, plug the cable in, release BOOT, and try again.

3. Write the app and the blank OTA selection:

   ```bash
   esptool --chip esp32c3 --port /dev/cu.wchusbserial11320 --baud 460800 \
     write-flash 0x10000 panda_status_open.bin 0xc000 ota_data_initial.bin
   ```

   esptool verifies each region after it writes it and resets the chip at the end.

4. Optional: watch the first boot log. Exit `screen` with Ctrl-A, then K, then y.

   ```bash
   screen /dev/cu.wchusbserial11320 115200
   ```

   Look for `panda_status_open` and the package version in the log. Save the log if anything goes wrong.

## First use

1. On your phone or Mac, join the Wi-Fi network **PandaStatus-DAF0**. The password is **987654321**.
2. Open **http://192.168.254.1/** if the setup page does not open by itself.
3. Follow the setup: language, home Wi-Fi, printer, done.
4. Check the LED color order. On the Lights page, turn on **Advanced**, pick the **Color order**, and select **Test**. The bar shows red, green, and blue thirds, starting at the cable end. Change the order until the colors match.

After setup, the page is at **http://pandastatus.local/** or at the IP shown in setup.

## Return to stock

Quick return to stock V2.0.0, while `app1` still holds it:

```bash
esptool --chip esp32c3 --port /dev/cu.wchusbserial11320 write-flash 0xc000 stock_otadata.bin
```

The **Return to stock** button on the Device page does the same over Wi-Fi.

When a firmware update has overwritten `app1`, restore stock over Wi-Fi from the stock image.
This needs firmware 0.2.4 or later:

```bash
./tools/restore-stock.sh status 10.10.20.162   # the IP of the light bar
```

The script downloads stock V2.0.0 from the BIGTREETECH repository and checks its SHA-256.
It then sends the image to `POST /ota`, and the firmware writes it to the inactive app slot and starts it.
Stock keeps its own old settings in `app_nvs`, so it may rejoin the home Wi-Fi or open the hotspot
**Panda_Status_V1_XXXX** (password **987654321**).

Full restore of the whole flash from your backup (this also restores the old stock settings):

```bash
esptool --chip esp32c3 --port /dev/cu.wchusbserial11320 --baud 460800 write-flash 0x0 panda-status-backup.bin
```

## If it does not boot

The stock bootloader has no automatic rollback. The firmware has its own fallback: after 3 crash resets in a row it boots the
other app slot, when that slot holds a valid app. The event log on the Device page then shows what happened.
A crash before the firmware starts is not covered. In that case use **Return to stock** above, or write the previous
app to `app0` over USB, then send the serial log from step 4.
