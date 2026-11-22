# Panda hardware documentation

The `docs/hardware*.md` files are the single source of hardware evidence for this repository. Each device has one
file. This file holds the rules, the checklist, the comparison, and the method that apply to all of them.

| Device | File | Product slug | Repository status |
|---|---|---|---|
| Panda Status V1 | [`hardware-status.md`](hardware-status.md) | `status` | Supported |
| Panda Jetpack v2 | [`hardware-jetpack-v2.md`](hardware-jetpack-v2.md) | `jetpack_v2` | Light firmware, checked on the owner's unit |
| Panda PWR | [`hardware-pwr.md`](hardware-pwr.md) | `pwr` | Complete. Runs on the owner's PWR (owner report, 2026-11-16). |
| Panda Breath | [`hardware-breath.md`](hardware-breath.md) | `breath` | Chamber heater and filter. Auto, On, and Dry control, Bambu printer link, Home Assistant. |

A device file or a mention in these files is not a support claim. Firmware behavior, wire contracts, and install
procedures stay with each product (`products/<slug>/`, `docs/API.md`, `products/pwr/API.md`). They link here for
the evidence.

## Evidence rules

- Record each claim with its source, date, and method.
- Label each claim:
  - **observed**: seen on a device, in tool output, in a capture, or read directly from an image or its strings.
  - **decoded**: read from a stock image by disassembly or from binary data.
  - **inferred**: a conclusion that no measurement or decode shows directly.
  - **unknown**: not established.
  - **owner report**: stated by the device owner.
  - **external**: stated by another project or a vendor document. Name the source and whether it is code or prose
    (for example **DragonBreath code**, **DragonBreath docs**, Manual, Photo).
- Include only directly supported findings. Keep unresolved items in the device file's not-established section,
  separate from confirmed facts.
- Do not copy a value from one device to another. A match between two devices is not evidence for either one. Do
  not add guessed values or a speculative template.
- Do not claim that shared firmware tests, host tests, or another product's hardware checks verify a device.
- Recorded device checks are historical observations of one build. They are not validation of the current version.
- Never commit flash dumps. They hold Wi-Fi passwords, printer access codes, and bind records. The only exception
  is the blanked V1 factory-reset dump named in [`hardware-status.md`](hardware-status.md#device-identity).
- Never record credentials found in a dump or a capture. Public vendor defaults, such as the AP password
  `987654321`, are allowed.

## Required evidence for a new product

Collect this evidence before a product gets a build target:

1. **Chip and flash**: chip family, exact part and revision, module marking with a photo or label, flash
   size and bus mode, stock image hash with its method. Secure boot, flash encryption, and eFuse state
   only where the stock boot flow uses them.
2. **Pins and peripherals**: data pins, pixel count, color order, and power limit if the device drives a
   light, button and input pins with stock gestures, and other peripherals with part numbers and buses. Use a
   board measurement or a decoded stock image, not a pin guess.
3. **Stock identity and partitions**: stock project name, version string, SDK or ESP-IDF version, the
   full partition table, the persistent storage layout, the update endpoint, image type, accepted project
   names, and app rollback behavior.
4. **Install and recovery**: first-install request and write target from stock, stock image URL, version,
   and SHA-256 for return to stock, the slot fallback that works without USB, and a recovery test with its
   result and date. If no USB flash dump is possible, read the partition table, otadata, and chip revision from
   the device with the first installed image.
5. **Hardware validation**: build version and test date, device identity and stock baseline, functions
   checked with observed results and functions not checked, power and current measurements with the test
   setup.

## Device comparison

A summary of the device files. Each value has its evidence and label in the device file.

| Item | Panda Status V1 | Panda Jetpack v2 | Panda PWR | Panda Breath |
|---|---|---|---|---|
| Chip | ESP32-C3 v1.1 | ESP32-C3 v1.1 | ESP32-C2 (ESP8684H) v1.2 | ESP32-C3 |
| Module | ESP32-C3-MINI-1 | Not read | ESP8684-MINI-1-H4 | ESP32-C3-MINI-1-H4X (DragonBreath docs) |
| Flash | 4 MB | 4 MB | 4 MB | 4 MB |
| Stock project | `panda_status` | `panda_jetpack` | `panda_pwr` (1.0.0.1). Factory 1.0.0 is `espnow_example`. | `panda_breath` |
| Stock ESP-IDF | v5.3.1-dirty | v5.1.4-dirty | v5.1.1 | v5.1.4-dirty |
| App slot size | `0x1F0000` | `0x1E0000` | `0x140000` | `0x1E0000` (DragonBreath docs) |
| USB access | WCH USB-serial bridge | None | WCH USB-serial bridge on USB-C | CH340K on USB-C (DragonBreath docs) |
| Stock updater | `POST /ota`, `OTA-Type: ota_fw` | `POST /ota`, `OTA-Type: ota_fw` | `POST /setotadata` | `POST /ota`, `OTA-Type: ota_fw` |
| Stock AP IP address | `192.168.254.1` | `192.168.254.1` | Not recorded. Captive portal redirects to `/config`. | `192.168.254.1` |
| Stock NVS namespace | `app_nvs` | `app_nvs` | `nvs` | `app_nvs` |

Patterns seen across the stock BTT images. Each device file has its own evidence:

- The ESP32-C3 products use the default AP password `987654321`, NVS namespace `app_nvs`, a captive portal with
  `/generate_204`, and a `/ws` WebSocket with `{"<root>": {...}}` messages. PWR also uses `987654321`.
- The ESP32-C3 updaters write only for `OTA-Type: ota_fw`. They select the slot with
  `esp_ota_get_next_update_partition(NULL)` and check no project name, version, or signature in the handler.
- The V1, Jetpack v2, and Panda Breath release images have no secure-boot signature block. On the owner's PWR,
  secure boot and flash encryption are off. App rollback is off where it was checked (V1, Jetpack v2, and PWR).
- Jetpack v2 and Panda Breath have the same partition table offsets and sizes. Panda Status V1 and PWR each have
  their own.
- The V1, Jetpack v2, and Panda Breath release files are app images only. They contain no bootloader and no partition table.

## Analysis procedure

Use this procedure to analyze a stock release image.

1. Install esptool with `uv tool install esptool`.
2. Run `esptool image-info <file>.bin` to get the header, segments, and app description.
3. Run `strings -n 4 -t x <file>.bin` to get strings with file offsets.
4. Find the gzip header `1f 8b 08` in the image and decompress it to get the web UI.
5. Disassemble the IROM and IRAM segments with Capstone (`CS_ARCH_RISCV`, `CS_MODE_RISCV32 | CS_MODE_RISCVC`).
6. Resolve `lui` and `addi` pairs to find code references to strings.

Notes for the procedure:

- Segment data starts 8 bytes after the segment header offset that `esptool image-info` reports. Add 8 to the
  reported file offset before you map an address.
- When the DROM segment is the first segment, its data starts at file offset `0x20`. The DROM virtual address is
  then the DROM load address minus `0x20` plus the file offset. Check the load address for each image.
- Device files add notes for specific images, such as the `gp` value or the UI storage.
