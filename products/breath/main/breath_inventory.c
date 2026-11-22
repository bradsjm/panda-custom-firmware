/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath read-only inventory. It reads the 24-byte bootloader header at flash zero, the security eFuses,
 * the running, boot, and next-update slots, both otadata entries, the partition-table sector, and the app_nvs key
 * list. The app_nvs handle is opened read-only and this module never writes, erases, or commits it.
 * Owner: Breath product. Contract: contract.md sections 7.1 and 8.
 */
#include "breath_inventory.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bootloader_common.h"
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_err.h"
#include "esp_flash.h"
#include "esp_flash_encrypt.h"
#include "esp_flash_partitions.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_secure_boot.h"
#include "esp_system.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "breath_board.h"

/** Log tag of the inventory. */
static const char *TAG = "breath_inv";

/** Offset of the second otadata entry. */
#define OTADATA_SECOND_OFFSET 0x1000u
/** Number of otadata entries. */
#define OTADATA_COUNT 2u
/** Number of bytes of the bootloader header after which the fields of interest lie. */
#define BOOTLOADER_CHIP_ID_OFFSET 12u
/** Offset of the full minimum revision value. */
#define BOOTLOADER_MIN_REV_FULL_OFFSET 15u
/** Offset of the full maximum revision value. */
#define BOOTLOADER_MAX_REV_FULL_OFFSET 17u
/** Plain application-image magic. */
#define BREATH_IMAGE_MAGIC 0xE9u
/** Encrypted application-image magic. */
#define BREATH_IMAGE_ENCRYPTED_MAGIC 0xEAu

/** One expected partition-table row. */
typedef struct {
    const char *label; /**< Partition label. */
    uint8_t type;      /**< Partition type. */
    uint8_t subtype;   /**< Partition subtype. */
    uint32_t offset;   /**< Flash offset. */
    uint32_t size;     /**< Size in bytes. */
} expected_partition_t;

/** Documented candidate table of docs/hardware-breath.md. */
static const expected_partition_t k_expected[BREATH_PARTITION_EXPECTED_COUNT] = {
    {"nvs", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, 0x9000u, 0x5000u},
    {"otadata", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, 0xE000u, 0x2000u},
    {"app0", ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, 0x10000u, 0x1E0000u},
    {"app1", ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, 0x1F0000u, 0x1E0000u},
    {"spiffs", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, 0x3D0000u, 0x2F000u},
    {"coredump", ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, 0x3FF000u, 0x1000u},
};

_Static_assert(sizeof(esp_ota_select_entry_t) == BREATH_OTADATA_ENTRY_LEN, "otadata entry size");
_Static_assert(sizeof(esp_partition_info_t) == 32, "partition-table entry size");

/** Adds one section error to the inventory error list. */
static void add_error(breath_inventory_t *out, const char *section, const char *code)
{
    if (out->error_count >= BREATH_ERROR_MAX) {
        return;
    }
    snprintf(out->errors[out->error_count].section, sizeof(out->errors[out->error_count].section), "%s", section);
    snprintf(out->errors[out->error_count].code, sizeof(out->errors[out->error_count].code), "%s", code);
    out->error_count++;
}

/** Returns the wire name of the reset reason. */
static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:
        return "power_on";
    case ESP_RST_EXT:
        return "external";
    case ESP_RST_SW:
        return "software";
    case ESP_RST_PANIC:
        return "panic";
    case ESP_RST_INT_WDT:
        return "interrupt_wdt";
    case ESP_RST_TASK_WDT:
        return "task_wdt";
    case ESP_RST_WDT:
        return "wdt";
    case ESP_RST_DEEPSLEEP:
        return "deep_sleep";
    case ESP_RST_BROWNOUT:
        return "brownout";
    case ESP_RST_SDIO:
        return "sdio";
    case ESP_RST_USB:
        return "usb";
    case ESP_RST_JTAG:
        return "jtag";
    case ESP_RST_EFUSE:
        return "efuse";
    case ESP_RST_PWR_GLITCH:
        return "power_glitch";
    case ESP_RST_CPU_LOCKUP:
        return "cpu_lockup";
    case ESP_RST_UNKNOWN:
    default:
        return "unknown";
    }
}

