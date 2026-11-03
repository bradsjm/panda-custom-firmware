// Host tests for pd_ota_check_head(): accepts this firmware's project and the stock project, refuses other projects.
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
    char err[160];
    char want[160];
    char full[33] = "abcdefghijklmnopqrstuvwxyz012345";  // 32 characters, no NUL inside the field.
    const char *own = "panda_status_open";
    const char *stock = "panda_status";

    // An image of this firmware's own project is accepted.
    make_head(h, own, strlen(own));
    CHECK(pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));

    // An image of the stock project is accepted, so return to stock over Wi-Fi works.
    make_head(h, stock, strlen(stock));
    CHECK(pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));

    // An image of a third Panda product is refused and named with both accepted projects.
    make_head(h, "panda_breath", 12);
    CHECK(!pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));
    snprintf(want, sizeof(want), "image is for \"panda_breath\", this device takes \"%s\" or \"%s\"", own, stock);
    CHECK(strcmp(err, want) == 0);

    // An image of the stock project is refused when the device takes another stock project.
    make_head(h, stock, strlen(stock));
    CHECK(!pd_ota_check_head(h, sizeof(h), own, "panda_breath", err, sizeof(err)));

    make_head(h, own, strlen(own));
    h[0] = 0;
    CHECK(!pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));
    CHECK(strcmp(err, "not an application image") == 0);

    make_head(h, own, strlen(own));
    h[32] = 0;
    CHECK(!pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));
    CHECK(strcmp(err, "not an application image") == 0);

    make_head(h, own, strlen(own));
    CHECK(!pd_ota_check_head(h, PD_OTA_HEAD_LEN - 1, own, stock, err, sizeof(err)));

    // A full 32-byte project field with no NUL is compared as a fixed-length name.
    make_head(h, full, 32);
    CHECK(pd_ota_check_head(h, sizeof(h), full, stock, err, sizeof(err)));
    CHECK(!pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));

    if (argc > 1) {
        FILE *f = fopen(argv[1], "rb");
        if (f != NULL) {
            size_t n = fread(h, 1, sizeof(h), f);
            fclose(f);
            CHECK(n == sizeof(h));
            CHECK(pd_ota_check_head(h, n, own, stock, err, sizeof(err)));
            // The same bytes are refused when the device takes other projects.
            CHECK(!pd_ota_check_head(h, n, stock, "panda_breath", err, sizeof(err)));
        } else {
            printf("real image not found, skipped\n");
        }
    }
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
