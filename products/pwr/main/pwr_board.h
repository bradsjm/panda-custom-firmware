/**
 * Panda PWR board constants: the output pins, their active levels, and the meter UART.
 * Source: products/pwr/DESIGN.md section 4 and README.md (decoded from the stock 1.0.0.1 image).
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

/** GPIO of the button. Unused: gap G12 is open, so no code configures or reads this pin. */
#define PWR_PIN_BUTTON 6
