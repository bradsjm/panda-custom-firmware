/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda PWR board constants: the output pins, their active levels, and the meter UART.
 * Source: docs/hardware-pwr.md#gpio-and-bus-pins (decoded from the stock 1.0.0.1 image). Output safety: both
 * outputs start off (gap G2 in docs/hardware-pwr.md#open-gaps is still open).
 * Owner: PWR integration.
 */
#pragma once

/** GPIO of the 220 V relay. Active low: level 0 closes the relay, level 1 opens it. */
#define PWR_PIN_RELAY 7
/** Level of PWR_PIN_RELAY that opens the relay (output off). */
#define PWR_RELAY_LEVEL_OFF 1
/** Level of PWR_PIN_RELAY that closes the relay (output on). */
#define PWR_RELAY_LEVEL_ON 0
/** GPIO of the USB1 switch. Active high: level 1 powers the port. */
#define PWR_PIN_USB1 18
/** Level of PWR_PIN_USB1 that switches the port off. */
#define PWR_USB1_LEVEL_OFF 0
/** Level of PWR_PIN_USB1 that powers the port. */
#define PWR_USB1_LEVEL_ON 1

/** UART number of the HLW8110 meter. */
#define PWR_METER_UART 1
/** GPIO that transmits to the meter (UART1 TX). */
#define PWR_PIN_METER_TX 2
/** GPIO that receives from the meter (UART1 RX). */
#define PWR_PIN_METER_RX 3
/** Meter UART baud rate. The frame format is 8 data bits, even parity, 1 stop bit. */
#define PWR_METER_BAUD 9600

/** GPIO of the user button: input with the internal pull-up (stock gpio_config), sampled every 1 ms by the stock firmware. */
#define PWR_PIN_BUTTON 10
/** Level of PWR_PIN_BUTTON while the button is pressed: low (decoded: the stock input is active low). Not yet measured on a device. */
#define PWR_BUTTON_LEVEL_PRESSED 0
/**
 * GPIO6 is NOT the button. The stock firmware writes the relay only after a level change on GPIO6 with mains in range, so it
 * is probably a mains zero-cross or feedback input (inferred). This firmware switches the relay directly and neither
 * configures nor reads GPIO6. The define documents the pin and is used by no code.
 */
#define PWR_PIN_GPIO6_UNUSED 6

/** GPIO of the status LED data line (SPI2 MOSI), decoded from the stock 1.0.0.1 image (gap G1). */
#define PWR_PIN_LED 4
/** SPI host that drives the LED: SPI2, host id 1. */
#define PWR_LED_SPI_HOST SPI2_HOST
