// Host tests for pd_settings.c and the name tables and event log of pd_state.c.
// pd_settings.c is included directly so the tests can reset its static state ("reboot").
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pd_settings.c"

// Panda Status V1 descriptor, so the factory defaults can be checked against the stock values.
static const pd_product_t k_test_product = {
    .name = "Panda Status", .model = "Panda Status V1", .stock_project = "panda_status",
    .hostname_default = "pandastatus", .ap_ssid_prefix = "PandaStatus-", .ha_id = "panda_status",
    .ha_origin_name = "Panda Status firmware", .ha_origin_url = "https://github.com/bigtreetech/Panda_Status",
    .led_gpio = 5, .button_gpio = 9, .led_count_default = 25,
};

static int g_checks;
static uint32_t g_cb_mask, g_cb_count;

// Settings change hook normally implemented by pd_app.c.
void pd_settings_changed(uint32_t mask) { g_cb_mask = mask; g_cb_count++; }

#define CHECK(c) do { g_checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static char *json_now(bool cred) { return pd_settings_to_json(cred); }

// Simulates a reboot: forget the in-memory state and load again from the fake flash.
static void reboot(void) { s_lock = NULL; g_cb_count = 0; CHECK(pd_settings_init() == ESP_OK); }

static esp_err_t apply(const char *j, bool persist, uint32_t *mask, char *err, size_t n) {
    return pd_settings_apply_json(j, strlen(j), persist, mask, err, n);
}

// API.md default document, with the fake MAC suffix DAF0.
static const char *API_DEFAULTS =
"{\"version\":1,\"device\":{\"hostname\":\"pandastatus\",\"lang\":\"en\",\"setup_done\":false},"
"\"wifi\":{\"ssid\":\"\",\"password\":\"\",\"ap_mode\":\"auto\",\"ap_ssid\":\"PandaStatus-DAF0\","
"\"ap_password\":\"987654321\",\"ap_ip\":\"192.168.254.1\"},\"source\":\"bambu\","
"\"printer\":{\"name\":\"\",\"serial\":\"\",\"ip\":\"\",\"access_code\":\"\",\"model\":\"\",\"auto_address\":true},"
"\"ha\":{\"enabled\":false,\"host\":\"\",\"port\":1883,\"user\":\"\",\"password\":\"\",\"discovery\":true},"
"\"light\":{\"power\":true,\"mode\":\"printer\",\"brightness\":50,\"reverse\":false,\"standby_min\":120,"
"\"finish_hold_min\":15,\"led_count\":25,\"color_order\":\"GRB\",\"current_ma\":600,"
"\"manual\":{\"effect\":\"static\",\"color\":\"#ffffff\",\"brightness\":100,\"speed\":50,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"music\":{\"effect\":\"pulse\",\"color\":\"#00b0ff\",\"brightness\":100,\"speed\":50,\"sensitivity\":50},"
"\"states\":{"
"\"idle\":{\"effect\":\"breathing\",\"color\":\"#ffffff\",\"brightness\":25,\"speed\":30,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"preparing\":{\"effect\":\"wave\",\"color\":\"#ffb000\",\"brightness\":70,\"speed\":50,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"printing\":{\"effect\":\"static\",\"color\":\"#ffffff\",\"brightness\":80,\"speed\":50,\"fill\":true,\"speed_fan\":false,\"rest\":\"#101010\"},"
"\"paused\":{\"effect\":\"breathing\",\"color\":\"#ffb000\",\"brightness\":70,\"speed\":40,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"finished\":{\"effect\":\"static\",\"color\":\"#00c853\",\"brightness\":80,\"speed\":50,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"error\":{\"effect\":\"breathing\",\"color\":\"#ff1a1a\",\"brightness\":100,\"speed\":35,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"}}}}";

