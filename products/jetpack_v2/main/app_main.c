/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Jetpack v2 entry point: the product descriptor and the call into the shared firmware.
 */
#include "pd.h"

/** Logo string of the Jetpack: 4 WS2812 pixels on GPIO5, offering the effects that suit a four-pixel light and
 * the three logo-only effects. */
static const pd_logo_hw_t k_logo = {
    .gpio = 5,
    .count = 4,
    .fx_mask = PD_FX_BIT(PD_FX_STATIC) | PD_FX_BIT(PD_FX_BREATHING) | PD_FX_BIT(PD_FX_STROBE) |
               PD_FX_BIT(PD_FX_COLOR_CYCLE) | PD_FX_BIT(PD_FX_RAINBOW) | PD_FX_BIT(PD_FX_MATCH_THEME) |
               PD_FX_BIT(PD_FX_SWEEP) | PD_FX_BIT(PD_FX_REVEAL),
};

/**
 * Panda Jetpack v2 identity and hardware values: 12-pixel ring on GPIO4, logo on GPIO5, GPIO9 BOOT button, fan PWM
 * input on GPIO0, no audio (docs/hardware-jetpack-v2.md).
 */
static const pd_product_t k_product = {
    .family = PD_FAMILY_ID_LIGHT,
    .name = "Panda Jetpack",
    .model = "Panda Jetpack v2",
    .noun = "light",
    .stock_project = "panda_jetpack",
    .hostname_default = "pandajetpack",
    .ap_ssid_prefix = "PandaJetpack-",
    .ha_id = "panda_jetpack",
    .ha_origin_name = "Panda Jetpack firmware",
    .ha_origin_url = "https://github.com/bradsjm/panda-custom-firmware",
    .led_gpio = 4,
    .button_gpio = 9,
    .led_count_default = 12,
    .fx_mask = PD_FX_BIT(PD_FX_STATIC) | PD_FX_BIT(PD_FX_BREATHING) | PD_FX_BIT(PD_FX_STROBE) | PD_FX_BIT(PD_FX_WAVE) |
               PD_FX_BIT(PD_FX_MARQUEE) | PD_FX_BIT(PD_FX_COLOR_CYCLE) | PD_FX_BIT(PD_FX_RAINBOW) |
               PD_FX_BIT(PD_FX_TEMPERATURE) | PD_FX_BIT(PD_FX_THERMOMETER) | PD_FX_BIT(PD_FX_CHASE) |
               PD_FX_BIT(PD_FX_TWIN_CHASE) | PD_FX_BIT(PD_FX_RAINBOW_CHASE) | PD_FX_BIT(PD_FX_LAGOON) |
               PD_FX_BIT(PD_FX_SUNSET) | PD_FX_BIT(PD_FX_ARCADE) | PD_FX_BIT(PD_FX_PRISM) |
               PD_FX_BIT(PD_FX_DUAL_HEAT),
    .ring = true,
    .audio = NULL,
    .logo = &k_logo,
    .fan_gpio = 0,
};

/** Starts the shared firmware for this product. */
void app_main(void)
{
    pd_start(&k_product);
}
