/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_probe_json.c.
 *
 * Contract under test: contract.md sections 7.1 and 8. The suite covers the exact top-level and nested schema,
 * null for unavailable measurements, string escaping, a full 32-key inventory with 16 partition rows, credential
 * records that may never show bytes, overflow failure with no partial document, and NaN/Infinity suppression.
 *
 * Defect it detects: a renamed or missing schema field, a fabricated zero instead of null, an escaping error that
 * breaks JSON, a report that overflows silently, a leak of wifi_info, bambu_mqtt_info, or ha_mqtt_info content, or
 * a NaN/Infinity that a JSON client cannot parse.
 *
 * Why no stronger test covers it: the renderer is pure, so this suite is the strongest check of the document
 * shape. The HTTP status and the static buffer are adapter behavior; the 503 overflow path is asserted here for
 * the renderer result and is checked again by inspection of breath_web.c.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_probe_json.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _before = g_fail; fn(); printf("%s %s\n", g_fail == _before ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/** Returns the first occurrence of needle, or NULL. */
static const char *find(const char *text, const char *needle)
{
    return strstr(text, needle);
}

/** Returns true when needle occurs within the first limit bytes of text. */
static bool contains_within(const char *text, const char *needle, size_t limit)
{
    const char *hit = strstr(text, needle);

    return hit != NULL && (size_t)(hit - text) < limit;
}

/** Counts the occurrences of needle. */
static unsigned count_of(const char *text, const char *needle)
{
    unsigned count = 0;
    size_t length = strlen(needle);
    const char *cursor = text;

    while ((cursor = strstr(cursor, needle)) != NULL) {
        count++;
        cursor += length;
    }
    return count;
}

/** Fills one valid baseline snapshot that every test can modify. */
static void base_snapshot(breath_probe_snapshot_t *snapshot)
{
    unsigned i;
    breath_nvs_record_t *record;
    breath_partition_entry_t *row;
    breath_button_report_t *button;

    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->uptime_ms = 123456u;
    snapshot->now_us = 123456000u;
    snapshot->snapshot_seq = 7u;
    snapshot->ready = true;
    snapshot->ota_active = false;
    snapshot->gpio18.input_enabled_at_entry = true;
    snapshot->gpio18.raw_input_bit_at_entry = 0u;
    snapshot->gpio18.have_input_level = true;
    snapshot->gpio18.input_level_before_output_setup = 0u;
    snapshot->gpio18.configured_off_level = 0u;
    snapshot->gpio18.active_level = 1u;
    snprintf(snapshot->inventory.reset_reason, sizeof(snapshot->inventory.reset_reason), "power_on");
    snapshot->inventory.bootloader.have_raw = true;
    snapshot->inventory.bootloader.raw[0] = 0xE9u;
    snapshot->inventory.bootloader.magic = 0xE9;
    snapshot->inventory.bootloader.have_chip_id = true;
    snapshot->inventory.bootloader.chip_id = 5u;
    snapshot->inventory.bootloader.have_min_revision = true;
    snapshot->inventory.bootloader.min_revision = 3u;
    snapshot->inventory.bootloader.have_max_revision = true;
    snapshot->inventory.bootloader.max_revision = 199u;
    snapshot->inventory.bootloader.plain = true;
    snapshot->inventory.have_running_slot = true;
    snprintf(snapshot->inventory.running_slot, sizeof(snapshot->inventory.running_slot), "ota_0");
    snapshot->inventory.have_boot_slot = true;
    snprintf(snapshot->inventory.boot_slot, sizeof(snapshot->inventory.boot_slot), "ota_0");
    snapshot->inventory.have_next_update_slot = true;
    snprintf(snapshot->inventory.next_update_slot, sizeof(snapshot->inventory.next_update_slot), "ota_1");
    snapshot->inventory.have_running_ota_state = true;
    snprintf(snapshot->inventory.running_ota_state, sizeof(snapshot->inventory.running_ota_state), "valid");
    snapshot->inventory.otadata.present = true;
    snapshot->inventory.otadata.count = 2u;
    for (i = 0; i < 2u; i++) {
        snapshot->inventory.otadata.entries[i].have_raw = true;
        snapshot->inventory.otadata.entries[i].raw[0] = (uint8_t)i;
        snapshot->inventory.otadata.entries[i].have_sequence = true;
        snapshot->inventory.otadata.entries[i].sequence = i + 1u;
        snapshot->inventory.otadata.entries[i].have_state = true;
        snapshot->inventory.otadata.entries[i].state = 0u;
        snapshot->inventory.otadata.entries[i].have_valid = true;
        snapshot->inventory.otadata.entries[i].valid = i == 0u;
    }
    snapshot->inventory.partition_table.offset = 0x8000u;
    snapshot->inventory.partition_table.length = 4096u;
    snapshot->inventory.partition_table.have_raw = true;
    snapshot->inventory.partition_table.raw[0] = 0xAAu;
    snapshot->inventory.partition_table.raw[1] = 0x50u;
    snapshot->inventory.partition_table.matches_expected = 1;
    snapshot->inventory.partition_table.count = 6u;
    {
        static const char *const labels[6] = {"nvs", "otadata", "app0", "app1", "spiffs", "coredump"};
        static const uint8_t types[6] = {1, 1, 0, 0, 1, 1};
        static const uint8_t subtypes[6] = {2, 0, 0x10, 0x11, 0x82, 3};
        static const uint32_t offsets[6] = {0x9000u, 0xE000u, 0x10000u, 0x1F0000u, 0x3D0000u, 0x3FF000u};
        static const uint32_t sizes[6] = {0x5000u, 0x2000u, 0x1E0000u, 0x1E0000u, 0x2F000u, 0x1000u};

        for (i = 0; i < 6u; i++) {
            row = &snapshot->inventory.partition_table.entries[i];
            snprintf(row->label, sizeof(row->label), "%s", labels[i]);
            row->type = types[i];
            row->subtype = subtypes[i];
            row->offset = offsets[i];
            row->size = sizes[i];
        }
    }
    snapshot->inventory.stock_nvs.count = 2u;
    record = &snapshot->inventory.stock_nvs.records[0];
    snprintf(record->key, sizeof(record->key), "sign");
    snprintf(record->type, sizeof(record->type), "u32");
    record->have_size = true;
    record->size_bytes = 4u;
    record->have_value = true;
    record->value[0] = 1u;
    record->value[1] = 2u;
    record->value[2] = 3u;
    record->value[3] = 4u;
    record->value_len = 4u;
    record->value_policy = BREATH_POLICY_HEX;
    record = &snapshot->inventory.stock_nvs.records[1];
    snprintf(record->key, sizeof(record->key), "wifi_info");
    snprintf(record->type, sizeof(record->type), "blob");
    record->have_size = true;
    record->size_bytes = 228u;
    record->value_policy = BREATH_POLICY_LENGTH_ONLY;
    snapshot->strap.pull_up_levels[0] = snapshot->strap.pull_up_levels[1] = snapshot->strap.pull_up_levels[2] = 1u;
    snapshot->strap.pull_down_levels[0] = snapshot->strap.pull_down_levels[1] = snapshot->strap.pull_down_levels[2] = 1u;
    snapshot->strap.classification = BREATH_STRAP_HIGH;
    snapshot->strap.have_reference = true;
    snapshot->strap.inferred_reference_ohm = 33000u;
    snapshot->button_count = BREATH_BUTTON_COUNT;
    for (i = 0; i < BREATH_BUTTON_COUNT; i++) {
        static const int gpios[4] = {2, 8, 9, 10};

        button = &snapshot->buttons[i];
        button->gpio = gpios[i];
        button->level = 0;
        button->active_low = true;
        button->rising_edges = i;
        button->falling_edges = i + 1u;
        button->have_last_edge = true;
        button->last_edge_us = snapshot->now_us - 5000u;
    }
    snapshot->adc.unit = 1u;
    snapshot->adc.bit_width = 12u;
    snapshot->adc.attenuation_db = 12u;
    snapshot->adc.supply_mv_assumed = 3300u;
    snapshot->adc.sample_period_ms = 20u;
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        breath_ntc_sample_t *channel = &snapshot->adc.channels[i];

        channel->channel = (uint8_t)i;
        channel->gpio = (uint8_t)i;
        channel->role = i == BREATH_ADC_ROLE_ELEMENT ? BREATH_ADC_ROLE_ELEMENT : BREATH_ADC_ROLE_CHAMBER;
        channel->read_ok = true;
        channel->calibration_ok = true;
        channel->raw_valid = true;
        channel->raw = 0x800u;
        channel->mv_valid = true;
        channel->mv = 1650u;
        channel->fault = BREATH_NTC_FAULT_NONE;
        channel->resistance_33000_ok = true;
        channel->resistance_33000_ohm = 33000.0;
        channel->resistance_82000_ok = true;
        channel->resistance_82000_ohm = 82000.0;
        channel->temperature_33000_ok = true;
        channel->temperature_33000_c = 54.17;
        channel->temperature_82000_ok = true;
        channel->temperature_82000_c = 31.60;
        channel->conservative_ok = true;
        channel->conservative_temperature_c = 54.17;
        channel->table_range = BREATH_TABLE_WITHIN;
        channel->sample_us = snapshot->now_us - (uint64_t)(i + 1u) * 10000u;
    }
    snapshot->zero_cross.raw_edges = 10u;
    snapshot->zero_cross.raw_periods = 9u;
    snapshot->zero_cross.raw_have_period = true;
    snapshot->zero_cross.raw_min_period_us = 9900u;
    snapshot->zero_cross.raw_max_period_us = 10100u;
    snapshot->zero_cross.raw_mean_period_us = 10000.0;
    snapshot->zero_cross.raw_edge_frequency_hz = 100.0;
    snapshot->zero_cross.accepted_edges = 10u;
    snapshot->zero_cross.accepted_periods = 9u;
    snapshot->zero_cross.accepted_have_period = true;
    snapshot->zero_cross.accepted_min_period_us = 9900u;
    snapshot->zero_cross.accepted_max_period_us = 10100u;
    snapshot->zero_cross.accepted_mean_period_us = 10000.0;
    snapshot->zero_cross.accepted_edge_frequency_hz = 100.0;
    snapshot->zero_cross.have_mains_frequency = true;
    snapshot->zero_cross.mains_frequency_hz = 50.0;
    snapshot->zero_cross.have_last_edge = true;
    snapshot->zero_cross.last_edge_us = snapshot->now_us - 5000u;
    snapshot->outputs.state = BREATH_OUTPUT_IDLE;
    snapshot->outputs.led_gpio = -1;
    snapshot->outputs.heater_admission_ready = true;
    snapshot->outputs.heater_inhibit = BREATH_INHIBIT_NONE;
    snapshot->outputs.test_sequence = 1u;
    snapshot->outputs.last_stop_reason = BREATH_STOP_NONE;
}