/** Returns the wire name of the running-slot OTA state. */
static const char *ota_state_name(esp_ota_img_states_t state)
{
    switch (state) {
    case ESP_OTA_IMG_NEW:
        return "new";
    case ESP_OTA_IMG_PENDING_VERIFY:
        return "pending_verify";
    case ESP_OTA_IMG_VALID:
        return "valid";
    case ESP_OTA_IMG_INVALID:
        return "invalid";
    case ESP_OTA_IMG_ABORTED:
        return "aborted";
    case ESP_OTA_IMG_UNDEFINED:
    default:
        return "undefined";
    }
}

/** Returns the wire name of an NVS type. */
static const char *nvs_type_name(nvs_type_t type)
{
    switch (type) {
    case NVS_TYPE_U8:
        return "u8";
    case NVS_TYPE_I8:
        return "i8";
    case NVS_TYPE_U16:
        return "u16";
    case NVS_TYPE_I16:
        return "i16";
    case NVS_TYPE_U32:
        return "u32";
    case NVS_TYPE_I32:
        return "i32";
    case NVS_TYPE_U64:
        return "u64";
    case NVS_TYPE_I64:
        return "i64";
    case NVS_TYPE_STR:
        return "str";
    case NVS_TYPE_BLOB:
        return "blob";
    case NVS_TYPE_ANY:
    default:
        return "unknown";
    }
}

/** Returns true for the four 4-byte records whose hex value the report may show. */
static bool nvs_key_allowlisted(const char *key)
{
    return strcmp(key, "sign") == 0 || strcmp(key, "ntc_bit") == 0 || strcmp(key, "ui_info") == 0 ||
           strcmp(key, "hotspot_ip") == 0;
}

/** Reads the bootloader image header at flash offset zero. */
static void read_bootloader(breath_inventory_t *out)
{
    breath_bootloader_t *bl = &out->bootloader; /* Bootloader record. */
    esp_err_t err;                              /* Result of the flash read. */

    bl->magic = -1;
    err = esp_flash_read(NULL, bl->raw, 0u, BREATH_BOOTLOADER_HEADER_LEN);
    if (err != ESP_OK) {
        snprintf(bl->error, sizeof(bl->error), "%s", esp_err_to_name(err));
        add_error(out, "bootloader", bl->error);
        return;
    }
    bl->have_raw = true;
    bl->magic = bl->raw[0];
    bl->plain = bl->raw[0] == (uint8_t)BREATH_IMAGE_MAGIC;
    bl->encrypted = bl->raw[0] == (uint8_t)BREATH_IMAGE_ENCRYPTED_MAGIC;
    if (bl->plain) {
        bl->have_chip_id = true;
        bl->chip_id = (uint16_t)((uint16_t)bl->raw[BOOTLOADER_CHIP_ID_OFFSET] |
                                 ((uint16_t)bl->raw[BOOTLOADER_CHIP_ID_OFFSET + 1u] << 8));
        bl->have_min_revision = true;
        bl->min_revision = (uint16_t)((uint16_t)bl->raw[BOOTLOADER_MIN_REV_FULL_OFFSET] |
                                      ((uint16_t)bl->raw[BOOTLOADER_MIN_REV_FULL_OFFSET + 1u] << 8));
        bl->have_max_revision = true;
        bl->max_revision = (uint16_t)((uint16_t)bl->raw[BOOTLOADER_MAX_REV_FULL_OFFSET] |
                                      ((uint16_t)bl->raw[BOOTLOADER_MAX_REV_FULL_OFFSET + 1u] << 8));
    }
}

/** Reads the security flags. Only flags are read, never key material. */
static void read_security(breath_inventory_t *out)
{
    out->security.secure_boot = esp_secure_boot_enabled();
    out->security.flash_encryption = esp_flash_encryption_enabled();
    out->security.dis_download_mode = esp_efuse_read_field_bit(ESP_EFUSE_DIS_DOWNLOAD_MODE);
    out->security.security_download_enabled = esp_efuse_read_field_bit(ESP_EFUSE_ENABLE_SECURITY_DOWNLOAD);
}

