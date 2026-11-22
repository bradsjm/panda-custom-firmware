/**
 * Pure record codecs and checkpoint decisions of the Breath heater (system contract 7.2). It encodes fields
 * explicitly, never a padded C struct, and never writes flash.
 * Owner: Breath product, Slice D. Contract: system contract 7.2 and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "breath_types.h"

/** Schema version of every Breath runtime record. */
#define BREATH_RECORD_VERSION 1
/** Largest encoded filter record in bytes. */
#define BREATH_RECORD_FILTER_MAX 64
/** Largest encoded fault-list record in bytes. */
#define BREATH_RECORD_FAULTS_MAX 1024
/** Largest encoded latch record in bytes. */
#define BREATH_RECORD_LATCH_MAX 48
/** Shortest accepted gap between two routine filter commits, in seconds. */
#define BREATH_FILTER_COMMIT_MIN_S 900

/** Persisted filter usage. */
typedef struct {
    uint8_t version;        /**< Record version. */
    uint32_t generation;    /**< Commit generation. */
    uint64_t lifetime_s;    /**< Blower lifetime in seconds. */
    uint64_t baseline_s;    /**< Replacement baseline in seconds. */
    uint64_t used_s;        /**< Derived: lifetime minus baseline, clamped at zero. */
} breath_filter_record_t;

/** Persisted fault list. */
typedef struct {
    uint8_t version;        /**< Record version. */
    uint32_t sequence;      /**< Newest fault sequence. */
    uint8_t count;          /**< Number of entries in entries. */
    breath_fault_entry_t entries[BREATH_FAULT_HISTORY_MAX]; /**< Newest first. */
} breath_faults_record_t;

/** Persisted fault latch. */
typedef struct {
    uint8_t version;        /**< Record version. */
    breath_fault_code_t code; /**< Active fault code, BREATH_FAULT_CODE_NONE when clear. */
    uint32_t sequence;      /**< Fault sequence that the latch references. */
    bool valid;             /**< The record passed its checksum and length checks. */
} breath_latch_record_t;

/** Result of one decode. */
typedef enum {
    BREATH_DECODE_OK = 0,      /**< Record valid. */
    BREATH_DECODE_ABSENT,      /**< No record stored. */
    BREATH_DECODE_BAD_LENGTH,  /**< Length mismatch. */
    BREATH_DECODE_BAD_VERSION, /**< Unknown schema version. */
    BREATH_DECODE_BAD_CHECKSUM,/**< Checksum mismatch. */
    BREATH_DECODE_BAD_VALUE    /**< A field is outside its range. */
} breath_decode_t;

/** Encodes the filter record into buf. Returns the length, or 0 when cap is too small. */
size_t breath_filter_encode(const breath_filter_record_t *record, uint8_t *buf, size_t cap);
/** Decodes the filter record. */
breath_decode_t breath_filter_decode(const uint8_t *buf, size_t len, breath_filter_record_t *record);
/** Encodes the fault list into buf. Returns the length, or 0 when cap is too small. */
size_t breath_faults_encode(const breath_faults_record_t *record, uint8_t *buf, size_t cap);
/** Decodes the fault list. */
breath_decode_t breath_faults_decode(const uint8_t *buf, size_t len, breath_faults_record_t *record);
/** Encodes the latch record into buf. Returns the length, or 0 when cap is too small. */
size_t breath_latch_encode(const breath_latch_record_t *record, uint8_t *buf, size_t cap);
/** Decodes the latch record. A malformed record must latch BREATH_FAULT_LATCH_UNREADABLE. */
breath_decode_t breath_latch_decode(const uint8_t *buf, size_t len, breath_latch_record_t *record);
/** Returns true when another routine filter commit is due at now_s. */
bool breath_filter_commit_due(uint64_t now_s, uint64_t last_commit_s);