static void test_schema_and_top_level(void)
{
    breath_probe_snapshot_t snapshot;
    char out[BREATH_REPORT_CAPACITY];
    size_t written = 0;

    base_snapshot(&snapshot);
    CHECK(breath_probe_render(&snapshot, out, sizeof(out), &written));
    CHECK(written == strlen(out));
    CHECK(out[written] == '\0');
    CHECK(find(out, "\"schema_version\":1") != NULL);
    CHECK(find(out, "\"product\":\"Panda Breath\"") != NULL);
    CHECK(find(out, "\"family\":\"heater\"") != NULL);
    CHECK(find(out, "\"project\":\"panda_breath_open\"") != NULL);
    CHECK(find(out, "\"uptime_ms\":123456") != NULL);
    CHECK(find(out, "\"snapshot_seq\":7") != NULL);
    CHECK(find(out, "\"ready\":true") != NULL);
    CHECK(find(out, "\"ota_active\":false") != NULL);
    CHECK(find(out, "\"boot\":{") != NULL);
    CHECK(find(out, "\"reset_reason\":\"power_on\"") != NULL);
    CHECK(find(out, "\"gpio18\":{") != NULL);
    CHECK(find(out, "\"input_enabled_at_entry\":true") != NULL);
    CHECK(find(out, "\"raw_input_bit_at_entry\":0") != NULL);
    CHECK(find(out, "\"input_level_before_output_setup\":0") != NULL);
    CHECK(find(out, "\"configured_off_level\":0") != NULL);
    CHECK(find(out, "\"active_level\":1") != NULL);
    CHECK(find(out, "\"active_level_evidence\":\"inferred\"") != NULL);
    CHECK(find(out, "\"bootloader\":{") != NULL);
    CHECK(find(out, "\"offset\":0") != NULL);
    CHECK(find(out, "\"length\":24") != NULL);
    CHECK(find(out, "\"encoding\":\"plain\"") != NULL);
    CHECK(find(out, "\"magic\":233") != NULL);
    CHECK(find(out, "\"chip_id\":5") != NULL);
    CHECK(find(out, "\"min_revision\":3") != NULL);
    CHECK(find(out, "\"max_revision\":199") != NULL);
    CHECK(find(out, "\"secure_boot\":false") != NULL);
    CHECK(find(out, "\"flash_encryption\":false") != NULL);
    CHECK(find(out, "\"dis_download_mode\":false") != NULL);
    CHECK(find(out, "\"security_download_enabled\":false") != NULL);
    CHECK(find(out, "\"running_slot\":\"ota_0\"") != NULL);
    CHECK(find(out, "\"boot_slot\":\"ota_0\"") != NULL);
    CHECK(find(out, "\"next_update_slot\":\"ota_1\"") != NULL);
    CHECK(find(out, "\"running_ota_state\":\"valid\"") != NULL);
    CHECK(find(out, "\"app_rollback_enabled\":false") != NULL);
    CHECK(find(out, "\"bootloader_rollback\":\"unknown\"") != NULL);
    CHECK(find(out, "\"otadata\":{") != NULL);
    CHECK(find(out, "\"index\":0") != NULL);
    CHECK(find(out, "\"sequence\":1") != NULL);
    CHECK(find(out, "\"valid\":true") != NULL);
    CHECK(find(out, "\"partition_table\":{") != NULL);
    CHECK(find(out, "\"matches_expected\":true") != NULL);
    CHECK(find(out, "\"label\":\"app0\"") != NULL);
    CHECK(find(out, "\"encrypted\":false") != NULL);
    CHECK(find(out, "\"stock_nvs\":{") != NULL);
    CHECK(find(out, "\"partition\":\"nvs\"") != NULL);
    CHECK(find(out, "\"namespace\":\"app_nvs\"") != NULL);
    CHECK(find(out, "\"truncated\":false") != NULL);
    CHECK(find(out, "\"strap\":{") != NULL);
    CHECK(find(out, "\"gpio\":19") != NULL);
    CHECK(find(out, "\"pull_up_levels\":[1,1,1]") != NULL);
    CHECK(find(out, "\"pull_down_levels\":[1,1,1]") != NULL);
    CHECK(find(out, "\"classification\":\"high\"") != NULL);
    CHECK(find(out, "\"inferred_reference_ohm\":33000") != NULL);
    CHECK(find(out, "\"buttons\":[") != NULL);
    CHECK(find(out, "\"adc\":{") != NULL);
    CHECK(find(out, "\"unit\":1") != NULL);
    CHECK(find(out, "\"bit_width\":12") != NULL);
    CHECK(find(out, "\"attenuation_db\":12") != NULL);
    CHECK(find(out, "\"supply_mv_assumed\":3300") != NULL);
    CHECK(find(out, "\"sample_period_ms\":20") != NULL);
    CHECK(find(out, "\"conversion_model\":\"dragonbreath_table_estimate\"") != NULL);
    CHECK(find(out, "\"channels\":[") != NULL);
    CHECK(find(out, "\"role\":\"chamber\"") != NULL);
    CHECK(find(out, "\"role\":\"element\"") != NULL);
    CHECK(find(out, "\"role_evidence\":\"observed\"") != NULL);
    CHECK(find(out, "\"age_ms\":10") != NULL);
    CHECK(find(out, "\"zero_cross\":{") != NULL);
    CHECK(find(out, "\"edge\":\"rising\"") != NULL);
    CHECK(find(out, "\"raw_edges\":10") != NULL);
    CHECK(find(out, "\"raw_periods\":9") != NULL);
    CHECK(find(out, "\"mains_frequency_hz_assuming_two_edges\":50") != NULL);
    CHECK(find(out, "\"outputs\":{") != NULL);
    CHECK(find(out, "\"state\":\"idle\"") != NULL);
    CHECK(find(out, "\"heater_admission_ready\":true") != NULL);
    CHECK(find(out, "\"heater_inhibit_reason\":null") != NULL);
    CHECK(find(out, "\"last_test\":null") != NULL);
    CHECK(find(out, "\"errors\":[]") != NULL);
}

