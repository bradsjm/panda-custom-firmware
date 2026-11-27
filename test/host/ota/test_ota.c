/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests of pd_ota_check_head() and pd_ota_check_head_ex(): accept this firmware's project and the stock
 * projects, refuse other projects, and check the chip id and revision range of the image header when a chip is
 * required. Owner: core. Contract: pd_ota_check.h.
 *
 * Contract: the image magic and the project field are checked before the chip fields; a project must equal the own
 * name or a stock name exactly, so a longer name with a stock prefix is refused; a C2 device accepts a chip id 0x000c
 * only, and the device revision must lie between the image minimum and maximum, where 0 and 0xffff mean no bound; a
 * call with no chip, or with PD_OTA_CHIP_ANY, keeps the old acceptance and accepts any chip id. No product passes
 * PD_OTA_CHIP_ANY now: every family checks the chip id of its build target.
 * Defect that makes the tests fail: a prefix match, an ignored chip id, or an ignored revision range lets a foreign or
 * incompatible image overwrite the running firmware, and a device whose other slot holds another product can no
 * longer return to stock over Wi-Fi.
 * Why no stronger test exists: the check is a pure function of the image bytes and the accepted project names. No
 * device OTA or partition table is available here, and the optional real-image argument only repeats these cases on a
 * local file, so the literal synthetic heads are the strongest check.
 */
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

// Sets the chip id (offset 12), min_chip_rev_full (offset 15), and max_chip_rev_full (offset 17) of the image header.
static void set_chip(uint8_t *h, unsigned chip, unsigned min_rev, unsigned max_rev) {
    h[12] = (uint8_t)chip; h[13] = (uint8_t)(chip >> 8);
    h[15] = (uint8_t)min_rev; h[16] = (uint8_t)(min_rev >> 8);
    h[17] = (uint8_t)max_rev; h[18] = (uint8_t)(max_rev >> 8);
}

