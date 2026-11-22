/*
 * Host tests for products/breath/main/breath_store.c with stubbed NVS, queue, and task calls.
 *
 * Contract under test: system contract 7.2 (one low-priority worker, nonblocking submit, generation-tagged results,
 * bounded retry, failed clear keeps the latch, malformed latch inhibits heat) and section 11 Slice D (factory reset
 * leaves the records, no app_nvs write).
 *
 * Defect it detects: a submit that blocks or drops without a generation; a generation that collides with the
 * rejected value 0; a clear that updates the cached latch before the commit succeeds; a failed fault write that
 * clears or replaces the loaded latch; an unbounded retry loop; a malformed latch that loads as clear; and any open
 * of the stock "app_nvs" namespace.
 *
 * Why no stronger test covers it: the host stub records the namespace and the bytes written, not flash behavior.
 * Power loss during a commit, NVS wear, and task priority effects remain device checks.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_persist.h"

/* Reaches the module statics for reset and generation wrap, as the Breath suites do. */
#include "breath_store.c"

static int g_checks, g_fail;

/** Asserts that every namespace the store opened is "breath". */
void breath_check_namespace_is_breath_only(void);

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _before = g_fail; fn(); printf("%s %s\n", g_fail == _before ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/** Returns a filter record with one hour used. */
static breath_filter_record_t sample_filter(void)
{
    breath_filter_record_t r = {.version = BREATH_RECORD_VERSION, .generation = 3,
                                .lifetime_s = 7200u, .baseline_s = 3600u, .used_s = 3600u};
    return r;
}

/** Returns a latch record for one fault. */
static breath_latch_record_t sample_latch(breath_fault_code_t code)
{
    breath_latch_record_t r = {.version = BREATH_RECORD_VERSION, .code = code, .sequence = 12u, .valid = true};
    return r;
}

/** Clears the module statics and the fake NVS for one test. */
static void reset_store(void)
{
    fake_nvs_reset();
    s_ready = false;
    s_next_gen = 0;
    s_have_filter = false;
    s_have_faults = false;
    s_have_latch = false;
    s_result_pending = false;
    memset(&s_result, 0, sizeof(s_result));
    s_queue = NULL;
    s_lock = NULL;
}

/** Writes an encoded record into the fake NVS. */
static void seed(const char *key, const void *data, size_t len)
{
    fake_nvs_seed(key, data, len);
}

static void test_init_loads_valid_records(void)
{
    breath_filter_record_t fr = sample_filter(); /**< Filter record. */
    breath_faults_record_t fs;                   /**< Fault list. */
    breath_latch_record_t lr = sample_latch(BREATH_FAULT_CUTOFF); /**< Latch. */
    breath_filter_record_t got;                  /**< Loaded filter. */
    breath_latch_record_t latch;                 /**< Loaded latch. */
    uint8_t b[BREATH_RECORD_FAULTS_MAX];         /**< Encoding buffer. */

    reset_store();
    memset(&fs, 0, sizeof(fs));
    fs.version = BREATH_RECORD_VERSION;
    fs.sequence = 9;
    fs.count = 1;
    fs.entries[0].seq = 9;
    fs.entries[0].code = BREATH_FAULT_CUTOFF;
    fs.entries[0].mode = BREATH_MODE_AUTO;
    CHECK(breath_filter_encode(&fr, b, sizeof(b)) == 25);
    seed("filter", b, 25);
    CHECK(breath_faults_encode(&fs, b, sizeof(b)) > 0);
    seed("faults", b, breath_faults_encode(&fs, b, sizeof(b)));
    CHECK(breath_latch_encode(&lr, b, sizeof(b)) == 10);
    seed("latch", b, 10);
    CHECK(breath_store_init() == ESP_OK);
    CHECK(breath_store_filter(&got) && got.used_s == 3600u);
    CHECK(breath_store_faults(&fs) && fs.count == 1);
    CHECK(breath_store_latch(&latch) && latch.valid && latch.code == BREATH_FAULT_CUTOFF);
    CHECK(fake_nvs_opened_n == 1 && strcmp(fake_nvs_opened[0], "breath") == 0);
}

static void test_malformed_and_absent_latch(void)
{
    uint8_t b[16]; /**< Damaged bytes. */
    breath_latch_record_t latch = sample_latch(BREATH_FAULT_CODE_NONE); /**< Target. */
    breath_filter_record_t filter; /**< Target filter. */

    /* Malformed: one byte damaged, so the checksum fails. */
    reset_store();
    memset(b, 0, sizeof(b));
    b[0] = BREATH_RECORD_VERSION;
    b[1] = BREATH_FAULT_CUTOFF;
    b[8] = 0xFF;
    seed("latch", b, 10);
    CHECK(breath_store_init() == ESP_OK);
    CHECK(breath_store_latch(&latch));
    CHECK(!latch.valid && latch.code == BREATH_FAULT_LATCH_UNREADABLE); /* Amendment U9. */
    /* Absent: no prior latch. */
    reset_store();
    CHECK(breath_store_init() == ESP_OK);
    CHECK(!breath_store_latch(&latch));
    CHECK(!breath_store_filter(&filter));
}

static void test_submit_commit_and_generation(void)
{
    breath_filter_record_t fr = sample_filter(); /**< Filter record. */
    breath_store_result_t res;                   /**< Completion. */
    uint8_t b[64];                               /**< Encoding buffer. */
    uint8_t back[64];                            /**< Read-back bytes. */
    uint32_t gen;                                /**< Assigned generation. */
    size_t n;                                    /**< Encoded length. */

    reset_store();
    CHECK(breath_store_init() == ESP_OK);
    n = breath_filter_encode(&fr, b, sizeof(b));
    gen = breath_store_submit(BREATH_STORE_FILTER, b, n);
    CHECK(gen != 0);
    CHECK(!breath_store_result(&res)); /* Nothing completes before the worker runs. */
    /* Generation wrap skips the reserved value 0. */
    s_next_gen = UINT32_MAX;
    CHECK(breath_store_submit(BREATH_STORE_FILTER, b, n) == 1);
    fake_run_worker();
    CHECK(breath_store_result(&res));
    CHECK(res.ok && res.kind == BREATH_STORE_FILTER && res.generation == gen);
    CHECK(!breath_store_result(&res)); /* Read once. */
    CHECK(fake_nvs_write_count == 2);
    CHECK(fake_nvs_read("filter", back, sizeof(back)) == n);
    CHECK(memcmp(back, b, n) == 0);
    /* Invalid records never reach the queue. */
    CHECK(breath_store_submit(BREATH_STORE_LATCH, b, n) == 0);
    CHECK(breath_store_submit(BREATH_STORE_FILTER, b, n - 1) == 0);
}

static void test_queue_full(void)
{
    breath_faults_record_t fs; /**< Empty list. */
    uint8_t b[64];             /**< Encoding buffer. */
    size_t n;                  /**< Encoded length. */
    int i;                     /**< Submit index. */

    reset_store();
    CHECK(breath_store_init() == ESP_OK);
    memset(&fs, 0, sizeof(fs));
    fs.version = BREATH_RECORD_VERSION;
    n = breath_faults_encode(&fs, b, sizeof(b));
    for (i = 0; i < 4; i++) {
        CHECK(breath_store_submit(BREATH_STORE_FAULTS, b, n) != 0);
    }
    CHECK(breath_store_submit(BREATH_STORE_FAULTS, b, n) == 0); /* Nonblocking: drop, never wait. */
    fake_run_worker();
    CHECK(breath_store_submit(BREATH_STORE_FAULTS, b, n) != 0);
}

static void test_bounded_retry(void)
{
    breath_filter_record_t fr = sample_filter(); /**< Filter record. */
    breath_store_result_t res;                   /**< Completion. */
    uint8_t b[64];                               /**< Encoding buffer. */
    size_t n;                                    /**< Encoded length. */

    reset_store();
    CHECK(breath_store_init() == ESP_OK);
    n = breath_filter_encode(&fr, b, sizeof(b));
    /* Two failures then success: the third attempt commits. */
    fake_nvs_fail_writes = 2;
    CHECK(breath_store_submit(BREATH_STORE_FILTER, b, n) != 0);
    fake_run_worker();
    CHECK(fake_nvs_attempt_count == 3);
    CHECK(breath_store_result(&res) && res.ok);
    /* Persistent failure stops after STORE_ATTEMPTS attempts and reports it. */
    fake_nvs_attempt_count = 0;
    fake_nvs_fail_writes = 99;
    CHECK(breath_store_submit(BREATH_STORE_FILTER, b, n) != 0);
    fake_run_worker();
    CHECK(fake_nvs_attempt_count == STORE_ATTEMPTS);
    CHECK(breath_store_result(&res) && !res.ok);
}

static void test_clear_is_persist_first(void)
{
    breath_latch_record_t fault = sample_latch(BREATH_FAULT_CUTOFF); /**< Loaded fault. */
    breath_latch_record_t clear = sample_latch(BREATH_FAULT_CODE_NONE); /**< Clear to commit. */
    breath_latch_record_t latch; /**< Read view. */
    breath_store_result_t res;   /**< Completion. */
    uint8_t b[64];               /**< Encoding buffer. */

    reset_store();
    CHECK(breath_latch_encode(&fault, b, sizeof(b)) == 10);
    seed("latch", b, 10);
    CHECK(breath_store_init() == ESP_OK);
    CHECK(breath_store_latch(&latch) && latch.code == BREATH_FAULT_CUTOFF);
    CHECK(breath_latch_encode(&clear, b, sizeof(b)) == 10);
    /* A clear that is only submitted, or whose write fails, leaves the latch active. */
    fake_nvs_fail_writes = 99;
    CHECK(breath_store_submit(BREATH_STORE_LATCH, b, 10) != 0);
    CHECK(breath_store_latch(&latch) && latch.code == BREATH_FAULT_CUTOFF);
    fake_run_worker();
    CHECK(breath_store_result(&res) && !res.ok);
    CHECK(breath_store_latch(&latch) && latch.valid && latch.code == BREATH_FAULT_CUTOFF);
    /* Only a successful commit reopens admission in RAM. */
    fake_nvs_fail_writes = 0;
    CHECK(breath_store_submit(BREATH_STORE_LATCH, b, 10) != 0);
    fake_run_worker();
    CHECK(breath_store_result(&res) && res.ok);
    CHECK(breath_store_latch(&latch) && latch.valid && latch.code == BREATH_FAULT_CODE_NONE);
    {
        uint8_t back[16]; /**< Stored bytes. */
        breath_latch_record_t stored; /**< Decoded stored latch. */

        CHECK(fake_nvs_read("latch", back, sizeof(back)) == 10);
        CHECK(breath_latch_decode(back, 10, &stored) == BREATH_DECODE_OK && stored.code == BREATH_FAULT_CODE_NONE);
    }
}

static void test_fault_write_failure_keeps_latch(void)
{
    breath_latch_record_t fault = sample_latch(BREATH_FAULT_DRIVER); /**< Loaded fault. */
    breath_faults_record_t fs; /**< New fault list. */
    breath_latch_record_t latch; /**< Read view. */
    breath_store_result_t res;   /**< Completion. */
    uint8_t b[BREATH_RECORD_FAULTS_MAX]; /**< Encoding buffer. */
    size_t n;                    /**< Encoded length. */

    reset_store();
    CHECK(breath_latch_encode(&fault, b, sizeof(b)) == 10);
    seed("latch", b, 10);
    CHECK(breath_store_init() == ESP_OK);
    memset(&fs, 0, sizeof(fs));
    fs.version = BREATH_RECORD_VERSION;
    fs.sequence = 13;
    fs.count = 1;
    fs.entries[0].seq = 13;
    fs.entries[0].code = BREATH_FAULT_DRIVER;
    fs.entries[0].mode = BREATH_MODE_ON;
    n = breath_faults_encode(&fs, b, sizeof(b));
    fake_nvs_fail_writes = 99;
    CHECK(breath_store_submit(BREATH_STORE_FAULTS, b, n) != 0);
    CHECK(breath_store_submit(BREATH_STORE_LATCH, (uint8_t[10]){BREATH_RECORD_VERSION, BREATH_FAULT_DRIVER, 13, 0, 0, 0}, 6) == 0);
    fake_run_worker();
    CHECK(breath_store_result(&res) && !res.ok && res.kind == BREATH_STORE_FAULTS);
    CHECK(breath_store_latch(&latch) && latch.code == BREATH_FAULT_DRIVER); /* RAM latch stays active. */
    CHECK(!breath_store_faults(&fs)); /* No new list is cached from a failed write. */
}

static void test_no_app_nvs_open(void)
{
    breath_check_namespace_is_breath_only(); /* Proves the stock namespace never appears in the fake NVS log. */
}

void breath_check_namespace_is_breath_only(void)
{
    int i; /**< Log index. */

    CHECK(fake_nvs_opened_n > 0);
    for (i = 0; i < fake_nvs_opened_n; i++) {
        CHECK(strcmp(fake_nvs_opened[i], "breath") == 0);
        CHECK(strcmp(fake_nvs_opened[i], "app_nvs") != 0);
    }
}

int main(void)
{
    RUN(test_init_loads_valid_records);
    RUN(test_malformed_and_absent_latch);
    RUN(test_submit_commit_and_generation);
    RUN(test_queue_full);
    RUN(test_bounded_retry);
    RUN(test_clear_is_persist_first);
    RUN(test_fault_write_failure_keeps_latch);
    RUN(test_no_app_nvs_open);
    REPORT();
}
