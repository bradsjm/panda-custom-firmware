/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host stubs of the ESP-IDF and product boundaries of pwr_control.c: the FreeRTOS primitives, the GPIO bus, NVS, the
 * clock, the settings store, and the adapters that need a device. Each stub records what the owner did, so the tests
 * assert the shipped sequencing instead of restating it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stub_api.h"

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "pwr_board.h"
#include "pwr_button.h"
#include "pwr_history.h"
#include "pwr_indicator.h"
#include "pwr_meter.h"
#include "pwr_settings.h"
#include "pwr_touch.h"

int64_t stub_now_us;
void (*stub_owner_pump)(void);
void (*stub_owner_boot)(void);

int stub_pin_level[64];
bool stub_pin_bad_readback[64];
stub_ev_t stub_events[128];
int stub_event_count;

bool stub_nvs_fail_relay;
bool stub_nvs_fail_energy;
int stub_nvs_relay_attempts;
int stub_nvs_energy_attempts;
bool stub_nvs_relay_present;
bool stub_nvs_relay_value;
/** relay_last value staged by nvs_set_u8 and made durable only by nvs_commit, as in real NVS. */
static bool s_relay_staged;
/** Staged relay_last value. */
static bool s_relay_staged_value;
bool stub_nvs_energy_present;
uint64_t stub_nvs_energy_mwh;
uint8_t stub_nvs_runtime[8];
bool stub_nvs_runtime_present;

bool stub_net_sta_connected;
char stub_net_sta_ip[16];
/** Real link logic shared by HTTP dispatch and Touch snapshots. */
pwr_touch_logic_t stub_link;
/** Injected peer erase failure. */
bool stub_fail_peer_erase;
/** Network completion to release to the owner. */
pd_net_touch_status_t stub_record_net;
/** Network results forwarded by the owner. */
int stub_record_results;
/** Attempts by the owner to save Wi-Fi credentials. */
int stub_wifi_attempts;
pwr_touch_action_t stub_touch_rx_action;
bool stub_touch_rx_poll_status;
pwr_touch_status_t stub_touch_status;
int stub_touch_status_count;

pd_settings_t stub_store;
bool stub_store_write_fail;
int stub_store_saves;
int stub_state_touches;

/** Fake semaphore: a count and the wait that the start path performs. */
struct stub_sem {
    int count; /**< Available count. */
    bool ack;  /**< True for the start acknowledgement. */
};

/** Fake event group. */
struct stub_eg {
    EventBits_t bits; /**< Current bits. */
};

/** Pool of fake semaphores, reused by successive owner boots. */
static struct stub_sem s_sems[8];
/** Pool of fake event groups, reused by successive owner boots. */
static struct stub_eg s_egs[2];
/** Next pool slot. */
static unsigned s_sem_next, s_eg_next;
/** Identity of the owner task. */
static int s_owner_task_id;
/** Identity of every producer task. */
static int s_producer_task_id;
/** True while the test runs owner code that only the owner task may run. */
static bool s_in_owner;

/** Records one stub event. */
static void record(stub_ev_kind_t kind, int pin, int level)
{
    if (stub_event_count < (int)(sizeof(stub_events) / sizeof(stub_events[0]))) {
        stub_events[stub_event_count].kind = kind;
        stub_events[stub_event_count].pin = pin;
        stub_events[stub_event_count].level = level;
        stub_event_count++;
    }
}

void stub_enter_owner(bool in_owner)
{
    s_in_owner = in_owner;
}

static void reset_blobs(void);