/** Copies a slot label, or leaves the slot absent. */
static void copy_slot(bool *have, char *label, size_t label_len, const esp_partition_t *part)
{
    if (part == NULL) {
        *have = false;
        label[0] = '\0';
        return;
    }
    *have = true;
    /* Partition labels are at most 16 bytes and may lack a NUL; copy with an explicit bound and terminate. */
    size_t n = strnlen(part->label, label_len - 1u); /**< Label length that fits with its NUL. */
    memcpy(label, part->label, n);
    label[n] = '\0';
}

/** Reads the running, boot, and next-update slots and the running OTA state. */
static void read_slots(breath_inventory_t *out)
{
    const esp_partition_t *running = esp_ota_get_running_partition(); /* Running slot. */
    const esp_partition_t *boot = esp_ota_get_boot_partition();       /* Boot slot. */
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL); /* Next update slot. */
    esp_ota_img_states_t state; /* Running-slot OTA state. */

    copy_slot(&out->have_running_slot, out->running_slot, sizeof(out->running_slot), running);
    copy_slot(&out->have_boot_slot, out->boot_slot, sizeof(out->boot_slot), boot);
    copy_slot(&out->have_next_update_slot, out->next_update_slot, sizeof(out->next_update_slot), next);
    out->have_running_ota_state = false;
    out->running_ota_state[0] = '\0';
    if (running != NULL && esp_ota_get_state_partition(running, &state) == ESP_OK) {
        out->have_running_ota_state = true;
        snprintf(out->running_ota_state, sizeof(out->running_ota_state), "%s", ota_state_name(state));
    }
}

/** Reads both otadata entries through the discovered partition. */
static void read_otadata(breath_inventory_t *out)
{
    breath_otadata_t *ota = &out->otadata; /* Otadata record. */
    const esp_partition_t *part;           /* Otadata partition. */
    unsigned i;                            /* Entry index. */

    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    if (part == NULL) {
        snprintf(ota->error, sizeof(ota->error), "otadata partition not found");
        add_error(out, "otadata", ota->error);
        return;
    }
    ota->present = true;
    ota->count = (uint8_t)OTADATA_COUNT; /* Both entries are always reported; a failed read carries its own error. */
    for (i = 0; i < OTADATA_COUNT; i++) {
        esp_ota_select_entry_t entry; /* Entry read from flash. */
        breath_otadata_entry_t *record = &ota->entries[i]; /* Report record. */
        esp_err_t err; /* Result of the read. */

        err = esp_partition_read(part, (size_t)i * OTADATA_SECOND_OFFSET, &entry, sizeof(entry));
        if (err != ESP_OK) {
            snprintf(record->error, sizeof(record->error), "%s", esp_err_to_name(err));
            add_error(out, "otadata", record->error);
            continue;
        }
        record->have_raw = true;
        memcpy(record->raw, &entry, sizeof(entry));
        record->have_sequence = true;
        record->sequence = entry.ota_seq;
        record->have_state = true;
        record->state = entry.ota_state;
        record->have_valid = true;
        record->valid = bootloader_common_ota_select_valid(&entry);
    }
}

/** Compares the parsed rows with the documented candidate table. */
static bool partition_table_matches(const breath_partition_table_t *table)
{
    unsigned i; /* Row index. */

    if (table->count != BREATH_PARTITION_EXPECTED_COUNT) {
        return false;
    }
    for (i = 0; i < BREATH_PARTITION_EXPECTED_COUNT; i++) {
        const breath_partition_entry_t *row = &table->entries[i]; /* Parsed row. */
        const expected_partition_t *want = &k_expected[i];        /* Expected row. */

        if (strcmp(row->label, want->label) != 0 || row->type != want->type || row->subtype != want->subtype ||
            row->offset != want->offset || row->size != want->size) {
            return false;
        }
    }
    return true;
}

