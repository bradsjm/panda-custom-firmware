// Host tests for pd_ota_check_head(): accepts only an app image of the expected project.
#include <stdio.h>
#include <string.h>
#include "pd_ota_check.h"

static int g_checks, g_failed;

#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// Builds a synthetic head: image magic, app description magic, and the given 32-byte project field.
static void make_head(uint8_t *h, const char *project, size_t project_len) {
    memset(h, 0, PD_OTA_HEAD_LEN);
    h[0] = 0xE9;
    h[32] = 0x32; h[33] = 0x54; h[34] = 0xCD; h[35] = 0xAB;  // 0xABCD5432 little-endian.
    memcpy(h + 80, project, project_len);
}

int main(int argc, char **argv) {
    uint8_t h[PD_OTA_HEAD_LEN];
    char err[96];
    char full[33] = "abcdefghijklmnopqrstuvwxyz012345";  // 32 characters, no NUL inside the field.

    make_head(h, "panda_status_open", 17);
    CHECK(pd_ota_check_head(h, sizeof(h), "panda_status_open", err, sizeof(err)));
    CHECK(!pd_ota_check_head(h, sizeof(h), "panda_status", err, sizeof(err)));
    CHECK(strstr(err, "this device needs \"panda_status\"") != NULL);
    CHECK(strstr(err, "image is for \"panda_status_open\"") != NULL);

    make_head(h, "panda_status_open", 17);
    h[0] = 0;
    CHECK(!pd_ota_check_head(h, sizeof(h), "panda_status_open", err, sizeof(err)));
    CHECK(strcmp(err, "not an application image") == 0);

    make_head(h, "panda_status_open", 17);
    h[32] = 0;
    CHECK(!pd_ota_check_head(h, sizeof(h), "panda_status_open", err, sizeof(err)));
    CHECK(strcmp(err, "not an application image") == 0);

    make_head(h, "panda_status_open", 17);
    CHECK(!pd_ota_check_head(h, PD_OTA_HEAD_LEN - 1, "panda_status_open", err, sizeof(err)));

    make_head(h, full, 32);
    CHECK(pd_ota_check_head(h, sizeof(h), full, err, sizeof(err)));

    if (argc > 1) {
        FILE *f = fopen(argv[1], "rb");
        if (f != NULL) {
            size_t n = fread(h, 1, sizeof(h), f);
            fclose(f);
            CHECK(n == sizeof(h));
            CHECK(pd_ota_check_head(h, n, "panda_status_open", err, sizeof(err)));
            CHECK(!pd_ota_check_head(h, n, "panda_status", err, sizeof(err)));
        } else {
            printf("real image not found, skipped\n");
        }
    }
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
