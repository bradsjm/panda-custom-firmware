/**
 * NVS worker of the Breath runtime records. Slice A freeze: no task is created and every submit reports failure, so
 * no record is written and persistence reports unavailable until Slice D lands.
 * Owner: Breath product, Slice D. Contract: system contract 7.2 and 10.2.
 */
#include "breath_store.h"

esp_err_t breath_store_init(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

uint32_t breath_store_submit(breath_store_kind_t kind, const void *record, size_t len)
{
    (void)kind;
    (void)record;
    (void)len;
    return 0;
}

bool breath_store_result(breath_store_result_t *out)
{
    if (out != NULL) {
        *out = (breath_store_result_t){0};
        out->ok = false;
    }
    return false;
}

bool breath_store_filter(breath_filter_record_t *out)
{
    (void)out;
    return false;
}

bool breath_store_faults(breath_faults_record_t *out)
{
    (void)out;
    return false;
}

bool breath_store_latch(breath_latch_record_t *out)
{
    (void)out;
    return false;
}
