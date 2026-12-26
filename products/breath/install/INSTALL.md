# Install and use the Panda Breath firmware

**Scope.** These steps apply to the `breath` product only: an ESP32-C3 Panda Breath chamber heater and filter running
this firmware. The firmware runs Auto, On, and Dry modes, follows a Bambu Lab printer, publishes Home Assistant
entities, and answers stock `chat` WebSocket clients. This directory is not a support claim for another device. The
wire contract is [`../API.md`](../API.md); the hardware evidence and its labels are in
[`../../../docs/hardware-breath.md`](../../../docs/hardware-breath.md).

## Status

- Firmware 0.4.0 runs on the owner's unit (owner report, 2026-11-22).
- The heater output, blower, thermistors, and panel buttons were observed on 2026-11-21. The facts that remain open
  are listed in [`../../../docs/hardware-breath.md`](../../../docs/hardware-breath.md) under "Not established".
- The stock firmware writes no project check in its OTA handler (decoded). The image checks in the install script are
  therefore the only guard against a wrong image.
- The retained stock bootloader loads this application on the owner's unit. A first boot on another unit is still a
  hardware gate.

## Safety

**External mains cut-off.** The relay of the Panda PWR at `panda-pwr-red.iot` supplies mains to both the Breath and the
printer. Cut that relay to remove mains from the heater. **The printer also stops when you cut it.** Check that no
print runs before you cut the relay. Reach the relay control through its own interface first, so that you can cut
mains independently of this computer and of the Breath.

The firmware and its scripts never contact, query, or operate that PWR. They print the procedure only.

If heating, airflow, or an LED differs from the commanded state, cut mains at that relay. Do not wait for a command
or a timeout. A welded SSR, a CPU lockup, and power loss are outside the firmware's control.

## Before you start

1. Check that no print runs.
2. Confirm that the relay control at `panda-pwr-red.iot` works from a second device.
3. Get the approval of the device owner for the write. A script that exists is not an approval to run it.
4. Build the image with `./tools/build.sh breath`. The image must be at most 1966080 bytes (`0x1E0000`).
5. Do not start a heater, filter, or drying run during the install.

The stock device must answer on your network and must run stock V1.0.3 or later. The test device serves its page as
plain HTML (observed 2026-11-21). The decoded releases V1.0.3 and V1.0.4 serve plain HTML; V1.0.1 and V1.0.2 serve
gzip-compressed HTML, and the install script refuses them with a fixed message.

## First install

Run the commands from the repository root:

```bash
./tools/build.sh breath
./tools/install-from-stock.sh breath panda-breath-red.iot
```

The host has no default. Use the IPv4 address if the name does not resolve. The root wrapper runs
`products/breath/tools/install-from-stock.sh`.

What the install script does:

- It checks the local image before any network request: C3 chip ID, a revision range that includes a real C3
  revision, DIO, 4 MB, 80 MHz, the project `panda_breath_open`, the 1966080-byte slot limit, segment bounds, the
  segment checksum, the appended SHA-256, and the absence of trailing data or a signature block.
- It recognizes stock firmware with two read-only HTTP GET requests. `GET /api/info` must not name a project, and
  `GET /` must be plain HTML of at most 512 KiB with the markers `Panda Breath`, `ota_fw`, `warehouse_temper`, and
  `ptc_sensor_status`. It follows no redirect and prints no page content.
- It prints the external cut-off procedure.
- It sends exactly one raw `POST /ota` with `OTA-Type: ota_fw` and `Content-Type: application/octet-stream`. It does
  not follow a redirect, does not send a multipart body, and never repeats the upload.
- It polls `GET /api/info` for up to 300 seconds. It reports `CONFIRMED` only when `project`, `chip`, `version`, and
  `build` match the local image. Otherwise it reports `NOT CONFIRMED`.

The HTTP 200 answer does not prove that the new image boots. The stock handler selects the inactive app slot; the
device may restart on its own or not at all.

If the result is `NOT CONFIRMED`:

- Do not send a reset command. This firmware exposes none for this purpose.
- Check `http://<host>/api/info`. Only the open firmware answers it.
- If nothing answers, cut mains at the PWR relay and power-cycle the Breath by hand.
- When it starts, look for the setup hotspot `PandaBreath-XXXX`. The firmware imports no stock Wi-Fi credentials, so
  it may not join your network until you set it up.

## Use

Finish the setup flow so that the device joins your network. The setup flow stores the core Wi-Fi settings. The
heater pages are then available at `http://<host>/`.

- **Heater page.** Select Auto, On, or Dry, set the shared target and the class targets, start or stop drying, and
  reset the filter baseline. The page shows the operating state, the reason, the chamber and element temperatures, the
  filter hours, and the active material.
- **Printer page.** Bind a Bambu Lab printer with its serial, IP address, and access code, or scan for it. A Panda
  relay can follow another device. The heater holds heat when the printer link or a heater-critical field is stale.
- **Home Assistant page.** Enable the broker, discovery, and the 36 heater entities. The commands use the shared
  `panda_breath/<MAC12>/command` topic.
- **Settings page.** Set the language, Wi-Fi, host name, target temperatures, purge time, filter life, and the drying
  presets.
