/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath entry point: drives every output off before any other application action, registers the shutdown
 * fail-off, starts the 1 ms deadline timer, and starts the shared firmware with the heater descriptor.
 * Owner: Breath product. Contract: contract.md sections 6.2, 6.6, and 10 slice 3, amendment A5.
 */
#include <stdbool.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"

#include "pd.h"

#include "breath_outputs.h"

#if !defined(PD_FAMILY_HEATER)
#error "products/breath must be built with PD_FAMILY=heater"
#endif

/** Log tag of the entry point. */
static const char *TAG = "breath_main";

/** Panda Breath identity and hardware values. The heater build has no diagnostics route and no shared button task. */
static const pd_product_t k_product = {
    .family = PD_FAMILY_ID_HEATER,
    .name = "Panda Breath",
    .model = "Panda Breath",
    .noun = "heater",
    .stock_project = "panda_breath",
    .stock_project_alt = NULL,
    .hostname_default = "pandabreath",
    .ap_ssid_prefix = "PandaBreath-",
    .ha_id = "panda_breath",
    .ha_origin_name = "Panda Breath firmware",
    .ha_origin_url = "https://github.com/bradsjm/panda-custom-firmware",
    .button_gpio = -1, /* The core starts no button task; the panel task reads the four buttons itself. */
    .diagnostics = false,
};

void app_main(void)
{
    /* First executable statement: outputs off before logging, NVS, allocation, or a task. */
    if (!breath_outputs_boot_safe()) {
        return;
    }
    {
        esp_err_t err = esp_register_shutdown_handler(breath_outputs_shutdown); /* Result of the registration. */

        if (err != ESP_OK) {
            ESP_LOGE(TAG, "shutdown handler registration failed: %s", esp_err_to_name(err));
        }
    }
    {
        esp_err_t err = breath_outputs_init(); /* Result of the deadline timer setup. */

        if (err != ESP_OK) {
            /* The owner still reports the hardware facts, but heater admission stays refused. */
            ESP_LOGE(TAG, "deadline timer unavailable: heater admission disabled");
        }
    }
    pd_start(&k_product);
}
