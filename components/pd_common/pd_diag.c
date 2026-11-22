/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Read-only device diagnostics: chip, flash, security state, partitions, boot data, and NVS statistics.
 * Owner: core. Contract: pd.h "Read-only device diagnostics". It writes nothing and reads no credential or key data.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bootloader_common.h"
#include "cJSON.h"
#include "esp_chip_info.h"
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_err.h"
#include "esp_flash.h"
#include "esp_flash_encrypt.h"
#include "esp_flash_partitions.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_secure_boot.h"
#include "soc/soc_caps.h"
#include "nvs.h"

#include "pd.h"

/** Size of the partition table region in bytes. */
#define PD_DIAG_TABLE_SIZE 0x1000
/** Offset of the second otadata entry inside the otadata partition, in bytes. */
#define PD_DIAG_OTADATA_SECOND 0x1000
/** Number of otadata entries the bootloader keeps. */
#define PD_DIAG_OTADATA_COUNT 2

/** Adds a string member that names the failed field, for example "flash_size_error". */
static void add_error(cJSON *object, const char *name, esp_err_t err)
{
    /* Member name with the error suffix. */
    char key[40];

    snprintf(key, sizeof(key), "%s_error", name);
    cJSON_AddStringToObject(object, key, esp_err_to_name(err));
}

/** Adds the chip target and revision. */
static void add_chip(cJSON *root)
{
    /* Chip description from the ROM and eFuse values. */
    esp_chip_info_t info;
    /* Chip object. */
    cJSON *node = cJSON_AddObjectToObject(root, "chip");

    if (node == NULL) {
        return;
    }
    esp_chip_info(&info);
    cJSON_AddStringToObject(node, "target", CONFIG_IDF_TARGET);
    cJSON_AddNumberToObject(node, "revision", info.revision);
    cJSON_AddNumberToObject(node, "cores", info.cores);
}

/** Adds the flash size, or null with an error text when it cannot be read. */
static void add_flash_size(cJSON *root)
{
    /* Flash size in bytes. */
    uint32_t size = 0;
    /* Result of the size call. */
    esp_err_t err = esp_flash_get_size(NULL, &size);

    if (err == ESP_OK) {
        cJSON_AddNumberToObject(root, "flash_size", size);
    } else {
        cJSON_AddNullToObject(root, "flash_size");
        add_error(root, "flash_size", err);
    }
}

/** Adds the secure boot, flash encryption, and download mode state. It reads flags only, never key data. */
static void add_security(cJSON *root)
{
    /* Security object. */
    cJSON *node = cJSON_AddObjectToObject(root, "security");

    if (node == NULL) {
        return;
    }
    cJSON_AddBoolToObject(node, "secure_boot", esp_secure_boot_enabled());
    cJSON_AddBoolToObject(node, "flash_encryption", esp_flash_encryption_enabled());
    cJSON_AddBoolToObject(node, "dis_download_mode", esp_efuse_read_field_bit(ESP_EFUSE_DIS_DOWNLOAD_MODE));
    cJSON_AddBoolToObject(node, "enable_security_download", esp_efuse_read_field_bit(ESP_EFUSE_ENABLE_SECURITY_DOWNLOAD));
#if SOC_USB_SERIAL_JTAG_SUPPORTED
    cJSON_AddBoolToObject(node, "dis_usb_serial_jtag", esp_efuse_read_field_bit(ESP_EFUSE_DIS_USB_SERIAL_JTAG));
#else
    /* The chip has no USB Serial/JTAG controller and its eFuse table has no such field. */
    cJSON_AddBoolToObject(node, "dis_usb_serial_jtag", false);
#endif
}

/** Adds every partition of the table the device runs with. */
static void add_partitions(cJSON *root)
{
    /* Array of partition records. */
    cJSON *array = cJSON_AddArrayToObject(root, "partitions");
    /* Iterator over every partition. */
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);

    if (array == NULL) {
        esp_partition_iterator_release(it);
        return;
    }
    if (it == NULL) {
        add_error(root, "partitions", ESP_ERR_NOT_FOUND);
        return;
    }
    for (; it != NULL; it = esp_partition_next(it)) {
        /* Partition under the iterator. */
        const esp_partition_t *part = esp_partition_get(it);
        /* One partition record. */
        cJSON *item = cJSON_CreateObject();

        if (item == NULL) {
            break;
        }
        cJSON_AddStringToObject(item, "label", part->label);
        cJSON_AddNumberToObject(item, "type", part->type);
        cJSON_AddNumberToObject(item, "subtype", part->subtype);
        cJSON_AddNumberToObject(item, "address", part->address);
        cJSON_AddNumberToObject(item, "size", part->size);
        cJSON_AddBoolToObject(item, "encrypted", part->encrypted);
        cJSON_AddItemToArray(array, item);
    }
    esp_partition_iterator_release(it);
}