void stub_reset(void)
{
    reset_blobs();
    stub_flush_calls = 0;
    stub_flush_probe = NULL;
    s_sem_next = 0;
    s_eg_next = 0;
    s_in_owner = false;
    memset(stub_pin_level, 0, sizeof(stub_pin_level));
    memset(stub_pin_bad_readback, 0, sizeof(stub_pin_bad_readback));
    memset(stub_events, 0, sizeof(stub_events));
    stub_event_count = 0;
    stub_now_us = 0;
    stub_owner_pump = NULL;
    stub_owner_boot = NULL;
    stub_nvs_fail_relay = false;
    stub_nvs_fail_energy = false;
    stub_nvs_relay_attempts = 0;
    stub_nvs_energy_attempts = 0;
    stub_nvs_relay_present = false;
    stub_nvs_relay_value = false;
    s_relay_staged = false;
    stub_nvs_energy_present = false;
    stub_nvs_energy_mwh = 0;
    memset(stub_nvs_runtime, 0, sizeof(stub_nvs_runtime));
    stub_nvs_runtime_present = false;
    stub_net_sta_connected = false;
    memset(stub_net_sta_ip, 0, sizeof(stub_net_sta_ip));
    memset(&stub_touch_rx_action, 0, sizeof(stub_touch_rx_action));
    pwr_touch_logic_init(&stub_link, NULL, 0);
    stub_fail_peer_erase = false;
    memset(&stub_record_net, 0, sizeof(stub_record_net));
    stub_record_results = 0;
    stub_wifi_attempts = 0;
    stub_touch_rx_poll_status = false;
    memset(&stub_touch_status, 0, sizeof(stub_touch_status));
    stub_touch_status_count = 0;
    stub_store_write_fail = false;
    stub_store_saves = 0;
    stub_state_touches = 0;
    stub_store_defaults();
}

void stub_store_defaults(void)
{
    memset(&stub_store, 0, sizeof(stub_store));
    stub_store.pwr.relay_boot = PWR_BOOT_LAST;
    stub_store.pwr.countdown_s = 60;
    stub_store.pwr.protect.limit_s = 30;
    stub_store.pwr.protect.sustained_min = 20;
    stub_store.pwr.protect.meter_fail_off = true;
}

int stub_event_find(stub_ev_kind_t kind, int from)
{
    int i; /**< Event index. */

    for (i = from; i < stub_event_count; i++) {
        if (stub_events[i].kind == kind) {
            return i;
        }
    }
    return -1;
}

/* ---------------------------------------------------------------- clock */

int64_t esp_timer_get_time(void)
{
    return stub_now_us;
}

/* ---------------------------------------------------------------- GPIO */

esp_err_t gpio_set_level(int pin, int level)
{
    if (pin >= 0 && pin < (int)(sizeof(stub_pin_level) / sizeof(stub_pin_level[0]))) {
        stub_pin_level[pin] = level;
    }
    record(STUB_EV_GPIO, pin, level);
    return ESP_OK;
}

int gpio_get_level(int pin)
{
    if (pin < 0 || pin >= (int)(sizeof(stub_pin_level) / sizeof(stub_pin_level[0]))) {
        return 0;
    }
    if (stub_pin_bad_readback[pin]) {
        return stub_pin_level[pin] == 0 ? 1 : 0;
    }
    return stub_pin_level[pin];
}

/* ---------------------------------------------------------------- heap and watchdog */

size_t heap_caps_get_free_size(unsigned caps)
{
    (void)caps;
    return 100000;
}

size_t heap_caps_get_minimum_free_size(unsigned caps)
{
    (void)caps;
    return 50000;
}

size_t heap_caps_get_largest_free_block(unsigned caps)
{
    (void)caps;
    return 40000;
}

esp_err_t esp_task_wdt_add(void *task)
{
    (void)task;
    return ESP_OK;
}

esp_err_t esp_task_wdt_reset(void)
{
    return ESP_OK;
}

const char *esp_err_to_name(esp_err_t err)
{
    return err == ESP_OK ? "ESP_OK" : "ESP_ERR";
}

/* ---------------------------------------------------------------- semaphores, tasks, event groups */

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    struct stub_sem *s = &s_sems[s_sem_next++ % (sizeof(s_sems) / sizeof(s_sems[0]))]; /**< Reused semaphore. */

    memset(s, 0, sizeof(*s));
    return s;
}

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    struct stub_sem *s = &s_sems[s_sem_next++ % (sizeof(s_sems) / sizeof(s_sems[0]))]; /**< Reused semaphore. */

    memset(s, 0, sizeof(*s));
    s->ack = true;
    return s;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks)
{
    (void)ticks;
    if (sem == NULL) {
        return pdFALSE;
    }
    if (sem->count > 0) {
        sem->count--;
        return pdTRUE;
    }
    if (sem->ack && stub_owner_boot != NULL) {
        /* The real owner task boots and then gives the acknowledgement that this take waits for. */
        stub_owner_boot();
        if (sem->count > 0) {
            sem->count--;
            return pdTRUE;
        }
    }
    return pdFALSE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t sem)
{
    if (sem == NULL) {
        return pdFALSE;
    }
    sem->count++;
    return pdTRUE;
}

