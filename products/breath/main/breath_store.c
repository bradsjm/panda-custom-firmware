/**
 * NVS worker of the Breath runtime records. One low-priority task owns namespace "breath" and its keys "filter",
 * "faults", and "latch". Producers copy a record into the queue and never wait on flash. A commit runs at most
 * once per submitted request, retries a bounded number of times, and is reported with the request generation. The
 * cached latch and fault list change only after a commit succeeds, so a failed clear leaves the fault active and a
 * failed fault write keeps the RAM latch. A malformed latch record loads as BREATH_FAULT_LATCH_UNREADABLE
 * (amendment U9). The stock "app_nvs" namespace is never opened here; only breath_inventory.c opens it, read-only.
 * Owner: Breath product, Slice D. Contract: system contract 7.2 and 10.2.
 */
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs.h"

#include "breath_store.h"

/** Log tag of this module. */
static const char *TAG = "breath_store";
/** NVS namespace of the runtime records. Never "app_nvs": the stock records are read-only and owned by the inventory. */
#define STORE_NAMESPACE "breath"
/** Key of the filter record. */
#define STORE_KEY_FILTER "filter"
/** Key of the fault list. */
#define STORE_KEY_FAULTS "faults"
/** Key of the latch record. */
#define STORE_KEY_LATCH "latch"
/** Number of queued requests. Producers drop a checkpoint instead of waiting. */
#define STORE_QUEUE_DEPTH 4
/** Stack bytes of the worker task. The largest local is the 1024-byte record buffer in init. */
#define STORE_TASK_STACK 3072
/** Task priority, below the output owner and the web server. */
#define STORE_TASK_PRIO 3
/** Total write attempts of one request before it reports failure. */
#define STORE_ATTEMPTS 3
/** Base delay of the bounded retry backoff, in milliseconds. */
#define STORE_RETRY_MS 20

/** One queued request: copied bytes plus their generation. */
typedef struct {
    breath_store_kind_t kind; /**< Record kind. */
    uint32_t generation;      /**< Request generation. */
    size_t len;               /**< Bytes in data. */
    uint8_t data[BREATH_RECORD_FAULTS_MAX]; /**< Encoded record. */
} store_request_t;

/** Queue and worker of this module. */
static QueueHandle_t s_queue;
/** Guards the cached records and the completion slot. */
static SemaphoreHandle_t s_lock;
/** Next request generation; 0 is reserved for a rejected submit. */
static uint32_t s_next_gen;
/** Cached filter record, valid when s_have_filter. */
static breath_filter_record_t s_filter;
/** Cached fault list, valid when s_have_faults. */
static breath_faults_record_t s_faults;
/** Cached latch, valid when s_have_latch. */
static breath_latch_record_t s_latch;
/** True when a committed filter record is cached. */
static bool s_have_filter;
/** True when a committed fault list is cached. */
static bool s_have_faults;
/** True when a latch state exists, including latch_unreadable. */
static bool s_have_latch;
/** Newest completion of the worker, pending until read. */
static breath_store_result_t s_result;
/** True while an unread completion waits in s_result. */
static bool s_result_pending;
/** True after a successful init. */
static bool s_ready;

/** Returns the NVS key of a kind, or NULL for an unknown kind. */
static const char *store_key(breath_store_kind_t kind)
{
    switch (kind) {
    case BREATH_STORE_FILTER:
        return STORE_KEY_FILTER;
    case BREATH_STORE_FAULTS:
        return STORE_KEY_FAULTS;
    case BREATH_STORE_LATCH:
        return STORE_KEY_LATCH;
    }
    return NULL;
}

/** Returns the largest record of a kind, or 0 for an unknown kind. */
static size_t store_max_len(breath_store_kind_t kind)
{
    switch (kind) {
    case BREATH_STORE_FILTER:
        return BREATH_RECORD_FILTER_MAX;
    case BREATH_STORE_FAULTS:
        return BREATH_RECORD_FAULTS_MAX;
    case BREATH_STORE_LATCH:
        return BREATH_RECORD_LATCH_MAX;
    }
    return 0;
}

/** Returns the decode result of an encoded record of a kind. */
static breath_decode_t store_decode(breath_store_kind_t kind, const uint8_t *data, size_t len)
{
    switch (kind) {
    case BREATH_STORE_FILTER: {
        breath_filter_record_t rec; /**< Decoded record. */

        return breath_filter_decode(data, len, &rec);
    }
    case BREATH_STORE_FAULTS: {
        breath_faults_record_t rec; /**< Decoded record. */

        return breath_faults_decode(data, len, &rec);
    }
    case BREATH_STORE_LATCH: {
        breath_latch_record_t rec; /**< Decoded record. */

        return breath_latch_decode(data, len, &rec);
    }
    }
    return BREATH_DECODE_BAD_VALUE;
}

/** Copies one committed encoded record into the cache. Called with s_lock held. */
static void store_cache_commit(breath_store_kind_t kind, const uint8_t *data, size_t len)
{
    switch (kind) {
    case BREATH_STORE_FILTER:
        if (breath_filter_decode(data, len, &s_filter) == BREATH_DECODE_OK) {
            s_have_filter = true;
        }
        break;
    case BREATH_STORE_FAULTS:
        if (breath_faults_decode(data, len, &s_faults) == BREATH_DECODE_OK) {
            s_have_faults = true;
        }
        break;
    case BREATH_STORE_LATCH:
        if (breath_latch_decode(data, len, &s_latch) == BREATH_DECODE_OK) {
            s_have_latch = true;
        }
        break;
    }
}

