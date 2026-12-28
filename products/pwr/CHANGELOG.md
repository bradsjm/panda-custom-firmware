# Changelog

## 0.1.27 (2026-12-28)

Initial GitHub Release for Panda PWR, starting from `main` at `e3b45dd5`.

- Support status: unsupported. Only Panda Status V1 is supported; a GitHub Release is not a support claim.
- Read the [PWR install guide](https://github.com/bradsjm/panda-custom-firmware/blob/main/products/pwr/install/INSTALL.md) before you write to a device.
- Disconnect all AC and USB loads and keep them disconnected until the [G2 bench check](https://github.com/bradsjm/panda-custom-firmware/blob/main/docs/hardware-pwr.md#open-gaps) confirms that the relay stays open during reset.
- No USB recovery file is included. Never use `idf.py flash`.
