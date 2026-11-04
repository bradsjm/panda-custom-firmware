# `status_v2`: next target, documentation only

Status: not supported and not buildable. This directory holds this README only. It has no
`CMakeLists.txt`, no `product.conf`, and no firmware or UI source. `product_list` from `tools/product.sh`
omits it, and `build.sh` rejects it because the product metadata is missing.

`status_v2` is the product slug for the next target. It is not the V1 stock firmware version V2.0.0.

## Evidence rules

- Record one claim with its source, date, and method, marked observed, inferred, or unknown.
- Do not copy V1, P2, Panda Breath, or PWR values, or add guessed values or a speculative template. A
  match with another device is not evidence.
- Do not claim that `status_v2` shares the status light API, settings, or hardware behavior.

## Required evidence

1. **Chip and flash**: chip family, exact part and revision, module marking with a photo or label, flash
   size and bus mode, stock image hash with its method. Secure boot, flash encryption, and eFuse state
   only where the stock boot flow uses them.
2. **Pins and peripherals**: data pins, pixel count, color order, and power limit if the device drives a
   light, button and input pins with stock gestures, and other peripherals with part numbers and buses. Use a
   board measurement or a decoded stock image, not a pin guess.
3. **Stock identity and partitions**: stock project name, version string, SDK or ESP-IDF version, the
   full partition table, the persistent storage layout, the update endpoint, image type, accepted project
   names, and app rollback behavior.
4. **Install and recovery**: first-install path and write targets from stock, stock image URL, version,
   and SHA-256 for return to stock, recovery access, port, backup and restore commands, and a recovery
   test with its result and date.
5. **Hardware validation**: build version and test date, device identity and stock baseline, functions
   checked with observed results and functions not checked, power and current measurements with the test
   setup.

## Current gaps and exit criteria

This repository records no V2 hardware facts yet. The target hardware, partition layout, stock project
name, install path, and recovery path are all open. That is why this directory is documentation only.

`status_v2` can become a build target when the evidence for its supported functions is recorded and the
owner approves the support scope. Open evidence for a function the firmware does not use does not block
that change. The change adds the real entrypoint, `CMakeLists.txt`, `product.conf`, partition table,
`sdkconfig.defaults`, and install files, plus product-local stock tools only for a supported stock
operation. An unsupported stock operation stays unavailable. Do not add a placeholder that writes to the
device.

## Related documents

- [`../status/README.md`](../status/README.md): supported V1 onboarding and build.
- [`../../docs/hardware.md`](../../docs/hardware.md): V1 evidence method and limits. It is not V2 evidence.
- [`../../README.md`](../../README.md): multi-product entry point and product metadata model.
