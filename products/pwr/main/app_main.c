/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda PWR entry point: forces both outputs off first, then starts the shared firmware with the product descriptor.
 * Owner: PWR integration. Contract: docs/hardware-pwr.md (board pins, output safety) and
 * products/pwr/API.md (startup order), phase3-contract.md section 4.
 */
#include "driver/gpio.h"
#include "esp_log.h"

#include "pd.h"
#include "pwr_board.h"

/** Log tag of the entry point. */
static const char *TAG = "pwr_main";

/** Panda PWR identity and hardware values. No LED is described: the indicator is not implemented (gap G1). */
static const pd_product_t k_product = {
    .family = PD_FAMILY_ID_POWER,
    .name = "Panda PWR",
    .model = "Panda PWR",
    .noun = "power switch",
    .stock_project = "panda_pwr",
    .stock_project_alt = "espnow_example",
    .hostname_default = "pandapwr",
    .ap_ssid_prefix = "PandaPWR-",
    .ha_id = "panda_pwr",
    .ha_origin_name = "Panda PWR firmware",
    .ha_origin_url = "https://github.com/bradsjm/panda-custom-firmware",
    .button_gpio = 10, /* Documentation only: the PWR polls it from the owner task, and the core starts no button task. */
    .diagnostics = false,
};

/**
 * Drives one output pin to its off level and then makes it an output. The level goes into the output register first,
 * so the pin drives the off level from the moment it becomes an output. The input buffer stays on so gpio_get_level
 * returns the driven level: the Touch status bytes 40 and 43 report these live pin readings, as the stock firmware does.
 * Returns true when every step succeeded.
 */
static bool output_off(gpio_num_t pin, int off_level, const char *name)
{
    /* Pin configuration: output with the input buffer on (readable level), no pull, no interrupt. */
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    /* Result of the driver calls. */
    esp_err_t err = gpio_set_level(pin, off_level);

    if (err == ESP_OK) {
        err = gpio_config(&cfg);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s output setup failed: %s", name, esp_err_to_name(err));
        return false;
    }
    return true;
}

/** Entry point. The two output setups are the first executable statements: relay off first, then USB1 off. */
void app_main(void)
{
    if (!output_off(PWR_PIN_RELAY, PWR_RELAY_LEVEL_OFF, "relay")) {
        return; /* Do not start the firmware and never energize an output after a failed setup. */
    }
    if (!output_off(PWR_PIN_USB1, PWR_USB1_LEVEL_OFF, "usb1")) {
        return;
    }
    pd_start(&k_product);
}
