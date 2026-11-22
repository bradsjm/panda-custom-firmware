/**
 * Pure record codecs of the Breath heater. Slice A freeze: no record is accepted yet, so heating stays refused when
 * the latch record cannot be read. Slice D implements the explicit field encoding and checksums.
 * Owner: Breath product, Slice D. Contract: system contract 7.2 and 10.2.
 */
#include "breath_persist.h"

size_t breath_filter_encode(const breath_filter_record_t *record, uint8_t *buf, size_t cap)
{
    (void)record;
    (void)buf;
    (void)cap;
    return 0;
}

breath_decode_t breath_filter_decode(const uint8_t *buf, size_t len, breath_filter_record_t *record)
{
    (void)buf;
    (void)record;
    return len == 0 ? BREATH_DECODE_ABSENT : BREATH_DECODE_BAD_LENGTH;
}

size_t breath_faults_encode(const breath_faults_record_t *record, uint8_t *buf, size_t cap)
{
    (void)record;
    (void)buf;
    (void)cap;
    return 0;
}

breath_decode_t breath_faults_decode(const uint8_t *buf, size_t len, breath_faults_record_t *record)
{
    (void)buf;
    (void)record;
    return len == 0 ? BREATH_DECODE_ABSENT : BREATH_DECODE_BAD_LENGTH;
}

size_t breath_latch_encode(const breath_latch_record_t *record, uint8_t *buf, size_t cap)
{
    (void)record;
    (void)buf;
    (void)cap;
    return 0;
}

breath_decode_t breath_latch_decode(const uint8_t *buf, size_t len, breath_latch_record_t *record)
{
    (void)buf;
    (void)record;
    return len == 0 ? BREATH_DECODE_ABSENT : BREATH_DECODE_BAD_LENGTH;
}

bool breath_filter_commit_due(uint64_t now_s, uint64_t last_commit_s)
{
    return now_s >= last_commit_s + BREATH_FILTER_COMMIT_MIN_S;
}
