/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure bounded JSON renderer of the Panda Breath probe report. It owns the document shape of contract section 7.1,
 * JSON escaping, number formatting without a float printf, and the credential allowlist. It has no dependency on
 * cJSON or ESP-IDF.
 * Owner: Breath product. Contract: contract.md sections 7.1 and 8.
 */
#include "breath_probe_json.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/** Largest object/array nesting that the renderer accepts. The schema needs four. */
#define JW_MAX_DEPTH 16

/** Bounded JSON writer state. */
typedef struct {
    char *buf;             /**< Destination buffer. */
    size_t cap;            /**< Destination capacity, including the terminating zero. */
    size_t len;            /**< Bytes written so far. */
    int depth;             /**< Current object or array depth. */
    bool first[JW_MAX_DEPTH]; /**< True while the current container has no member yet. */
    bool ok;               /**< False after an overflow or an impossible depth. */
} jw_t;

/** Writes raw bytes and sets ok false on overflow. */
static void jw_raw(jw_t *w, const char *text, size_t length)
{
    if (!w->ok) {
        return;
    }
    if (length > w->cap || w->len + length + 1u > w->cap) {
        w->ok = false;
        return;
    }
    memcpy(w->buf + w->len, text, length);
    w->len += length;
}

/** Writes one byte. */
static void jw_char(jw_t *w, char c)
{
    jw_raw(w, &c, 1);
}

/** Writes a JSON string with the required escapes. */
static void jw_string(jw_t *w, const char *text)
{
    static const char k_hex[] = "0123456789abcdef"; /* Hex digits of the control escapes. */
    const unsigned char *p = (const unsigned char *)text; /* Byte iterator. */

    if (!w->ok) {
        return;
    }
    if (text == NULL) {
        jw_raw(w, "null", 4);
        return;
    }
    jw_char(w, '"');
    while (*p != '\0' && w->ok) {
        unsigned char c = *p++; /* Current byte. */

        switch (c) {
        case '"':
            jw_raw(w, "\\\"", 2);
            break;
        case '\\':
            jw_raw(w, "\\\\", 2);
            break;
        case '\b':
            jw_raw(w, "\\b", 2);
            break;
        case '\f':
            jw_raw(w, "\\f", 2);
            break;
        case '\n':
            jw_raw(w, "\\n", 2);
            break;
        case '\r':
            jw_raw(w, "\\r", 2);
            break;
        case '\t':
            jw_raw(w, "\\t", 2);
            break;
        default:
            if (c < 0x20u) {
                char escape[6] = {'\\', 'u', '0', '0', k_hex[(c >> 4) & 0x0Fu], k_hex[c & 0x0Fu]}; /* Control escape. */

                jw_raw(w, escape, sizeof(escape));
            } else {
                jw_char(w, (char)c);
            }
            break;
        }
    }
    jw_char(w, '"');
}

