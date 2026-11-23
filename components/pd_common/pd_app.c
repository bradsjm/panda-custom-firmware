/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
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
#include "pd_ext.h"

/** Log tag of this module. */
static const char *TAG = "ps_main";

/** Settings change bits that reach the Home Assistant module. */
#ifdef PD_FAMILY_LIGHT
#define APP_HA_MASK (PD_CHG_DEVICE | PD_CHG_SOURCE | PD_CHG_HA)
#else
#define APP_HA_MASK (PD_CHG_DEVICE | PD_CHG_HA)
#endif

/** Logs a failed start of one module. The firmware keeps running without that module. */
static void check_start(const char *name, esp_err_t err)
{
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s failed to start: %s", name, esp_err_to_name(err));
    }
}

/**
 * Starts the only modules that safe mode runs: the network, the extension safe stage, and the safe web server.
 * The extension owner tasks, printer, Home Assistant, audio, WebSocket push, and button stay off.
 */
static void start_safe_mode(void)
{
    ESP_LOGW(TAG, "safe mode: %s", pd_bootguard_safe_reason());
    check_start("network", pd_net_start());
    pd_ext_start(PD_EXT_START_SAFE);
    check_start("safe web server", pd_web_start_safe());
}

void pd_settings_changed(uint32_t mask)
{
    if ((mask & (PD_CHG_DEVICE | PD_CHG_WIFI)) != 0) {
        pd_net_apply(mask);
    }
    pd_ext_apply_printer(mask);
    if ((mask & APP_HA_MASK) != 0) {
        pd_ha_apply(mask);
    }
    pd_ext_apply(mask);
    pd_state_touch();
}

void pd_start(const pd_product_t *product)
{
    const esp_partition_t *running; /* Partition this image runs from. */
    esp_err_t err;                  /* Result of the setup calls. */

    /* The CMake family selection decides what is linked. A descriptor of the other family would run the wrong
     * extension, so refuse it before any module starts. */
    if (product->family != PD_FAMILY_ID_BUILD) {
        ESP_LOGE(TAG, "product descriptor family does not match this firmware build, not starting");
        return;
    }
#ifdef PD_FAMILY_LIGHT
#ifndef PD_HAS_AUDIO
    /* The audio modules are not linked into this build, so a descriptor with a microphone is refused. */
    if (product->audio != NULL) {
        ESP_LOGE(TAG, "product descriptor has audio but this firmware build has no audio support, not starting");
        return;
    }
#endif
#endif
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
    if (pd_bootguard_safe_mode()) {
        start_safe_mode();
        pd_bootguard_arm();
        pd_log_event(PD_LOG_WARN, "Started %s %s in safe mode", product->name,
                     esp_app_get_description()->version);
        return;
    }
    pd_ext_start(PD_EXT_START_EARLY);
    check_start("network", pd_net_start());
    pd_ext_start(PD_EXT_START_NETWORK_READY);
    check_start("home assistant", pd_ha_start());
    check_start("web server", pd_web_start());
    pd_ext_start(PD_EXT_START_LATE);
    pd_bootguard_arm();
    pd_log_event(PD_LOG_INFO, "Started %s %s", product->name, esp_app_get_description()->version);
}