static void test_arrays_and_counts(void)
{
    breath_probe_snapshot_t snapshot;
    char out[BREATH_REPORT_CAPACITY];
    size_t written = 0;

    base_snapshot(&snapshot);
    CHECK(breath_probe_render(&snapshot, out, sizeof(out), &written));
    CHECK(count_of(out, "\"role\":\"chamber\"") == 1u);
    CHECK(count_of(out, "\"role\":\"element\"") == 1u);
    /* Contract: the board has four buttons (breath_board.h: "Number of button records in every report" is 4).
     * Defect: the renderer emits a dropped or duplicated button record. Why no stronger test: the rendered count is
     * the only observable proof of the bound; a production-constant expectation would shrink together with the defect. */
    CHECK(count_of(out, "\"active_low\":true") == 4u);
    CHECK(count_of(out, "\"channel\":0") == 1u);
    CHECK(count_of(out, "\"channel\":1") == 1u);
    CHECK(count_of(out, "\"gpio\":2") == 1u);
    CHECK(count_of(out, "\"gpio\":8") == 1u);
    CHECK(count_of(out, "\"gpio\":9") == 1u);
    CHECK(count_of(out, "\"gpio\":10") == 1u);
}

static void test_null_handling(void)
{
    breath_probe_snapshot_t snapshot;
    char out[BREATH_REPORT_CAPACITY];
    size_t written = 0;

    base_snapshot(&snapshot);
    snapshot.inventory.bootloader.have_raw = false;
    snapshot.inventory.bootloader.magic = -1;
    snapshot.inventory.bootloader.have_chip_id = false;
    snapshot.inventory.bootloader.have_min_revision = false;
    snapshot.inventory.bootloader.have_max_revision = false;
    snapshot.inventory.have_running_slot = false;
    snapshot.inventory.have_boot_slot = false;
    snapshot.inventory.have_next_update_slot = false;
    snapshot.inventory.have_running_ota_state = false;
    snapshot.inventory.otadata.present = false;
    snapshot.inventory.otadata.count = 0u;
    snprintf(snapshot.inventory.otadata.error, sizeof(snapshot.inventory.otadata.error), "not found");
    snapshot.inventory.partition_table.have_raw = false;
    snapshot.inventory.partition_table.matches_expected = -1;
    snapshot.inventory.partition_table.count = 0u;
    snapshot.inventory.stock_nvs.count = 0u;
    snapshot.strap.have_reference = false;
    snapshot.zero_cross.raw_have_period = false;
    snapshot.zero_cross.accepted_have_period = false;
    snapshot.zero_cross.have_mains_frequency = false;
    snapshot.zero_cross.have_last_edge = false;
    snapshot.adc.channels[0].raw_valid = false;
    snapshot.adc.channels[0].mv_valid = false;
    snapshot.adc.channels[0].temperature_33000_ok = false;
    snapshot.adc.channels[0].temperature_82000_ok = false;
    snapshot.adc.channels[0].conservative_ok = false;
    snapshot.adc.channels[0].resistance_33000_ok = false;
    snapshot.adc.channels[0].resistance_82000_ok = false;
    snapshot.adc.channels[0].sample_us = 0u;

    CHECK(breath_probe_render(&snapshot, out, sizeof(out), &written));
    CHECK(find(out, "\"raw_hex\":null") != NULL);
    CHECK(find(out, "\"magic\":null") != NULL);
    CHECK(find(out, "\"chip_id\":null") != NULL);
    CHECK(find(out, "\"min_revision\":null") != NULL);
    CHECK(find(out, "\"max_revision\":null") != NULL);
    CHECK(find(out, "\"running_slot\":null") != NULL);
    CHECK(find(out, "\"boot_slot\":null") != NULL);
    CHECK(find(out, "\"next_update_slot\":null") != NULL);
    CHECK(find(out, "\"running_ota_state\":null") != NULL);
    CHECK(find(out, "\"entries\":[]") != NULL);
    CHECK(find(out, "\"inferred_reference_ohm\":null") != NULL);
    CHECK(find(out, "\"raw_min_period_us\":null") != NULL);
    CHECK(find(out, "\"raw_mean_period_us\":null") != NULL);
    CHECK(find(out, "\"mains_frequency_hz_assuming_two_edges\":null") != NULL);
    CHECK(find(out, "\"last_edge_age_ms\":null") != NULL);
    CHECK(find(out, "\"raw\":null") != NULL);
    CHECK(find(out, "\"mv\":null") != NULL);
    CHECK(find(out, "\"age_ms\":null") != NULL);
    CHECK(find(out, "\"temperature_33000_c\":null") != NULL);
    CHECK(find(out, "\"temperature_82000_c\":null") != NULL);
    CHECK(find(out, "\"conservative_temperature_c\":null") != NULL);
    CHECK(find(out, "\"table_range\":null") != NULL);
    CHECK(find(out, "\"last_test\":null") != NULL);
}

