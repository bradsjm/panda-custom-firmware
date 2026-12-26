/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Synchronous NVS adapter of the Breath filter, sensor calibration, operating state, and Home Assistant migration
 * flag. One namespace, no task and no queue. The owner writes the filter record only outside heat and accepts the
 * short flash call in its own context; the state saver task in breath_control.c writes the operating-state record. A
 * missing key is not an error for the caller; any other read or decode defect is, so the owner keeps usage unknown
 * instead of resetting it.
 * Owner: Breath product, Slice D. Contract: system contract 7.2 and 10.2.
 */
#include "breath_store.h"

#include <stddef.h>
#include <stdint.h>

#include "esp_log.h"
#include "nvs.h"

/** Log tag of this module. */
static const char *TAG = "breath_store";
/** NVS namespace of the filter record. Never "app_nvs". */
#define STORE_NAMESPACE "breath"
/** Key of the filter record. */
#define STORE_KEY_FILTER "filter"
/** Key of the Home Assistant discovery migration flag. */
#define STORE_KEY_HA_MIGRATED "ha_mig"
/** Key of the operating-state record. */
#define STORE_KEY_STATE "state"
/** Device calibration stays local across settings imports and resets. */
#define STORE_KEY_ELEMENT "element_gpio"

uint8_t breath_store_element_gpio(void)
{
    nvs_handle_t handle; /**< Calibration namespace. */
    uint8_t gpio = UINT8_MAX; /**< Unknown until the read succeeds. */
    esp_err_t err = nvs_open(STORE_NAMESPACE, NVS_READONLY, &handle); /**< Namespace or record result. */
    if (err == ESP_OK) {
        err = nvs_get_u8(handle, STORE_KEY_ELEMENT, &gpio);
        nvs_close(handle);
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return BREATH_DEFAULT_ELEMENT_GPIO;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "element pin read failed: %s", esp_err_to_name(err));
        return UINT8_MAX;
    }
    if (gpio > 1u) {
        ESP_LOGE(TAG, "invalid stored element pin: %u", (unsigned)gpio);
        return UINT8_MAX;
    }
    return gpio;
}

esp_err_t breath_store_save_element_gpio(uint8_t gpio)
{
    nvs_handle_t handle; /**< Calibration namespace. */
    esp_err_t err = nvs_open(STORE_NAMESPACE, NVS_READWRITE, &handle); /**< First storage error. */
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, STORE_KEY_ELEMENT, gpio);
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    return err;
}

esp_err_t breath_store_load_filter(breath_filter_record_t *out)
{
    uint8_t blob[BREATH_RECORD_FILTER_MAX]; /**< Read buffer. */
    nvs_handle_t handle;                    /**< Open handle. */
    size_t len = sizeof(blob);              /**< Read length. */
    esp_err_t err;                          /**< Outcome of the read. */

    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    err = nvs_open(STORE_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "filter namespace open failed: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_get_blob(handle, STORE_KEY_FILTER, blob, &len);
    nvs_close(handle);
    if (err != ESP_OK) {
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "filter read failed: %s", esp_err_to_name(err));
        }
        return err;
    }
    if (breath_filter_decode(blob, len, out) != BREATH_DECODE_OK) {
        ESP_LOGW(TAG, "filter record is not valid: %u bytes", (unsigned)len);
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t breath_store_save_filter(const breath_filter_record_t *record)
{
    uint8_t blob[BREATH_RECORD_FILTER_MAX]; /**< Encoded record. */
    nvs_handle_t handle;                    /**< Open handle. */
    size_t len;                             /**< Encoded length. */
    esp_err_t err;                          /**< First error. */

    if (record == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    len = breath_filter_encode(record, blob, sizeof(blob));
    if (len == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    err = nvs_open(STORE_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "filter namespace open failed: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_set_blob(handle, STORE_KEY_FILTER, blob, len);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "filter record not written: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t breath_store_load_state(breath_state_record_t *out)
{
    uint8_t blob[BREATH_RECORD_STATE_MAX]; /**< Read buffer. */
    nvs_handle_t handle;                   /**< Open handle. */
    size_t len = sizeof(blob);             /**< Read length. */
    esp_err_t err;                         /**< Outcome of the read. */

    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    err = nvs_open(STORE_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        /* A namespace that was never written is the same as a missing key. */
        return err;
    }
    err = nvs_get_blob(handle, STORE_KEY_STATE, blob, &len);
    nvs_close(handle);
    if (err != ESP_OK) {
        return err;
    }
    if (breath_state_decode(blob, len, out) != BREATH_DECODE_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t breath_store_save_state(const breath_state_record_t *record)
{
    uint8_t blob[BREATH_RECORD_STATE_MAX]; /**< Encoded record. */
    nvs_handle_t handle;                   /**< Open handle. */
    size_t len;                            /**< Encoded length. */
    esp_err_t err;                         /**< First error. */

    if (record == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    len = breath_state_encode(record, blob, sizeof(blob));
    if (len == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    err = nvs_open(STORE_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(handle, STORE_KEY_STATE, blob, len);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

bool breath_store_ha_migrated(void)
{
    nvs_handle_t handle; /* Open handle. */
    uint8_t value = 0u;  /* Stored flag. */
    esp_err_t err;       /* Outcome of the read. */

    err = nvs_open(STORE_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "migration flag namespace open failed: %s", esp_err_to_name(err));
        return false;
    }
    err = nvs_get_u8(handle, STORE_KEY_HA_MIGRATED, &value);
    nvs_close(handle);
    if (err != ESP_OK) {
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "migration flag read failed: %s", esp_err_to_name(err));
        }
        return false;
    }
    return value == 1u;
}

esp_err_t breath_store_set_ha_migrated(void)
{
    nvs_handle_t handle; /* Open handle. */
    esp_err_t err;       /* First error. */

    err = nvs_open(STORE_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "migration flag namespace open failed: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_set_u8(handle, STORE_KEY_HA_MIGRATED, 1u);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "migration flag not written: %s", esp_err_to_name(err));
    }
    return err;
}