/** Writes an unsigned decimal integer. */
static void jw_u64(jw_t *w, uint64_t value)
{
    char digits[21]; /* Decimal digits, reversed. */
    size_t count = 0; /* Number of digits. */

    do {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    while (count > 0u) {
        count--;
        jw_char(w, digits[count]);
    }
}

/** Writes a nonnegative double rounded to two decimals, trimming trailing zeros, or null when not finite. */
static void jw_double(jw_t *w, double value)
{
    bool negative;   /* True for a negative value. */
    double scaled;   /* Value in hundredths. */
    uint64_t hundredths; /* Rounded hundredths. */
    uint32_t fraction;   /* Remainder in hundredths. */

    if (!isfinite(value) || value > 1.0e15 || value < -1.0e15) {
        jw_raw(w, "null", 4);
        return;
    }
    negative = value < 0.0;
    if (negative) {
        value = -value;
    }
    scaled = value * 100.0;
    hundredths = (uint64_t)(scaled + 0.5);
    if (negative) {
        jw_char(w, '-');
    }
    jw_u64(w, hundredths / 100u);
    fraction = (uint32_t)(hundredths % 100u);
    if (fraction != 0u) {
        char tail[3] = {'.', (char)('0' + fraction / 10u), (char)('0' + fraction % 10u)}; /* Fraction text. */

        if (fraction % 10u == 0u) {
            jw_raw(w, tail, 2);
        } else {
            jw_raw(w, tail, 3);
        }
    }
}

/** Writes one member separator when the current container already has a member. */
static void jw_prefix(jw_t *w)
{
    if (!w->ok || w->depth <= 0) {
        return;
    }
    if (!w->first[w->depth - 1]) {
        jw_char(w, ',');
    }
    w->first[w->depth - 1] = false;
}

/** Opens an object. */
static void jw_obj_open(jw_t *w)
{
    jw_char(w, '{');
    if (w->depth >= JW_MAX_DEPTH) {
        w->ok = false;
        return;
    }
    w->depth++;
    w->first[w->depth - 1] = true;
}

/** Closes an object. */
static void jw_obj_close(jw_t *w)
{
    jw_char(w, '}');
    if (w->depth > 0) {
        w->depth--;
    }
}

/** Opens an array. */
static void jw_arr_open(jw_t *w)
{
    jw_char(w, '[');
    if (w->depth >= JW_MAX_DEPTH) {
        w->ok = false;
        return;
    }
    w->depth++;
    w->first[w->depth - 1] = true;
}

/** Closes an array. */
static void jw_arr_close(jw_t *w)
{
    jw_char(w, ']');
    if (w->depth > 0) {
        w->depth--;
    }
}

/** Writes an object key. */
static void jw_key(jw_t *w, const char *key)
{
    jw_prefix(w);
    jw_string(w, key);
    jw_char(w, ':');
}

/** Writes true or false. */
static void jw_bool(jw_t *w, bool value)
{
    if (value) {
        jw_raw(w, "true", 4);
    } else {
        jw_raw(w, "false", 5);
    }
}

/** Writes null. */
static void jw_null(jw_t *w)
{
    jw_raw(w, "null", 4);
}

/** Writes a string, or null for an empty or absent string. */
static void jw_str_or_null(jw_t *w, const char *text)
{
    if (text == NULL || text[0] == '\0') {
        jw_null(w);
    } else {
        jw_string(w, text);
    }
}

/** Writes an unsigned value, or null when it is not valid. */
static void jw_u64_or_null(jw_t *w, bool valid, uint64_t value)
{
    if (valid) {
        jw_u64(w, value);
    } else {
        jw_null(w);
    }
}

/** Writes a double, or null when it is not valid. */
static void jw_double_or_null(jw_t *w, bool valid, double value)
{
    if (valid) {
        jw_double(w, value);
    } else {
        jw_null(w);
    }
}

/** Writes lowercase hex of a byte range as a JSON string. */
static void jw_hex(jw_t *w, const uint8_t *data, size_t length)
{
    static const char k_hex[] = "0123456789abcdef"; /* Hex digits. */
    size_t i;                                      /* Byte index. */

    if (!w->ok) {
        return;
    }
    jw_char(w, '"');
    for (i = 0; i < length && w->ok; i++) {
        char pair[2] = {k_hex[(data[i] >> 4) & 0x0Fu], k_hex[data[i] & 0x0Fu]}; /* One byte as hex. */

        jw_raw(w, pair, 2);
    }
    jw_char(w, '"');
}

/** Returns the wire name of a thermistor fault, taking precedence over staleness. */
static const char *fault_name(const breath_ntc_sample_t *sample)
{
    if (sample->stale) {
        return "stale";
    }
    switch (sample->fault) {
    case BREATH_NTC_FAULT_OPEN:
        return "open";
    case BREATH_NTC_FAULT_SHORT:
        return "short";
    case BREATH_NTC_FAULT_READ_ERROR:
        return "read_error";
    case BREATH_NTC_FAULT_CALIBRATION_ERROR:
        return "calibration_error";
    case BREATH_NTC_FAULT_CONVERSION_ERROR:
        return "conversion_error";
    case BREATH_NTC_FAULT_NONE:
    default:
        return "none";
    }
}

/** Returns the wire name of a table range, or NULL for an unknown range. */
static const char *range_name(breath_table_range_t range)
{
    switch (range) {
    case BREATH_TABLE_WITHIN:
        return "within";
    case BREATH_TABLE_COLD_BOUND:
        return "cold_bound";
    case BREATH_TABLE_HOT_BOUND:
        return "hot_bound";
    case BREATH_TABLE_UNKNOWN:
    default:
        return NULL;
    }
}

/** Returns the wire name of a strap class. */
static const char *strap_name(breath_strap_class_t classification)
{
    switch (classification) {
    case BREATH_STRAP_LOW:
        return "low";
    case BREATH_STRAP_HIGH:
        return "high";
    case BREATH_STRAP_FLOATING:
        return "floating";
    case BREATH_STRAP_UNSTABLE:
    default:
        return "unstable";
    }
}

/** Returns the wire name of an output state. */
static const char *state_name(breath_output_state_t state)
{
    switch (state) {
    case BREATH_OUTPUT_LED:
        return "led";
    case BREATH_OUTPUT_BLOWER:
        return "blower";
    case BREATH_OUTPUT_HEATER_PRERUN:
        return "heater_prerun";
    case BREATH_OUTPUT_HEATER_PULSE:
        return "heater_pulse";
    case BREATH_OUTPUT_HEATER_POSTRUN:
        return "heater_postrun";
    case BREATH_OUTPUT_LOCKED:
        return "locked";
    case BREATH_OUTPUT_IDLE:
    default:
        return "idle";
    }
}

/** Returns the wire name of a test kind. */
static const char *test_kind_name(breath_test_kind_t kind)
{
    switch (kind) {
    case BREATH_TEST_LED:
        return "led";
    case BREATH_TEST_BLOWER:
        return "blower";
    case BREATH_TEST_HEATER:
        return "heater";
    case BREATH_TEST_NONE:
    default:
        return "none";
    }
}

/** Returns the wire name of a test outcome. */
static const char *outcome_name(breath_outcome_t outcome)
{
    switch (outcome) {
    case BREATH_OUTCOME_COMPLETE:
        return "complete";
    case BREATH_OUTCOME_ABORTED:
        return "aborted";
    case BREATH_OUTCOME_RUNNING:
    default:
        return "running";
    }
}

/** Returns the wire name of a stop reason, or NULL for none. */
static const char *stop_reason_name(breath_stop_reason_t reason)
{
    switch (reason) {
    case BREATH_STOP_COMPLETE:
        return "complete";
    case BREATH_STOP_OPERATOR:
        return "operator";
    case BREATH_STOP_OTA:
        return "ota";
    case BREATH_STOP_TARGET:
        return "target";
    case BREATH_STOP_ELEMENT_HOT:
        return "element_hot";
    case BREATH_STOP_SENSOR_FAULT:
        return "sensor_fault";
    case BREATH_STOP_STALE_SAMPLE:
        return "stale_sample";
    case BREATH_STOP_DEADLINE:
        return "deadline";
    case BREATH_STOP_DRIVER_FAULT:
        return "driver_fault";
    case BREATH_STOP_WATCHDOG:
        return "watchdog";
    case BREATH_STOP_SHUTDOWN:
        return "shutdown";
    case BREATH_STOP_NONE:
    default:
        return NULL;
    }
}

/** Returns the wire name of a heater inhibit, or NULL for none. */
static const char *inhibit_name(breath_inhibit_t inhibit)
{
    switch (inhibit) {
    case BREATH_INHIBIT_OWNER_UNAVAILABLE:
        return "owner_unavailable";
    case BREATH_INHIBIT_DEADLINE:
        return "deadline_unavailable";
    case BREATH_INHIBIT_WATCHDOG:
        return "watchdog_unavailable";
    case BREATH_INHIBIT_DRIVER:
        return "driver_fault";
    case BREATH_INHIBIT_OTA:
        return "ota";
    case BREATH_INHIBIT_LOCKED:
        return "locked";
    case BREATH_INHIBIT_PULSE_CONSUMED:
        return "pulse_consumed";
    case BREATH_INHIBIT_TEST_ACTIVE:
        return "test_active";
    case BREATH_INHIBIT_SENSOR:
        return "sensor";
    case BREATH_INHIBIT_NONE:
    default:
        return NULL;
    }
}

/** Returns true when a record may print four hex bytes: the four established 4-byte keys only. */
static bool hex_allowed(const breath_nvs_record_t *record)
{
    if (!record->have_size || !record->have_value || record->size_bytes != 4u || record->value_len != 4u) {
        return false;
    }
    return strcmp(record->key, "sign") == 0 || strcmp(record->key, "ntc_bit") == 0 ||
           strcmp(record->key, "ui_info") == 0 || strcmp(record->key, "hotspot_ip") == 0;
}

/** Writes the optional error string of a section. */
static void render_error(jw_t *w, const char *error)
{
    jw_key(w, "error");
    jw_str_or_null(w, error);
}

/** Writes the boot object. */
static void render_boot(jw_t *w, const breath_probe_snapshot_t *snapshot)
{
    const breath_inventory_t *inv = &snapshot->inventory; /* Inventory shortcut. */
    const breath_bootloader_t *bl = &inv->bootloader;     /* Bootloader shortcut. */
    const breath_otadata_t *ota = &inv->otadata;          /* Otadata shortcut. */
    const breath_partition_table_t *pt = &inv->partition_table; /* Partition-table shortcut. */
    unsigned i; /* Entry index. */

    jw_key(w, "boot");
    jw_obj_open(w);
    jw_key(w, "reset_reason");
    jw_string(w, inv->reset_reason[0] != '\0' ? inv->reset_reason : "unknown");
    jw_key(w, "gpio18");
    jw_obj_open(w);
    jw_key(w, "input_enabled_at_entry");
    jw_bool(w, snapshot->gpio18.input_enabled_at_entry);
    jw_key(w, "raw_input_bit_at_entry");
    jw_u64(w, snapshot->gpio18.raw_input_bit_at_entry);
    jw_key(w, "input_level_before_output_setup");
    jw_u64_or_null(w, snapshot->gpio18.have_input_level, snapshot->gpio18.input_level_before_output_setup);
    jw_key(w, "configured_off_level");
    jw_u64(w, snapshot->gpio18.configured_off_level);
    jw_key(w, "active_level");
    jw_u64(w, snapshot->gpio18.active_level);
    jw_key(w, "active_level_evidence");
    jw_string(w, BREATH_HEATER_ACTIVE_LEVEL_EVIDENCE);
    jw_obj_close(w);
    jw_key(w, "bootloader");
    jw_obj_open(w);
    jw_key(w, "offset");
    jw_u64(w, 0u);
    jw_key(w, "length");
    jw_u64(w, BREATH_BOOTLOADER_HEADER_LEN);
    jw_key(w, "raw_hex");
    if (bl->have_raw) {
        jw_hex(w, bl->raw, BREATH_BOOTLOADER_HEADER_LEN);
    } else {
        jw_null(w);
    }
    jw_key(w, "encoding");
    jw_string(w, bl->plain ? "plain" : (bl->encrypted ? "encrypted" : "unknown"));
    jw_key(w, "magic");
    jw_u64_or_null(w, bl->have_raw && bl->magic >= 0, (uint64_t)(bl->magic >= 0 ? bl->magic : 0));
    jw_key(w, "chip_id");
    jw_u64_or_null(w, bl->have_chip_id, bl->chip_id);
    jw_key(w, "min_revision");
    jw_u64_or_null(w, bl->have_min_revision, bl->min_revision);
    jw_key(w, "max_revision");
    jw_u64_or_null(w, bl->have_max_revision, bl->max_revision);
    render_error(w, bl->error);
    jw_obj_close(w);
    jw_key(w, "security");
    jw_obj_open(w);
    jw_key(w, "secure_boot");
    jw_bool(w, inv->security.secure_boot);
    jw_key(w, "flash_encryption");
    jw_bool(w, inv->security.flash_encryption);
    jw_key(w, "dis_download_mode");
    jw_bool(w, inv->security.dis_download_mode);
    jw_key(w, "security_download_enabled");
    jw_bool(w, inv->security.security_download_enabled);
    jw_obj_close(w);
    jw_key(w, "running_slot");
    jw_str_or_null(w, inv->have_running_slot ? inv->running_slot : NULL);
    jw_key(w, "boot_slot");
    jw_str_or_null(w, inv->have_boot_slot ? inv->boot_slot : NULL);
    jw_key(w, "next_update_slot");
    jw_str_or_null(w, inv->have_next_update_slot ? inv->next_update_slot : NULL);
    jw_key(w, "running_ota_state");
    jw_str_or_null(w, inv->have_running_ota_state ? inv->running_ota_state : NULL);
    jw_key(w, "app_rollback_enabled");
    jw_bool(w, false);
    jw_key(w, "bootloader_rollback");
    jw_string(w, BREATH_BOOTLOADER_ROLLBACK);
    jw_key(w, "otadata");
    jw_obj_open(w);
    render_error(w, ota->error);
    jw_key(w, "entries");
    jw_arr_open(w);
    for (i = 0; i < ota->count && i < 2u; i++) {
        const breath_otadata_entry_t *entry = &ota->entries[i]; /* Entry shortcut. */

        jw_prefix(w);
        jw_obj_open(w);
        jw_key(w, "index");
        jw_u64(w, i);
        jw_key(w, "raw_hex");
        if (entry->have_raw) {
            jw_hex(w, entry->raw, BREATH_OTADATA_ENTRY_LEN);
        } else {
            jw_null(w);
        }
        jw_key(w, "sequence");
        jw_u64_or_null(w, entry->have_sequence, entry->sequence);
        jw_key(w, "state");
        jw_u64_or_null(w, entry->have_state, entry->state);
        jw_key(w, "valid");
        if (entry->have_valid) {
            jw_bool(w, entry->valid);
        } else {
            jw_null(w);
        }
        render_error(w, entry->error);
        jw_obj_close(w);
    }
    jw_arr_close(w);
    jw_obj_close(w);
    jw_key(w, "partition_table");
    jw_obj_open(w);
    jw_key(w, "offset");
    jw_u64(w, pt->offset);
    jw_key(w, "length");
    jw_u64(w, pt->length);
    jw_key(w, "raw_hex");
    if (pt->have_raw) {
        jw_hex(w, pt->raw, pt->length <= BREATH_PARTITION_TABLE_LEN ? pt->length : BREATH_PARTITION_TABLE_LEN);
    } else {
        jw_null(w);
    }
    jw_key(w, "matches_expected");
    if (pt->matches_expected < 0) {
        jw_null(w);
    } else {
        jw_bool(w, pt->matches_expected != 0);
    }
    render_error(w, pt->error);
    jw_key(w, "entries");
    jw_arr_open(w);
    for (i = 0; i < pt->count && i < BREATH_PARTITION_MAX; i++) {
        const breath_partition_entry_t *entry = &pt->entries[i]; /* Partition shortcut. */

        jw_prefix(w);
        jw_obj_open(w);
        jw_key(w, "label");
        jw_string(w, entry->label);
        jw_key(w, "type");
        jw_u64(w, entry->type);
        jw_key(w, "subtype");
        jw_u64(w, entry->subtype);
        jw_key(w, "offset");
        jw_u64(w, entry->offset);
        jw_key(w, "size");
        jw_u64(w, entry->size);
        jw_key(w, "encrypted");
        jw_bool(w, entry->encrypted);
        jw_obj_close(w);
    }
    jw_arr_close(w);
    jw_obj_close(w);
    jw_obj_close(w);
}

/** Writes the stock_nvs object. Credential keys can never carry hex here. */
static void render_stock_nvs(jw_t *w, const breath_probe_snapshot_t *snapshot)
{
    const breath_stock_nvs_t *nvs = &snapshot->inventory.stock_nvs; /* NVS shortcut. */
    unsigned i; /* Record index. */

    jw_key(w, "stock_nvs");
    jw_obj_open(w);
    jw_key(w, "partition");
    jw_string(w, "nvs");
    jw_key(w, "namespace");
    jw_string(w, "app_nvs");
    render_error(w, nvs->error);
    jw_key(w, "truncated");
    jw_bool(w, nvs->truncated);
    jw_key(w, "records");
    jw_arr_open(w);
    for (i = 0; i < nvs->count && i < BREATH_NVS_KEYS_MAX; i++) {
        const breath_nvs_record_t *record = &nvs->records[i]; /* Record shortcut. */
        bool show_hex = record->value_policy == BREATH_POLICY_HEX && hex_allowed(record); /* Allowlist result. */

        jw_prefix(w);
        jw_obj_open(w);
        jw_key(w, "key");
        jw_string(w, record->key);
        jw_key(w, "type");
        jw_string(w, record->type[0] != '\0' ? record->type : "unknown");
        jw_key(w, "size_bytes");
        jw_u64_or_null(w, record->have_size, record->size_bytes);
        jw_key(w, "value_hex");
        if (show_hex) {
            jw_hex(w, record->value, record->value_len);
        } else {
            jw_null(w);
        }
        jw_key(w, "value_policy");
        jw_string(w, show_hex ? "hex" : "length_only");
        render_error(w, record->error);
        jw_obj_close(w);
    }
    jw_arr_close(w);
    jw_obj_close(w);
}

/** Writes the strap object. */
static void render_strap(jw_t *w, const breath_probe_snapshot_t *snapshot)
{
    const breath_strap_report_t *strap = &snapshot->strap; /* Strap shortcut. */
    unsigned i; /* Sample index. */

    jw_key(w, "strap");
    jw_obj_open(w);
    jw_key(w, "gpio");
    jw_u64(w, BREATH_PIN_STRAP);
    jw_key(w, "pull_up_levels");
    jw_arr_open(w);
    for (i = 0; i < BREATH_STRAP_SAMPLES; i++) {
        jw_prefix(w);
        jw_u64(w, strap->pull_up_levels[i]);
    }
    jw_arr_close(w);
    jw_key(w, "pull_down_levels");
    jw_arr_open(w);
    for (i = 0; i < BREATH_STRAP_SAMPLES; i++) {
        jw_prefix(w);
        jw_u64(w, strap->pull_down_levels[i]);
    }
    jw_arr_close(w);
    jw_key(w, "classification");
    jw_string(w, strap_name(strap->classification));
    jw_key(w, "inferred_reference_ohm");
    jw_u64_or_null(w, strap->have_reference, strap->inferred_reference_ohm);
    render_error(w, strap->error);
    jw_obj_close(w);
}

/** Writes the button array. */
static void render_buttons(jw_t *w, const breath_probe_snapshot_t *snapshot)
{
    unsigned i; /* Button index. */

    jw_key(w, "buttons");
    jw_arr_open(w);
    for (i = 0; i < snapshot->button_count && i < BREATH_BUTTON_COUNT; i++) {
        const breath_button_report_t *button = &snapshot->buttons[i]; /* Button shortcut. */
        uint64_t age_ms = 0; /* Age of the last edge. */
        bool have_age = button->have_last_edge && snapshot->now_us >= button->last_edge_us;

        if (have_age) {
            age_ms = (snapshot->now_us - button->last_edge_us) / 1000u;
        }
        jw_prefix(w);
        jw_obj_open(w);
        jw_key(w, "gpio");
        jw_u64(w, (uint64_t)button->gpio);
        jw_key(w, "level");
        jw_u64(w, (uint64_t)(button->level != 0 ? 1 : 0));
        jw_key(w, "active_low");
        jw_bool(w, button->active_low);
        jw_key(w, "rising_edges");
        jw_u64(w, button->rising_edges);
        jw_key(w, "falling_edges");
        jw_u64(w, button->falling_edges);
        jw_key(w, "counter_overflow");
        jw_bool(w, button->counter_overflow);
        jw_key(w, "last_edge_age_ms");
        jw_u64_or_null(w, have_age, age_ms);
        jw_obj_close(w);
    }
    jw_arr_close(w);
}

/** Writes one ADC channel object. */
static void render_adc_channel(jw_t *w, const breath_ntc_sample_t *sample, uint64_t now_us)
{
    const char *role = sample->role == BREATH_ADC_ROLE_ELEMENT ? "element" : "chamber"; /* Role name. */
    /* Table-range name, null when no conservative temperature exists (schema 7.1). */
    const char *range = sample->conservative_ok ? range_name(sample->table_range) : NULL;
    bool have_age = sample->sample_us != 0u && now_us >= sample->sample_us; /* Age availability. */
    uint64_t age_ms = have_age ? (now_us - sample->sample_us) / 1000u : 0u;   /* Sample age. */
    bool stale = sample->stale ||
                 (have_age && (now_us - sample->sample_us) >= BREATH_SAMPLE_STALE_US); /* Freshness of this channel. */

    jw_obj_open(w);
    jw_key(w, "channel");
    jw_u64(w, sample->channel);
    jw_key(w, "gpio");
    jw_u64(w, sample->gpio);
    jw_key(w, "role");
    jw_string(w, role);
    jw_key(w, "role_evidence");
    jw_string(w, BREATH_ADC_ROLE_EVIDENCE);
    jw_key(w, "raw");
    jw_u64_or_null(w, sample->raw_valid, sample->raw);
    jw_key(w, "mv");
    jw_u64_or_null(w, sample->mv_valid, sample->mv);
    jw_key(w, "calibration");
    jw_string(w, sample->calibration_ok ? "curve_fitting" : "unavailable");
    jw_key(w, "age_ms");
    jw_u64_or_null(w, have_age, age_ms);
    jw_key(w, "fault");
    jw_string(w, stale ? "stale" : fault_name(sample));
    jw_key(w, "resistance_33000_ohm");
    jw_double_or_null(w, sample->resistance_33000_ok, sample->resistance_33000_ohm);
    jw_key(w, "resistance_82000_ohm");
    jw_double_or_null(w, sample->resistance_82000_ok, sample->resistance_82000_ohm);
    jw_key(w, "temperature_33000_c");
    jw_double_or_null(w, sample->temperature_33000_ok, sample->temperature_33000_c);
    jw_key(w, "temperature_82000_c");
    jw_double_or_null(w, sample->temperature_82000_ok, sample->temperature_82000_c);
    jw_key(w, "conservative_temperature_c");
    jw_double_or_null(w, sample->conservative_ok, sample->conservative_temperature_c);
    jw_key(w, "table_range");
    jw_str_or_null(w, range);
    jw_obj_close(w);
}

/** Writes the adc object. */
static void render_adc(jw_t *w, const breath_probe_snapshot_t *snapshot)
{
    unsigned i; /* Channel index. */

    jw_key(w, "adc");
    jw_obj_open(w);
    jw_key(w, "unit");
    jw_u64(w, snapshot->adc.unit);
    jw_key(w, "bit_width");
    jw_u64(w, snapshot->adc.bit_width);
    jw_key(w, "attenuation_db");
    jw_u64(w, snapshot->adc.attenuation_db);
    jw_key(w, "supply_mv_assumed");
    jw_u64(w, snapshot->adc.supply_mv_assumed);
    jw_key(w, "sample_period_ms");
    jw_u64(w, snapshot->adc.sample_period_ms);
    jw_key(w, "conversion_model");
    jw_string(w, BREATH_CONVERSION_MODEL);
    jw_key(w, "channels");
    jw_arr_open(w);
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        jw_prefix(w);
        render_adc_channel(w, &snapshot->adc.channels[i], snapshot->now_us);
    }
    jw_arr_close(w);
    jw_obj_close(w);
}

