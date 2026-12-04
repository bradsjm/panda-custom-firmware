# Panda PWR hardware and stock firmware

**Scope.** This file covers the Panda PWR (`pwr`, FCC ID `2BAS6-PANDAPWR`, ESP32-C2) and its stock firmware. Its values
do not apply to any other device, including the Panda PWR V2 board, Panda Status V1, Panda Breath, and `jetpack_v2`.
Rules that apply to every device are in [`hardware.md`](hardware.md), including the
[evidence rules](hardware.md#evidence-rules). The firmware of this repository is in
[`products/pwr`](../products/pwr/README.md).

The sections below record the stock firmware analysis and the device checks from 2026-11-04 and
2026-11-05. They are historical evidence from the vendor images and the owner's unit. They are not
results of this firmware. Each finding states whether it was observed on the owner's unit, read from
a vendor image, or inferred.

## Sources

| Source | Content |
|---|---|
| [bigtreetech/PandaPWR](https://github.com/bigtreetech/PandaPWR) | Firmware images, `pwr_api.md`, user manual, MQTT variant notes |
| [bigtreetech/PandaTouch](https://github.com/bigtreetech/PandaTouch) | Panda Touch firmware images, used for the other side of the link |
| [BTT wiki: Panda PWR](https://global.bttwiki.com/Panda%20PWR.html) | Product specification and bind procedure |

No vendor source code is published. The firmware findings come from image headers, strings, the HTTP URI
table, and disassembly of stripped images.

## Hardware

| Item | Value | Evidence |
|---|---|---|
| Module | ESP8684-MINI-1-H4 | Manual, wiki |
| Chip | ESP32-C2 (ESP8684H), revision v1.2, 26 MHz crystal. Secure boot and flash encryption off. | `esptool chip-id` on the owner's unit. Crystal and security state observed. |
| Flash | 4 MB, GigaDevice (`c8`/`4016`), DIO, 60 MHz | `esptool flash-id` |
| Radio in use | 2.4 GHz Wi-Fi only | Manual, wiki, firmware |

The chip supports BLE. No published or installed PWR firmware enables it.

### Board, from FCC ID `2BAS6-PANDAPWR`

The FCC filing (granted Aug 20 2024, test report BCTC2406762225E) has internal photos and ratings.
Part markings below are read from those photos.

| Function | Part or value | Evidence |
|---|---|---|
| Rating | Input AC 100–240 V. IEC-C13 output 100–220 VAC, rated load current 9 A. USB-A 5 V 1.5 A, two ports. USB-C input 5 V. The FCC test report states "AC 100-240V 50/60Hz 3A"; the manual's 9 A is the load rating. | Manual v1.01, test report |
| AC inlet | IEC panel socket | Photo |
| AC switching | Songle `SRD-05VDC-SL-B` relay, 5 V coil, contacts 10 A 250 VAC | Photo |
| Protection | Glass fuse, `T2A 250V` fuse, X capacitor, Y capacitor, common-mode choke | Photo |
| 5 V supply | Hi-Link `HLK-20M05`, 100-240 VAC in, 5 V 4 A (20 W) out | Photo |
| Voltage sensing | `ZMPT107-1` voltage transformer | Photo |
| Current sensing | Not identified. A yellow EE-core transformer sits next to the inlet. | Photo |
| Metering IC | HLW8110 command set and register map. See [Power metering](#power-metering). The part marking is not read. | Disassembly |
| USB serial | WCH bridge. The host shows `/dev/cu.wchusbserial*`. A 10-pin package next to the USB-C port fits a CH340K. | Host port name, photo |
| USB-C | 5 V input, firmware flashing, factory reset | Manual, test report |
| USB1 | USB-A 5 V, switched by firmware | Manual |
| USB2 | USB-A 5 V, always on. It can power a Panda Touch. | Manual |
| Button | One `Bind` key | Manual |
| Indicator | One multicolor LED: blue, green, red | Manual |
| Expansion | 4-pin header next to the module, function not known | Photo |
| Antenna | PCB antenna on the module, 1 dBi peak | Test report |

### GPIO and bus pins

| Function | Pin or bus | Detail | Evidence |
|---|---|---|---|
| AC relay | GPIO7 | Active low. Songle SRD-05VDC-SL-B. | Decoded from `gpio_config` in the 1.0.0.1 image, FCC photo |
| USB1 switch | GPIO18 | Active high | Decoded from `gpio_config` in the 1.0.0.1 image |
| Button | GPIO10 | Input with the internal pull-up, active low, sampled every 1 ms by the stock firmware (hold marks 0.8, 2, 5, 8 s). The pressed level is decoded, not measured (gap G12). The stock button path has no debounce and no 3 s or 8 s gesture. | Decoded (phase 5). The first decode from `gpio_config` read the button as GPIO6 (input). That decode was wrong. |
| GPIO6 | Not the button | The stock firmware writes the relay (GPIO7) only after a level change on GPIO6 with mains in range (45 to 65 Hz, at least 10 V). Probably a mains zero-cross or feedback input (inferred). The stock relay write is therefore synchronized to GPIO6 edges. | Decoded, role inferred |
| Meter | UART1, TX GPIO2, RX GPIO3 | HLW8110 command set, 9600 8E1 | Decoded |
| Status LED | GPIO4 | One WS2812-style RGB pixel through SPI2 (MOSI only, 6 MHz, one SPI byte per LED bit: `0xF0` for one, `0xC0` for zero), colour order G, R, B. Colour hook at 0x4200b93a, 24 SPI bytes per pixel. | Decoded from the stock colour hook (it sends the channels green, red, blue). The part is inferred. Gap G1 |

Button actions from the manual (labels below are manual unless marked decoded):

- Hold about 3 s: bind mode, blue pulse. Decoded: the firmware threshold is a 2 s hold. At that count
  (`FUN_ram_420073e4`, counter 2000 ms) the loop sets event-group bit 0x01, and `com_task` injects link event 0
  through `FUN_ram_4200a5ba`. The manual rounds this to about 3 s.
- Double-click: switch the 220 V output on.
- Hold about 8 s: factory reset, red pulse.

LED states from the manual: blue for LAN standalone, blue pulse for bind search, green for a working
Touch link, green flashing for a Touch link error, red pulse for factory reset.

### Power metering

Decoded from the 1.0.0.1 image. Register names follow the HLW8110 register map. The map was not
checked against a datasheet in this repository.

UART1 runs at 9600 baud, 8 data bits, even parity, 1 stop bit. TX is GPIO2 and RX is GPIO3. Each write
frame is `A5`, the register address with bit 7 set, the data, and a checksum that is the inverted byte
sum. The driver uses these special commands: `E5` to enable writes, `DC` to disable writes, `5A` to
select current channel A, and `96` to reset the chip.

Initialization writes these values, then reads them back:

| Register | Value |
|---|---|
| `0x00` SYSCON | `0x0A04` |
| `0x01` EMUCON | `0x0181` |
| `0x13` EMUCON2 | `0x046D` |
| `0x1D` | `0x3219` |
| `0x40` IE | `0x4680` |

The driver reads each factory coefficient once and keeps it in RAM. The coefficients are `0x70`
RmsIAC, `0x72` RmsUC, `0x73` PowerPAC, and `0x76` EnergyAC. The firmware has no user calibration
value in NVS or in an HTTP route.

Conversion as executed:

| Quantity | Formula | Unit |
|---|---|---|
| Voltage | `RmsU(0x26) × RmsUC / 2^22 / 0.51 / 100` | V |
| Current | `RmsIA(0x24) × RmsIAC / 2^23 / 1000` | A |
| Active power | `PowerPA(0x2C) × PowerPAC / 2^31 / 0.51` | W |
| Energy step | `Energy_PA(0x28) × EnergyAC / 2^29 / 0.51` | kWh |
| Frequency | `3579545 / (8 × Ufreq(0x23))` | Hz |

Notes:

- `0.51` is the only board constant. It scales the voltage channel, so it also scales power and energy.
  The current formula has no board constant.
- A 24-bit reading with bit 23 set returns 0 V or 0 A. Power uses the absolute value of the signed
  32-bit register.
- The code also multiplies by 1000 and divides by 1000 in each path. These steps cancel.
- The energy formula has no HFConst factor. It is correct only when HFConst is the chip default. The open firmware
  reads register 0x02 at init and turns energy counting off for any other value.
- The decode says the driver adds an energy step to a running total when the step is at least 0.001 kWh, then
  clears the chip counter. This conflicts with the datasheet: the stock EMUCON2 `0x046D` has `EPA_CA` set, so
  reading `Energy_PA` does not clear it, and the register is read-only. The decoded "clear" probably refers to the
  stock RAM accounting or to `PFCnt_PA`; that is an inference. The open firmware treats the counter as free-running
  (datasheet EMUCON2 bit 10). A bench read of register 0x28 twice settles it (gap G16).
- Register 0x1D (0x3219) selects the INT1 and INT2 pin functions (INT1 voltage zero-crossing, INT2 PFB pulse). IE
  0x4680 enables overload and overcurrent interrupts, but the threshold registers 0x19 to 0x1C keep the disabled
  value 0xFFFF, and the HLW8110 (SOP-8) has no INT pins.
- The NVS key `power` holds a 4-byte float. The observed value 0.00213 matches an energy total in kWh.
  This is inferred.

### Panda PWR V2

FCC ID `2BAS6-PANDAPWRV2` (granted Jul 3 2026) is a different board. It has a separate small control
PCB with an Espressif module, USB-C, USB-A, and an 8-pin connector to the power board. Its test report
covers BLE and 2.4 GHz Wi-Fi. The declaration letter says that `BIQU Panda PWR V2`, `BIQU Panda PWR`,
and `BIQU PopPWR` are the same hardware under this ID. These notes do not apply to V2. A V2 firmware
can use BLE.

## Firmware images

| Image | Project | Build | IDF | Notes |
|---|---|---|---|---|
| `Firmware/1.0.0` | `espnow_example` | Oct 15 2024 | v5.1.1 | ESP-NOW, mDNS, `/get_power`, `/cmd` |
| `Firmware/1.0.0.1` | `panda_pwr`, `V1.0.0.1` | Jan 13 2025 | v5.1.1 | Fixes Wi-Fi scan retry and the NVS magic check. |
| `Beta/1.0.1_beta1` | `panda_pwr`, `V1.0.1 beta1` | Jan 14 2025 | v5.1.1 | Same code line as 1.0.0.1 |
| `pwr_mqtt_broker/01.00.02.05` | `panda_pwr` | not set | v5.3.3 | MQTT client. No ESP-NOW, no mDNS, no `/cmd`. Do not assume Panda Touch support. |

## Flash layout of the owner's unit

Observed on 2026-11-04 with read-only `esptool` commands.

| Name | Offset | Size | Content |
|---|---|---|---|
| `nvs` | `0x9000` | `0x5000` | Settings, bind record, PHY calibration |
| `otadata` | `0xe000` | `0x2000` | Sequence 2 in the second sector, so `app1` boots |
| `app0` | `0x10000` | `0x140000` | Factory V1.0.0 (`espnow_example`, Aug 20 2024). It is not the repository 1.0.0 image. |
| `app1` | `0x150000` | `0x140000` | V1.0.0.1. The first 794,624 bytes equal the published image. |
| `spiffs` | `0x290000` | `0x170000` | Not read |

Boot chain (2026-11-05 spike report `boot.md`, not in the repository): security features off, otadata honoured,
app rollback off. An ESP-IDF 5.5.5 app should boot in either slot (inferred: format check, not flashed).

The PWR offsets differ from V1. Do not apply the V1 procedures in `products/status/install/FLASHING.md`.

## Network interfaces

### SoftAP and captive portal

The SoftAP SSID is `PandaPWR_` plus five random capital letters. The default password is `987654321`
in every image. A captive portal redirects to `/config`.

### mDNS

Version 1.0.0.1 advertises `pwr_<mac12>.local` with service `_http._tcp`. `<mac12>` is the STA MAC in
lowercase hex without separators. The factory `app0` build of Aug 20 2024 has no mDNS.

### HTTP

URI table in the 1.0.0.1 image:

| Method | Path | Purpose |
|---|---|---|
| GET | `/` | Web UI |
| GET | `/config` | Network setup page |
| GET | `/generate_204` | Captive portal probe |
| GET | `/getaplist` | Wi-Fi scan list |
| GET | `/get_state` | JSON: firmware version, SoftAP, STA IP |
| GET | `/update_ele_data` | JSON: voltage, current, power, energy, switch and countdown state |
| GET | `/get_power` | Binary status frame |
| POST | `/set` | Form body, for example `power=1&usb=0` |
| POST | `/setotadata` | OTA upload |
| POST | `/cmd` | Binary command frame. The reply is `pwr_ok` or `pwr_failed`. |

`pwr_api.md` documents `/set`, `/update_ele_data`, and the `/get_power` frame. `/cmd` is not documented.

### Binary frame

Confirmed in the frame builder and parser:

```
AA | cmd | len | data[len] | CRC16 lo | CRC16 hi | 5A | A5
```

- The total length is `len + 7`.
- The CRC16 covers `cmd`, `len`, and `data`.
- The parser rejects a bad head, bad tail, bad CRC, or `cmd > 8`.
- `cmd = 1`, `len = 0x3C` is the status frame described in `pwr_api.md`: IP string, voltage, current,
  power, energy, and frequency as 32-bit floats, then switch and auto-off state.
- The CRC is CRC-16/MODBUS (init `FFFF`, reflected polynomial `A001`), sent low byte first. It
  reproduces the `pwr_api.md` example, and all 141 Touch frames in the emulator test used this order.
  The stock code computes a byte-swapped value and writes its high byte first; the wire result is the same.
- Commands 2 to 5 and 8 are decoded. See the [Panda Touch link](#panda-touch-link) section below.

## Panda Touch link

### Summary

The Panda Touch link uses ESP-NOW over Wi-Fi. It does not use Bluetooth, BLE pairing, or NFC.

- The installed images, the published PWR images, and Panda Touch 1.0.7.3 contain no BLE host stack.
  NimBLE, Bluedroid, GAP, GATT, and HCI strings are all absent.
- The `bt_*` strings in these images are RF PHY calibration names. Every ESP32 image has them.
- The bind captures on 2026-11-05 show only ESP-NOW frames between the two devices.

"Place the Touch on the casing" is a user instruction. Neither firmware has a proximity or RSSI check
that this analysis found.

### Keys

Both firmwares contain the same fixed 16-byte ESP-NOW keys as strings:

- The PMK goes to `esp_now_set_pmk()` at startup.
- The LMK is copied into the peer entry when a peer is added.

Every PWR and every Panda Touch uses the same values. The link is encrypted with CCMP. It is not
authenticated per device: a device that knows the constants can join.

### Bind sequence

Observed on 2026-11-05 with a passive ESP32-S3 sniffer.

| Step | Frame | Protected | Size |
|---|---|---|---|
| 1 | PWR to broadcast: 01/01 bind advertisement, one every 200 ms while the country channels are swept in ascending cyclic order, for 20 s from the 2 s hold (decoded). A fixed channel therefore sees one every nchan x 200 ms: 2.2 s for 11 channels. | No | 132 B frame, 89 B ESP-NOW body |
| 2 | Touch to PWR: 00/01 connect request. The 802.11 receiver address is broadcast; the ESP-NOW transport destination is the PWR STA MAC (decoded). | No | 55 B frame, 12 B body |
| 3 | PWR to Touch: 04/04 hello, every 200 ms until the record arrives (decoded) | Yes | 71 B |
| 4 | Touch to PWR: 04/04 credential record | Yes | 174 B, the largest frame seen |
| 5 | Periodic traffic starts | Yes | See below |

Plaintext bodies:

- Advertisement: `01 01 e1 ce 0f`, six `ff` bytes, `4d`, then the 77-byte body. The `ff` bytes match an empty
  peer MAC. The body is a count, up to ten deduplicated Touch MACs, and a zero remainder; it is all zero when the
  window opens and grows when a Touch sends a 00/01 with first body byte 1 (decoded).
- Reply: `00 01 e0 d8 01`, the PWR STA MAC, `00`. The reply names the PWR that it accepts. The PWR requires the
  ESP-NOW transport destination and envelope bytes 5 to 10 to equal its own station MAC; a broadcast transport
  destination is rejected (decoded).

Both bodies use a 12-byte header: type, state, recipient magic (`E0` PWR, `E1` Touch), sender class
(`CE` PWR, `D8` Touch), flags, destination MAC, body length. The full message sequence is in
the [Panda Touch link](#panda-touch-link) section above. A clean-room emulator confirmed it against the owner's
Touch on 2026-11-05. The 20 s window is decoded from the state-1 timeout (`+0x30` = 20000 ms from the trigger);
the capture's roughly 5 s is the operator delay before the Touch answered.

After step 2, the CCMP packet number of both devices restarts at 1. Before the bind they were at 143 and
597. A packet number restart occurs when a new peer security association is created, so the bind
recreates the encrypted link.

The 174 B frame carries the Touch Wi-Fi details: a 12-byte header and a 103-byte body (SSID field 33 bytes,
password field 65 bytes, a 32-bit value at offset 104 with no decoded reader, and the station channel in
byte 108). Decoded from the stock image and the Touch image, and confirmed by size in the emulator test.

### Steady-state traffic

| Direction | Size | Interval | Probable content |
|---|---|---|---|
| PWR to Touch | 138 B | 1.01 s | Status frame (`cmd = 1`, 60 data bytes) |
| PWR to Touch | 71 B | about 5 s | Keepalive: header type `08`, empty body |
| Touch to PWR | 78 B | 1.01 s | Status poll: cmd 1 frame |
| Touch to PWR | 71 B | about 6.7 s | Keepalive: header type `08`, empty body |

Encrypted messages add 16 bytes to the 43 bytes of plaintext overhead.

All steady-state frames are CCMP-protected. The PWR advertisement appeared on channel 3 in one capture
and on channel 1 in the successful capture. Decoded: during bind the link sets the next country channel
(`esp_wifi_set_channel(schan + k)`, ascending cyclic) before each 200 ms advertisement, so a capture sees
different channels. Outside bind there is no channel stepping. Byte 108 of `esp_bind` is the station
channel: the Wi-Fi init applies it with `esp_wifi_set_channel` and stores the same value as the link's
current channel (`0x42004d58`). The link therefore follows the Touch Wi-Fi channel; this is decoded, not
inferred.

## NVS records

Namespace `nvs`, observed on the owner's unit. Wi-Fi driver settings are not stored (`WIFI_STORAGE_RAM`).

| Key | Size | Content |
|---|---|---|
| `esp_bind` | 109 B | Peer MAC (0-5), SSID field 33 B (6-38), password field 65 B (39-103), 32-bit value at 104 (no decoded reader), station channel at 108 |
| `pwr_config` | 20 B | Switch and mode settings, then two 32-bit countdown values (60 s default) |
| `power` | 4 B | Relay or energy state |
| `wifi_ap` | 98 B | SoftAP SSID and password |
| `magic` | 4 B | `0xbeaf5aa5` NVS format marker. Written by the 1.0.0.1 code. Not seen in the dump. |

Notes:

- The `esp_bind` strings are the Wi-Fi SSID and password from the Touch, decoded: the record apply copies them to
  the station configuration (`FUN_ram_4200478a`), and the cmd 8 handler writes both fields into the same blob
  (`FUN_ram_42004984`). The layout inference and the decoded writers agree.
- The default `esp_bind` has MAC `ff:ff:ff:ff:ff:ff` and channel byte 1.
- Byte 108 is the station channel, not a bind flag. The Wi-Fi init applies it with `esp_wifi_set_channel` and copies
  it to the link's current channel. Unbind resets it to 1. The observed value 2 on a bound unit and 1 after an unbind
  agree with that role; the binding state itself lives in link RAM, not in this byte.
- `pwr_config` byte 2 changed from 1 to 2 at that bind. The phase 5 decode shows that this byte is the stock countdown
  control (1 run, 2 pause by the Touch, 3 pause by the web), set by cmd 2 selector 2. The earlier reading as a work mode
  was an inference; the Touch showed no difference for it.
- NVS keeps erased copies of older records. A flash dump can expose earlier Wi-Fi passwords.

## Device access on the owner's setup

- The PWR USB serial adapter appears on the remote USB host as `/dev/cu.wchusbserial11320`. The V1
  Status unit used the same port name. Run `esptool chip-id` before any other command. ESP32-C2 is PWR.
  ESP32-C3 is V1.
- The open firmware prints its console on UART0 at 74880 baud. Open the port with DTR and RTS low, or the bridge resets
  the chip (observed 2026-11-25 with pyserial). An earlier check saw no output at 74880 or 115200 baud after a reset.
- The development ESP32-S3 sniffer was on `/dev/cu.usbmodem111401`. The sniffer source is not in this
  repository.
- All PWR checks used read commands only: `chip-id`, `flash-id`, and `read-flash`.
- Do not commit PWR flash dumps. They contain Wi-Fi credentials and bind records.

## Sniffer method

To repeat the capture:

1. Put a spare ESP32 in Wi-Fi promiscuous mode with the management-frame filter.
2. Keep action frames (`0xd0`) whose source or destination is the PWR or Touch MAC. Count other ESP-NOW
   frames without logging them.
3. Keep protected frames of the two devices. In a protected frame, the ESP-NOW header is encrypted and
   is not at offset 24.
4. Hop channels 1 to 13 at 250 ms until the first match, then hold the channel. The link channel is not
   known in advance.
5. Unbind on the Touch, open Add Panda PWR, then hold Bind on the PWR for about 2 s (the decoded threshold; the
   manual says about 3 s).

Keep the sniffer near both devices. A capture held on channel 3 saw the advertisement but no Touch
reply, and that bind did not complete. The cause was not isolated.

## Recorded firmware runs

- 2026-11-15: runs of the open firmware on the owner's PWR with no load, including a USB install, boot guard and
  safe-mode checks, and the `ps_ha` stack measurement. Details are in
  [Open gaps](#open-gaps) (G22, G23).
- 2026-11-25: OTA with `CONFIG_SPI_FLASH_AUTO_SUSPEND=y` and the Wi-Fi IRAM options off failed on 0.1.16 and 0.1.17
  with "upload timed out", also at 32 KB/s. Ping loss during the upload was 68% (observed, ping from the LAN).
  0.1.18 (auto-suspend off, Wi-Fi IRAM options on) passed OTA, but the lifetime heap minimum fell to 6.8 KB and HA
  discovery failed at boot (observed, UART0 at 74880 baud). 0.1.19 (auto-suspend off, Wi-Fi IRAM options off) passed
  5 of 5 back-to-back OTAs at about 22 s each, with a 18 KB heap minimum and no discovery failure (observed).
- 2026-11-16: the firmware runs on the owner's PWR, and the owner considers it complete (owner report). The build
  version and whether a mains load was connected are not recorded.

## Open gaps

Moved from the deleted PWR design document section 17. Only the rows that are still open are kept;
rows marked Resolved in that section are dropped. Labels follow [hardware.md](hardware.md#evidence-rules).
Rows without a label are open and not established.

| ID | Gap | Blocks | Next step |
|---|---|---|---|
| G1 | Decoded and implemented, unverified on hardware. Stock drives GPIO4 as a WS2812-style pixel through SPI2: MOSI only, 6 MHz, one SPI byte per LED bit (`0xF0` one, `0xC0` zero), 24 bytes per pixel in the order G, R, B (colour hook at 0x4200b93a). The stock decode report's "three SPI bits per LED bit" is wrong: the loop writes one byte per bit. Open: the real LED part and colour order, and the brightness on the board. | Indicator | Look at the LED while the firmware shows each state, with no mains load |
| G2 | Relay state during reset and boot ROM. | R1 | Bench check with the relay load disconnected |
| G3 | Status byte 0 bit meaning. Bit 0 = relay worked in the test. Bits for other states are not known. | Exact stock parity | Compare against the stock PWR with the Touch |
| G4 | C2 runtime heap. | R7 | Phase 3 feasibility gate, on an ESP32-C2 development board or the PWR with approval |
| G5 | Meter accuracy. | R5 | Compare with a reference meter |
| G6 | NVS free space with stock records. | R9 | Read-only NVS page statistics from the existing dump method |
| G8 | IDF 5.5.5 app boot under the stock bootloader. | R10 | First bench install |
| G11 | Partly resolved 2026-11-05 (decoded): channel stepping found the Touch on channel 1. S3 bench (observed): sweep mode bound with one accept (first bind, credentials saved), and the station-kept mode bound with one accept. Bind from hotspot mode with no saved network is the first-bind case. Open: repeat on the real PWR. | Pairing UX | Repeat on the real PWR |
| G12 | Decoded, bench check pending. The user button is GPIO10: an input with the internal pull-up, sampled every 1 ms, active low (stock hold marks 0.8, 2, 5, and 8 s). GPIO6 is probably a mains zero-cross or feedback input (inferred), and the stock relay write waits for a GPIO6 edge; this firmware does not use GPIO6. Implemented on GPIO10 with the button gestures in `pwr_button_logic.h`. Open: the pressed level on the board, the role of GPIO6, and the stock GPIO10 boot flag. | Button | Read GPIO10 with the stock firmware, pressed and released, with no mains load |
| G14 | Open (formula ambiguous). The checksum is register 0x6F, two bytes, read-only, seed 0xFFFF over the coefficient registers 0x70 to 0x77 (datasheet EN REV 1.00 section 9.6.4, CN REV 2.0 section 8.7.4). The vendor text disagrees with itself: the CN formula masks 8 bits and lists RmsUC twice and no PowerPBC; the EN formula takes the low two bytes. The driver checks the four coefficients for zero only. | Meter self-check | Bench: read 0x70 to 0x77 and 0x6F once and test the candidate formulas offline |
| G15 | Station behavior while the firmware steps channels for binding, and the access-point selection on a multi-AP network (see the [Panda Touch link](#panda-touch-link) section). S3 bench (observed): with two access points of the same name, the station chose the one on the Touch channel after a restart, and the sweep mode bound with the hotspot on. Conflict, hold, and roam recovery were not exercised. | Pairing, link after roam | Bench test of conflict, hold, and roam on the real PWR |
| G16 | Decoded from the datasheet; bench confirmation open. `Energy_PA` is 24-bit unsigned, and EMUCON2 bit 10 `EPA_CA` selects clear-on-read. The stock value `0x046D` sets it, so the counter is free-running and production uses the running mode. Re-init rebase, backward-step handling, and an HFConst check guard the total. Still to confirm on a device: read 0x28 twice 5 s apart with and without a small load. Reverse-power behavior (`Pmode` 00) is inferred from the register text, not measured. | Energy correctness | Bench read of 0x28 as described |
| G17 | Wi-Fi responsiveness during OTA and NVS writes with Wi-Fi code out of IRAM. | R7 configuration | Feasibility gates 1 and 2 |
| G18 | A failed off write with `relay_boot: last` can restore on after a crash. The firmware writes the immediate off, the off record before the command result, `power.relay_persist_ok`, and the 5 s retry. The restore-on risk remains. | R1 with `last` | Decide whether a second record or a different default is needed after bench tests of NVS write failures |
| G21 | Trip-to-flash window: a power cut between the relay switching off and the lockout write (milliseconds), or a failed write, leaves no record. With `relay_boot` `on`, or `last` with the saved state still on, the next boot switches the relay on. The firmware implements the latch, the versioned record, generation invalidation, and the retries. The window remains; no session marker was added. | R12 | Decide after bench tests whether to write a "relay on" session marker before switching on, so that a boot without a clean off record needs an explicit on |
| G22 | Observed 2026-11-15 with the owner's Touch and PWR (no load). With auto power-off on and a 1 minute idle time, the Touch sent `countdown_s` 60 (cmd 4) and cmd 2 selector 2 value 1, and the relay went off 60 s after the start; the Touch then showed auto-off and the relay off. Cancel from the Touch (values 0 and 2 with auto-off off) works. The Touch also sends commands over HTTP `POST /cmd` and reads `GET /get_power`. Open: pause (value 3) from the Touch. | Pause from the Touch | Exercise pause (value 3) from the Touch and record what the relay does |
| G23 | Firmware safety checks from the 2026-11-13 review. Observed 2026-11-15 on the owner's PWR (USB install, no load): the boot guard state in `.noinit` RAM survives a panic reset under the stock bootloader, and three panics in sequence started safe mode. With Home Assistant on, the `ps_ha` stack overflowed at 4 KB and started safe mode again (fixed in 0.1.3 by growing the task stack). In safe mode, an upload to `/ota` failed with an empty reply after about 44 s, so the recovery was a USB write; a normal-mode `/ota` update took 14 s. Not yet run: P8 trips with no meter sample, and the owner task watchdog restart of a blocked owner. | Crash-loop recovery, R12 | Bench session with no mains load and a test build that can force each fault |

## Not established

- Header byte 4 (flags). The cmd 3 bit 0 is the Touch switch next to that temperature; the open firmware echoes it unchanged.
- Meaning of the 32-bit value at `esp_bind` offset 104 and the full `pwr_config` layout. Byte 108 is decoded as the
  station channel.
- The open hardware gaps of the firmware are in [Open gaps](#open-gaps).