BaseType_t xTaskCreate(void (*entry)(void *), const char *name, uint32_t stack, void *arg, unsigned prio,
                       TaskHandle_t *out)
{
    (void)entry;
    (void)name;
    (void)stack;
    (void)arg;
    (void)prio;
    if (out != NULL) {
        *out = &s_owner_task_id;
    }
    return pdPASS;
}

void vTaskDelete(TaskHandle_t task)
{
    (void)task;
}

TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return s_in_owner ? &s_owner_task_id : &s_producer_task_id;
}

UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task)
{
    (void)task;
    return 1000;
}

uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t ticks)
{
    (void)clear_on_exit;
    (void)ticks;
    return 0;
}

void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *higher_prio_woken)
{
    (void)task;
    if (higher_prio_woken != NULL) {
        *higher_prio_woken = pdFALSE;
    }
}

void xTaskNotifyGive(TaskHandle_t task)
{
    (void)task;
}

void vTaskDelay(TickType_t ticks)
{
    (void)ticks;
}

EventGroupHandle_t xEventGroupCreate(void)
{
    struct stub_eg *eg = &s_egs[s_eg_next++ % (sizeof(s_egs) / sizeof(s_egs[0]))]; /**< Reused event group. */

    memset(eg, 0, sizeof(*eg));
    return eg;
}

EventBits_t xEventGroupSetBits(EventGroupHandle_t eg, EventBits_t bits)
{
    if (eg == NULL) {
        return 0;
    }
    eg->bits |= bits;
    record(STUB_EV_SIGNAL, 0, (int)bits);
    return eg->bits;
}

EventBits_t xEventGroupClearBits(EventGroupHandle_t eg, EventBits_t bits)
{
    if (eg == NULL) {
        return 0;
    }
    eg->bits &= ~bits;
    return eg->bits;
}

EventBits_t xEventGroupGetBits(EventGroupHandle_t eg)
{
    return eg == NULL ? 0 : eg->bits;
}

EventBits_t xEventGroupWaitBits(EventGroupHandle_t eg, EventBits_t bits, BaseType_t clear, BaseType_t wait_all,
                                TickType_t ticks)
{
    EventBits_t have; /**< Bits of interest that are set. */

    if (eg == NULL) {
        return 0;
    }
    if (stub_owner_pump != NULL) {
        s_in_owner = true;  /* The owner task runs and may complete the ticket this producer waits for. */
        stub_owner_pump();
        s_in_owner = false;
    } else {
        stub_now_us += (int64_t)ticks * 1000; /* No other task runs: the wait lasts its whole timeout. */
    }
    have = eg->bits & bits;
    if ((wait_all != pdFALSE ? have == bits : have != 0) && clear != pdFALSE) {
        eg->bits &= ~have;
    }
    return have;
}

/* ---------------------------------------------------------------- NVS */

/** One fake NVS record. */
typedef struct {
    char key[16];   /**< Key name. */
    uint8_t bytes[64]; /**< Value bytes. */
    size_t len;     /**< Value length. */
    bool blob;      /**< True when the value is a blob. */
    bool present;   /**< True when the key exists. */
} stub_nvs_rec_t;

/** Fake namespace contents. */
static stub_nvs_rec_t s_nvs[] = {
    {"", {0}, 0, false, false},
    {"", {0}, 0, false, false},
    {"", {0}, 0, false, false},
    {"", {0}, 0, false, false},
    {"", {0}, 0, false, false},
};

/** A fresh device has no records left by another test. */
static void reset_blobs(void)
{
    memset(s_nvs, 0, sizeof(s_nvs));
}

/** Returns the record of one key, or NULL. */
static stub_nvs_rec_t *nvs_rec(const char *key)
{
    size_t i; /**< Record index. */

    for (i = 0; i < sizeof(s_nvs) / sizeof(s_nvs[0]); i++) {
        if (s_nvs[i].present && strcmp(s_nvs[i].key, key) == 0) {
            return &s_nvs[i];
        }
    }
    return NULL;
}

