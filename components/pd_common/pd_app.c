/**
 * Shared boot order and settings-change routing for every Panda product.
 * Owner: core. Contract: pd.h "Settings" (pd_settings_changed) and the start functions.
 */
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "nvs_flash.h"

#include "pd.h"

/** Log tag of this module. */
static const char *TAG = "ps_main";

/** Logs a failed start of one module. The firmware keeps running without that module. */
static void check_start(const char *name, esp_err_t err)
{
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s failed to start: %s", name, esp_err_to_name(err));
    }
}

/**
 * Starts the only modules that safe mode runs: the network, a static LED pattern, and the safe web server.
 * The light render task, printer, Home Assistant, audio, WebSocket push, and button stay off.
 */
static void start_safe_mode(void)
{
    ESP_LOGW(TAG, "safe mode: %s", pd_bootguard_safe_reason());
    check_start("network", pd_net_start());
    check_start("safe LED pattern", pd_light_start_safe());
    check_start("safe web server", pd_web_start_safe());
}

/** Routes a settings change mask to the modules a firmware variant runs. */
typedef void (*route_fn_t)(uint32_t mask);

/** Router set by the start function. NULL routes nothing. */
static route_fn_t s_route;

/** Routes a change mask to every module of the full firmware. */
static void route_full(uint32_t mask)
{
    if ((mask & (PD_CHG_DEVICE | PD_CHG_WIFI)) != 0) {
        pd_net_apply(mask);
    }
    if ((mask & (PD_CHG_SOURCE | PD_CHG_PRINTER)) != 0) {
        pd_printer_apply(mask);
    }
    if ((mask & (PD_CHG_DEVICE | PD_CHG_SOURCE | PD_CHG_PRINTER | PD_CHG_HA)) != 0) {
        pd_ha_apply(mask);
    }
    if ((mask & (PD_CHG_LIGHT | PD_CHG_SOURCE)) != 0) {
        pd_light_apply();
    }
}

/** Routes a change mask to the network only, the one module the maintenance firmware applies settings to. */
static void route_maintenance(uint32_t mask)
{
    if ((mask & (PD_CHG_DEVICE | PD_CHG_WIFI)) != 0) {
        pd_net_apply(mask);
    }
}

void pd_settings_changed(uint32_t mask)
{
    if (s_route != NULL) {
        s_route(mask);
    }
    pd_state_touch();
}

/** Runs the start steps shared by every firmware variant, from the product descriptor to the loaded settings. */
static void start_common(const pd_product_t *product)
{
    const esp_partition_t *running; /* Partition this image runs from. */
    esp_err_t err;                  /* Result of the setup calls. */

    pd_product_set(product);

    /* Never erase the NVS partition: it also holds the stock firmware's records. */
    err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGE(TAG, "NVS cannot be used (%s). Continuing without saved settings", esp_err_to_name(err));
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
    }
    pd_bootguard_start();
    check_start("esp_netif", esp_netif_init());
    check_start("event loop", esp_event_loop_create_default());

    running = esp_ota_get_running_partition();
    ESP_LOGI(TAG, "%s %s, ESP-IDF %s, running from %s", product->name, esp_app_get_description()->version,
             esp_get_idf_version(), running != NULL ? running->label : "unknown");

    pd_state_init();
    pd_bootguard_log();
    check_start("settings", pd_settings_init());
}

void pd_start(const pd_product_t *product)
{
    s_route = route_full;
    start_common(product);
    if (pd_bootguard_safe_mode()) {
        start_safe_mode();
        pd_bootguard_arm();
        pd_log_event(PD_LOG_WARN, "Started %s %s in safe mode", product->name,
                     esp_app_get_description()->version);
        return;
    }
    check_start("light", pd_light_start());
    check_start("network", pd_net_start());
    check_start("printer", pd_printer_start());
    check_start("home assistant", pd_ha_start());
    check_start("web server", pd_web_start());
    check_start("button", pd_button_start());
    check_start("audio", pd_audio_start());
    pd_bootguard_arm();
    pd_log_event(PD_LOG_INFO, "Started %s %s", product->name, esp_app_get_description()->version);
}

void pd_start_maintenance(const pd_product_t *product)
{
    s_route = route_maintenance;
    start_common(product);
    check_start("network", pd_net_start());
    if (pd_bootguard_safe_mode()) {
        ESP_LOGW(TAG, "safe mode: %s", pd_bootguard_safe_reason());
        check_start("safe web server", pd_web_start_safe());
    } else {
        check_start("maintenance web server", pd_web_start_maintenance());
        if (product->hwprobe != NULL) {
            check_start("hardware probe", pd_hwprobe_start());
        }
    }
    pd_bootguard_arm();
    if (pd_bootguard_safe_mode()) {
        pd_log_event(PD_LOG_WARN, "Started %s %s in safe mode", product->name,
                     esp_app_get_description()->version);
    } else {
        pd_log_event(PD_LOG_INFO, "Started %s %s in maintenance mode", product->name,
                     esp_app_get_description()->version);
    }
}
