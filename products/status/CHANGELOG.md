# Changelog

## 0.8.1 (2026-12-28)

Initial GitHub Release for Panda Status V1, starting from `main` at `e3b45dd5`.

- Support status: supported.
- Read the [Status V1 flashing guide](https://github.com/bradsjm/panda-custom-firmware/blob/main/products/status/install/FLASHING.md) before you write to a device.
- First install over Wi-Fi requires stock firmware V2.0.0.
- Never use `idf.py flash`, because it overwrites the bootloader and partition table.
- The stock bootloader has rollback disabled; recovery from a failed boot requires USB.
