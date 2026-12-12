/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Host fakes of the boundaries that pwr_ha.c and the compiled pd_ha.c call: the settings store, the owner seams, the
 * shared state JSON helper, the broker client, and FreeRTOS. Every call is recorded so a test can assert the exact
 * topic route, the payload of a number, and that a press topic never reads the stored duration. The Home Assistant
 * topics, unique ids, payload matcher, and JSON helpers are the shipped pd_ha.c code, compiled into the test.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mqtt_client.h"

#include "pd.h"
#include "pd_ext.h"
#include "pwr_control.h"

/* ---------------------------------------------------------------------------------------- network and product fakes */

/** Station MAC that pd_ha.c must use in every topic and unique id. */
#define FAKE_MAC "a0b1c2d3e4f5"

/** Descriptor of the power product, enough for the Home Assistant names and origin fields. */
static const pd_product_t k_product = {
    .family = PD_FAMILY_ID_POWER, .name = "Panda PWR", .model = "Panda PWR", .stock_project = "panda_pwr",
    .hostname_default = "pandapwr", .ap_ssid_prefix = "PandaPWR-", .ha_id = "panda_pwr",
    .ha_origin_name = "test", .ha_origin_url = "test", .button_gpio = -1,
};

const pd_product_t *pd_product(void)
{
    return &k_product;
}

const char *pd_net_mac_id(void)
{
    return FAKE_MAC;
}

/* ------------------------------------------------------------------------------------------ Home Assistant core fakes */

void host_log(const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
}

/* --------------------------------------------------------------------------------------------- settings store fakes */

char fake_settings_json[256];
size_t fake_settings_json_len;
bool fake_settings_persist;
uint32_t fake_settings_changed;
esp_err_t fake_settings_result = ESP_OK;
unsigned fake_settings_calls;
unsigned fake_settings_get_calls;
pd_settings_t fake_settings;

void pd_settings_get(pd_settings_t *out)
{
    fake_settings_get_calls++;
    *out = fake_settings;
}

esp_err_t pd_settings_apply_json(const char *json, size_t len, bool persist, uint32_t *changed_mask,
                                 char *error, size_t error_len)
{
    fake_settings_calls++;
    snprintf(fake_settings_json, sizeof(fake_settings_json), "%.*s",
             (int)(len < sizeof(fake_settings_json) ? len : sizeof(fake_settings_json) - 1), json);
    fake_settings_json_len = len; /* The supplied length itself, so a wrong length is visible to the test. */
    fake_settings_persist = persist;
    if (changed_mask != NULL) {
        *changed_mask = fake_settings_changed;
    }
    if (error != NULL && error_len > 0) {
        error[0] = '\0';
    }
    return fake_settings_result;
}

unsigned fake_activity_calls;
void pd_activity(void)
{
    fake_activity_calls++;
}

/* ------------------------------------------------------------------------------------------------- owner fakes */

pwr_snapshot_t fake_snapshot;

void pwr_control_snapshot(pwr_snapshot_t *out)
{
    *out = fake_snapshot;
}

pwr_result_t fake_cmd_results[8];
unsigned fake_cmd_result_count;
pwr_cmd_kind_t fake_cmd_kind[8];
pwr_cmd_source_t fake_cmd_source[8];
bool fake_cmd_on[8];
uint32_t fake_cmd_seconds[8];
bool fake_cmd_seconds_set[8];
unsigned fake_cmd_count;

pwr_result_t pwr_control_command(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds,
                                 bool have_seconds)
{
    pwr_result_t result = {200, PWR_REASON_OK}; /* Default accepted result. */
    unsigned i = fake_cmd_count;                /* Index of this call. */

    if (i < 8) {
        fake_cmd_kind[i] = kind;
        fake_cmd_source[i] = source;
        fake_cmd_on[i] = on;
        fake_cmd_seconds[i] = seconds;
        fake_cmd_seconds_set[i] = have_seconds;
    }
    fake_cmd_count++;
    if (i < fake_cmd_result_count) {
        result = fake_cmd_results[i];
    }
    return result;
}

pwr_result_t fake_emergency_result = {200, PWR_REASON_OK};
unsigned fake_emergency_calls;

