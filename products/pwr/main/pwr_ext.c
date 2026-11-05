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
    case PD_EXT_START_LATE:
    case PD_EXT_START_SAFE:
    default:
        break; /* Safe mode starts no owner and no automation: the outputs stay as app_main left them. */
    }
}

void pd_ext_apply_printer(uint32_t mask)
{
    (void)mask; /* The power family has no printer. */
}

void pd_ext_apply(uint32_t mask)
{
    if ((mask & (PD_CHG_POWER | PD_CHG_TOUCH)) != 0) {
        pwr_control_settings_changed(); /* An atomic flag plus a wake-up: no queue, so a change cannot be lost. */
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

uint32_t pd_ext_settings_diff(const pd_settings_t *a, const pd_settings_t *b)
{
    return pwr_settings_diff(&a->pwr, &b->pwr);
}

bool pd_ext_settings_migrate(pd_settings_t *s)
{
    return pwr_settings_migrate(&s->pwr);
}

void pd_ext_ota(bool active)
{
    pwr_control_ota(active);
}

void pd_ext_button_short(void)
{
    pwr_snapshot_t snap; /* Current state, which decides the toggle. */

    /* No GPIO6 producer exists until gap G12 is resolved, so the core never calls this. The logical source stays testable. */
    pwr_control_snapshot(&snap);
    (void)pwr_control_command_async(PWR_CMD_RELAY_SET, PWR_SRC_BUTTON, !snap.relay, 0);
}