/** Writes the zero_cross object. */
static void render_zero_cross(jw_t *w, const breath_probe_snapshot_t *snapshot)
{
    const breath_zc_snapshot_t *zc = &snapshot->zero_cross; /* Zero-cross shortcut. */
    bool have_age = zc->have_last_edge && snapshot->now_us >= zc->last_edge_us; /* Age availability. */
    uint64_t age_ms = have_age ? (snapshot->now_us - zc->last_edge_us) / 1000u : 0u; /* Edge age. */

    jw_key(w, "zero_cross");
    jw_obj_open(w);
    jw_key(w, "gpio");
    jw_u64(w, BREATH_PIN_ZERO_CROSS);
    jw_key(w, "edge");
    jw_string(w, BREATH_ZC_EDGE_NAME);
    jw_key(w, "raw_edges");
    jw_u64(w, zc->raw_edges);
    jw_key(w, "raw_periods");
    jw_u64(w, zc->raw_periods);
    jw_key(w, "raw_min_period_us");
    jw_u64_or_null(w, zc->raw_have_period, zc->raw_min_period_us);
    jw_key(w, "raw_max_period_us");
    jw_u64_or_null(w, zc->raw_have_period, zc->raw_max_period_us);
    jw_key(w, "raw_mean_period_us");
    jw_double_or_null(w, zc->raw_have_period, zc->raw_mean_period_us);
    jw_key(w, "raw_edge_frequency_hz");
    jw_double_or_null(w, zc->raw_have_period, zc->raw_edge_frequency_hz);
    jw_key(w, "accepted_edges");
    jw_u64(w, zc->accepted_edges);
    jw_key(w, "rejected_close_edges");
    jw_u64(w, zc->rejected_close_edges);
    jw_key(w, "accepted_min_period_us");
    jw_u64_or_null(w, zc->accepted_have_period, zc->accepted_min_period_us);
    jw_key(w, "accepted_max_period_us");
    jw_u64_or_null(w, zc->accepted_have_period, zc->accepted_max_period_us);
    jw_key(w, "accepted_mean_period_us");
    jw_double_or_null(w, zc->accepted_have_period, zc->accepted_mean_period_us);
    jw_key(w, "accepted_edge_frequency_hz");
    jw_double_or_null(w, zc->accepted_have_period, zc->accepted_edge_frequency_hz);
    jw_key(w, "mains_frequency_hz_assuming_two_edges");
    jw_double_or_null(w, zc->have_mains_frequency, zc->mains_frequency_hz);
    jw_key(w, "last_edge_age_ms");
    jw_u64_or_null(w, have_age, age_ms);
    jw_key(w, "counter_overflow");
    jw_bool(w, zc->counter_overflow);
    jw_obj_close(w);
}

