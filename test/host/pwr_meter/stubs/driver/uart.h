/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of driver/uart.h: the UART boundary of pwr_meter.c. The scripted device lives in uart_stub.c.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

typedef int uart_port_t;

/** Configuration fields that the meter driver sets. */
typedef struct {
    int baud_rate;   /**< Baud rate. */
    int data_bits;   /**< Data bits. */
    int parity;      /**< Parity. */
    int stop_bits;   /**< Stop bits. */
    int flow_ctrl;   /**< Flow control. */
    int source_clk;  /**< Clock source. */
} uart_config_t;

#define UART_DATA_8_BITS 3
#define UART_PARITY_EVEN 2
#define UART_STOP_BITS_1 1
#define UART_HW_FLOWCTRL_DISABLE 0
#define UART_SCLK_DEFAULT 0
#define UART_PIN_NO_CHANGE (-1)

esp_err_t uart_driver_install(uart_port_t port, int rx_buf, int tx_buf, int queue, void *handle, int flags);
esp_err_t uart_param_config(uart_port_t port, const uart_config_t *config);
esp_err_t uart_set_pin(uart_port_t port, int tx, int rx, int rts, int cts);
esp_err_t uart_flush_input(uart_port_t port);
int uart_write_bytes(uart_port_t port, const void *data, size_t len);
int uart_read_bytes(uart_port_t port, void *data, uint32_t len, TickType_t ticks);
esp_err_t uart_get_buffered_data_len(uart_port_t port, size_t *size);
esp_err_t uart_wait_tx_done(uart_port_t port, TickType_t ticks);
