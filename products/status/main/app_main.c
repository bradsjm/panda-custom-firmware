/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Status V1 entry point: the product descriptor and the call into the shared firmware.
 */
#include "pd.h"

/** Panda Status V1 identity and hardware values: GPIO5 WS2812 data, GPIO9 BOOT button, 25 LEDs (docs/hardware-status.md). */
static const pd_product_t k_product = {
    .family = PD_FAMILY_ID_LIGHT,
    .name = "Panda Status",
    .model = "Panda Status V1",
    .stock_project = "panda_status",
    .hostname_default = "pandastatus",
    .ap_ssid_prefix = "PandaStatus-",
    .ha_id = "panda_status",
    .ha_origin_name = "Panda Status firmware",
    .ha_origin_url = "https://github.com/bradsjm/panda-custom-firmware",
    .led_gpio = 5,
    .button_gpio = 9,
    .led_count_default = 25,
    .fx_mask = PD_FX_MASK_STATUS,
    .ring = false,
    .audio = true,
    .logo = NULL,
    .fan_gpio = -1,
    .diagnostics = false,
};

/** Starts the shared firmware for this product. */
void app_main(void)
{
    pd_start(&k_product);
}
