/**
 * Stock-compatible JSON translation of the Breath heater (system contract 6.2 and 6.4). It validates a whole frame
 * before any action and keeps one canonical model. No transport and no task here.
 * Owner: Breath product, Slice E. Contract: system contract 6.2, 6.4, 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

#include "breath_types.h"

/** One parsed legacy settings patch. */
typedef struct {
    bool have_target;   /**< target_c holds a requested shared target. */
    int target_c;       /**< Shared target in degrees C. */
    bool have_enable;   /**< work_on holds a value. */
    bool enable;        /**< Requested enabled state. */
    bool have_mode;     /**< work_mode holds a value. */
    breath_mode_t mode; /**< Requested mode. */
} breath_legacy_patch_t;

/**
 * Validates one legacy root object and fills the patch. Returns false and writes a reason into err for an unknown
 * writable member, a malformed value, or an unsupported printer type. A stub of Slice A returns false.
 */
bool breath_legacy_settings_patch(const cJSON *root, breath_legacy_patch_t *patch, char *err, size_t err_len);
/** Appends one legacy settings snapshot to root. Returns false on allocation failure. */
bool breath_legacy_settings_json(cJSON *root, const breath_settings_t *settings, const breath_snapshot_t *snapshot);
/** Appends one legacy status root. Returns false on allocation failure. */
bool breath_legacy_status_json(cJSON *root, const breath_snapshot_t *snapshot);
