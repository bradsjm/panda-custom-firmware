# Install and use the Panda Breath probe firmware

**Scope.** These steps apply to the `breath` product only: an ESP32-C3 Panda Breath chamber heater and filter running
the probe firmware. The probe reports hardware facts and runs bounded manual output tests. It is not a
thermostat, it has no printer link, and it has no Home Assistant heater entity. This directory is not a support claim
for chamber-heater control. The wire contract is [`../API.md`](../API.md); the hardware evidence and its labels are in
[`../../../docs/hardware-breath.md`](../../../docs/hardware-breath.md).

## Status

- The probe firmware has not run on a device. No check of the SSR, the blower, the thermistors, or the bootloader ran
  for this build.
- The heater active level is **inferred**. GPIO18 as the heater output is also inferred. The SSR may react to the
  opposite level or not at all. Keep the external mains cut-off within reach at every output test.
- The stock firmware writes no project check in its OTA handler (decoded). The image checks in the install script are
  therefore the only guard against a wrong image.
- Whether the retained stock bootloader loads this newer application is not established. First boot is an explicit
  hardware gate, not a validated result.

## Safety

**External mains cut-off.** The relay of the Panda PWR at `panda-pwr-red.iot` supplies mains to both the Breath and the
printer. Cut that relay to remove mains from the heater. **The printer also stops when you cut it.** Check that no
print runs before you cut the relay. Reach the relay control through its own interface first, so that you can cut
mains independently of this computer and of the Breath.

The probe firmware and its scripts never contact, query, or operate that PWR. They print the procedure only.

If heating, airflow, or an LED differs from the commanded state, cut mains at that relay. Do not wait for a command
or a timeout. A welded SSR, a CPU lockup, and power loss are outside the firmware's control.

## Before you start

1. Check that no print runs.
2. Confirm that the relay control at `panda-pwr-red.iot` works from a second device.
3. Get the approval of the device owner for the write. A script that exists is not an approval to run it.
4. Build the image with `./tools/build.sh breath`. The image must be at most 1966080 bytes (`0x1E0000`).
5. Do not open the stock web UI and start a heater, filter, or drying run during the install.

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

- Do not send a reset command. The probe firmware exposes none for this purpose.
- Check `http://<host>/api/info`. Only the open firmware answers it.
- If nothing answers, cut mains at the PWR relay and power-cycle the Breath by hand.
- When it starts, look for the setup hotspot `PandaBreath-XXXX`. The probe imports no stock Wi-Fi credentials, so it
  may not join your network until you set it up.

Finish the setup flow so that the device joins your network. The setup flow stores the core Wi-Fi settings. There
is no probe page.

## Probe procedure

Follow this order. The external cut-off must be available at every step.

1. **Check that no print runs.** The relay also powers the printer.
2. **Identify the PWR relay** at `panda-pwr-red.iot` as the external mains cut-off.
3. **Verify that you can reach that relay control independently.**
4. **Install the probe firmware** with the first-install command above.
5. **Collect the read-only report.** It performs GET requests only:

   ```bash
   products/breath/tools/report.sh panda-breath-red.iot
   ```

   The report prints the boot, partition, security, strap, button, ADC, zero-cross, output, and NVS inventory fields
   of [`../API.md`](../API.md). It prints no credential value: `wifi_info`, `bambu_mqtt_info`, and `ha_mqtt_info`
   appear by type and length only.

6. **Review the pin, ADC, strap, and boot evidence.** Keep the labels: heater level `inferred`, sensor roles
   `inferred`, zero-cross input `decoded`, buttons `inferred`. Record the actual partition rows, the security flags,
   and the chip revision. Do not treat a decoded or inferred value as a measurement of this board.

7. **Run each LED test separately.** Start with GPIO4, then 5, 6, and 21. Use 1000 ms:

   ```bash
   curl -sS -X POST http://panda-breath-red.iot/api/command \
     -H 'Content-Type: application/json' -d '{"cmd":"probe_led","gpio":4,"duration_ms":1000}'
   ```

   Record which physical LED lights for each GPIO. Repeat with the other pins, one at a time.

8. **Run the blower test and observe airflow.** Use 5000 ms:

   ```bash
   curl -sS -X POST http://panda-breath-red.iot/api/command \
     -H 'Content-Type: application/json' -d '{"cmd":"probe_blower","on":true,"duration_ms":5000}'
   ```

   The blower is on or off only. The report shows `zero_cross` statistics, which indicate whether the mains input
   reaches the optocoupler.