static void test_escaping(void)
{
    breath_probe_snapshot_t snapshot;
    char out[BREATH_REPORT_CAPACITY];
    size_t written = 0;

    base_snapshot(&snapshot);
    snapshot.inventory.stock_nvs.count = 1u;
    memset(&snapshot.inventory.stock_nvs.records[0], 0, sizeof(snapshot.inventory.stock_nvs.records[0]));
    snprintf(snapshot.inventory.stock_nvs.records[0].key, sizeof(snapshot.inventory.stock_nvs.records[0].key),
             "a\"b\\c\x01");
    snprintf(snapshot.inventory.stock_nvs.records[0].type, sizeof(snapshot.inventory.stock_nvs.records[0].type), "str");
    snapshot.inventory.stock_nvs.records[0].have_size = true;
    snapshot.inventory.stock_nvs.records[0].size_bytes = 4u;
    snapshot.inventory.stock_nvs.records[0].value_policy = BREATH_POLICY_LENGTH_ONLY;

    CHECK(breath_probe_render(&snapshot, out, sizeof(out), &written));
    CHECK(find(out, "\"key\":\"a\\\"b\\\\c\\u0001\"") != NULL);
}

/** Checks that one record's JSON object carries length-only policy and no hex. */
static bool record_is_length_only(const char *text, const char *key)
{
    char needle[64];
    const char *start;

    snprintf(needle, sizeof(needle), "\"key\":\"%s\"", key);
    start = strstr(text, needle);
    return start != NULL && contains_within(start, "\"value_hex\":null", 200u) &&
           contains_within(start, "\"value_policy\":\"length_only\"", 220u);
}

