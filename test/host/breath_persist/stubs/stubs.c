/** Host implementations of the stubbed NVS, queue, and task calls of the Breath store suite. */
#include <stdlib.h>
#include <string.h>

#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

int fake_nvs_fail_writes, fake_nvs_write_count, fake_nvs_attempt_count, fake_nvs_opened_n;
char fake_nvs_opened[8][16];

/** One stored blob. */
typedef struct {
    char key[16];   /**< Record name. */
    uint8_t data[1024]; /**< Blob bytes. */
    size_t len;     /**< Stored length, 0 when absent. */
} fake_blob_t;

static fake_blob_t s_blobs[8]; /**< Stored records. */
static TaskFunction_t s_worker; /**< Recorded worker entry. */

/** Returns the slot of a key, or -1. */
static int blob_slot(const char *key)
{
    int i; /**< Slot index. */

    for (i = 0; i < 8; i++) {
        if (s_blobs[i].len != 0 && strcmp(s_blobs[i].key, key) == 0) {
            return i;
        }
    }
    return -1;
}

void fake_nvs_reset(void)
{
    memset(s_blobs, 0, sizeof(s_blobs));
    s_worker = NULL;
    fake_nvs_fail_writes = 0;
    fake_nvs_write_count = 0;
    fake_nvs_attempt_count = 0;
    fake_nvs_opened_n = 0;
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)mode;
    if (fake_nvs_opened_n < 8) {
        strncpy(fake_nvs_opened[fake_nvs_opened_n++], ns, 15);
    }
    *h = 1;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    int i = blob_slot(key); /**< Slot index. */

    (void)h;
    if (i < 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (out == NULL) {
        *len = s_blobs[i].len;
        return ESP_OK;
    }
    if (*len < s_blobs[i].len) {
        *len = s_blobs[i].len;
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(out, s_blobs[i].data, s_blobs[i].len);
    *len = s_blobs[i].len;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *data, size_t len)
{
    int i; /**< Slot index. */

    (void)h;
    fake_nvs_attempt_count++;
    if (fake_nvs_fail_writes > 0) {
        fake_nvs_fail_writes--;
        return ESP_FAIL;
    }
    i = blob_slot(key);
    if (i < 0) {
        for (i = 0; i < 8; i++) {
            if (s_blobs[i].len == 0) {
                break;
            }
        }
    }
    strncpy(s_blobs[i].key, key, 15);
    memcpy(s_blobs[i].data, data, len);
    s_blobs[i].len = len;
    fake_nvs_write_count++;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h)
{
    (void)h;
}

void fake_nvs_seed(const char *key, const void *data, size_t len)
{
    (void)nvs_set_blob(1, key, data, len);
}

size_t fake_nvs_read(const char *key, void *out, size_t cap)
{
    int i = blob_slot(key); /**< Slot index. */

    if (i < 0 || s_blobs[i].len > cap) {
        return 0;
    }
    memcpy(out, s_blobs[i].data, s_blobs[i].len);
    return s_blobs[i].len;
}

int xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, unsigned prio, TaskHandle_t *out)
{
    (void)name;
    (void)stack;
    (void)arg;
    (void)prio;
    (void)out;
    s_worker = fn;
    return pdPASS;
}

void fake_run_worker(void)
{
    if (s_worker != NULL) {
        s_worker(NULL); /* The worker drains the queue and returns when it is empty. */
    }
}

void vTaskDelay(uint32_t ticks)
{
    (void)ticks;
}

void vTaskDelete(TaskHandle_t task)
{
    (void)task;
}

/** One ring queue. */
struct fake_queue {
    unsigned depth;    /**< Capacity. */
    unsigned item_size;/**< Bytes per item. */
    unsigned head;     /**< Read index. */
    unsigned count;    /**< Queued items. */
    uint8_t items[4 * 1056]; /**< Storage for the four-item queue this module creates. */
};

static struct fake_queue s_queue; /**< The single queue of the store. */
static int s_queue_used;          /**< True when s_queue is live. */

QueueHandle_t xQueueCreate(unsigned depth, unsigned item_size)
{
    (void)depth;
    s_queue_used = 1;
    s_queue.item_size = item_size;
    s_queue.head = 0;
    s_queue.count = 0;
    return &s_queue;
}

int xQueueSend(QueueHandle_t q, const void *item, uint32_t wait)
{
    unsigned index; /**< Write index. */

    (void)wait;
    if (q == NULL || q->count >= 4) {
        return pdFALSE;
    }
    index = (q->head + q->count) % 4;
    memcpy(q->items + index * q->item_size, item, q->item_size);
    q->count++;
    return pdTRUE;
}

int xQueueReceive(QueueHandle_t q, void *item, uint32_t wait)
{
    (void)wait;
    if (q == NULL || q->count == 0) {
        return pdFALSE;
    }
    memcpy(item, q->items + q->head * q->item_size, q->item_size);
    q->head = (q->head + 1) % 4;
    q->count--;
    return pdTRUE;
}