/** Writes the outputs object. */
static void render_outputs(jw_t *w, const breath_probe_snapshot_t *snapshot)
{
    const breath_output_snapshot_t *out = &snapshot->outputs; /* Outputs shortcut. */
    const char *inhibit = inhibit_name(out->heater_inhibit);  /* Inhibit name. */
    const char *stop = stop_reason_name(out->last_stop_reason); /* Global stop name. */

    jw_key(w, "outputs");
    jw_obj_open(w);
    jw_key(w, "state");
    jw_string(w, state_name(out->state));
    jw_key(w, "heater_commanded_on");
    jw_bool(w, out->heater_commanded_on);
    jw_key(w, "blower_commanded_on");
    jw_bool(w, out->blower_commanded_on);
    jw_key(w, "led_gpio");
    jw_u64_or_null(w, out->led_gpio >= 0, (uint64_t)(out->led_gpio >= 0 ? out->led_gpio : 0));
    jw_key(w, "heater_pulse_consumed");
    jw_bool(w, out->heater_pulse_consumed);
    jw_key(w, "heater_admission_ready");
    jw_bool(w, out->heater_admission_ready);
    jw_key(w, "heater_inhibit_reason");
    jw_str_or_null(w, inhibit);
    jw_key(w, "heater_remaining_ms");
    jw_u64(w, out->heater_remaining_ms);
    jw_key(w, "blower_remaining_ms");
    jw_u64(w, out->blower_remaining_ms);
    jw_key(w, "test_sequence");
    jw_u64(w, out->test_sequence);
    jw_key(w, "last_stop_reason");
    jw_str_or_null(w, stop);
    jw_key(w, "last_test");
    if (!out->have_last_test) {
        jw_null(w);
    } else {
        const breath_test_report_t *test = &out->last_test;          /* Test shortcut. */
        const char *test_stop = stop_reason_name(test->stop_reason); /* Test stop name. */

        jw_obj_open(w);
        jw_key(w, "kind");
        jw_string(w, test_kind_name(test->kind));
        jw_key(w, "requested_ms");
        jw_u64(w, test->requested_ms);
        jw_key(w, "started_ms");
        jw_u64(w, test->started_us / 1000u);
        jw_key(w, "heater_on_ms");
        jw_u64(w, test->heater_on_us / 1000u);
        jw_key(w, "heater_off_ms");
        jw_u64_or_null(w, test->have_heater_off, test->heater_off_us / 1000u);
        jw_key(w, "ended_ms");
        jw_u64_or_null(w, test->have_ended, test->ended_us / 1000u);
        jw_key(w, "outcome");
        jw_string(w, outcome_name(test->outcome));
        jw_key(w, "stop_reason");
        jw_str_or_null(w, test_stop);
        jw_key(w, "element_peak_estimate_c");
        jw_double_or_null(w, test->have_element_peak, test->element_peak_estimate_c);
        jw_obj_close(w);
    }
    jw_obj_close(w);
}

