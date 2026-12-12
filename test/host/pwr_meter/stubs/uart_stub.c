/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Scripted HLW8110 device. See uart_stub.h.
#include <stdbool.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_timer.h"
#include "uart_stub.h"

int64_t fake_meter_now_us;
/** Inject a startup failure before any chip transaction. */
bool fake_uart_install_fail;
/** Latest read register selected by a two-byte request. */
static uint8_t s_read_reg;
/** Latest read register valid. */
static bool s_read_valid;
/** Reply data per register. */
static uint8_t s_data[256][4];
/** Reply lengths per register. */
static size_t s_data_len[256];
/** Set while a read of this register must time out. */
static bool s_fail[256];
/** Read request count per register. */
static unsigned s_reads[256];
/** Completed transaction count. */
static unsigned s_transactions;
/** Data bytes of the latest reply per register. */
static uint8_t s_last[256][4];
/** Data length of the latest reply per register. */
static size_t s_last_len[256];
/** True while the scripted reply is held back. */
static bool s_hold;
/** Reply bytes that the driver sees as buffered. */
static size_t s_buffered;
/** Number of frames that the write log holds. */
#define UART_STUB_WRITE_LOG 64
/** Recorded write frames, truncated to eight bytes. */
static uint8_t s_write_log[UART_STUB_WRITE_LOG][8];
/** Length of each recorded write frame. */
static size_t s_write_log_len[UART_STUB_WRITE_LOG];
/** Number of recorded write frames. */
static unsigned s_write_log_count;
uint32_t fake_uart_max_timeout; /* Largest timeout passed to uart_read_bytes. */

/** Returns the inverted byte sum over the header, register, and data. */
static uint8_t uart_checksum(uint8_t reg, const uint8_t *data, size_t len)
{
    uint32_t sum = 0xA5u + reg; /* Datasheet includes the header and the register. */
    size_t i;

    for (i = 0; i < len; i++) {
        sum += data[i];
    }
    return (uint8_t)(~sum);
}

void fake_uart_reset(void)
{
    s_read_reg = 0;
    s_read_valid = false;
    memset(s_data, 0, sizeof(s_data));
    memset(s_data_len, 0, sizeof(s_data_len));
    memset(s_fail, 0, sizeof(s_fail));
    memset(s_reads, 0, sizeof(s_reads));
    s_transactions = 0;
    memset(s_last, 0, sizeof(s_last));
    memset(s_last_len, 0, sizeof(s_last_len));
    s_hold = false;
    s_buffered = 0;
    s_write_log_count = 0;
    fake_uart_max_timeout = 0;
    fake_meter_now_us = 0;
    fake_uart_install_fail = false;
}

void fake_uart_reply(uint8_t reg, const uint8_t *data, size_t len, int fail)
{
    if (len > 4) {
        len = 4;
    }
    memcpy(s_data[reg], data, len);
    s_data_len[reg] = len;
    s_fail[reg] = fail != 0;
}

unsigned fake_uart_reads(uint8_t reg)
{
    return s_reads[reg];
}

unsigned fake_uart_transactions(void)
{
    return s_transactions;
}

void fake_uart_hold(bool hold)
{
    s_hold = hold; /* A held reply stays scripted and becomes visible when the hold is released. */
}

size_t fake_uart_last_data(uint8_t reg, uint8_t out[4])
{
    memcpy(out, s_last[reg], s_last_len[reg]);
    return s_last_len[reg];
}

unsigned fake_uart_write_frames(void)
{
    return s_write_log_count;
}

size_t fake_uart_write_frame(unsigned i, uint8_t out[8])
{
    size_t n; /* Length of the recorded frame. */

    if (i >= s_write_log_count) {
        return 0;
    }
    n = s_write_log_len[i];
    memcpy(out, s_write_log[i], n);
    return n;
}

int64_t esp_timer_get_time(void)
{
    return fake_meter_now_us;
}

esp_err_t uart_driver_install(uart_port_t port, int rx_buf, int tx_buf, int queue, void *handle, int flags)
{
    (void)port;
    (void)rx_buf;
    (void)tx_buf;
    (void)queue;
    (void)handle;
    (void)flags;
    return fake_uart_install_fail ? ESP_FAIL : ESP_OK;
}

esp_err_t uart_param_config(uart_port_t port, const uart_config_t *config)
{
    (void)port;
    (void)config;
    return ESP_OK;
}

esp_err_t uart_set_pin(uart_port_t port, int tx, int rx, int rts, int cts)
{
    (void)port;
    (void)tx;
    (void)rx;
    (void)rts;
    (void)cts;
    return ESP_OK;
}

esp_err_t uart_flush_input(uart_port_t port)
{
    (void)port;
    return ESP_OK;
}

int uart_write_bytes(uart_port_t port, const void *data, size_t len)
{
    const uint8_t *p = data; /* Request bytes. */
    size_t keep = len <= sizeof(s_write_log[0]) ? len : sizeof(s_write_log[0]); /* Bytes the log keeps. */

    (void)port;
    if (s_write_log_count < UART_STUB_WRITE_LOG) {
        memcpy(s_write_log[s_write_log_count], data, keep);
        s_write_log_len[s_write_log_count] = keep;
        s_write_log_count++;
    }
    s_transactions++;
    if (len == 2 && (p[1] & 0x80u) == 0) {
        s_read_reg = p[1];
        s_read_valid = true;
        /* The scripted reply lands in the driver buffer at once, unless the test holds it back. */
        s_buffered = s_fail[s_read_reg] ? 0 : s_data_len[s_read_reg] + 1u;
        return (int)len;
    }
    s_read_valid = false; /* A write is not followed by a reply. */
    if (len >= 4 && (p[1] & 0x80u) != 0) {
        uint8_t reg = (uint8_t)(p[1] & 0x7Fu);

        if (len == 5) { /* A two-byte register write (header, register, data2, checksum) sets its readback. */
            s_data[reg][0] = p[2];
            s_data[reg][1] = p[3];
            s_data_len[reg] = 2;
            s_fail[reg] = false;
        }
    }
    return (int)len;
}

int uart_read_bytes(uart_port_t port, void *data, uint32_t len, TickType_t ticks)
{
    uint8_t *out = data; /* Reply buffer. */
    uint8_t reg;         /* Register selected by the last request. */
    size_t n;            /* Data bytes to produce. */

    (void)port;
    if ((uint32_t)ticks > fake_uart_max_timeout) {
        fake_uart_max_timeout = (uint32_t)ticks;
    }
    if (!s_read_valid || len < 1) {
        return 0;
    }
    reg = s_read_reg;
    n = len - 1u;
    s_reads[reg]++;
    if (s_fail[reg] || s_data_len[reg] != n) {
        return 0; /* Timeout or malformed reply: the driver sees a short read. */
    }
    memcpy(s_last[reg], s_data[reg], n);
    s_last_len[reg] = n;
    memcpy(out, s_data[reg], n);
    out[n] = uart_checksum(reg, s_data[reg], n);
    s_buffered = 0; /* The read consumed the reply. */
    return (int)(n + 1u);
}

esp_err_t uart_get_buffered_data_len(uart_port_t port, size_t *size)
{
    (void)port;
    if (size == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *size = s_hold ? 0 : s_buffered;
    return ESP_OK;
}

esp_err_t uart_wait_tx_done(uart_port_t port, TickType_t ticks)
{
    (void)port;
    (void)ticks;
    return ESP_OK;
}