/** Adds a slot label member, or null when the slot is unknown. */
static void add_slot(cJSON *root, const char *name, const esp_partition_t *part)
{
    if (part != NULL) {
        cJSON_AddStringToObject(root, name, part->label);
    } else {
        cJSON_AddNullToObject(root, name);
    }
}

/** Adds one otadata entry with its sequence, state, and validity, or an error text when the read fails. */
static void add_otadata_entry(cJSON *array, const esp_partition_t *part, int index)
{
    /* Entry read from flash. */
    esp_ota_select_entry_t entry;
    /* Entry record. */
    cJSON *item = cJSON_CreateObject();
    /* Result of the read call. */
    esp_err_t err;

    if (item == NULL) {
        return;
    }
    cJSON_AddNumberToObject(item, "index", index);
    err = esp_partition_read(part, (size_t)index * PD_DIAG_OTADATA_SECOND, &entry, sizeof(entry));
    if (err == ESP_OK) {
        cJSON_AddNumberToObject(item, "seq", entry.ota_seq);
        cJSON_AddNumberToObject(item, "state", entry.ota_state);
        cJSON_AddBoolToObject(item, "valid", bootloader_common_ota_select_valid(&entry));
    } else {
        cJSON_AddNullToObject(item, "seq");
        cJSON_AddNullToObject(item, "state");
        cJSON_AddNullToObject(item, "valid");
        add_error(item, "entry", err);
    }
    cJSON_AddItemToArray(array, item);
}

/** Adds both otadata entries, or null with an error text when the otadata partition is missing. */
static void add_otadata(cJSON *root)
{
    /* Otadata partition of the running table. */
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    /* Array of entry records. */
    cJSON *array;
    /* Loop index over the entries. */
    int i;

    if (part == NULL) {
        cJSON_AddNullToObject(root, "otadata");
        add_error(root, "otadata", ESP_ERR_NOT_FOUND);
        return;
    }
    array = cJSON_AddArrayToObject(root, "otadata");
    if (array == NULL) {
        return;
    }
    for (i = 0; i < PD_DIAG_OTADATA_COUNT; i++) {
        add_otadata_entry(array, part, i);
    }
}

/** Adds the statistics of the default NVS partition, or null with an error text when they cannot be read. */
static void add_nvs(cJSON *root)
{
    /* Entry counts of the default partition. */
    nvs_stats_t stats;
    /* Result of the statistics call. */
    esp_err_t err = nvs_get_stats(NULL, &stats);
    /* NVS object. */
    cJSON *node;

    if (err != ESP_OK) {
        cJSON_AddNullToObject(root, "nvs");
        add_error(root, "nvs", err);
        return;
    }
    node = cJSON_AddObjectToObject(root, "nvs");
    if (node == NULL) {
        return;
    }
    cJSON_AddNumberToObject(node, "used_entries", (double)stats.used_entries);
    cJSON_AddNumberToObject(node, "free_entries", (double)stats.free_entries);
    cJSON_AddNumberToObject(node, "available_entries", (double)stats.available_entries);
    cJSON_AddNumberToObject(node, "total_entries", (double)stats.total_entries);
    cJSON_AddNumberToObject(node, "namespace_count", (double)stats.namespace_count);
}

char *pd_diag_json(void)
{
    /* Root of the diagnostics document. */
    cJSON *root = cJSON_CreateObject();
    /* Serialized document. */
    char *json;

    if (root == NULL) {
        return NULL;
    }
    add_chip(root);
    add_flash_size(root);
    add_security(root);
    add_partitions(root);
    add_slot(root, "running", esp_ota_get_running_partition());
    add_slot(root, "boot", esp_ota_get_boot_partition());
    add_slot(root, "next_update", esp_ota_get_next_update_partition(NULL));
    add_otadata(root);
    add_nvs(root);
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

bool pd_diag_region(const char *name, uint32_t *offset, uint32_t *size)
{
    /* Otadata partition of the running table. */
    const esp_partition_t *part;

    if (name == NULL) {
        return false;
    }
    if (strcmp(name, "bootloader") == 0) {
        *offset = 0;
        *size = CONFIG_PARTITION_TABLE_OFFSET;
        return true;
    }
    if (strcmp(name, "partition_table") == 0) {
        *offset = CONFIG_PARTITION_TABLE_OFFSET;
        *size = PD_DIAG_TABLE_SIZE;
        return true;
    }
    if (strcmp(name, "otadata") == 0) {
        part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
        if (part == NULL) {
            return false;
        }
        *offset = part->address;
        *size = part->size;
        return true;
    }
    return false;
}
