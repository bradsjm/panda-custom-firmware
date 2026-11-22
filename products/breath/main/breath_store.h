/**
 * One low-priority NVS worker for the Breath runtime records (namespace "breath"). Producers submit copied values;
 * the output owner never waits on flash. No other module opens the namespace.
 * Owner: Breath product, Slice D. Contract: system contract 7.2 and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "breath_persist.h"

/** Kind of a persistence request. */
typedef enum {
    BREATH_STORE_FILTER = 0, /**< Checkpoint the filter record. */
    BREATH_STORE_FAULTS,     /**< Persist the fault list. */
    BREATH_STORE_LATCH       /**< Persist the latch. */
} breath_store_kind_t;

/** One completion, tagged with its request generation. */
typedef struct {
    breath_store_kind_t kind; /**< Record kind. */
    uint32_t generation;      /**< Request generation, echoed from breath_store_submit(). */
    bool ok;                  /**< The commit succeeded. */
} breath_store_result_t;

/** Starts the worker and loads the records. Call once at boot before the owner starts. */
esp_err_t breath_store_init(void);
/** Copies the request and returns its generation without waiting for flash. Returns 0 when the queue is full. */
uint32_t breath_store_submit(breath_store_kind_t kind, const void *record, size_t len);
/** Copies the newest completion into out. Returns false when none is pending. */
bool breath_store_result(breath_store_result_t *out);
/** Copies the loaded filter record. Returns false when no valid record exists. */
bool breath_store_filter(breath_filter_record_t *out);
/** Copies the loaded fault list. Returns false when no valid record exists. */
bool breath_store_faults(breath_faults_record_t *out);
/** Copies the loaded latch. Returns false when no valid record exists. */
bool breath_store_latch(breath_latch_record_t *out);