/** Returns a free record slot. */
static stub_nvs_rec_t *nvs_slot(const char *key)
{
    size_t i; /**< Record index. */

    for (i = 0; i < sizeof(s_nvs) / sizeof(s_nvs[0]); i++) {
        if (!s_nvs[i].present) {
            memset(&s_nvs[i], 0, sizeof(s_nvs[i]));
            snprintf(s_nvs[i].key, sizeof(s_nvs[i].key), "%s", key);
            return &s_nvs[i];
        }
    }
    return NULL;
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)ns;
    (void)mode;
    if (h != NULL) {
        *h = 1;
    }
    return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out)
{
    (void)h;
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(key, "relay_last") == 0) {
        if (!stub_nvs_relay_present) {
            return ESP_ERR_NVS_NOT_FOUND;
        }
        *out = stub_nvs_relay_value ? 1u : 0u;
        return ESP_OK;
    }
    return ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t value)
{
    (void)h;
    if (strcmp(key, "relay_last") == 0) {
        stub_nvs_relay_attempts++;
        if (stub_nvs_fail_relay) {
            return ESP_FAIL;
        }
        s_relay_staged = true; /* Not durable until nvs_commit. */
        s_relay_staged_value = value != 0;
        record(STUB_EV_NVS_RELAY, PWR_PIN_RELAY, stub_pin_level[PWR_PIN_RELAY]);
        return ESP_OK;
    }
    return ESP_ERR_INVALID_ARG;
}

esp_err_t nvs_get_u64(nvs_handle_t h, const char *key, uint64_t *out)
{
    (void)h;
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(key, "energy") == 0) {
        if (!stub_nvs_energy_present) {
            return ESP_ERR_NVS_NOT_FOUND;
        }
        *out = stub_nvs_energy_mwh;
        return ESP_OK;
    }
    return ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_set_u64(nvs_handle_t h, const char *key, uint64_t value)
{
    (void)h;
    if (strcmp(key, "energy") == 0) {
        stub_nvs_energy_attempts++;
        if (stub_nvs_fail_energy) {
            return ESP_FAIL;
        }
        stub_nvs_energy_present = true;
        stub_nvs_energy_mwh = value;
        record(STUB_EV_NVS_ENERGY, 0, 0);
        return ESP_OK;
    }
    return ESP_ERR_INVALID_ARG;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    stub_nvs_rec_t *r; /**< Record. */

    (void)h;
    if (len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(key, "pwr_runtime") == 0) {
        if (!stub_nvs_runtime_present) {
            return ESP_ERR_NVS_NOT_FOUND;
        }
        if (out == NULL) {
            *len = sizeof(stub_nvs_runtime);
            return ESP_OK;
        }
        if (*len < sizeof(stub_nvs_runtime)) {
            return ESP_ERR_INVALID_ARG;
        }
        memcpy(out, stub_nvs_runtime, sizeof(stub_nvs_runtime));
        *len = sizeof(stub_nvs_runtime);
        return ESP_OK;
    }
    r = nvs_rec(key);
    if (r == NULL) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (out == NULL) {
        *len = r->len;
        return ESP_OK;
    }
    if (*len < r->len) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(out, r->bytes, r->len);
    *len = r->len;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *val, size_t len)
{
    stub_nvs_rec_t *r; /**< Target record. */

    (void)h;
    if (len > sizeof(r->bytes)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(key, "pwr_runtime") == 0) {
        if (len == sizeof(stub_nvs_runtime)) {
            memcpy(stub_nvs_runtime, val, len);
            stub_nvs_runtime_present = true;
            return ESP_OK;
        }
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(key, "protect_trip") == 0) {
        record(STUB_EV_NVS_TRIP, 0, 1);
    }
    r = nvs_rec(key);
    if (r == NULL) {
        r = nvs_slot(key);
    }
    if (r == NULL) {
        return ESP_FAIL;
    }
    memcpy(r->bytes, val, len);
    r->len = len;
    r->blob = true;
    r->present = true;
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    stub_nvs_rec_t *r = nvs_rec(key); /**< Record. */

    (void)h;
    if (r == NULL) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (stub_fail_peer_erase && strcmp(key, "touch_peer") == 0) {
        return ESP_FAIL;
    }
    if (strcmp(key, "protect_trip") == 0) {
        record(STUB_EV_NVS_TRIP, 0, 0);
    }
    memset(r, 0, sizeof(*r));
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    if (s_relay_staged) {
        stub_nvs_relay_present = true;
        stub_nvs_relay_value = s_relay_staged_value;
        s_relay_staged = false;
        record(STUB_EV_NVS_COMMIT, PWR_PIN_RELAY, stub_pin_level[PWR_PIN_RELAY]);
    }
    return ESP_OK;
}