pwr_result_t pwr_control_emergency(pwr_cmd_source_t source)
{
    (void)source;
    fake_emergency_calls++;
    return fake_emergency_result;
}

const char *pwr_result_text(pwr_result_t result)
{
    return result.status == 200u || result.status == 202u ? "" : "scripted refusal";
}

bool pwr_state_add_json(cJSON *root, const pwr_snapshot_t *snapshot)
{
    (void)snapshot;
    return cJSON_AddObjectToObject(root, "power") != NULL;
}

/* --------------------------------------------------------------------------------------------- core module fakes */

/** Fixed monotonic time of the host clock, in microseconds. */
#define FAKE_NOW_US 1000000

int64_t esp_timer_get_time(void)
{
    return FAKE_NOW_US;
}

bool pd_restart_reserve(void)
{
    return true; /* No upload runs in this dispatcher suite. */
}

void pd_restart_cancel(void) {}

esp_err_t pd_settings_flush(void)
{
    return ESP_OK;
}

uint32_t fake_restart_ms;
unsigned fake_restart_calls;

void pd_restart_later(uint32_t delay_ms)
{
    fake_restart_calls++;
    fake_restart_ms = delay_ms;
}

unsigned fake_log_calls;

void pd_log_event(pd_log_level_t level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
    (void)fake_log_calls;
}

const esp_app_desc_t *esp_app_get_description(void)
{
    static const esp_app_desc_t desc = {.version = "1.0.0", .project_name = "panda_pwr", .idf_ver = "v5.5.5"};

    return &desc;
}

/* ---------------------------------------------------------------------------------------------- FreeRTOS fakes */

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return (SemaphoreHandle_t)1;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t handle, TickType_t wait)
{
    (void)handle;
    (void)wait;
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t handle)
{
    (void)handle;
    return pdTRUE;
}

void vSemaphoreDelete(SemaphoreHandle_t handle)
{
    (void)handle;
}

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size)
{
    (void)length;
    (void)item_size;
    return (QueueHandle_t)1;
}

BaseType_t xQueueSend(QueueHandle_t queue, const void *item, TickType_t wait)
{
    (void)queue;
    (void)item;
    (void)wait;
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t wait)
{
    (void)queue;
    (void)item;
    (void)wait;
    return pdFALSE;
}

BaseType_t xQueueReset(QueueHandle_t queue)
{
    (void)queue;
    return pdTRUE;
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t queue)
{
    (void)queue;
    return 0;
}

void vQueueDelete(QueueHandle_t queue)
{
    (void)queue;
}

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t priority,
                       TaskHandle_t *out)
{
    (void)fn;
    (void)name;
    (void)stack;
    (void)arg;
    (void)priority;
    if (out != NULL) {
        *out = (TaskHandle_t)1;
    }
    return pdPASS;
}

void vTaskDelay(TickType_t ticks)
{
    (void)ticks;
}

void vTaskDelete(TaskHandle_t task)
{
    (void)task;
}

TickType_t xTaskGetTickCount(void)
{
    return 0;
}

/* ------------------------------------------------------------------------------------------------ MQTT fakes */

esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t *config)
{
    (void)config;
    return (esp_mqtt_client_handle_t)1;
}

esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t client, esp_mqtt_event_id_t event,
                                         void (*handler)(void *, esp_event_base_t, int32_t, void *), void *arg)
{
    (void)client;
    (void)event;
    (void)handler;
    (void)arg;
    return ESP_OK;
}

esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t client)
{
    (void)client;
    return ESP_OK;
}

esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t client)
{
    (void)client;
    return ESP_OK;
}

esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t client)
{
    (void)client;
    return ESP_OK;
}

int esp_mqtt_client_publish(esp_mqtt_client_handle_t client, const char *topic, const char *payload, int len, int qos,
                            int retain)
{
    (void)client;
    (void)topic;
    (void)payload;
    (void)len;
    (void)qos;
    (void)retain;
    return 0;
}

int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t client, const char *topic, int qos)
{
    (void)client;
    (void)topic;
    (void)qos;
    return 0;
}

UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task)
{
    (void)task;
    return 0;
}