static void test_defaults(void) {
    char *j;
    cJSON *a, *b;
    pd_settings_t s;
    CHECK(pd_settings_init() == ESP_OK);
    pd_settings_get(&s);
    CHECK(!strcmp(s.ap_ssid, "PandaStatus-DAF0"));
    CHECK(s.led_count == 25 && s.brightness == 50 && s.current_ma == 600 && s.ha_port == 1883);
    CHECK(s.music.fx == PD_MFX_PULSE && s.music.color.r == 0x00 && s.music.color.g == 0xb0 &&
          s.music.color.b == 0xff && s.music.brightness == 100 && s.music.speed == 50 &&
          s.music.sensitivity == 50);
    CHECK(fake_nvs_writes == 0);               // first boot writes nothing
    j = json_now(true);
    a = cJSON_Parse(j);
    b = cJSON_Parse(API_DEFAULTS);
    CHECK(a && b && cJSON_Compare(a, b, true));  // defaults equal the API.md document
    cJSON_Delete(a); cJSON_Delete(b);
    // Round trip: applying our own export changes nothing.
    {
        uint32_t mask = 99; char err[96];
        CHECK(apply(j, true, &mask, err, sizeof(err)) == ESP_OK);
        CHECK(mask == 0 && g_cb_count == 0 && fake_nvs_writes == 0);
    }
    free(j);
}

static void test_roundtrip_persist(void) {
    char err[96]; uint32_t mask = 0; char *before, *after;
    const char *patch = "{\"device\":{\"hostname\":\"bar-1\",\"lang\":\"zh\",\"setup_done\":true},"
        "\"wifi\":{\"ssid\":\"Home\",\"password\":\"hunter2hunter2\",\"ap_mode\":\"off\",\"ap_ip\":\"10.1.2.1\"},"
        "\"source\":\"ha\",\"printer\":{\"serial\":\"01P00A\",\"ip\":\"192.168.1.9\",\"access_code\":\"12345678\"},"
        "\"ha\":{\"enabled\":true,\"host\":\"mqtt.lan\",\"port\":8883,\"user\":\"u\",\"password\":\"pw\"},"
        "\"light\":{\"brightness\":77,\"color_order\":\"RGB\",\"standby_min\":0,"
        "\"manual\":{\"effect\":\"rainbow\",\"color\":\"#AABBCC\",\"speed\":99},"
        "\"states\":{\"error\":{\"effect\":\"strobe\",\"fill\":true}}}}";
    g_cb_count = 0;
    CHECK(apply(patch, true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == (PD_CHG_DEVICE | PD_CHG_WIFI | PD_CHG_SOURCE | PD_CHG_PRINTER | PD_CHG_HA | PD_CHG_LIGHT));
    CHECK(g_cb_count == 1 && g_cb_mask == mask);
    CHECK(fake_nvs_writes == 1);
    before = json_now(true);
    reboot();
    after = json_now(true);
    CHECK(!strcmp(before, after));   // survives a reboot
    CHECK(strstr(after, "#aabbcc") != NULL);
    free(before); free(after);
    // Version increments on every applied change.
    {
        uint32_t v = pd_settings_version();
        CHECK(apply("{\"light\":{\"brightness\":10}}", true, &mask, err, sizeof(err)) == ESP_OK);
        CHECK(mask == PD_CHG_LIGHT && pd_settings_version() == v + 1);
        CHECK(apply("{\"light\":{\"brightness\":10}}", true, &mask, err, sizeof(err)) == ESP_OK);
        CHECK(mask == 0 && pd_settings_version() == v + 1);
    }
}

static void test_invalid_rejected(void) {
    static const char *bad[] = {
        "{\"light\":{\"brightness\":101}}", "{\"light\":{\"brightness\":-1}}", "{\"light\":{\"brightness\":50.5}}",
        "{\"light\":{\"brightness\":\"50\"}}", "{\"light\":{\"standby_min\":3}}", "{\"light\":{\"standby_min\":241}}",
        "{\"light\":{\"finish_hold_min\":241}}", "{\"light\":{\"led_count\":0}}", "{\"light\":{\"led_count\":101}}",
        "{\"light\":{\"current_ma\":99}}", "{\"light\":{\"current_ma\":1201}}", "{\"light\":{\"color_order\":\"XYZ\"}}",
        "{\"light\":{\"mode\":\"disco\"}}", "{\"light\":{\"power\":1}}", "{\"light\":\"x\"}",
        "{\"light\":{\"manual\":{\"speed_fan\":1}}}", "{\"light\":{\"manual\":{\"speed_fan\":\"true\"}}}",
        "{\"light\":{\"states\":{\"printing\":{\"speed_fan\":null}}}}", "{\"light\":{\"states\":{\"paused\":{\"speed_fan\":0}}}}",
        "{\"light\":{\"manual\":{\"speed\":0}}}", "{\"light\":{\"manual\":{\"speed\":101}}}",
        "{\"light\":{\"manual\":{\"color\":\"red\"}}}", "{\"light\":{\"manual\":{\"color\":\"#12345\"}}}",
        "{\"light\":{\"manual\":{\"effect\":\"nope\"}}}", "{\"light\":{\"states\":{\"idle\":{\"brightness\":200}}}}",
        "{\"ha\":{\"port\":0}}", "{\"ha\":{\"port\":65536}}", "{\"ha\":{\"enabled\":true,\"host\":\"\"}}",
        "{\"wifi\":{\"ap_ip\":\"300.1.1.1\"}}", "{\"wifi\":{\"ap_ip\":\"1.2.3\"}}", "{\"wifi\":{\"ap_ip\":\"127.0.0.1\"}}",
        "{\"wifi\":{\"ap_mode\":\"sometimes\"}}", "{\"wifi\":{\"password\":\"short\"}}",
        "{\"wifi\":{\"ap_password\":\"abc\"}}", "{\"wifi\":{\"ap_ssid\":\"\"}}",
        "{\"wifi\":{\"ssid\":\"123456789012345678901234567890123\"}}",
        "{\"printer\":{\"ip\":\"nope\"}}", "{\"source\":\"cloud\"}", "{\"device\":{\"lang\":\"fr\"}}",
        "{\"device\":{\"hostname\":\"bad name\"}}", "{\"device\":{\"hostname\":\"\"}}", "{\"version\":2}",
        "[1,2]", "not json", "{\"light\":{\"brightness\":5,\"led_count\":0}}",   // valid part must not apply
        "{\"device\":{\"hostname\":\"ok-name\"},\"light\":{\"current_ma\":5}}",
    };
    char err[96]; uint32_t mask = 7; char *before, *after; size_t i; uint32_t v = pd_settings_version();
    before = json_now(true);
    g_cb_count = 0;
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        esp_err_t r;
        mask = 7; err[0] = 0;
        r = apply(bad[i], true, &mask, err, sizeof(err));
        if (r == ESP_OK) printf("accepted: %s\n", bad[i]);
        CHECK(r != ESP_OK);
        CHECK(mask == 0 && err[0] != 0);
    }
    after = json_now(true);
    CHECK(!strcmp(before, after));
    CHECK(g_cb_count == 0 && pd_settings_version() == v);
    free(before); free(after);
}