void nvs_close(nvs_handle_t h)
{
    (void)h;
    s_relay_staged = false; /* A close without a commit drops the staged value. */
}

/* ---------------------------------------------------------------- settings store */

void pd_settings_get(pd_settings_t *out)
{
    if (out != NULL) {
        *out = stub_store;
    }
}

esp_err_t pd_settings_update(pd_settings_mutate_fn mutate, void *ctx, bool persist, uint32_t *changed_mask,
                             char *err, size_t err_len)
{
    pd_settings_t cand = stub_store; /**< Candidate record. */

    stub_store_saves++;
    if (mutate != NULL && !mutate(&cand, ctx, err, err_len)) {
        return ESP_ERR_INVALID_ARG;
    }
    stub_store = cand;
    if (changed_mask != NULL) {
        *changed_mask = 1;
    }
    if (persist && stub_store_write_fail) {
        return ESP_FAIL; /* In RAM, not durable: the store keeps the accepted value and marks the record dirty. */
    }
    return ESP_OK;
}

esp_err_t pd_settings_try_update(pd_settings_mutate_fn mutate, void *ctx, uint32_t *changed_mask)
{
    return pd_settings_update(mutate, ctx, false, changed_mask, NULL, 0);
}

int stub_flush_calls;
void (*stub_flush_probe)(void);

esp_err_t pd_settings_flush(void)
{
    stub_flush_calls++;
    if (stub_flush_probe != NULL) {
        stub_flush_probe();
    }
    return stub_store_write_fail ? ESP_FAIL : ESP_OK;
}

esp_err_t pd_settings_apply_wifi_if_unset(const char *ssid, const char *password, bool *applied)
{
    stub_wifi_attempts++;
    (void)ssid;
    (void)password;
    if (applied != NULL) {
        *applied = false;
    }
    return ESP_OK;
}

void pd_settings_changed(uint32_t mask)
{
    (void)mask;
}

void pd_log_event(pd_log_level_t level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
}

void pd_state_touch(void)
{
    stub_state_touches++;
}

void pd_net_status(pd_net_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->sta_configured = stub_net_sta_connected;
    out->sta_connected = stub_net_sta_connected;
    if (stub_net_sta_connected) {
        memcpy(out->sta_ip, stub_net_sta_ip, sizeof(out->sta_ip) - 1u);
    }
}

void pd_net_touch_status(pd_net_touch_status_t *out)
{
    *out = stub_record_net;
}

void pd_net_touch_record_apply(uint32_t generation, uint8_t channel)
{
    stub_record_net.record_generation = generation;
    stub_record_net.record_done = false;
    (void)channel;
}

size_t pd_ha_stack_high_water(void)
{
    return 0;
}

/* ---------------------------------------------------------------- device-only adapters */

esp_err_t pwr_meter_open(pwr_meter_t *m)
{
    if (m != NULL) {
        memset(m, 0, sizeof(*m));
    }
    return ESP_OK;
}

bool pwr_meter_busy(const pwr_meter_t *m)
{
    (void)m;
    return false;
}

bool pwr_meter_step(pwr_meter_t *m, int64_t now_us, pwr_sample_t *sample)
{
    (void)m;
    (void)now_us;
    (void)sample;
    return false;
}

void pwr_meter_publish_energy(pwr_meter_t *m)
{
    if (m != NULL) {
        /* The driver copy is this one assignment (pwr_meter.c); the owner's call to it is what this build observes. */
        m->published_energy = m->energy;
    }
}

void pwr_button_start(void)
{
}

void pwr_button_service(int64_t now_us)
{
    (void)now_us;
}

bool pwr_button_busy(void)
{
    return false;
}

void pwr_indicator_start(void)
{
}

void pwr_indicator_update(const pwr_snapshot_t *snap, int64_t now_us, bool hotspot)
{
    (void)snap;
    (void)now_us;
    (void)hotspot;
}

void pwr_indicator_safe_off(void)
{
}

esp_err_t pwr_touch_start(void)
{
    return ESP_OK;
}

bool pwr_touch_running(void)
{
    return true;
}

bool pwr_touch_commands_ready(void)
{
    return true;
}

