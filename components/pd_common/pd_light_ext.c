/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Light extension entry points: startup stages, settings-change routing, OTA indication, and the short
 * button action. The core calls them through the pd_ext.h hooks.
 * Owner: light extension. Contract: pd_ext.h. The code was moved from pd_app.c, pd_button.c, and pd_web.c.
 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"

#include "pd.h"
#include "pd_ext.h"

/** Log tag of the startup stages. It is the tag that pd_app.c used before the split. */
static const char *TAG = "ps_main";
/** Log tag of the short button action. It is the tag that pd_button.c used before the split. */
static const char *TAG_BUTTON = "ps_button";

/** Logs a failed start of one module. The firmware keeps running without that module. */
static void check_start(const char *name, esp_err_t err)
{
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s failed to start: %s", name, esp_err_to_name(err));
    }
}

void pd_ext_start(pd_ext_start_stage_t stage)
{
    const pd_product_t *product = pd_product(); /* Product descriptor of this build. */

    switch (stage) {
    case PD_EXT_START_EARLY:
        check_start("light", pd_light_start());
        break;
    case PD_EXT_START_NETWORK_READY:
        check_start("printer", pd_printer_start());
        break;
    case PD_EXT_START_LATE:
        check_start("button", pd_button_start());
        if (product->audio != NULL) {
#ifdef PD_HAS_AUDIO
            check_start("audio", pd_audio_start());
#endif
        }
        if (product->fan_gpio >= 0) {
            check_start("fan", pd_fan_start());
        }
        break;
    case PD_EXT_START_SAFE:
        check_start("safe LED pattern", pd_light_start_safe());
        break;
    }
}

void pd_ext_apply_printer(uint32_t mask)
{
    if ((mask & (PD_CHG_SOURCE | PD_CHG_PRINTER)) != 0) {
        pd_printer_apply(mask);
    }
}

void pd_ext_apply(uint32_t mask)
{
    if ((mask & (PD_CHG_LIGHT | PD_CHG_SOURCE)) != 0) {
        pd_light_apply();
    }
}

void pd_ext_ota(bool active)
{
    pd_light_ota_mode(active);
}

/** Toggles the master light power through the settings path, so it is saved and propagated. */
void pd_light_button_short(void)
{
    static pd_settings_t s; /**< Current settings. Static: off the 3072-byte ps_button task stack, the only caller task. */
    pd_light_status_t ls;   /* Current light status. */
    char json[40];          /* Patch document. */
    char err[96];           /* Validation message. */
    uint32_t mask = 0;      /* Changed groups, not used here. */
    esp_err_t res;          /* Result of the settings call. */

    pd_settings_get(&s);
    pd_light_status(&ls);
    pd_activity();
    if (s.light.power && ls.standby) {
        return; /* The activity call woke the light from standby. That is the whole action. */
    }
    snprintf(json, sizeof(json), "{\"light\":{\"power\":%s}}", s.light.power ? "false" : "true");
    res = pd_settings_apply_json(json, strlen(json), true, &mask, err, sizeof(err));
    if (res != ESP_OK) {
        ESP_LOGW(TAG_BUTTON, "power toggle failed: %s", err);
    } else {
        ESP_LOGI(TAG_BUTTON, "light power %s", s.light.power ? "off" : "on");
    }
}