static void test_music(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s; char *before, *after;
    // The music mode name is accepted and reports one light change.
    CHECK(apply("{\"light\":{\"mode\":\"music\"}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.mode == PD_MODE_MUSIC);
    // The whole music section applies and reports one light change.
    CHECK(apply("{\"light\":{\"music\":{\"effect\":\"beat\",\"color\":\"#123456\",\"brightness\":70,"
                "\"speed\":90,\"sensitivity\":10}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.music.fx == PD_MFX_BEAT && s.music.color.r == 0x12 && s.music.color.g == 0x34 &&
          s.music.color.b == 0x56 && s.music.brightness == 70 && s.music.speed == 90 &&
          s.music.sensitivity == 10);
    // The export lists the music section after manual and the mode name.
    before = json_now(true);
    CHECK(strstr(before, "\"music\":{\"effect\":\"beat\",\"color\":\"#123456\",\"brightness\":70,"
                         "\"speed\":90,\"sensitivity\":10}") != NULL);
    CHECK(strstr(before, "\"mode\":\"music\"") != NULL);
    {
        const char *manual = strstr(before, "\"manual\":"); /* Manual section. */
        const char *music = strstr(before, "\"music\":");   /* Music section. */
        const char *states = strstr(before, "\"states\":"); /* States section. */
        CHECK(manual != NULL && music != NULL && states != NULL && manual < music && music < states);
    }
    // The record survives a reboot and the export round trip changes nothing.
    reboot();
    after = json_now(true);
    CHECK(!strcmp(before, after));
    CHECK(apply(after, true, &mask, err, sizeof(err)) == ESP_OK && mask == 0);
    // Absent music fields keep their value.
    CHECK(apply("{\"light\":{\"music\":{\"speed\":33}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&s);
    CHECK(s.music.speed == 33 && s.music.fx == PD_MFX_BEAT && s.music.brightness == 70 &&
          s.music.color.r == 0x12);
    free(before); free(after);
}

static void test_music_invalid(void) {
    static const char *bad[] = {
        "{\"light\":{\"music\":{\"brightness\":101}}}", "{\"light\":{\"music\":{\"brightness\":-1}}}",
        "{\"light\":{\"music\":{\"brightness\":50.5}}}", "{\"light\":{\"music\":{\"speed\":0}}}",
        "{\"light\":{\"music\":{\"speed\":101}}}", "{\"light\":{\"music\":{\"sensitivity\":0}}}",
        "{\"light\":{\"music\":{\"sensitivity\":101}}}", "{\"light\":{\"music\":{\"effect\":\"nope\"}}}",
        "{\"light\":{\"music\":{\"color\":\"red\"}}}", "{\"light\":{\"music\":{\"color\":\"#12345\"}}}",
        "{\"light\":{\"music\":\"x\"}}",
    };
    char err[96]; uint32_t mask = 7; char *before, *after; size_t i;
    before = json_now(true);
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        mask = 7;
        err[0] = 0;
        CHECK(apply(bad[i], true, &mask, err, sizeof(err)) != ESP_OK);
        CHECK(mask == 0 && err[0] != 0);
        if (strstr(bad[i], "effect") != NULL) {
            // The unknown effect names the field and the three accepted names.
            CHECK(strstr(err, "light.music.effect") != NULL && strstr(err, "pulse") != NULL &&
                  strstr(err, "level") != NULL && strstr(err, "beat") != NULL);
        } else if (strstr(bad[i], "\"music\":\"x\"") != NULL) {
            CHECK(strstr(err, "music") != NULL);
        } else {
            CHECK(strstr(err, "light.music.") != NULL);
        }
    }
    after = json_now(true);
    CHECK(!strcmp(before, after));
    free(before); free(after);
}

static void test_secrets(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s; char *pub, *full;
    CHECK(apply("{\"wifi\":{\"password\":\"homepass1\",\"ap_password\":\"hotspot99\"},"
                "\"printer\":{\"access_code\":\"abcd1234\"},\"ha\":{\"password\":\"mqttpw\"}}", true, &mask, err, sizeof(err)) == ESP_OK);
    // Empty and absent secrets keep the stored value while the SSID stays the same.
    CHECK(apply("{\"wifi\":{\"password\":\"\",\"ap_password\":\"\"},"
                "\"printer\":{\"access_code\":\"\"},\"ha\":{\"password\":\"\"}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == 0);
    CHECK(apply("{\"printer\":{\"name\":\"X\"}}", true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&s);
    CHECK(!strcmp(s.sta_pass, "homepass1") && !strcmp(s.ap_pass, "hotspot99"));
    // A new SSID with a new password stores that password.
    CHECK(apply("{\"wifi\":{\"ssid\":\"Net\",\"password\":\"netpass12\"}}", true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&s);
    CHECK(!strcmp(s.sta_pass, "netpass12"));
    // A new SSID without a password is an open network, so the old password is cleared.
    CHECK(apply("{\"wifi\":{\"ssid\":\"OpenNet\",\"password\":\"\"}}", true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&s);
    CHECK(s.sta_pass[0] == '\0' && !strcmp(s.ap_pass, "hotspot99"));
    // Restore a station password so the export checks below still see one.
    CHECK(apply("{\"wifi\":{\"password\":\"homepass1\"}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(!strcmp(s.pr_code, "abcd1234") && !strcmp(s.ha_pass, "mqttpw"));
    // Export without credentials omits every secret and writes *_set flags.
    pub = json_now(false);
    CHECK(!strstr(pub, "homepass1") && !strstr(pub, "hotspot99") && !strstr(pub, "abcd1234") && !strstr(pub, "mqttpw"));
    CHECK(!strstr(pub, "\"password\"") && !strstr(pub, "\"ap_password\"") && !strstr(pub, "\"access_code\""));
    CHECK(strstr(pub, "\"password_set\":true") && strstr(pub, "\"ap_password_set\":true"));
    CHECK(strstr(pub, "\"access_code_set\":true"));
    // An export without credentials can be imported again without losing secrets.
    CHECK(apply(pub, true, &mask, err, sizeof(err)) == ESP_OK && mask == 0);
    full = json_now(true);
    CHECK(strstr(full, "\"password\":\"homepass1\"") && strstr(full, "\"access_code\":\"abcd1234\""));
    free(pub); free(full);
}

static void test_persist_flags(void) {
    char err[96]; uint32_t mask = 0; int w; pd_settings_t s;
    // persist=false does not write flash; flush writes once; flush again is a no-op.
    w = fake_nvs_writes;
    CHECK(apply("{\"light\":{\"manual\":{\"speed\":11}}}", false, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(fake_nvs_writes == w && mask == PD_CHG_LIGHT);
    CHECK(pd_settings_flush() == ESP_OK && fake_nvs_writes == w + 1);
    CHECK(pd_settings_flush() == ESP_OK && fake_nvs_writes == w + 1);
    // A write failure returns an error and keeps both memory and flash unchanged.
    fake_nvs_fail_write = 1;
    CHECK(apply("{\"light\":{\"brightness\":33}}", true, &mask, err, sizeof(err)) != ESP_OK);
    CHECK(mask == 0 && strstr(err, "Not saved") != NULL);
    pd_settings_get(&s);
    CHECK(s.brightness != 33);
    fake_nvs_fail_write = 0;
    reboot();
    pd_settings_get(&s);
    CHECK(s.brightness != 33 && s.manual.speed == 11);
}

// Builds a document with every string at its full length. piece is the repeated text,
// either "x" (plain) or "\\\"" (a quote that costs two bytes in the stored record).
static void full_doc(char *doc, size_t cap, const char *piece) {
    static const int lens[12] = {31, 32, 64, 32, 63, 47, 23, 15, 23, 63, 63, 64};
    char f[12][200]; int i, k; const char *t = "";
    for (i = 0; i < 12; i++) {
        f[i][0] = 0;
        for (k = 0; k < lens[i]; k++) strcat(f[i], i == 0 ? "x" : piece);
    }
    (void)t;
    snprintf(doc, cap,
        "{\"device\":{\"hostname\":\"%s\"},\"wifi\":{\"ssid\":\"%s\",\"password\":\"%s\",\"ap_mode\":\"always\","
        "\"ap_ssid\":\"%s\",\"ap_password\":\"%s\",\"ap_ip\":\"223.255.255.254\"},"
        "\"printer\":{\"name\":\"%s\",\"serial\":\"%s\",\"ip\":\"255.255.255.255\",\"access_code\":\"%s\",\"model\":\"%s\"},"
        "\"ha\":{\"enabled\":true,\"host\":\"%s\",\"port\":65535,\"user\":\"%s\",\"password\":\"%s\"},"
        "\"light\":{\"color_order\":\"GRB\",\"manual\":{\"effect\":\"color_cycle\",\"color\":\"#ffffff\",\"rest\":\"#ffffff\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"brightness\":100},"
        "\"states\":{\"idle\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},\"preparing\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},"
        "\"printing\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},\"paused\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},"
        "\"finished\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},\"error\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"}}}}",
        f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11]);
}

static void test_speed_fan(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s; char *before, *after; int i;
    // Factory defaults: every profile has speed_fan off.
    pd_settings_defaults(&s);
    CHECK(!s.manual.speed_fan);
    for (i = 0; i < PD_ST_COUNT; i++) CHECK(!s.state[i].speed_fan);
    // The export lists the field in every profile.
    {
        char *j = json_now(false); const char *p = j; int n = 0;
        while ((p = strstr(p, "\"speed_fan\":false")) != NULL) { n++; p++; }
        CHECK(n == 7);
        free(j);
    }
    // A patch sets one profile only and reports a light change.
    CHECK(apply("{\"light\":{\"states\":{\"printing\":{\"speed_fan\":true}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.state[PD_ST_PRINTING].speed_fan && !s.state[PD_ST_PAUSED].speed_fan && !s.manual.speed_fan);
    CHECK(s.state[PD_ST_PRINTING].speed == 50 && s.state[PD_ST_PRINTING].fill);   // other fields stay
    // The same value again changes nothing.
    CHECK(apply("{\"light\":{\"states\":{\"printing\":{\"speed_fan\":true}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == 0);
    // A patch without the field keeps it.
    CHECK(apply("{\"light\":{\"states\":{\"printing\":{\"speed\":20}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&s);
    CHECK(s.state[PD_ST_PRINTING].speed_fan && s.state[PD_ST_PRINTING].speed == 20);
    // Survives a reboot and a round trip of the export.
    CHECK(apply("{\"light\":{\"manual\":{\"speed_fan\":true},\"states\":{\"preparing\":{\"speed_fan\":true},\"paused\":{\"speed_fan\":true}}}}",
                true, &mask, err, sizeof(err)) == ESP_OK);
    before = json_now(true);
    reboot();
    after = json_now(true);
    CHECK(!strcmp(before, after));
    pd_settings_get(&s);
    CHECK(s.manual.speed_fan && s.state[PD_ST_PREPARING].speed_fan && s.state[PD_ST_PRINTING].speed_fan &&
          s.state[PD_ST_PAUSED].speed_fan && !s.state[PD_ST_IDLE].speed_fan && !s.state[PD_ST_FINISHED].speed_fan &&
          !s.state[PD_ST_ERROR].speed_fan);
    CHECK(apply(after, true, &mask, err, sizeof(err)) == ESP_OK && mask == 0);
    // Turning it off is a change too.
    CHECK(apply("{\"light\":{\"manual\":{\"speed_fan\":false}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(!s.manual.speed_fan);
    free(before); free(after);
}

static void test_size_limit(void) {
    char doc[5000]; char err[96]; uint32_t mask = 0; char *rec, *before;
    // Worst realistic record with every string at full length stays under 2 KiB.
    full_doc(doc, sizeof(doc), "x");
    CHECK(apply(doc, true, &mask, err, sizeof(err)) == ESP_OK);
    rec = json_now(true);
    printf("worst-case record: %zu bytes (limit %d)\n", strlen(rec), PD_RECORD_MAX);
    CHECK(strlen(rec) < PD_RECORD_MAX);
    free(rec);
    // Escaping can blow the record up: it must be rejected with no change.
    before = json_now(true);
    full_doc(doc, sizeof(doc), "\\\"");
    CHECK(apply(doc, true, &mask, err, sizeof(err)) != ESP_OK);
    CHECK(strstr(err, "too large") != NULL);
    rec = json_now(true);
    CHECK(!strcmp(before, rec));
    free(before); free(rec);
}

static void test_resets(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s; int i;
    CHECK(apply("{\"light\":{\"brightness\":12,\"reverse\":true,\"led_count\":40,\"music\":{\"effect\":\"level\","
                "\"color\":\"#ff0000\",\"brightness\":5,\"speed\":5,\"sensitivity\":100}},"
                "\"wifi\":{\"ssid\":\"Keep\"}}", true, &mask, err, sizeof(err)) == ESP_OK);
    g_cb_count = 0;
    CHECK(pd_settings_reset_lighting() == ESP_OK);
    CHECK(g_cb_count == 1 && g_cb_mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.brightness == 50 && !s.reverse && s.led_count == 25 && !strcmp(s.sta_ssid, "Keep"));
    CHECK(s.music.fx == PD_MFX_PULSE && s.music.color.r == 0x00 && s.music.color.g == 0xb0 &&
          s.music.color.b == 0xff && s.music.brightness == 100 && s.music.speed == 50 &&
          s.music.sensitivity == 50);
    // Printer IP: bind a printer first. Invalid input is rejected, and a refused update changes nothing.
    CHECK(apply("{\"source\":\"bambu\",\"printer\":{\"serial\":\"01P00A\",\"ip\":\"192.168.1.9\","
                "\"access_code\":\"12345678\",\"auto_address\":true}}", true, &mask, err, sizeof(err)) == ESP_OK);
    g_cb_count = 0;
    CHECK(pd_settings_set_printer_ip("01P00A", "bad") == ESP_ERR_INVALID_ARG);
    CHECK(pd_settings_set_printer_ip(NULL, "192.168.1.63") == ESP_ERR_INVALID_ARG);
    {
        int w = fake_nvs_writes;
        // A different serial is refused.
        CHECK(pd_settings_set_printer_ip("01P00B", "192.168.1.63") == ESP_ERR_INVALID_STATE);
        // A source other than Bambu is refused.
        CHECK(apply("{\"source\":\"ha\"}", true, &mask, err, sizeof(err)) == ESP_OK);
        w = fake_nvs_writes;
        g_cb_count = 0;
        CHECK(pd_settings_set_printer_ip("01P00A", "192.168.1.63") == ESP_ERR_INVALID_STATE);
        CHECK(fake_nvs_writes == w && g_cb_count == 0);
        CHECK(apply("{\"source\":\"bambu\",\"printer\":{\"auto_address\":false}}", true, &mask, err, sizeof(err)) == ESP_OK);
        // auto_address off is refused.
        w = fake_nvs_writes;
        g_cb_count = 0;
        CHECK(pd_settings_set_printer_ip("01P00A", "192.168.1.63") == ESP_ERR_INVALID_STATE);
        CHECK(fake_nvs_writes == w && g_cb_count == 0);
        CHECK(apply("{\"printer\":{\"auto_address\":true}}", true, &mask, err, sizeof(err)) == ESP_OK);
        // The refusals left the stored IP alone.
        pd_settings_get(&s);
        CHECK(!strcmp(s.pr_ip, "192.168.1.9"));
        // The matching serial is accepted, in any letter case.
        g_cb_count = 0;
        CHECK(pd_settings_set_printer_ip("01P00A", "192.168.1.63") == ESP_OK);
        CHECK(g_cb_count == 1 && g_cb_mask == PD_CHG_PRINTER);
        // The same value writes nothing.
        w = fake_nvs_writes;
        g_cb_count = 0;
        CHECK(pd_settings_set_printer_ip("01p00a", "192.168.1.63") == ESP_OK);
        CHECK(fake_nvs_writes == w && g_cb_count == 0);
    }
    reboot();
    pd_settings_get(&s);
    CHECK(!strcmp(s.pr_ip, "192.168.1.63"));
    // Factory reset erases psfw, restores defaults, and never opens another namespace.
    CHECK(pd_settings_factory_reset() == ESP_OK);
    pd_settings_get(&s);
    CHECK(s.sta_ssid[0] == 0 && s.brightness == 50);
    reboot();
    pd_settings_get(&s);
    CHECK(s.sta_ssid[0] == 0 && s.pr_ip[0] == 0);
    for (i = 0; i < fake_nvs_opened_n; i++) CHECK(!strcmp(fake_nvs_opened[i], "psfw"));
}

static void test_bad_stored_record(void) {
    // A damaged stored record falls back to defaults and does not crash.
    nvs_handle_t h; pd_settings_t s;
    CHECK(nvs_open("psfw", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_str(h, "cfg", "{\"light\":{\"brightness\":999}}") == ESP_OK);
    reboot();
    pd_settings_get(&s);
    CHECK(s.brightness == 50);
    CHECK(nvs_set_str(h, "cfg", "garbage") == ESP_OK);
    reboot();
    pd_settings_get(&s);
    CHECK(s.brightness == 50);
}

static void test_music_missing(void) {
    // A stored record without light.music loads the music defaults.
    pd_settings_t s; nvs_handle_t h; char *full, *text; cJSON *root, *light;
    CHECK(pd_settings_reset_lighting() == ESP_OK);
    full = json_now(true);
    root = cJSON_Parse(full);
    CHECK(root != NULL && cJSON_IsObject(root));
    light = cJSON_GetObjectItemCaseSensitive(root, "light");
    CHECK(light != NULL && cJSON_IsObject(light));
    cJSON_DeleteItemFromObjectCaseSensitive(light, "music");
    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    CHECK(text != NULL && strstr(text, "\"music\"") == NULL);
    CHECK(nvs_open("psfw", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_str(h, "cfg", text) == ESP_OK);
    nvs_close(h);
    cJSON_free(text);
    free(full);
    reboot();
    pd_settings_get(&s);
    CHECK(s.music.fx == PD_MFX_PULSE && s.music.color.r == 0x00 && s.music.color.g == 0xb0 &&
          s.music.color.b == 0xff && s.music.brightness == 100 && s.music.speed == 50 &&
          s.music.sensitivity == 50);
}

static void test_names_and_log(void) {
    char buf[40]; pd_fx_t fx; pd_state_id_t st; pd_phase_t ph; pd_music_fx_t mfx; pd_event_t ev[40];
    int i; size_t n;
    CHECK(!strcmp(pd_fx_name(PD_FX_COLOR_CYCLE), "color_cycle"));
    CHECK(pd_fx_parse("rainbow", &fx) && fx == PD_FX_RAINBOW && !pd_fx_parse("x", &fx) && !pd_fx_parse(NULL, &fx));
    CHECK(!pd_fx_parse("progress", &fx));
    // Every wire name maps back to its own effect. This protects the settings names and the Home
    // Assistant effect list, which both use the pd_fx_t order: a name in the wrong table slot would
    // silently select the wrong effect, and no other test reads the whole table.
    for (i = 0; i < PD_FX_COUNT; i++) {
        CHECK(pd_fx_parse(pd_fx_name((pd_fx_t)i), &fx) && (int)fx == i);
    }
    CHECK(!strcmp(pd_fx_name(PD_FX_TEMPERATURE), "temperature"));
    CHECK(!strcmp(pd_fx_name(PD_FX_THERMOMETER), "thermometer"));
    CHECK(pd_state_parse("finished", &st) && st == PD_ST_FINISHED && !strcmp(pd_state_name(PD_ST_ERROR), "error"));
    CHECK(pd_phase_parse("failed", &ph) && ph == PD_PHASE_FAILED && !pd_phase_parse("error", &ph));
    CHECK(!strcmp(pd_link_name(PD_LINK_AUTH_FAILED), "auth_failed") && !strcmp(pd_source_name(PD_SRC_HA), "ha"));
    CHECK(!strcmp(pd_music_fx_name(PD_MFX_LEVEL), "level") && !strcmp(pd_music_fx_name(PD_MFX_BEAT), "beat"));
    CHECK(pd_music_fx_parse("beat", &mfx) && mfx == PD_MFX_BEAT && !pd_music_fx_parse("x", &mfx) &&
          !pd_music_fx_parse(NULL, &mfx));
    for (i = 0; i < PD_MFX_COUNT; i++) {
        CHECK(pd_music_fx_parse(pd_music_fx_name((pd_music_fx_t)i), &mfx) && (int)mfx == i);
    }
    CHECK(!strcmp(pd_music_fx_name((pd_music_fx_t)PD_MFX_COUNT), "pulse"));
    CHECK(!strcmp(pd_stage_text(0, buf, sizeof(buf)), "") && !strcmp(pd_stage_text(255, buf, sizeof(buf)), ""));
    CHECK(!strcmp(pd_stage_text(1, buf, sizeof(buf)), "Auto bed leveling"));
    CHECK(!strcmp(pd_stage_text(99, buf, sizeof(buf)), "Stage 99"));
    // Event ring: 32 entries, oldest first, sequence numbers keep counting.
    pd_state_init();
    CHECK(pd_log_seq() == 0);
    {
        uint32_t v = pd_state_version();
        for (i = 1; i <= 40; i++) pd_log_event(PD_LOG_INFO, "event %d", i);
        CHECK(pd_state_version() >= v + 40);
    }
    CHECK(pd_log_seq() == 40);
    n = pd_log_get(ev, 40);
    CHECK(n == 32 && !strcmp(ev[0].msg, "event 9") && !strcmp(ev[31].msg, "event 40"));
    n = pd_log_get(ev, 3);
    CHECK(n == 3 && !strcmp(ev[0].msg, "event 38") && !strcmp(ev[2].msg, "event 40"));
    pd_log_clear();
    CHECK(pd_log_seq() == 0 && pd_log_get(ev, 40) == 0);
    pd_log_event(PD_LOG_WARN, "after clear");
    CHECK(pd_log_seq() == 41 && pd_log_get(ev, 40) == 1);
    {
        int64_t t0 = pd_activity_time();
        pd_activity();
        CHECK(pd_activity_time() > t0);
    }
}

int main(void) {
    pd_product_set(&k_test_product);
    test_names_and_log();
    test_defaults();
    test_roundtrip_persist();
    test_invalid_rejected();
    test_music();
    test_music_invalid();
    test_secrets();
    test_persist_flags();
    test_speed_fan();
    test_size_limit();
    test_resets();
    test_bad_stored_record();
    test_music_missing();
    printf("OK: %d checks passed\n", g_checks);
    return 0;
}
