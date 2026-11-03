/**
 * Pure check of the first bytes of an uploaded app image against the project name of this device and the stock project.
 * Owner: web. Contract: pd_ota_check.h. Offsets follow the ESP-IDF app image layout.
 */
#include <stdio.h>
#include <string.h>

#include "pd_ota_check.h"

/** Magic byte at offset 0 of every ESP-IDF image. */
#define IMAGE_MAGIC 0xE9
/** Offset of the app description magic word: 24 byte image header plus 8 byte segment header. */
#define DESC_MAGIC_OFFSET 32
/** App description magic word, ESP_APP_DESC_MAGIC_WORD. */
#define DESC_MAGIC 0xABCD5432u
/** Offset of project_name[32] in the app description. */
#define PROJECT_OFFSET 80
/** Size of project_name in the app description. */
#define PROJECT_LEN 32

bool pd_ota_check_head(const uint8_t *head, size_t len, const char *project, const char *stock_project,
                       char *err, size_t err_len)
{
    /* Little-endian app description magic word read from the image. */
    uint32_t magic;
    /* Project name of the image, NUL-terminated. */
    char name[PROJECT_LEN + 1];

    if (len < PD_OTA_HEAD_LEN || head[0] != IMAGE_MAGIC) {
        snprintf(err, err_len, "not an application image");
        return false;
    }
    magic = (uint32_t)head[DESC_MAGIC_OFFSET] | (uint32_t)head[DESC_MAGIC_OFFSET + 1] << 8 |
            (uint32_t)head[DESC_MAGIC_OFFSET + 2] << 16 | (uint32_t)head[DESC_MAGIC_OFFSET + 3] << 24;
    if (magic != DESC_MAGIC) {
        snprintf(err, err_len, "not an application image");
        return false;
    }
    memcpy(name, head + PROJECT_OFFSET, PROJECT_LEN);
    name[PROJECT_LEN] = '\0';
    if (strncmp(name, project, PROJECT_LEN) != 0 && strncmp(name, stock_project, PROJECT_LEN) != 0) {
        snprintf(err, err_len, "image is for \"%.32s\", this device takes \"%.32s\" or \"%.32s\"", name, project,
                 stock_project);
        return false;
    }
    return true;
}
