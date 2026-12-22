# Panda Jetpack v2: light firmware

Product status: see the product table in [`../../README.md`](../../README.md). An earlier version was installed and checked on the owner's unit (see "0.2.0 on the device" in [`../../docs/hardware-jetpack-v2.md`](../../docs/hardware-jetpack-v2.md#020-on-the-device)). It runs the same light
firmware and embedded UI as `status`. It has a 12-pixel ring, a separate 4-pixel logo light, Home
Assistant over MQTT, printer status, and network and device settings. It has no audio. The speed for
`speed_fan` comes from the local PWM line on GPIO0.

`jetpack_v2` is the product slug for Panda Jetpack v2. The project is `panda_jetpack_open`. The version
is `PROJECT_VER` in `CMakeLists.txt`.

Build it with `./tools/build.sh jetpack_v2`. The image goes to `dist/jetpack_v2/panda_jetpack_open.bin`.
Install and return-to-stock steps are in [`install/INSTALL.md`](install/INSTALL.md).

## Product facts

| Item | Value |
|---|---|
| Entry point | `main/app_main.c` supplies the `pd_product_t` descriptor and calls `pd_start()`. |
| Started modules | Settings, network, light, printer, Home Assistant, web server, button, and fan. Audio does not start. The boot guard runs as in `status`. |
| Main light | 12-pixel ring on GPIO4, GRB, one chain wired anti-clockwise from the top. The firmware maps logical pixel i to physical pixel (n - i) mod n, so effects run clockwise from the top by default. `reverse` gives anti-clockwise. |
| Logo light | 4 pixels on GPIO5, GRB, one chain. Pixel 0 is on the left. |
| Fan input | GPIO0, input with pull-up, any-edge interrupt. The line is a 200 Hz PWM signal, not inverted, with 3.3 V logic. |
| Button | GPIO9 BOOT, active low. It is not reachable while the unit is installed. |
| Audio | None. The firmware has no music mode or music settings. `GET /api/audio` answers 404. |
| Effects | Main string: `static`, `breathing`, `strobe`, `wave`, `marquee`, `color_cycle`, `rainbow`, `temperature`, `thermometer`, `chase`, `twin_chase`, `rainbow_chase`, `lagoon`, `sunset`, `arcade`, `prism`, and `dual_heat`. No `cylon`. |
| Logo effects | `static`, `breathing`, `strobe`, `color_cycle`, `rainbow`, `match_theme`, `sweep`, and `reveal`. |
| Home Assistant | Base topic `panda_jetpack/<id>`. A main light, printer sensors, a `Logo` light, and a `Logo effect speed` number. |
| Hostname | `pandajetpack`, so `pandajetpack.local`. |
| Setup hotspot | `PandaJetpack-XXXX`, password `987654321`, address `192.168.254.1`. |
| Settings | NVS namespace `psfw`, key `cfg`, as in `status`. Stock `app_nvs` stays unchanged. |
| Partition table | `partitions.csv` is the table read from the owner's unit. It serves build size checks only. Installs never write it. |
| Image limit | `app0` is `0x1e0000` (1966080) bytes, the measured slot size. |

## HTTP routes

The full UI is served at `GET /`. The routes are the shared light routes in
[`../../docs/API.md`](../../docs/API.md), with these product values:

| Route | Behavior |
|---|---|
| `GET /api/info` | Reports `"features":{"audio":false,"logo":true,"ring":true,"diagnostics":true}`. It lists the main effects, the logo effects, and `logo_count` 4. |
| `GET /api/state` | The shared state document with `light.logo_frame` and no `light.mic`. |
| `POST /api/settings` | Accepts `light.logo`. It refuses `light.music`, `light.idle_music`, and `light.mode` `music`. |
| `GET /api/audio` | Answers `404` with `this product has no audio`. |
| `GET /api/diagnostics` | Read-only device report. |
| `GET /api/diagnostics/flash?region=` | Raw bytes of `bootloader`, `partition_table`, or `otadata`. |
| `POST /api/command` | The shared commands in `docs/API.md`. There is no `led_test` command. |

`GET /api/hardware`, the maintenance page, and the `led_test` command are removed. Safe mode uses the
shared recovery page. The ring shows the safe-mode pattern. The logo stays dark.

## Hardware evidence

The Panda Jetpack v2 has no USB access, so install, update, and recovery use only the network OTA path. The access
constraint, the stock image, pin, board, updater, boot, install, and probe evidence, the 0.2.0 check on the owner's
unit, and the device readout are in [`../../docs/hardware-jetpack-v2.md`](../../docs/hardware-jetpack-v2.md). The
evidence rules are in [`../../docs/hardware.md`](../../docs/hardware.md#evidence-rules).

## Related documents

- [`../status/README.md`](../status/README.md): supported V1 onboarding and build.
- [`../../docs/hardware-jetpack-v2.md`](../../docs/hardware-jetpack-v2.md): stock image, pins, board, and device evidence for Panda Jetpack v2, with the open items.
- [`../../README.md`](../../README.md): multi-product entry point and product metadata model.