static void test_credential_records_length_only(void)
{
    breath_probe_snapshot_t snapshot;
    char out[BREATH_REPORT_CAPACITY];
    size_t written = 0;

    base_snapshot(&snapshot);
    snapshot.inventory.stock_nvs.count = 4u;
    memset(snapshot.inventory.stock_nvs.records, 0, sizeof(snapshot.inventory.stock_nvs.records));
    {
        static const char *const keys[4] = {"wifi_info", "bambu_mqtt_info", "ha_mqtt_info", "sign"};
        static const char *const secrets[3] = {"SECR", "LEAK", "PASS"};
        unsigned i;

        for (i = 0; i < 4u; i++) {
            breath_nvs_record_t *record = &snapshot.inventory.stock_nvs.records[i];

            snprintf(record->key, sizeof(record->key), "%s", keys[i]);
            snprintf(record->type, sizeof(record->type), "blob");
            record->have_size = true;
            record->have_value = true;
            record->value_len = 4u;
            record->value_policy = BREATH_POLICY_HEX;
            if (i < 3u) {
                record->size_bytes = i == 0u ? 228u : 4u;
                memcpy(record->value, secrets[i], 4u);
            } else {
                record->size_bytes = 4u;
                record->value[0] = 1u;
                record->value[1] = 2u;
                record->value[2] = 3u;
                record->value[3] = 4u;
            }
        }
    }
    CHECK(breath_probe_render(&snapshot, out, sizeof(out), &written));
    /* Contract: credential records are length-only, so the secret bytes never reach the document, not even as hex.
     * Defect: a renderer that hex-encodes a length-only record ("SECR" is 53454352, "LEAK" is 4c45414b, "PASS" is
     * 50415353 in the lowercase output of jw_hex). Why no stronger test: a plaintext search passes while the hex
     * leak ships; the hex search plus the per-record policy checks below cover the whole path. */
    CHECK(find(out, "53454352") == NULL);
    CHECK(find(out, "4c45414b") == NULL);
    CHECK(find(out, "50415353") == NULL);
    CHECK(find(out, "\"value_hex\":\"01020304\"") != NULL);
    CHECK(find(out, "\"value_policy\":\"hex\"") != NULL);
    CHECK(record_is_length_only(out, "wifi_info"));
    CHECK(record_is_length_only(out, "bambu_mqtt_info"));
    CHECK(record_is_length_only(out, "ha_mqtt_info"));
}