// Checks the second stock alias and the chip checks of the power family.
// Test justification. Contract: pd_ota_check.h chip and revision rules. Defect that fails the test: a wrong chip id,
// a revision below the image minimum or above the maximum, or a project outside the accepted names is accepted, or a
// valid one is refused. No stronger test: the real-image argument is optional, so this synthetic C2 head is the only
// coverage of the chip rule. The assertions are accept and refuse results. The bad-magic refusal is checked once in
// main, through the plain wrapper that adds no chip rule, so it is not repeated here.
static void test_power(void) {
    uint8_t h[PD_OTA_HEAD_LEN];
    char err[160];
    const char *own = "panda_pwr_open";
    const char *stock = "panda_pwr";
    const char *alt = "espnow_example";
    const pd_ota_chip_t c2 = {0x000C, 102};  // ESP32-C2 at revision v1.2.
    const char *names[] = {own, stock, alt};
    size_t i;

    // The own project and both stock names are accepted for a C2 image of revisions v1.0 to v2.99.
    for (i = 0; i < 3; i++) {
        make_head(h, names[i], strlen(names[i]));
        set_chip(h, 0x000C, 100, 299);
        CHECK(pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    }
    // The same names are refused on a wrong chip: ESP32-C3, ESP32, and an image with chip id 0.
    for (i = 0; i < 3; i++) {
        make_head(h, names[i], strlen(names[i]));
        set_chip(h, 0x0005, 100, 299);
        CHECK(!pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
        set_chip(h, 0x0000, 100, 299);
        CHECK(!pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    }
    // A project outside the three names is refused on the right chip.
    make_head(h, "panda_status", 12);
    set_chip(h, 0x000C, 100, 299);
    CHECK(!pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    // A name that only starts like a stock name is refused.
    make_head(h, "espnow_example2", 15);
    set_chip(h, 0x000C, 100, 299);
    CHECK(!pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    make_head(h, "panda_pw", 8);
    set_chip(h, 0x000C, 100, 299);
    CHECK(!pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    // A wrong chip with a wrong project reports the chip.
    make_head(h, "panda_status", 12);
    set_chip(h, 0x0005, 100, 299);
    CHECK(!pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));

    // Revision range: the minimum may equal the chip, one above is refused.
    make_head(h, own, strlen(own));
    set_chip(h, 0x000C, 102, 299);
    CHECK(pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    set_chip(h, 0x000C, 103, 299);
    CHECK(!pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    // The maximum may equal the chip, one below is refused. 0 and 0xFFFF mean no maximum.
    set_chip(h, 0x000C, 100, 102);
    CHECK(pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    set_chip(h, 0x000C, 100, 101);
    CHECK(!pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    set_chip(h, 0x000C, 100, 0);
    CHECK(pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    set_chip(h, 0x000C, 100, 0xFFFF);
    CHECK(pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
    set_chip(h, 0x000C, 0, 0);
    CHECK(pd_ota_check_head_ex(h, sizeof(h), own, stock, alt, &c2, err, sizeof(err)));
}

// Checks the stock name matcher and that a call with no chip keeps its old acceptance.
// Test justification. Contract: pd_ota_check.h pd_ota_is_stock() and the plain wrapper. Defect that fails the
// test: the matcher accepts a prefix or an empty name, or the wrapper applies a chip rule it never had. No stronger
// test: the power case uses the extended call. The assertions are match and accept or refuse results.
static void test_light_and_matcher(void) {
    uint8_t h[PD_OTA_HEAD_LEN];
    char err[160];
    char old_err[160];
    const pd_ota_chip_t any = {PD_OTA_CHIP_ANY, 0};

    CHECK(pd_ota_is_stock("panda_pwr", "panda_pwr", "espnow_example"));
    CHECK(pd_ota_is_stock("espnow_example", "panda_pwr", "espnow_example"));
    CHECK(!pd_ota_is_stock("panda_pwr_open", "panda_pwr", "espnow_example"));
    CHECK(!pd_ota_is_stock("espnow", "panda_pwr", "espnow_example"));
    CHECK(pd_ota_is_stock("panda_status", "panda_status", NULL));
    CHECK(!pd_ota_is_stock("espnow_example", "panda_status", NULL));
    CHECK(!pd_ota_is_stock(NULL, "panda_status", NULL));
    CHECK(!pd_ota_is_stock("", "panda_status", NULL));

    // Plain call without alias and chip: the old function keeps its acceptance and any chip id is accepted.
    make_head(h, "panda_breath", 12);
    set_chip(h, 0x0001, 0, 0);
    CHECK(!pd_ota_check_head(h, sizeof(h), "panda_status_open", "panda_status", old_err, sizeof(old_err)));
    CHECK(!pd_ota_check_head_ex(h, sizeof(h), "panda_status_open", "panda_status", NULL, NULL, err, sizeof(err)));
    CHECK(!pd_ota_check_head_ex(h, sizeof(h), "panda_status_open", "panda_status", NULL, &any, err, sizeof(err)));
    // An accepted project with an incompatible chip id and revision range is accepted by the plain wrapper and by
    // the extended call without a chip, so a chip rule that the wrapper never had fails here.
    make_head(h, "panda_status", 12);
    set_chip(h, 0x0001, 300, 1);
    CHECK(pd_ota_check_head(h, sizeof(h), "panda_status_open", "panda_status", old_err, sizeof(old_err)));
    CHECK(pd_ota_check_head_ex(h, sizeof(h), "panda_status_open", "panda_status", NULL, NULL, err, sizeof(err)));
    CHECK(pd_ota_check_head_ex(h, sizeof(h), "panda_status_open", "panda_status", NULL, &any, err, sizeof(err)));
    // Without an alias a second stock name is not taken.
    make_head(h, "espnow_example", 14);
    CHECK(!pd_ota_check_head_ex(h, sizeof(h), "panda_status_open", "panda_status", NULL, NULL, err, sizeof(err)));
}

int main(int argc, char **argv) {
    uint8_t h[PD_OTA_HEAD_LEN];
    char err[160];
    char full[33] = "abcdefghijklmnopqrstuvwxyz012345";  // 32 characters, no NUL inside the field.
    const char *own = "panda_status_open";
    const char *stock = "panda_status";

    // Test justification. Contract: pd_ota_check.h project acceptance. Defect that fails the test: a foreign project
    // is accepted, the stock name is refused, a short head is read, or a full 32-byte project field is compared as a C
    // string. No stronger test: test_power covers the chip rules. The assertions are accept and refuse results.

    // An image of this firmware's own project is accepted.
    make_head(h, own, strlen(own));
    CHECK(pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));

    // An image of the stock project is accepted, so return to stock over Wi-Fi works.
    make_head(h, stock, strlen(stock));
    CHECK(pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));

    // An image of a third Panda product is refused and named with both accepted projects.
    make_head(h, "panda_breath", 12);
    CHECK(!pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));

    // An image of the stock project is refused when the device takes another stock project.
    make_head(h, stock, strlen(stock));
    CHECK(!pd_ota_check_head(h, sizeof(h), own, "panda_breath", err, sizeof(err)));

    make_head(h, own, strlen(own));
    h[0] = 0;
    CHECK(!pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));

    make_head(h, own, strlen(own));
    h[32] = 0;
    CHECK(!pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));

    make_head(h, own, strlen(own));
    CHECK(!pd_ota_check_head(h, PD_OTA_HEAD_LEN - 1, own, stock, err, sizeof(err)));

    // A full 32-byte project field with no NUL is compared as a fixed-length name.
    make_head(h, full, 32);
    CHECK(pd_ota_check_head(h, sizeof(h), full, stock, err, sizeof(err)));
    CHECK(!pd_ota_check_head(h, sizeof(h), own, stock, err, sizeof(err)));

    test_power();
    test_light_and_matcher();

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