/** Reads the partition-table sector and parses its rows. */
static void read_partition_table(breath_inventory_t *out)
{
    breath_partition_table_t *table = &out->partition_table; /* Table record. */
    esp_err_t err;                                           /* Result of the flash read. */
    unsigned i;                                              /* Row index. */

    table->offset = (uint32_t)CONFIG_PARTITION_TABLE_OFFSET;
    table->length = BREATH_PARTITION_TABLE_LEN;
    table->matches_expected = -1;
    err = esp_flash_read(NULL, table->raw, table->offset, table->length);
    if (err != ESP_OK) {
        snprintf(table->error, sizeof(table->error), "%s", esp_err_to_name(err));
        add_error(out, "partition_table", table->error);
        return;
    }
    table->have_raw = true;
    for (i = 0; i < BREATH_PARTITION_MAX; i++) {
        esp_partition_info_t info;                          /* Parsed row. */
        breath_partition_entry_t *row = &table->entries[i]; /* Report row. */

        memcpy(&info, table->raw + i * sizeof(info), sizeof(info));
        if (info.magic != ESP_PARTITION_MAGIC) {
            break;
        }
        /* The table label is a fixed 16-byte field, not a C string. */
        memcpy(row->label, info.label, sizeof(info.label));
        row->label[sizeof(info.label)] = '\0';
        row->type = info.type;
        row->subtype = info.subtype;
        row->offset = info.pos.offset;
        row->size = info.pos.size;
        row->encrypted = (info.flags & PART_FLAG_ENCRYPTED) != 0u;
        table->count++;
    }
    table->matches_expected = partition_table_matches(table) ? 1 : 0;
}

/** Reads one NVS record by type and length, without reading a non-allowlisted blob or string value. */
static void read_nvs_record(nvs_handle_t handle, const nvs_entry_info_t *info, breath_nvs_record_t *record)
{
    bool allow = nvs_key_allowlisted(info->key); /* Key may carry hex. */
    esp_err_t err = ESP_OK;                      /* Result of the typed read. */
    uint8_t value[BREATH_NVS_VALUE_MAX];         /* Allowlisted bytes. */
    size_t length;                               /* Stored length. */

    snprintf(record->key, sizeof(record->key), "%s", info->key);
    snprintf(record->type, sizeof(record->type), "%s", nvs_type_name(info->type));
    memset(value, 0, sizeof(value));
    switch (info->type) {
    case NVS_TYPE_U8: {
        uint8_t v = 0; /* Scalar value. */

        err = nvs_get_u8(handle, info->key, &v);
        if (err == ESP_OK) {
            record->have_size = true;
            record->size_bytes = sizeof(v);
        }
        break;
    }
    case NVS_TYPE_I8: {
        int8_t v = 0; /* Scalar value. */

        err = nvs_get_i8(handle, info->key, &v);
        if (err == ESP_OK) {
            record->have_size = true;
            record->size_bytes = sizeof(v);
        }
        break;
    }
    case NVS_TYPE_U16: {
        uint16_t v = 0; /* Scalar value. */

        err = nvs_get_u16(handle, info->key, &v);
        if (err == ESP_OK) {
            record->have_size = true;
            record->size_bytes = sizeof(v);
        }
        break;
    }
    case NVS_TYPE_I16: {
        int16_t v = 0; /* Scalar value. */

        err = nvs_get_i16(handle, info->key, &v);
        if (err == ESP_OK) {
            record->have_size = true;
            record->size_bytes = sizeof(v);
        }
        break;
    }
    case NVS_TYPE_U32: {
        uint32_t v = 0; /* Scalar value. */

        err = nvs_get_u32(handle, info->key, &v);
        if (err == ESP_OK) {
            record->have_size = true;
            record->size_bytes = sizeof(v);
            if (allow) {
                memcpy(value, &v, sizeof(v));
                record->have_value = true;
                record->value_len = (uint8_t)sizeof(v);
            }
        }
        break;
    }
    case NVS_TYPE_I32: {
        int32_t v = 0; /* Scalar value. */

        err = nvs_get_i32(handle, info->key, &v);
        if (err == ESP_OK) {
            record->have_size = true;
            record->size_bytes = sizeof(v);
            if (allow) {
                memcpy(value, &v, sizeof(v));
                record->have_value = true;
                record->value_len = (uint8_t)sizeof(v);
            }
        }
        break;
    }
    case NVS_TYPE_U64: {
        uint64_t v = 0; /* Scalar value. */

        err = nvs_get_u64(handle, info->key, &v);
        if (err == ESP_OK) {
            record->have_size = true;
            record->size_bytes = sizeof(v);
        }
        break;
    }
    case NVS_TYPE_I64: {
        int64_t v = 0; /* Scalar value. */

        err = nvs_get_i64(handle, info->key, &v);
        if (err == ESP_OK) {
            record->have_size = true;
            record->size_bytes = sizeof(v);
        }
        break;
    }
    case NVS_TYPE_STR:
        length = 0;
        err = nvs_get_str(handle, info->key, NULL, &length);
        if (err == ESP_OK) {
            record->have_size = true;
            record->size_bytes = length;
        }
        break;
    case NVS_TYPE_BLOB:
        length = 0;
        err = nvs_get_blob(handle, info->key, NULL, &length);
        if (err == ESP_OK) {
            record->have_size = true;
            record->size_bytes = length;
            if (allow && length == 4u) {
                size_t read_len = 4u; /* Exact allowlisted length. */

                err = nvs_get_blob(handle, info->key, value, &read_len);
                if (err == ESP_OK && read_len == 4u) {
                    record->have_value = true;
                    record->value_len = 4u;
                }
            }
        }
        break;
    case NVS_TYPE_ANY:
    default:
        break;
    }
    if (err != ESP_OK) {
        snprintf(record->error, sizeof(record->error), "%s", esp_err_to_name(err));
        return;
    }
    if (record->have_value && record->value_len == 4u) {
        memcpy(record->value, value, 4u);
        record->value_policy = BREATH_POLICY_HEX;
    } else {
        record->value_policy = BREATH_POLICY_LENGTH_ONLY;
    }
}