static void test_maximum_inventory(void)
{
    breath_probe_snapshot_t snapshot;
    char out[BREATH_REPORT_CAPACITY];
    size_t written = 0;
    unsigned i;

    base_snapshot(&snapshot);
    snapshot.inventory.stock_nvs.count = BREATH_NVS_KEYS_MAX;
    for (i = 0; i < BREATH_NVS_KEYS_MAX; i++) {
        breath_nvs_record_t *record = &snapshot.inventory.stock_nvs.records[i];

        memset(record, 0, sizeof(*record));
        snprintf(record->key, sizeof(record->key), "k%u", i);
        snprintf(record->type, sizeof(record->type), "blob");
        record->have_size = true;
        record->size_bytes = 10u;
        record->value_policy = BREATH_POLICY_LENGTH_ONLY;
    }
    snapshot.inventory.partition_table.count = BREATH_PARTITION_MAX;
    for (i = 6u; i < BREATH_PARTITION_MAX; i++) {
        breath_partition_entry_t *row = &snapshot.inventory.partition_table.entries[i];

        memset(row, 0, sizeof(*row));
        snprintf(row->label, sizeof(row->label), "p%u", i);
        row->type = 1u;
        row->subtype = 2u;
        row->offset = 0x100000u + i * 0x1000u;
        row->size = 0x1000u;
    }
    CHECK(breath_probe_render(&snapshot, out, sizeof(out), &written));
    CHECK(written == strlen(out));
    /* Contract: the inventory reads at most 32 stock NVS keys (breath_board.h: BREATH_NVS_KEYS_MAX is 32).
     * Defect: a bound that silently drops records from a full inventory. Why no stronger test: the fixture fills
     * exactly 32 records, so the rendered count is the only direct proof; a production-constant expectation would
     * shrink together with the defect. */
    CHECK(count_of(out, "\"key\":\"") == 32u);
    CHECK(find(out, "\"label\":\"p15\"") != NULL);
}