- **Panel buttons.** Dry, Auto, and Power select a mode; On selects On. A 5 s Power hold opens the hotspot.

`heater_enable` with `on:false` is the Off path. It stops the heater, cancels the lease and drying, clears the RAM
fault latch, and keeps the selected mode. A fault is RAM only; a restart also clears it.

The device also serves the native API, the stock `/ws` format, and the heater history and fault routes. The exact
documents are in [`../API.md`](../API.md).

### Set the thermistor mapping

**WARNING:** Confirm which GPIO connects to the heater element thermistor before you change the mapping.
An incorrect assignment makes the controller use the element temperature as the chamber temperature.
The GPIO19 strap selects the reference resistor, not the sensor roles.
See the [measurements for Blue and Red](../../../docs/hardware-breath.md#device-observations-2026-12-26).

Use the [native API](../API.md#commands) with `curl` and `jq`. The web settings page has no mapping control.

| `element_gpio` | Heater element | Chamber |
|---|---|---|
| `0` (default) | GPIO0 | GPIO1 |
| `1` | GPIO1 | GPIO0 |

1. Set `host` to the address of the intended unit. This example uses Blue.

   ```bash
   host=panda-breath-blue.iot
   ```

2. Select Off on the heater page.
3. Wait for cooldown and any firmware update to finish.
4. Check the current assignment and output states.

   ```bash
   curl -fsS "http://$host/api/state" | jq '.heater | {element_gpio, enabled, heater_on, blower_on, cool_left_s}'
   ```

   `enabled`, `heater_on`, and `blower_on` must all be `false`. `cool_left_s` must be `null`.
   If the pin is already correct, stop here.

5. Send the command for the confirmed element pin. For GPIO0, replace `1` with `0`.

   ```bash
   curl -fsS -H 'Content-Type: application/json' \
     -d '{"cmd":"heater_sensor_map","element_gpio":1}' "http://$host/api/command" -w '\nHTTP %{http_code}\n'
   ```

6. Repeat step 4 to verify the new pin. HTTP 200 means complete. HTTP 202 means pending.
   Keep the unit Off if `element_gpio` is `null` or does not match the confirmed pin.

The device saves the mapping in flash before it applies the change. No restart is necessary.
The mapping survives restarts and factory resets. Settings exports do not include it.
Older firmware ignores the mapping and uses GPIO0 for the element.

## Update

Later builds use the shared update path:

```bash
./tools/build.sh breath
./tools/ota.sh breath panda-breath-red.iot
```

The OTA start forces the heater and the blower off, closes output admission, and restarts after a successful upload.
Wait for the heater and blower to stop before you start an update. Do not repeat an upload whose result is unknown.

## Return to stock

```bash
./tools/restore-stock.sh breath [host]
```

The host defaults to `panda-breath-red.iot`. The script downloads the pinned stock image
`Firmware/1.0.4/panda_breath_v1.0.4.bin` from
`https://raw.githubusercontent.com/bigtreetech/Panda_Breath/76642ab/Firmware/1.0.4/panda_breath_v1.0.4.bin`, checks
its SHA-256 `8123e670122723dd5b9596526923dcaa22b881553d1212be8f6d018f692fd694` and its image header, and only then
contacts the device. It requires `GET /api/info` project `panda_breath_open` on chip `esp32c3`, and an idle heater:

- `GET /api/state` must return `heater.heater_on` false and `heater.blower_on` false. Otherwise the script refuses
  with `ERROR: the heater or the blower is on. Turn the heater off and wait for the blower to stop before a restore.
  Nothing was sent.`
- A missing or unreadable state document is refused with `ERROR: http://<host>/api/state did not return the heater
  state. Nothing was sent.`

The install never writes the partition table, so the restore does not check its layout. The core OTA handler rejects
an image larger than the app slot.

It sends one raw `POST /ota` with the same two headers, then waits up to 300 seconds for a stock identity answer.

- If the wait ends, the script reports `NOT CONFIRMED`. That does not prove a failure. The stock firmware keeps its
  old settings in NVS (decoded records), so it may join another network or open its hotspot
  `Panda_Breath_<MAC>` at `192.168.254.1`.
- If nothing answers, cut mains at the PWR relay, power-cycle the Breath by hand, and check again.
- The script never repeats the upload automatically.

## Recovery

The firmware keeps the stock bootloader, partition table, and NVS. The shared boot guard starts safe mode after
repeated crashes and serves the restricted recovery page. NVS is never erased by the boot guard.

A USB write needs the on-board CH340K bridge, and no USB procedure is documented for this product. A USB write can
erase or replace the bootloader, the partition table, or NVS. It needs a separate approval and its own procedure. Do
not use `idf.py flash` or a generic esptool write from this package.

## Offline tests

```bash
python3 test/tools/test_breath_image.py   # synthetic C3 image rules
bash test/tools/test_breath.sh            # recognition, install, idle gate, and restore behavior
bash test/tools/run.sh                    # the shared offline registry, which includes test_breath.sh
```

The tests use a loopback stock fixture, a stub `curl`, and synthetic images. They do not contact a device, download
the stock file, or prove any hardware behavior.
