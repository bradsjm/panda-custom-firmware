/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Scripted HLW8110 device behind the host UART stub. A read request selects the register; the next read returns the
// configured data bytes and the datasheet checksum. A register write with two data bytes also sets that register's
// readback, so the driver init readback succeeds without a second script.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Host clock that esp_timer_get_time returns. Written by the driver-cycle test. */
extern int64_t fake_meter_now_us;
/** Reject the UART driver installation. */
extern bool fake_uart_install_fail;

/** Clears every scripted reply, read counter, hold, transaction count, recorded frame, and the host clock, so each
 * driver case starts from the same device state and in any run order. */
void fake_uart_reset(void);
/** Sets the data bytes that a read of reg returns. fail makes every read of reg time out. */
void fake_uart_reply(uint8_t reg, const uint8_t *data, size_t len, int fail);
/** Returns the number of read requests for reg. */
unsigned fake_uart_reads(uint8_t reg);
/** Returns the number of completed UART transactions (one write plus its optional read). */
unsigned fake_uart_transactions(void);
/** Holds the scripted reply: uart_get_buffered_data_len reports no byte until the hold is released. */
void fake_uart_hold(bool hold);
/** Largest timeout that uart_read_bytes received, in ticks. Reset by the test before a scenario. */
extern uint32_t fake_uart_max_timeout;
/** Copies the raw data bytes of the latest reply for reg. Returns the byte count. */
size_t fake_uart_last_data(uint8_t reg, uint8_t out[4]);
/** Returns the number of frames that uart_write_bytes received since the last fake_uart_reset. */
unsigned fake_uart_write_frames(void);
/** Copies recorded frame i, 0-based, up to eight bytes. Returns its length, or 0 when i is out of range. */
size_t fake_uart_write_frame(unsigned i, uint8_t out[8]);