static void test_overflow_fails(void)
{
    breath_probe_snapshot_t snapshot;
    char small[256];
    size_t written = 123u;

    base_snapshot(&snapshot);
    memset(small, 'X', sizeof(small));
    CHECK(!breath_probe_render(&snapshot, small, sizeof(small), &written));
    CHECK(written == 0u);
    CHECK(small[0] == '\0');
    CHECK(!breath_probe_render(&snapshot, NULL, 1024u, &written));
    CHECK(!breath_probe_render(NULL, small, sizeof(small), &written));
    CHECK(written == 0u);
}

static void test_no_nan_or_infinity(void)
{
    breath_probe_snapshot_t snapshot;
    char out[BREATH_REPORT_CAPACITY];
    size_t written = 0;

    base_snapshot(&snapshot);
    snapshot.adc.channels[0].temperature_33000_c = NAN;
    snapshot.adc.channels[0].temperature_82000_c = INFINITY;
    snapshot.adc.channels[0].conservative_temperature_c = -INFINITY;
    snapshot.adc.channels[0].resistance_33000_ohm = NAN;
    snapshot.zero_cross.raw_mean_period_us = NAN;
    CHECK(breath_probe_render(&snapshot, out, sizeof(out), &written));
    CHECK(find(out, "\"temperature_33000_c\":null") != NULL);
    CHECK(find(out, "\"temperature_82000_c\":null") != NULL);
    CHECK(find(out, "\"conservative_temperature_c\":null") != NULL);
    CHECK(find(out, "\"resistance_33000_ohm\":null") != NULL);
    CHECK(find(out, "\"raw_mean_period_us\":null") != NULL);
    CHECK(find(out, "nan") == NULL);
    CHECK(find(out, "infinity") == NULL);
}