9. **Run one explicitly requested heater pulse.** Use the shortest useful duration first, for example 1000 ms:

   ```bash
   curl -sS -X POST http://panda-breath-red.iot/api/command \
     -H 'Content-Type: application/json' -d '{"cmd":"probe_heater_pulse","duration_ms":1000}'
   ```

   The pulse lasts at most 120 s. Add `"target_c": 60` to end it when the element estimate reaches 60 °C. The blower
   turns on 500 ms before the pulse and runs 30 to 300 s after it, until both estimates are at or below 40 °C. The
   pulse aborts at an estimated 80 °C on either thermistor, using the strap reference (82 kΩ on the observed unit), or
   at any thermistor fault or stale sample. One pulse is allowed per boot, and an aborted pulse stays consumed. A rejected request does not
   consume the allowance.

   If the element heats when no pulse runs, or does not heat during a pulse, cut mains at the PWR relay. Record the
   observed behavior and do not repeat the pulse until the active level is established.

   `probe_stop` stops the heater and the LEDs. The required heater post-run continues:

   ```bash
   curl -sS -X POST http://panda-breath-red.iot/api/command \
     -H 'Content-Type: application/json' -d '{"cmd":"probe_stop"}'
   ```

10. **Collect the final report.** Run `report.sh` again and save both reports. The difference shows the observed
    edges, ADC ages, output outcomes, and stop reasons.

Do not use a reboot as an automatic way to get another pulse. A reboot permits another manual pulse, and the
procedure must not rely on that.

## What the install changes

- It writes one application image through the receiver's OTA implementation. That implementation writes the inactive
  app slot and selects it.
- It does not write the bootloader, the partition table, or `otadata` directly.
- It keeps NVS, including the stock namespaces and records. The probe does not import the stock Wi-Fi, printer, or
  broker credentials. It reads the credential records by length only.
- It does not mount or write the `spiffs` partition.
- No rollback is configured. The other slot keeps the previous image until the next update writes it. The shared
  boot guard can enter safe mode after repeated crashes. It never erases NVS.

## Update the probe

Later probe builds use the shared update path:

```bash
./tools/build.sh breath
./tools/ota.sh breath panda-breath-red.iot
```

An update during an active output test is not part of this procedure. Wait for `outputs.state` to be `idle`.

## Return to stock

```bash
./tools/restore-stock.sh breath [host]
```

The host defaults to `panda-breath-red.iot`. The script downloads the pinned stock image
`Firmware/1.0.4/panda_breath_v1.0.4.bin` from
`https://raw.githubusercontent.com/bigtreetech/Panda_Breath/76642ab/Firmware/1.0.4/panda_breath_v1.0.4.bin`, checks
its SHA-256 `8123e670122723dd5b9596526923dcaa22b881553d1212be8f6d018f692fd694` and its image header, and only then
contacts the device. It requires:

- `GET /api/info` project `panda_breath_open` on chip `esp32c3`.
- A readable `GET /api/probe` partition report with `matches_expected` true and the app slots `app0` at `0x10000`
  with `0x1E0000` bytes and `app1` at `0x1F0000` with `0x1E0000` bytes.
- `outputs.state` `idle` with the heater and blower not commanded on.

It sends one raw `POST /ota` with the same two headers, then waits up to 300 seconds for a stock identity answer.

- If the wait ends, the script reports `NOT CONFIRMED`. That does not prove a failure. The stock firmware keeps its
  old settings in NVS (decoded records), so it may join another network or open its hotspot
  `Panda_Breath_<MAC>` at `192.168.254.1`.
- If nothing answers, cut mains at the PWR relay, power-cycle the Breath by hand, and check again.
- The script never repeats the upload automatically.

## Recovery

The probe keeps the stock bootloader, partition table, and NVS. The shared boot guard starts safe mode after repeated
crashes and serves the restricted recovery page.

A USB write needs the on-board CH340K bridge, and no USB procedure is documented for this probe. A USB write can
erase or replace the bootloader, the partition table, or NVS. It needs a separate approval and its own procedure. Do
not use `idf.py flash` or a generic esptool write from this package.

## Checks after a restore

- `GET /` returns the stock page. `GET /api/info` returns a redirect on stock firmware (observed 2026-11-21).
- The stock firmware serves its own UI, printer link, and heater control again.
- The probe report is absent.

## Offline tests

```bash
python3 test/tools/test_breath_image.py   # synthetic C3 image rules
bash test/tools/test_breath.sh            # recognition, install, restore, and report behavior
bash test/tools/run.sh                    # the shared offline registry, which includes test_breath.sh
```

The tests use a loopback stock fixture, a stub `curl`, and synthetic images. They do not contact a device, download
the stock file, or prove any hardware behavior.
