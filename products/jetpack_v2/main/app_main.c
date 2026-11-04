/**
 * Panda Jetpack v2 maintenance firmware entry point: the product descriptor and the call into the shared firmware.
 */
#include "pd.h"

/**
 * Hardware probe pins from the stock image (products/jetpack_v2/README.md): fan signal GPIO0, the 12-pixel ring on
 * GPIO4, and the 4 logo pixels on GPIO5. Only the LED test command drives the LED pins.
 */
static const pd_hwprobe_t k_hwprobe = {
    .fan_gpio = 0,
    .strings = {{.gpio = 4, .count = 12}, {.gpio = 5, .count = 4}},
};

/**
 * Panda Jetpack v2 identity. The GPIO and LED values are the recorded stock values (products/jetpack_v2/README.md).
 * The light functions do not run, and the Home Assistant fields stay empty.
 */
static const pd_product_t k_product = {
    .name = "Panda Jetpack",
    .model = "Panda Jetpack v2",
    .stock_project = "panda_jetpack",
    .hostname_default = "pandajetpack",
    .ap_ssid_prefix = "PandaJetpack-",
    .led_gpio = 4,
    .button_gpio = 9,
    .led_count_default = 12,
    .hwprobe = &k_hwprobe,
};

/** Starts the shared maintenance firmware for this product. */
void app_main(void)
{
    pd_start_maintenance(&k_product);
}