static void test_outputs_and_last_test(void)
{
    breath_probe_snapshot_t snapshot;
    char out[BREATH_REPORT_CAPACITY];
    size_t written = 0;

    base_snapshot(&snapshot);
    snapshot.outputs.state = BREATH_OUTPUT_LOCKED;
    snapshot.outputs.heater_pulse_consumed = true;
    snapshot.outputs.heater_admission_ready = false;
    snapshot.outputs.heater_inhibit = BREATH_INHIBIT_LOCKED;
    snapshot.outputs.test_sequence = 2u;
    snapshot.outputs.last_stop_reason = BREATH_STOP_ELEMENT_HOT;
    snapshot.outputs.have_last_test = true;
    snapshot.outputs.last_test.kind = BREATH_TEST_HEATER;
    snapshot.outputs.last_test.requested_ms = 10000u;
    snapshot.outputs.last_test.started_us = 500000u;
    snapshot.outputs.last_test.heater_on_us = 500000u;
    snapshot.outputs.last_test.have_heater_off = true;
    snapshot.outputs.last_test.heater_off_us = 620000u;
    snapshot.outputs.last_test.have_ended = true;
    snapshot.outputs.last_test.ended_us = 30000000u;
    snapshot.outputs.last_test.outcome = BREATH_OUTCOME_ABORTED;
    snapshot.outputs.last_test.stop_reason = BREATH_STOP_ELEMENT_HOT;
    snapshot.outputs.last_test.have_element_peak = true;
    snapshot.outputs.last_test.element_peak_estimate_c = 80.0;

    CHECK(breath_probe_render(&snapshot, out, sizeof(out), &written));
    CHECK(find(out, "\"state\":\"locked\"") != NULL);
    CHECK(find(out, "\"heater_pulse_consumed\":true") != NULL);
    CHECK(find(out, "\"heater_admission_ready\":false") != NULL);
    CHECK(find(out, "\"heater_inhibit_reason\":\"locked\"") != NULL);
    CHECK(find(out, "\"last_stop_reason\":\"element_hot\"") != NULL);
    CHECK(find(out, "\"kind\":\"heater\"") != NULL);
    CHECK(find(out, "\"requested_ms\":10000") != NULL);
    CHECK(find(out, "\"started_ms\":500") != NULL);
    CHECK(find(out, "\"heater_on_ms\":500") != NULL);
    CHECK(find(out, "\"heater_off_ms\":620") != NULL);
    CHECK(find(out, "\"ended_ms\":30000") != NULL);
    CHECK(find(out, "\"outcome\":\"aborted\"") != NULL);
    CHECK(find(out, "\"stop_reason\":\"element_hot\"") != NULL);
    CHECK(find(out, "\"element_peak_estimate_c\":80") != NULL);
}

int main(void)
{
    RUN(test_schema_and_top_level);
    RUN(test_arrays_and_counts);
    RUN(test_null_handling);
    RUN(test_escaping);
    RUN(test_credential_records_length_only);
    RUN(test_maximum_inventory);
    RUN(test_overflow_fails);
    RUN(test_no_nan_or_infinity);
    RUN(test_outputs_and_last_test);
    REPORT();
}
