/**
 * Stock JSON translation of the Breath heater. Slice A freeze: every legacy mutation is refused and no snapshot is
 * generated, so a stock client cannot change heat before Slice E lands.
 * Owner: Breath product, Slice E. Contract: system contract 6.2 and 6.4.
 */
#include <stdio.h>

#include "breath_legacy.h"

bool breath_legacy_settings_patch(const cJSON *root, breath_legacy_patch_t *patch, char *err, size_t err_len)
{
    (void)root;
    if (patch != NULL) {
        *patch = (breath_legacy_patch_t){0};
    }
    if (err != NULL && err_len > 0) {
        snprintf(err, err_len, "legacy settings are not available yet");
    }
    return false;
}

bool breath_legacy_settings_json(cJSON *root, const breath_settings_t *settings, const breath_snapshot_t *snapshot)
{
    (void)root;
    (void)settings;
    (void)snapshot;
    return true;
}

bool breath_legacy_status_json(cJSON *root, const breath_snapshot_t *snapshot)
{
    (void)root;
    (void)snapshot;
    return true;
}
