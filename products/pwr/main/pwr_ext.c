/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Power extension entry points: startup stages, settings routing, the settings codec hooks, the OTA gate, and the
 * button action. The core calls them through the pd_ext.h hooks. The state, info, and command hooks are in pwr_web.c and
 * the Home Assistant hooks are in pwr_ha.c.
 * Owner: PWR integration. Contract: pd_ext.h, phase3-contract.md section 3.
 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"

#include "pd.h"
#include "pd_ext.h"
#include "pwr_control.h"
#include "pwr_indicator.h"
#include "pwr_settings.h"

/** Log tag of the startup stages. */
static const char *TAG = "pwr_ext";

void pd_ext_start(pd_ext_start_stage_t stage)
{
    esp_err_t err; /* Result of the owner start. */

    switch (stage) {
    case PD_EXT_START_EARLY:
        /* The owner reads its records, initializes the meter driver, and applies the boot policy before this returns.
         * A failed start leaves both outputs off and every command producer gets 503. */
        err = pwr_control_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "power owner failed to start: %s", esp_err_to_name(err));
        }
        break;
    case PD_EXT_START_NETWORK_READY:
        /* The owner starts the Touch adapter. A flag and a wake-up only: no radio call runs in this hook. */
        pwr_control_touch_network_ready();
        break;
    case PD_EXT_START_SAFE:
        /* Safe mode starts no owner, no Touch link, and no automation: the outputs stay as app_main left them. The LED shows
         * nothing: one dark frame clears a colour that the LED kept from before the restart. */
        pwr_indicator_safe_off();
        break;
    case PD_EXT_START_LATE:
    default:
        break;
    }
}

void pd_ext_apply_printer(uint32_t mask)
{
    (void)mask; /* The power family has no printer. */
}

void pd_ext_apply(uint32_t mask)
{
    if ((mask & (PD_CHG_POWER | PD_CHG_TOUCH)) != 0) {
        pwr_control_settings_changed(); /* The owner reads the one store before it applies the next event. */
    }
}

void pd_ext_settings_defaults(pd_settings_t *s)
{
    pwr_settings_defaults(&s->pwr);
}

bool pd_ext_settings_patch(pd_ext_settings_stage_t stage, pd_settings_t *s, const pd_settings_t *before,
                           const cJSON *root, bool load, char *err, size_t err_len)
{
    (void)before;
    if (stage == PD_EXT_SETTINGS_BEFORE_HA) {
        return pwr_settings_reject_foreign(root, err, err_len);
    }
    return pwr_settings_patch(&s->pwr, root, load, err, err_len);
}

bool pd_ext_settings_json(pd_ext_settings_stage_t stage, cJSON *root, const pd_settings_t *s, bool credentials)
{
    (void)credentials;
    if (stage == PD_EXT_SETTINGS_BEFORE_HA) {
        return true;
    }
    return pwr_settings_json(root, &s->pwr);
}

/** The change-group table of the power family, in the documented order. */
static const pd_ext_change_group_t k_change_groups[] = {
    {PD_CHG_DEVICE, "device"}, {PD_CHG_WIFI, "wifi"}, {PD_CHG_HA, "ha"},
    {PD_CHG_POWER, "power"},   {PD_CHG_TOUCH, "touch"},
};

const pd_ext_change_group_t *pd_ext_change_groups(size_t *count)
{
    if (count != NULL) {
        *count = sizeof(k_change_groups) / sizeof(k_change_groups[0]);
    }
    return k_change_groups;
}

uint32_t pd_ext_settings_diff(const pd_settings_t *a, const pd_settings_t *b)
{
    return pwr_settings_diff(&a->pwr, &b->pwr);
}

bool pd_ext_settings_migrate(pd_settings_t *s)
{
    return pwr_settings_migrate(&s->pwr);
}

uint32_t pd_ext_settings_intent(const cJSON *root)
{
    const cJSON *pwr; /* Power section of the document. */
    const cJSON *cd;  /* Countdown duration member. */

    if (root == NULL) {
        return 0;
    }
    pwr = cJSON_GetObjectItemCaseSensitive(root, "pwr");
    cd = pwr != NULL ? cJSON_GetObjectItemCaseSensitive(pwr, "countdown_s") : NULL;
    return cJSON_IsNumber(cd) ? 1u : 0u; /* Bit 0: an explicit duration write, even of an unchanged value. */
}

void pd_ext_settings_applied(uint32_t intent, const pd_settings_t *after)
{
    if ((intent & 1u) != 0 && after != NULL) {
        pwr_control_countdown_duration_written(after->pwr.countdown_s); /* Reload the stored time left. */
    }
}

void pd_ext_ota(bool active)
{
    pwr_control_ota(active);
}

void pd_ext_button_short(void)
{
    /* Called by pwr_button.c for a short press of the GPIO10 button. The owner picks the target when it executes the toggle. */
    (void)pwr_control_command_async(PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0, false);
}