/** Writes one encoded record to NVS. Returns ESP_OK when the commit is durable. */
static esp_err_t store_write(breath_store_kind_t kind, const uint8_t *data, size_t len)
{
    nvs_handle_t handle; /**< Open handle. */
    esp_err_t err;       /**< Outcome. */

    err = nvs_open(STORE_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(handle, store_key(kind), data, len);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

/** Runs one queued request with bounded retry, then publishes its completion. */
static void store_process(const store_request_t *req)
{
    esp_err_t err = ESP_FAIL; /**< Outcome of the last attempt. */
    int attempt;              /**< Attempt index. */

    for (attempt = 0; attempt < STORE_ATTEMPTS; attempt++) {
        if (attempt > 0) {
            vTaskDelay(pdMS_TO_TICKS(STORE_RETRY_MS << (attempt - 1)));
        }
        err = store_write(req->kind, req->data, req->len);
        if (err == ESP_OK) {
            break;
        }
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "record %d generation %u not written: %s", (int)req->kind, (unsigned)req->generation,
                 esp_err_to_name(err));
    }
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    if (err == ESP_OK) {
        store_cache_commit(req->kind, req->data, req->len);
    }
    s_result = (breath_store_result_t){.kind = req->kind, .generation = req->generation, .ok = err == ESP_OK};
    s_result_pending = true;
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

/** Worker loop: one request at a time, in submission order. */
static void store_task(void *arg)
{
    store_request_t req; /**< Received request. */

    (void)arg;
    for (;;) {
        if (xQueueReceive(s_queue, &req, portMAX_DELAY) != pdTRUE) {
            break;
        }
        store_process(&req);
    }
    vTaskDelete(NULL);
}

esp_err_t breath_store_init(void)
{
    uint8_t blob[BREATH_RECORD_FAULTS_MAX]; /**< Static record buffer for the load. */
    nvs_handle_t handle;                     /**< Open handle. */
    size_t len;                              /**< Record length. */
    esp_err_t err;                           /**< Outcome. */
    breath_decode_t decoded;                 /**< Decode outcome. */

    if (s_ready) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    s_queue = xQueueCreate(STORE_QUEUE_DEPTH, sizeof(store_request_t));
    if (s_lock == NULL || s_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    err = nvs_open(STORE_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    /* Filter record. A damaged record reports unknown usage; it never resets to zero. */
    len = sizeof(blob);
    if (nvs_get_blob(handle, STORE_KEY_FILTER, blob, &len) == ESP_OK &&
        breath_filter_decode(blob, len, &s_filter) == BREATH_DECODE_OK) {
        s_have_filter = true;
    }
    /* Fault list. */
    len = sizeof(blob);
    if (nvs_get_blob(handle, STORE_KEY_FAULTS, blob, &len) == ESP_OK &&
        breath_faults_decode(blob, len, &s_faults) == BREATH_DECODE_OK) {
        s_have_faults = true;
    }
    /* Latch. Absent means no prior latch; malformed means latch_unreadable and refused heat. */
    len = sizeof(blob);
    if (nvs_get_blob(handle, STORE_KEY_LATCH, blob, &len) == ESP_OK) {
        memset(&s_latch, 0, sizeof(s_latch));
        decoded = breath_latch_decode(blob, len, &s_latch);
        if (decoded == BREATH_DECODE_OK) {
            s_have_latch = true;
        } else if (decoded != BREATH_DECODE_ABSENT) {
            s_have_latch = true;
            s_latch.version = BREATH_RECORD_VERSION;
            s_latch.code = BREATH_FAULT_LATCH_UNREADABLE;
            s_latch.valid = false;
        }
    }
    nvs_close(handle);
    if (xTaskCreate(store_task, "breath_store", STORE_TASK_STACK, NULL, STORE_TASK_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_ready = true;
    return ESP_OK;
}

uint32_t breath_store_submit(breath_store_kind_t kind, const void *record, size_t len)
{
    store_request_t req; /**< Request under construction. */
    uint32_t gen;        /**< Generation assigned to this request. */

    if (!s_ready || record == NULL || len == 0 || len > store_max_len(kind) || store_key(kind) == NULL) {
        return 0;
    }
    if (store_decode(kind, record, len) != BREATH_DECODE_OK) {
        return 0;
    }
    memset(&req, 0, sizeof(req));
    req.kind = kind;
    req.len = len;
    memcpy(req.data, record, len);
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    gen = ++s_next_gen;
    if (gen == 0) {
        gen = ++s_next_gen; /* Generation 0 means "rejected"; wrap past it. */
    }
    req.generation = gen;
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    if (xQueueSend(s_queue, &req, 0) != pdTRUE) {
        return 0;
    }
    return gen;
}

bool breath_store_result(breath_store_result_t *out)
{
    bool pending; /**< Completion availability. */

    if (out == NULL || !s_ready) {
        return false;
    }
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    pending = s_result_pending;
    if (pending) {
        *out = s_result;
        s_result_pending = false;
    }
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    return pending;
}

bool breath_store_filter(breath_filter_record_t *out)
{
    bool have; /**< Cached record availability. */

    if (out == NULL || !s_ready) {
        return false;
    }
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    have = s_have_filter;
    if (have) {
        *out = s_filter;
    }
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    return have;
}

bool breath_store_faults(breath_faults_record_t *out)
{
    bool have; /**< Cached record availability. */

    if (out == NULL || !s_ready) {
        return false;
    }
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    have = s_have_faults;
    if (have) {
        *out = s_faults;
    }
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    return have;
}

bool breath_store_latch(breath_latch_record_t *out)
{
    bool have; /**< Cached latch availability. */

    if (out == NULL || !s_ready) {
        return false;
    }
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    have = s_have_latch;
    if (have) {
        *out = s_latch;
    }
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    return have;
}
