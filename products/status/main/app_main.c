/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Status V1 entry point: the product descriptor and the call into the shared firmware.
 */
#include "pd.h"

/** Panda Status V1 identity and hardware values: GPIO5 WS2812 data, GPIO9 BOOT button, 25 LEDs (docs/hardware-status.md). */
/** Microphone codec pins: the decoded stock values from docs/hardware-status.md, not yet measured. */
static const pd_audio_hw_t k_audio = {.i2c_sda = 2, .i2c_scl = 3, .i2s_mclk = 0, .i2s_bclk = 1, .i2s_ws = 4, .i2s_din = 10};
/** Effects of the Panda Status V1 bar: static through cylon plus the four themes and dual heat. Product-local:
 * no other product uses this mask. */
#define PD_FX_MASK_STATUS (((PD_FX_BIT(PD_FX_CYLON) << 1) - 1u) | PD_FX_BIT(PD_FX_LAGOON) | PD_FX_BIT(PD_FX_SUNSET) | \
                           PD_FX_BIT(PD_FX_ARCADE) | PD_FX_BIT(PD_FX_PRISM) | PD_FX_BIT(PD_FX_DUAL_HEAT))
static const pd_product_t k_product = {
    .family = PD_FAMILY_ID_LIGHT,
    .name = "Panda Status",
    .model = "Panda Status V1",
    .noun = "light bar",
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
    .audio = &k_audio,
    .logo = NULL,
    .fan_gpio = -1,
};

/** Starts the shared firmware for this product. */
void app_main(void)
{
    pd_start(&k_product);
}
