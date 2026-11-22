/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Status LED driver. See pwr_indicator.h.
 * Owner: PWR integration.
 */
#include <stdbool.h>
#include <string.h>

#include "driver/spi_master.h"
#include "esp_log.h"

#include "pd.h"
#include "pwr_board.h"
#include "pwr_indicator.h"
#include "pwr_indicator_logic.h"

/** Log tag of the indicator. */
static const char *TAG = "pwr_ind";

/** SPI clock in hertz: 6 MHz, as the stock firmware. */
#define IND_SPI_HZ 6000000
/** Shortest time between two evaluations in microseconds. */
#define IND_STEP_US 100000

/** Bus handle of the pixel device, NULL while the indicator is off. */
static spi_device_handle_t s_dev;
/** True after the bus was initialized. */
static bool s_bus;
/** Colour of the last frame sent. */
static pwr_ind_rgb_t s_last;
/** True after the first frame, so that the first state is always sent. */
static bool s_sent;
/** Time of the last evaluation in microseconds. */
static int64_t s_next_us;

/** Opens the bus and the device. Returns true when both exist. */
static bool open_bus(void)
{
    const spi_bus_config_t bus = {
        .mosi_io_num = PWR_PIN_LED,
        .miso_io_num = -1,
        .sclk_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = PWR_IND_FRAME_BYTES, /* Below the 64 byte FIFO: no DMA buffer is needed. */
    };
    const spi_device_interface_config_t dev = {
        .clock_speed_hz = IND_SPI_HZ,
        .mode = 0,
        .spics_io_num = -1,
        .queue_size = 1,
    };
    esp_err_t err = spi_bus_initialize(PWR_LED_SPI_HOST, &bus, SPI_DMA_DISABLED);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LED bus start failed: %s, the indicator stays off", esp_err_to_name(err));
        return false;
    }
    s_bus = true;
    err = spi_bus_add_device(PWR_LED_SPI_HOST, &dev, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LED device start failed: %s, the indicator stays off", esp_err_to_name(err));
        s_dev = NULL;
        (void)spi_bus_free(PWR_LED_SPI_HOST);
        s_bus = false;
        return false;
    }
    return true;
}

/** Closes the device and the bus. */
static void close_bus(void)
{
    if (s_dev != NULL) {
        (void)spi_bus_remove_device(s_dev);
        s_dev = NULL;
    }
    if (s_bus) {
        (void)spi_bus_free(PWR_LED_SPI_HOST);
        s_bus = false;
    }
}

/** Sends one colour. Returns true when the transfer worked. */
static bool send(pwr_ind_rgb_t color)
{
    uint8_t frame[PWR_IND_FRAME_BYTES]; /* SPI bytes of the pixel. */
    spi_transaction_t t;                /* One polling transfer of 24 bytes: about 32 microseconds. */

    pwr_indicator_encode(color, frame);
    memset(&t, 0, sizeof(t));
    t.length = PWR_IND_FRAME_BYTES * 8u;
    t.tx_buffer = frame;
    return spi_device_polling_transmit(s_dev, &t) == ESP_OK;
}

void pwr_indicator_start(void)
{
    if (s_dev == NULL && open_bus()) {
        s_sent = false;
        s_next_us = 0;
    }
}

void pwr_indicator_update(const pwr_snapshot_t *snap, int64_t now_us)
{
    pd_net_status_t net;      /* Hotspot and station state. */
    pwr_ind_state_t state;    /* State to show. */
    pwr_ind_rgb_t color;      /* Colour of the state now. */

    if (s_dev == NULL || now_us < s_next_us) {
        return;
    }
    s_next_us = now_us + IND_STEP_US;
    pd_net_status(&net);
    state = pwr_indicator_state(snap, net.ap_on && !net.sta_connected);
    color = pwr_indicator_color(state, (uint32_t)(now_us / 1000));
    if (s_sent && memcmp(&color, &s_last, sizeof(color)) == 0) {
        return;
    }
    if (send(color)) {
        s_last = color;
        s_sent = true;
    }
}

void pwr_indicator_safe_off(void)
{
    const pwr_ind_rgb_t dark = {0, 0, 0}; /* Safe mode shows nothing. */

    if (open_bus()) {
        (void)send(dark);
        close_bus();
    }
}
