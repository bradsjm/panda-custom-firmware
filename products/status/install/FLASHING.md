# Flash Panda Status firmware over USB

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
Both work only until you install a firmware update through the new firmware, because that update writes `app1`.

Full restore of the whole flash from your backup (this also restores the old stock settings):

```bash
esptool --chip esp32c3 --port /dev/cu.wchusbserial11320 --baud 460800 write-flash 0x0 panda-status-backup.bin
```

## If it does not boot

The stock bootloader has no automatic rollback. The firmware has its own fallback: after 3 crash resets in a row it boots the
other app slot, when that slot holds a valid app. The event log on the Device page then shows what happened.
A crash before the firmware starts is not covered. In that case use **Return to stock** above, or write the previous
app to `app0` over USB, then send the serial log from step 4.