/** Enumerates up to BREATH_NVS_KEYS_MAX keys of app_nvs, read-only. */
static void read_nvs(breath_inventory_t *out)
{
    breath_stock_nvs_t *nvs = &out->stock_nvs; /* NVS report. */
    nvs_iterator_t it = NULL;                  /* Key iterator. */
    nvs_handle_t handle;                       /* Read-only namespace handle. */
    esp_err_t err;                             /* Result of the NVS calls. */

    err = nvs_entry_find("nvs", "app_nvs", NVS_TYPE_ANY, &it);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_handle_t probe; /* Handle used only to tell an empty namespace from a missing one. */

        if (nvs_open("app_nvs", NVS_READONLY, &probe) == ESP_OK) {
            nvs_close(probe); /* The namespace exists and holds no keys. */
            return;
        }
        snprintf(nvs->error, sizeof(nvs->error), "app_nvs is not found");
        add_error(out, "stock_nvs", nvs->error);
        return;
    }
    if (err != ESP_OK) {
        snprintf(nvs->error, sizeof(nvs->error), "%s", esp_err_to_name(err));
        add_error(out, "stock_nvs", nvs->error);
        return;
    }
    err = nvs_open("app_nvs", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        snprintf(nvs->error, sizeof(nvs->error), "%s", esp_err_to_name(err));
        add_error(out, "stock_nvs", nvs->error);
        nvs_release_iterator(it);
        return;
    }
    while (it != NULL) {
        nvs_entry_info_t info; /* One key description. */

        if (nvs_entry_info(it, &info) == ESP_OK) {
            if (nvs->count < BREATH_NVS_KEYS_MAX) {
                read_nvs_record(handle, &info, &nvs->records[nvs->count]);
                nvs->count++;
            } else {
                nvs->truncated = true;
                break;
            }
        }
        if (nvs_entry_next(&it) != ESP_OK) {
            break;
        }
    }
    if (it != NULL) {
        nvs_release_iterator(it);
    }
    nvs_close(handle);
}

esp_err_t breath_inventory_read(breath_inventory_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    snprintf(out->reset_reason, sizeof(out->reset_reason), "%s", reset_reason_name(esp_reset_reason()));
    read_bootloader(out);
    read_security(out);
    read_slots(out);
    read_otadata(out);
    read_partition_table(out);
    read_nvs(out);
    ESP_LOGI(TAG, "inventory: reset=%s nvs_keys=%u truncated=%d", out->reset_reason, out->stock_nvs.count,
             out->stock_nvs.truncated ? 1 : 0);
    return ESP_OK;
}