/** Writes the errors array. */
static void render_errors(jw_t *w, const breath_probe_snapshot_t *snapshot)
{
    const breath_inventory_t *inv = &snapshot->inventory; /* Inventory shortcut. */
    unsigned i; /* Error index. */

    jw_key(w, "errors");
    jw_arr_open(w);
    for (i = 0; i < inv->error_count && i < BREATH_ERROR_MAX; i++) {
        jw_prefix(w);
        jw_obj_open(w);
        jw_key(w, "section");
        jw_string(w, inv->errors[i].section);
        jw_key(w, "code");
        jw_string(w, inv->errors[i].code);
        jw_obj_close(w);
    }
    jw_arr_close(w);
}

bool breath_probe_render(const breath_probe_snapshot_t *snapshot, char *buffer, size_t capacity, size_t *written)
{
    jw_t writer; /* Bounded writer. */

    if (written != NULL) {
        *written = 0;
    }
    if (snapshot == NULL || buffer == NULL || capacity == 0u) {
        return false;
    }
    memset(&writer, 0, sizeof(writer));
    writer.buf = buffer;
    writer.cap = capacity;
    writer.ok = true;
    jw_obj_open(&writer);
    jw_key(&writer, "schema_version");
    jw_u64(&writer, BREATH_PROBE_SCHEMA_VERSION);
    jw_key(&writer, "product");
    jw_string(&writer, BREATH_PRODUCT_NAME);
    jw_key(&writer, "family");
    jw_string(&writer, BREATH_FAMILY_NAME);
    jw_key(&writer, "project");
    jw_string(&writer, BREATH_PROJECT_NAME);
    jw_key(&writer, "uptime_ms");
    jw_u64(&writer, snapshot->uptime_ms);
    jw_key(&writer, "snapshot_seq");
    jw_u64(&writer, snapshot->snapshot_seq);
    jw_key(&writer, "ready");
    jw_bool(&writer, snapshot->ready);
    jw_key(&writer, "ota_active");
    jw_bool(&writer, snapshot->ota_active);
    render_boot(&writer, snapshot);
    render_stock_nvs(&writer, snapshot);
    render_strap(&writer, snapshot);
    render_buttons(&writer, snapshot);
    render_adc(&writer, snapshot);
    render_zero_cross(&writer, snapshot);
    render_outputs(&writer, snapshot);
    render_errors(&writer, snapshot);
    jw_obj_close(&writer);
    if (!writer.ok) {
        buffer[0] = '\0';
        return false;
    }
    buffer[writer.len] = '\0';
    if (written != NULL) {
        *written = writer.len;
    }
    return true;
}
