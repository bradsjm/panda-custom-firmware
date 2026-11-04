/**
 * Panda Jetpack v2 maintenance firmware entry point: the product descriptor and the call into the shared firmware.
 */
#include "pd.h"

/**
 * Panda Jetpack v2 identity. The GPIO and LED values are the recorded stock values (products/jetpack_v2/README.md).
 * The maintenance firmware drives no LED or button, and the Home Assistant fields stay empty.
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
};

/** Starts the shared maintenance firmware for this product. */
void app_main(void)
{
    pd_start_maintenance(&k_product);
}