int pwr_touch_queue_status(const pwr_touch_status_t *status, int64_t now_us)
{
    (void)now_us;
    if (status == NULL) {
        return -1;
    }
    stub_touch_status = *status;
    stub_touch_status_count++;
    return 0;
}

void pwr_touch_record_applied(bool accepted, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    stub_record_results++;
    (void)accepted;
    (void)now_us;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
}

const uint8_t *pwr_touch_record_blob(void)
{
    return NULL;
}

void pwr_touch_record_persisted(bool ok, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    pwr_touch_input_t done = {.kind = PWR_TOUCH_EV_DONE, .done = PWR_TOUCH_DONE_RECORD, .ok = ok,
                              .generation = stub_link.generation};
    pwr_touch_effects_t fx;

    pwr_touch_logic_event(&stub_link, &done, now_us, &fx);
    *out = (pwr_touch_owner_fx_t){.publish = fx.publish};
}

void pwr_touch_handle_rx(const pwr_touch_rx_t *rx, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    (void)rx;
    (void)now_us;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        /* The radio decode is a separate unit (pwr_touch_logic.c, covered by test/host/pwr_touch); this stub stands for
         * the adapter that hands the owner one decoded action, so the owner's apply path is what these cases prove. */
        out->has_action = stub_touch_rx_action.kind != PWR_TOUCH_ACT_NONE;
        out->action = stub_touch_rx_action;
        out->poll_status = stub_touch_rx_poll_status;
    }
}

void pwr_touch_handle_http_frame(const uint8_t *frame, size_t available, uint8_t frame_len, uint32_t client_ip,
                                 int64_t arrival_us, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    pwr_touch_effects_t fx;

    (void)now_us;
    pwr_touch_logic_http_frame(&stub_link, frame, available, frame_len, client_ip, arrival_us, &fx);
    *out = (pwr_touch_owner_fx_t){.action = fx.action, .has_action = fx.action.kind != PWR_TOUCH_ACT_NONE,
                                 .handler_result = fx.handler_result, .handler_result_valid = fx.handler_result_valid,
                                 .publish = fx.publish};
}

void pwr_touch_handle_http_contact(uint32_t client_ip, int64_t arrival_us, int64_t now_us, pwr_touch_owner_fx_t *out)
{
    (void)client_ip;
    (void)arrival_us;
    (void)now_us;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
}

void pwr_touch_step(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    (void)now_us;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
}

void pwr_touch_tx_hold(bool hold)
{
    (void)hold;
}

void pwr_touch_action_done(bool accepted, pwr_touch_owner_fx_t *out)
{
    pwr_touch_effects_t fx = {0};

    pwr_touch_logic_action_commit(&stub_link, accepted, &fx);
    out->publish |= fx.publish;
}

pwr_touch_cmd_result_t pwr_touch_bind_start(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    (void)now_us;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    return PWR_TOUCH_CMD_OK;
}

pwr_touch_cmd_result_t pwr_touch_unbind(int64_t now_us, pwr_touch_owner_fx_t *out)
{
    pwr_touch_input_t event = {.kind = PWR_TOUCH_EV_UNBIND};
    pwr_touch_effects_t fx;

    pwr_touch_logic_event(&stub_link, &event, now_us, &fx);
    *out = (pwr_touch_owner_fx_t){.persist_erase = fx.erase_record, .publish = fx.publish};
    stub_link.persist_pending |= fx.erase_record;
    return stub_link.persist_pending ? PWR_TOUCH_CMD_ERASE_PENDING : PWR_TOUCH_CMD_OK;
}

int64_t pwr_touch_deadline(int64_t now_us)
{
    (void)now_us;
    return INT64_MAX;
}

void pwr_touch_snapshot(pwr_touch_snapshot_t *out, int64_t now_us)
{
    pwr_touch_logic_snapshot(&stub_link, now_us, out);
}

void pwr_touch_log_diag(const pwr_touch_diag_t *diag, int64_t now_us)
{
    (void)diag;
    (void)now_us;
}

bool pwr_settings_ota_admit(const pwr_settings_t *cur, const pwr_settings_t *cand, bool ota_active, char *err,
                            size_t err_len)
{
    (void)cur;
    (void)cand;
    (void)ota_active;
    (void)err;
    (void)err_len;
    return true;
}
