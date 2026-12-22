/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests of pd_settings.c and of the name tables and event log that pd_state.c and the light and printer name
 * units provide. Owner: core settings.
 * Contract: pd.h "Settings" and docs/API.md "Settings document". A restart must not lose a pending HA change.
 * An OTA reservation must block a restart and vice versa. Checking only before the save races admission;
 * scheduling a timer after a failed save loses the retry. Only this suite drives the real HA
 * restart handler with the real store and reloads its record from the fake flash.
 *
 * Contract: one settings store for every family. A patch is validated as a whole before any change, so a refused patch
 * leaves the record, the version counter, the flash, and the change callbacks untouched. The stored record is sparse and
 * holds every changed field. The export without credentials omits every secret, and that export imports again without
 * losing one. The source and mode rules hold, including the ddp pair, the load migration that runs once, and the
 * lighting reset. An old or partial stored record loads with the defaults for its missing members, while a damaged or
 * foreign record falls back to the whole defaults. A factory reset deletes only the settings key of its own namespace
 * and keeps the boot history. A typed mutator that refuses commits nothing. A product descriptor gates the effect mask,
 * the logo fields, and the audio members. The name tables map each wire name to its own value, the event log keeps the
 * newest events, and the record limit and the cJSON nesting limit of the product build are enforced.
 * Defect that makes the tests fail: a patch that applies its valid members before the invalid one; a sparse record that
 * drops a changed field or stores a default; an export that leaks a secret or loses one on reimport; a wrong mode for a
 * source; a migration that reruns at every boot or is lost after a failed save; a lighting reset that keeps a stale
 * profile; a load that refuses a valid old record or keeps a damaged one; a factory reset that erases the boot history
 * or opens another namespace; a mutator refusal that commits the candidate; a descriptor gate that exposes an
 * unsupported field; a name table whose parser and printer disagree; an oversized record or a too-deep body that is
 * accepted.
 * Why no stronger test exists: pd_settings.c is included directly so its static state can be reset ("reboot") and the
 * sparse record can be read before and after the fake NVS. The HTTP and HA layers only call this code, and no device
 * flash is available here, so the fake NVS with its write counter is the strongest check of the store.
 * test/host/light_docs compares complete light extension documents but cannot reset this store or read its raw record,
 * and test/host/heater_settings links the heater family and cannot reach the light product gates. The parser
 * configuration comes from the product build: run.sh reads the cJSON nesting limit from every product CMakeLists.txt
 * and fails when one omits it or the products disagree, so a firmware that loses the limit fails here.
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "pd_settings.c"

// Panda Status V1 descriptor, so the factory defaults can be checked against the stock values.
static const pd_audio_hw_t k_test_audio = {.i2c_sda = 2, .i2c_scl = 3, .i2s_mclk = 0, .i2s_bclk = 1, .i2s_ws = 4, .i2s_din = 10};
/** Effects of the Panda Status V1 bar: static through cylon plus the four themes and dual heat. Test-local copy
 * of the product mask. */
#define PD_FX_MASK_STATUS (((PD_FX_BIT(PD_FX_CYLON) << 1) - 1u) | PD_FX_BIT(PD_FX_LAGOON) | PD_FX_BIT(PD_FX_SUNSET) | \
                               PD_FX_BIT(PD_FX_ARCADE) | PD_FX_BIT(PD_FX_PRISM) | PD_FX_BIT(PD_FX_DUAL_HEAT))
static const pd_product_t k_test_product = {
    .name = "Panda Status", .model = "Panda Status V1", .stock_project = "panda_status",
    .hostname_default = "pandastatus", .ap_ssid_prefix = "PandaStatus-", .ha_id = "panda_status",
    .ha_origin_name = "Panda Status firmware", .ha_origin_url = "https://github.com/bigtreetech/Panda_Status",
    .led_gpio = 5, .button_gpio = 9, .led_count_default = 25,
    .fx_mask = PD_FX_MASK_STATUS, .ring = false, .audio = &k_test_audio, .logo = NULL, .fan_gpio = -1,
};

// Logo string of the Jetpack-like descriptor: static, breathing, strobe, color_cycle, rainbow, and the logo effects.
static const pd_logo_hw_t k_test_logo = {
    .gpio = 5, .count = 4,
    .fx_mask = PD_FX_BIT(PD_FX_STATIC) | PD_FX_BIT(PD_FX_BREATHING) | PD_FX_BIT(PD_FX_STROBE) |
               PD_FX_BIT(PD_FX_COLOR_CYCLE) | PD_FX_BIT(PD_FX_RAINBOW) | PD_FX_BIT(PD_FX_MATCH_THEME) |
               PD_FX_BIT(PD_FX_SWEEP) | PD_FX_BIT(PD_FX_REVEAL),
};

// Panda Jetpack v2 descriptor: chase effects but no cylon, a logo, and no audio.
static const pd_product_t k_jet_product = {
    .name = "Panda Jetpack", .model = "Panda Jetpack v2", .stock_project = "panda_jetpack",
    .hostname_default = "pandajetpack", .ap_ssid_prefix = "PandaJetpack-", .ha_id = "panda_jetpack",
    .ha_origin_name = "Panda Jetpack firmware", .ha_origin_url = "https://github.com/bigtreetech/Panda_Status",
    .led_gpio = 4, .button_gpio = 9, .led_count_default = 12,
    .fx_mask = PD_FX_BIT(PD_FX_STATIC) | PD_FX_BIT(PD_FX_BREATHING) | PD_FX_BIT(PD_FX_STROBE) |
               PD_FX_BIT(PD_FX_WAVE) | PD_FX_BIT(PD_FX_MARQUEE) | PD_FX_BIT(PD_FX_COLOR_CYCLE) |
               PD_FX_BIT(PD_FX_RAINBOW) | PD_FX_BIT(PD_FX_TEMPERATURE) | PD_FX_BIT(PD_FX_THERMOMETER) |
               PD_FX_BIT(PD_FX_CHASE) | PD_FX_BIT(PD_FX_TWIN_CHASE) | PD_FX_BIT(PD_FX_RAINBOW_CHASE) |
               PD_FX_BIT(PD_FX_LAGOON) | PD_FX_BIT(PD_FX_SUNSET) | PD_FX_BIT(PD_FX_ARCADE) |
               PD_FX_BIT(PD_FX_PRISM) | PD_FX_BIT(PD_FX_DUAL_HEAT),
    .ring = true, .audio = NULL, .logo = &k_test_logo, .fan_gpio = 0,
};

static int g_checks;
static uint32_t g_cb_mask, g_cb_count;

// Settings change hook normally implemented by pd_app.c.
void pd_settings_changed(uint32_t mask) { g_cb_mask = mask; g_cb_count++; }

#define CHECK(c) do { g_checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static char *json_now(bool cred) { return pd_settings_to_json(cred); }

// Simulates a reboot: forget the in-memory state and load again from the fake flash.
static void reboot(void) { s_lock = NULL; s_dirty = false; g_cb_count = 0; CHECK(pd_settings_init() == ESP_OK); }

// Starts a case from an empty flash and the factory defaults, whatever the previous case left. Every case that
// checks defaults, absolute change masks, or the first flash write calls this first.
static void fresh_settings(void) {
    if (s_lock == NULL) CHECK(pd_settings_init() == ESP_OK);
    CHECK(pd_settings_factory_reset() == ESP_OK);
    reboot();
}

static esp_err_t apply(const char *j, bool persist, uint32_t *mask, char *err, size_t n) {
    return pd_settings_apply_json(j, strlen(j), persist, mask, err, n);
}

// Returns true when two profiles hold every field with the same value.
static bool same_profile(const pd_profile_t *a, const pd_profile_t *b) {
    return a->fx == b->fx && a->color.r == b->color.r && a->color.g == b->color.g &&
           a->color.b == b->color.b && a->brightness == b->brightness && a->speed == b->speed &&
           a->fill == b->fill && a->speed_fan == b->speed_fan && a->rest.r == b->rest.r &&
           a->rest.g == b->rest.g && a->rest.b == b->rest.b;
}

// Returns true when two music profiles hold every field with the same value.
static bool same_music(const pd_music_t *a, const pd_music_t *b) {
    return a->fx == b->fx && a->color.r == b->color.r && a->color.g == b->color.g &&
           a->color.b == b->color.b && a->palette == b->palette && a->brightness == b->brightness &&
           a->speed == b->speed && a->sensitivity == b->sensitivity;
}

// Returns true when two settings records hold every field with the same value. Written field by
// field, independently of the module's own comparison helpers, so a missed field shows up here.
static bool same_settings(const pd_settings_t *a, const pd_settings_t *b) {
    int st;
#define SAME_TEXT(f) (strcmp(a->f, b->f) == 0)
    if (a->version != b->version || a->setup_done != b->setup_done || a->ap_mode != b->ap_mode ||
        a->printer.source != b->printer.source || a->printer.auto_address != b->printer.auto_address ||
        a->ha_enabled != b->ha_enabled || a->ha_port != b->ha_port ||
        a->ha_discovery != b->ha_discovery || a->light.power != b->light.power || a->light.mode != b->light.mode ||
        a->light.brightness != b->light.brightness || a->light.idle_music != b->light.idle_music ||
        a->light.reverse != b->light.reverse || a->light.standby_min != b->light.standby_min ||
        a->light.finish_hold_min != b->light.finish_hold_min ||
        a->light.finish_until_next != b->light.finish_until_next || a->light.led_count != b->light.led_count ||
        a->light.color_order != b->light.color_order || a->light.current_ma != b->light.current_ma) {
        return false;
    }
    if (!SAME_TEXT(hostname) || !SAME_TEXT(lang) || !SAME_TEXT(sta_ssid) || !SAME_TEXT(sta_pass) ||
        !SAME_TEXT(ap_ssid) || !SAME_TEXT(ap_pass) || !SAME_TEXT(ap_ip) || !SAME_TEXT(printer.pr_name) ||
        !SAME_TEXT(printer.pr_serial) || !SAME_TEXT(printer.pr_ip) || !SAME_TEXT(printer.pr_code) || !SAME_TEXT(printer.pr_model) ||
        !SAME_TEXT(ha_host) || !SAME_TEXT(ha_user) || !SAME_TEXT(ha_pass)) {
        return false;
    }
#undef SAME_TEXT
    if (!same_profile(&a->light.manual, &b->light.manual) || !same_music(&a->light.music, &b->light.music)) {
        return false;
    }
    for (st = 0; st < PD_ST_COUNT; st++) {
        if (!same_profile(&a->light.state[st], &b->light.state[st])) {
            return false;
        }
    }
    return true;
}

// Builds the full settings document of s, the shape that GET /api/settings returns.
static char *full_document(const pd_settings_t *s) {
    cJSON *tree = settings_tree(s, true);
    char *text;
    CHECK(tree != NULL);
    text = cJSON_PrintUnformatted(tree);
    cJSON_Delete(tree);
    CHECK(text != NULL);
    return text;
}

// Deterministic state of the property-test generator, so a failing case repeats.
static uint32_t g_rng;

// Returns the next pseudo-random 32-bit value (xorshift32).
static uint32_t rnd32(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

// Returns a pseudo-random value from 0 to n-1.
static uint32_t rnd_below(uint32_t n) { return n == 0 ? 0 : rnd32() % n; }

// Returns true or false with equal chance.
static bool rnd_bool(void) { return (rnd32() & 1u) != 0; }

// Printable characters of the generated texts. Quote and backslash stay out, so a generated
// record keeps a predictable size; escaping is covered by the fixed documents below.
static const char k_alpha[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_.:/#+@()[]{}";

// Fills buf with n random alphabet characters and terminates it.
static void rnd_text(char *buf, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        buf[i] = k_alpha[rnd_below(sizeof(k_alpha) - 1)];
    }
    buf[n] = '\0';
}

// Returns a random text length from minlen to cap-1. The scale 1..4 spreads the draws over the
// whole field and reaches cap-1 at 4.
static size_t rnd_len(size_t cap, size_t minlen, int scale) {
    size_t extra = cap - 1 - minlen;   // Characters above the minimum.
    size_t draw = extra == 0 ? 0 : rnd_below((uint32_t)extra + 1);
    return minlen + draw * (size_t)scale / 4;
}

// Writes a valid host name of 1 to PD_LEN_HOST-1 characters.
static void rnd_hostname(char *out) {
    static const char alnum[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    size_t n = 1 + rnd_below(PD_LEN_HOST - 1);
    size_t i;
    for (i = 0; i < n; i++) {
        out[i] = alnum[rnd_below(sizeof(alnum) - 1)];
    }
    out[n] = '\0';
}

// Writes a valid IPv4 address in dotted decimal form.
static void rnd_ip(char *out, size_t cap) {
    unsigned a = 1 + rnd_below(223);
    if (a == 127) {
        a = 128;
    }
    snprintf(out, cap, "%u.%u.%u.%u", a, rnd_below(256), rnd_below(256), 1 + rnd_below(254));
}

// Fills one light profile with random values inside the accepted ranges.
static void rnd_profile(pd_profile_t *p) {
    memset(p, 0, sizeof(*p));
    p->fx = (pd_fx_t)rnd_below(PD_FX_CYLON + 1); // Stays inside the status mask of the test product.
    p->color.r = (uint8_t)rnd_below(256);
    p->color.g = (uint8_t)rnd_below(256);
    p->color.b = (uint8_t)rnd_below(256);
    p->brightness = (uint8_t)rnd_below(101);
    p->speed = (uint8_t)(1 + rnd_below(100));
    p->fill = rnd_bool();
    p->speed_fan = rnd_bool();
    p->rest.r = (uint8_t)rnd_below(256);
    p->rest.g = (uint8_t)rnd_below(256);
    p->rest.b = (uint8_t)rnd_below(256);
}

// Fills s with random valid settings. scale 1..4 limits every string to 1/4..4/4 of its length.
// Secret fields stay non-empty: an empty secret keeps the stored text by design, so it cannot
// prove a round trip.
static void rnd_settings(pd_settings_t *s, int scale) {
    int st;
    memset(s, 0, sizeof(*s));
    s->version = 1;
    rnd_hostname(s->hostname);
    snprintf(s->lang, sizeof(s->lang), "%s", rnd_bool() ? "en" : "zh");
    s->setup_done = rnd_bool();

    rnd_text(s->sta_ssid, rnd_len(PD_LEN_SSID, 0, scale));
    rnd_text(s->sta_pass, rnd_len(PD_LEN_PASS, 8, scale));
    s->ap_mode = (pd_ap_mode_t)rnd_below(3);
    rnd_text(s->ap_ssid, rnd_len(PD_LEN_SSID, 1, scale));
    rnd_text(s->ap_pass, rnd_len(PD_LEN_PASS - 1, 8, scale));
    rnd_ip(s->ap_ip, sizeof(s->ap_ip));

    s->printer.source = (pd_source_t)rnd_below(4);
    rnd_text(s->printer.pr_name, rnd_len(PD_LEN_NAME, 0, scale));
    rnd_text(s->printer.pr_serial, rnd_len(PD_LEN_SERIAL, 0, scale));
    /* The store keeps the serial in upper case, so the round-trip candidate uses the stored form. */
    for (char *c = s->printer.pr_serial; *c != '\0'; c++) {
        if (*c >= 'a' && *c <= 'z') {
            *c = (char)(*c - 'a' + 'A');
        }
    }
    if (rnd_bool()) {
        rnd_ip(s->printer.pr_ip, sizeof(s->printer.pr_ip));
    }
    rnd_text(s->printer.pr_code, rnd_len(PD_LEN_CODE, 1, scale));
    rnd_text(s->printer.pr_model, rnd_len(PD_LEN_MODEL, 0, scale));
    s->printer.auto_address = rnd_bool();

    s->ha_enabled = rnd_bool();
    // A document that enables Home Assistant needs a host, else validation refuses it.
    rnd_text(s->ha_host, rnd_len(PD_LEN_BROKER, s->ha_enabled ? 1 : 0, scale));
    s->ha_port = (uint16_t)(1 + rnd_below(65535));
    rnd_text(s->ha_user, rnd_len(PD_LEN_USER, 0, scale));
    rnd_text(s->ha_pass, rnd_len(PD_LEN_PASS, 1, scale));
    s->ha_discovery = rnd_bool();

    s->light.power = rnd_bool();
    // Only a valid source and mode pair: printer with a printer source, manual with ddp, manual or music with none.
    if (s->printer.source == PD_SRC_NONE) s->light.mode = (pd_mode_t)(PD_MODE_MANUAL + rnd_below(2));
    else if (s->printer.source == PD_SRC_DDP) s->light.mode = PD_MODE_MANUAL;
    else s->light.mode = PD_MODE_PRINTER;
    s->light.brightness = (uint8_t)rnd_below(101);
    rnd_profile(&s->light.manual);
    for (st = 0; st < PD_ST_COUNT; st++) {
        rnd_profile(&s->light.state[st]);
    }
    s->light.music.fx = (pd_music_fx_t)rnd_below(PD_MFX_COUNT);
    s->light.music.color.r = (uint8_t)rnd_below(256);
    s->light.music.color.g = (uint8_t)rnd_below(256);
    s->light.music.color.b = (uint8_t)rnd_below(256);
    s->light.music.palette = (pd_music_palette_t)rnd_below(PD_MPAL_COUNT);
    s->light.music.brightness = (uint8_t)rnd_below(101);
    s->light.music.speed = (uint8_t)(1 + rnd_below(100));
    s->light.music.sensitivity = (uint8_t)(1 + rnd_below(100));
    s->light.idle_music = rnd_bool();
    s->light.reverse = rnd_bool();
    s->light.standby_min = rnd_bool() ? 0 : (uint16_t)(5 + rnd_below(236));
    s->light.finish_hold_min = (uint16_t)rnd_below(241);
    s->light.finish_until_next = rnd_bool();
    s->light.led_count = (uint8_t)(1 + rnd_below(PD_LED_MAX));
    s->light.color_order = (pd_color_order_t)rnd_below(6);
    s->light.current_ma = (uint16_t)(100 + rnd_below(1101));
}

// Returns the stored bytes of every text member of s. The generator draws only characters that JSON stores as one
// byte, so this sum is the text part of the sparse record without asking the serializer.
static size_t text_bytes(const pd_settings_t *s) {
    return strlen(s->hostname) + strlen(s->lang) + strlen(s->sta_ssid) + strlen(s->sta_pass) + strlen(s->ap_ssid) +
           strlen(s->ap_pass) + strlen(s->ap_ip) + strlen(s->printer.pr_name) + strlen(s->printer.pr_serial) +
           strlen(s->printer.pr_ip) + strlen(s->printer.pr_code) + strlen(s->printer.pr_model) +
           strlen(s->ha_host) + strlen(s->ha_user) + strlen(s->ha_pass);
}

// Generates settings whose sparse record is known to fit the 2 KiB limit without the serializer: the text bytes stay
// under a fixed budget and the JSON keys of a full record cost less than the remaining margin. A serializer that grew
// the record would fail the store instead of shrinking the draw, so an oversized regression cannot hide here.
static void rnd_storable_settings(pd_settings_t *s) {
    int attempt;
    for (attempt = 0; attempt < 12; attempt++) {
        rnd_settings(s, attempt < 3 ? 4 : attempt < 6 ? 3 : attempt < 9 ? 2 : 1);
        if (text_bytes(s) <= 600) {
            return;
        }
    }
    printf("FAIL: no candidate under the text budget after 12 attempts\n");
    CHECK(0);
}

// API.md default document, with the fake MAC suffix DAF0.
// Justification (changed document). The contract is docs/API.md: the default export lists seven states with the
// Lagoon theme and dual heat, and `heating` between `preparing` and `printing`. The plausible defects are a missing
// or misplaced default, or a wrong default value. test_heating_state checks the legacy stored-record defaults, but
// only this comparison covers the whole default document.
static const char *API_DEFAULTS =
"{\"version\":1,\"device\":{\"hostname\":\"pandastatus\",\"lang\":\"en\",\"setup_done\":false},"
"\"wifi\":{\"ssid\":\"\",\"password\":\"\",\"ap_mode\":\"auto\",\"ap_ssid\":\"PandaStatus-DAF0\","
"\"ap_password\":\"987654321\",\"ap_ip\":\"192.168.254.1\"},\"source\":\"bambu\","
"\"printer\":{\"name\":\"\",\"serial\":\"\",\"ip\":\"\",\"access_code\":\"\",\"model\":\"\",\"auto_address\":true},"
"\"ha\":{\"enabled\":false,\"host\":\"\",\"port\":1883,\"user\":\"\",\"password\":\"\",\"discovery\":true},"
"\"light\":{\"power\":true,\"mode\":\"printer\",\"brightness\":50,\"reverse\":false,\"standby_min\":120,"
"\"finish_hold_min\":15,\"finish_until_next\":false,\"led_count\":25,\"color_order\":\"GRB\",\"current_ma\":600,"
"\"manual\":{\"effect\":\"static\",\"color\":\"#ffffff\",\"brightness\":100,\"speed\":50,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"music\":{\"effect\":\"pulse\",\"color\":\"#00b0ff\",\"palette\":\"fixed\",\"brightness\":100,\"speed\":50,\"sensitivity\":50},"
"\"idle_music\":false,"
"\"states\":{"
"\"idle\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"brightness\":35,\"speed\":50,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"preparing\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"brightness\":70,\"speed\":50,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"heating\":{\"effect\":\"dual_heat\",\"color\":\"#35b5ff\",\"brightness\":70,\"speed\":50,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"printing\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"brightness\":80,\"speed\":50,\"fill\":true,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"paused\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"brightness\":70,\"speed\":50,\"fill\":true,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"finished\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"brightness\":80,\"speed\":50,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"},"
"\"error\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"brightness\":100,\"speed\":50,\"fill\":false,\"speed_fan\":false,\"rest\":\"#000000\"}}}}";

// Test justification (order-independent setup). Contract: docs/API.md default document. Defect that fails the test: a
// load that writes flash, or a default value that differs from the document. No stronger test: only this comparison
// covers the whole default document; the case resets the flash itself, so it no longer depends on test order.
static void test_defaults(void) {
    char *j;
    cJSON *a, *b;
    pd_settings_t s;
    int w;   // Flash writes before the load.
    // Empty flash and factory defaults, so the case does not depend on an earlier case.
    if (s_lock == NULL) CHECK(pd_settings_init() == ESP_OK);
    CHECK(pd_settings_factory_reset() == ESP_OK);
    w = fake_nvs_writes;
    reboot();
    CHECK(fake_nvs_writes == w);               // first boot writes nothing
    pd_settings_get(&s);
    CHECK(!strcmp(s.ap_ssid, "PandaStatus-DAF0"));
    CHECK(s.light.led_count == 25 && s.light.brightness == 50 && s.light.current_ma == 600 && s.ha_port == 1883);
    CHECK(s.light.music.fx == PD_MFX_PULSE && s.light.music.color.r == 0x00 && s.light.music.color.g == 0xb0 &&
          s.light.music.color.b == 0xff && s.light.music.palette == PD_MPAL_FIXED && s.light.music.brightness == 100 &&
          s.light.music.speed == 50 && s.light.music.sensitivity == 50);
    CHECK(!s.light.idle_music);
    j = json_now(true);
    a = cJSON_Parse(j);
    b = cJSON_Parse(API_DEFAULTS);
    CHECK(a && b && cJSON_Compare(a, b, true));  // defaults equal the API.md document
    cJSON_Delete(a); cJSON_Delete(b);
    // Round trip: applying our own export changes nothing.
    {
        uint32_t mask = 99; char err[96];
        CHECK(apply(j, true, &mask, err, sizeof(err)) == ESP_OK);
        CHECK(mask == 0 && g_cb_count == 0 && fake_nvs_writes == w);
    }
    free(j);
}

// Test justification (order-independent setup). Contract: docs/API.md settings document and the sparse NVS record.
// Defect that fails the test: an applied patch that writes flash more than once or not at all, loses a changed field
// across a reboot, or reports a wrong change mask. No stronger test: the property test compares fields but not the
// flash write count or the change mask of a mixed patch.
static void test_roundtrip_persist(void) {
    char err[96]; uint32_t mask = 0; char *before, *after;
    int w;   // Flash writes before the patch.
    const char *patch = "{\"device\":{\"hostname\":\"bar-1\",\"lang\":\"zh\",\"setup_done\":true},"
        "\"wifi\":{\"ssid\":\"Home\",\"password\":\"hunter2hunter2\",\"ap_mode\":\"off\",\"ap_ip\":\"10.1.2.1\"},"
        "\"source\":\"ha\",\"printer\":{\"serial\":\"01P00A\",\"ip\":\"192.168.1.9\",\"access_code\":\"12345678\"},"
        "\"ha\":{\"enabled\":true,\"host\":\"mqtt.lan\",\"port\":8883,\"user\":\"u\",\"password\":\"pw\"},"
        "\"light\":{\"brightness\":77,\"color_order\":\"RGB\",\"standby_min\":0,"
        "\"manual\":{\"effect\":\"rainbow\",\"color\":\"#AABBCC\",\"speed\":99},"
        "\"states\":{\"error\":{\"effect\":\"strobe\",\"fill\":true}}}}";
    // Fresh defaults and flash, so the write check is a delta and not an absolute count.
    fresh_settings();
    w = fake_nvs_writes;
    CHECK(apply(patch, true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == (PD_CHG_DEVICE | PD_CHG_WIFI | PD_CHG_SOURCE | PD_CHG_PRINTER | PD_CHG_HA | PD_CHG_LIGHT));
    CHECK(g_cb_count == 1 && g_cb_mask == mask);
    CHECK(fake_nvs_writes == w + 1);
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

// Contract: docs/API.md "Settings document": a patch is validated as a whole, so every invalid member of the light,
// wifi, printer, source, device, or version group is refused with ESP_ERR_INVALID_ARG and changes nothing. Defect that
// fails the test: a patch that applies a valid member before the invalid one, accepts an out-of-range value or a wrong
// type, or writes flash, bumps the version, or calls the change hook on a refusal. No stronger test: the happy paths
// assert the accepted values, and no other case counts the flash writes and the stored text of the generic refusal
// table. The unknown mode name is checked here once, with these side effects; test_mode_pairs covers the valid mode
// pairs only.
static void test_invalid_rejected(void) {
    static const char *bad[] = {
        "{\"light\":{\"brightness\":101}}", "{\"light\":{\"brightness\":-1}}", "{\"light\":{\"brightness\":50.5}}",
        "{\"light\":{\"brightness\":\"50\"}}", "{\"light\":{\"standby_min\":3}}", "{\"light\":{\"standby_min\":241}}",
        "{\"light\":{\"finish_until_next\":1}}", "{\"light\":{\"finish_until_next\":\"true\"}}",
        "{\"light\":{\"finish_until_next\":null}}", "{\"light\":{\"finish_hold_min\":30,\"finish_until_next\":0}}",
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
    const char *stored; int writes;
    before = json_now(true);
    stored = fake_nvs_text("psfw");
    writes = fake_nvs_writes;
    g_cb_count = 0;
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        esp_err_t r;
        mask = 7; err[0] = 0;
        v = pd_settings_version();
        r = apply(bad[i], true, &mask, err, sizeof(err));
        if (r == ESP_OK) printf("accepted: %s\n", bad[i]);
        CHECK(r == ESP_ERR_INVALID_ARG);
        CHECK(mask == 0 && err[0] != 0);
        // Every refused row leaves the version, the callbacks, the flash, and the stored text alone.
        CHECK(pd_settings_version() == v && g_cb_count == 0 && fake_nvs_writes == writes);
        {
            const char *now = fake_nvs_text("psfw"); /* Stored text after the refusal. */
            CHECK((now == NULL && stored == NULL) || (now != NULL && stored != NULL && !strcmp(now, stored)));
        }
    }
    after = json_now(true);
    CHECK(!strcmp(before, after));
    free(before); free(after);
}

static void test_music(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s; char *before, *after;
    // Fresh defaults and flash, so the export checks below cannot see a record of an earlier case.
    fresh_settings();
    // Music mode needs source none. The source change without a mode gives manual.
    CHECK(apply("{\"source\":\"none\"}", true, &mask, err, sizeof(err)) == ESP_OK);
    // The music mode name is accepted and reports one light change.
    CHECK(apply("{\"light\":{\"mode\":\"music\"}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.light.mode == PD_MODE_MUSIC);
    // The whole music section applies and reports one light change.
    CHECK(apply("{\"light\":{\"music\":{\"effect\":\"beat\",\"color\":\"#123456\",\"palette\":\"beat\","
                "\"brightness\":70,\"speed\":90,\"sensitivity\":10}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.light.music.fx == PD_MFX_BEAT && s.light.music.color.r == 0x12 && s.light.music.color.g == 0x34 &&
          s.light.music.color.b == 0x56 && s.light.music.palette == PD_MPAL_BEAT && s.light.music.brightness == 70 &&
          s.light.music.speed == 90 && s.light.music.sensitivity == 10);
    // The export lists the music section with the palette. The member order of the whole document is compared in
    // test/host/light_docs/expected/settings_full.json, so it is not repeated here.
    before = json_now(true);
    CHECK(strstr(before, "\"music\":{\"effect\":\"beat\",\"color\":\"#123456\",\"palette\":\"beat\","
                         "\"brightness\":70,\"speed\":90,\"sensitivity\":10}") != NULL);
    CHECK(strstr(before, "\"idle_music\":false") != NULL);
    CHECK(strstr(before, "\"mode\":\"music\"") != NULL);
    // The record survives a reboot and the export round trip changes nothing.
    reboot();
    after = json_now(true);
    CHECK(!strcmp(before, after));
    CHECK(apply(after, true, &mask, err, sizeof(err)) == ESP_OK && mask == 0);
    // Absent music fields keep their value.
    CHECK(apply("{\"light\":{\"music\":{\"speed\":33}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&s);
    CHECK(s.light.music.speed == 33 && s.light.music.fx == PD_MFX_BEAT && s.light.music.brightness == 70 &&
          s.light.music.color.r == 0x12 && s.light.music.palette == PD_MPAL_BEAT);
    // The palette is a light change and survives a reboot.
    CHECK(apply("{\"light\":{\"music\":{\"palette\":\"rainbow\"}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.light.music.palette == PD_MPAL_RAINBOW && s.light.music.fx == PD_MFX_BEAT);
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.music.palette == PD_MPAL_RAINBOW);
    // idle_music is a light change and survives a reboot.
    CHECK(apply("{\"light\":{\"idle_music\":true}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.light.idle_music);
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.idle_music && s.light.music.palette == PD_MPAL_RAINBOW);
    // The same values again change nothing.
    CHECK(apply("{\"light\":{\"idle_music\":true,\"music\":{\"palette\":\"rainbow\"}}}", true, &mask,
                err, sizeof(err)) == ESP_OK);
    CHECK(mask == 0);
    free(before); free(after);
}

// Test justification. Contract: docs/API.md "light.music" ranges, names, and types. Defect that fails the test: a
// value outside its range, an unknown effect or palette, or a wrong type is accepted, or a refused patch changes the
// record. No stronger test: the valid music cases send no bad values. The refusal text is not a stable value, so only
// the rejection, the clear change mask, the present error, and the unchanged export are asserted.
static void test_music_invalid(void) {
    static const char *bad[] = {
        "{\"light\":{\"music\":{\"brightness\":101}}}", "{\"light\":{\"music\":{\"brightness\":-1}}}",
        "{\"light\":{\"music\":{\"brightness\":50.5}}}", "{\"light\":{\"music\":{\"speed\":0}}}",
        "{\"light\":{\"music\":{\"speed\":101}}}", "{\"light\":{\"music\":{\"sensitivity\":0}}}",
        "{\"light\":{\"music\":{\"sensitivity\":101}}}", "{\"light\":{\"music\":{\"effect\":\"nope\"}}}",
        "{\"light\":{\"music\":{\"color\":\"red\"}}}", "{\"light\":{\"music\":{\"color\":\"#12345\"}}}",
        "{\"light\":{\"music\":\"x\"}}", "{\"light\":{\"music\":{\"palette\":\"nope\"}}}",
        "{\"light\":{\"music\":{\"palette\":1}}}", "{\"light\":{\"idle_music\":1}}",
        "{\"light\":{\"idle_music\":\"true\"}}", "{\"light\":{\"idle_music\":null}}",
    };
    char err[96]; uint32_t mask = 7; char *before, *after; size_t i;
    before = json_now(true);
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        mask = 7;
        err[0] = 0;
        CHECK(apply(bad[i], true, &mask, err, sizeof(err)) != ESP_OK);
        CHECK(mask == 0 && err[0] != 0);
    }
    after = json_now(true);
    CHECK(!strcmp(before, after));
    free(before); free(after);
}

// Test justification. Contract: docs/API.md "Settings document" and the credential export rule: without
// credentials each secret is replaced by its own "<key>_set" flag in its own section, and the export can be imported
// again without losing a secret. Defect that fails the test: a section that omits its flag (a flag search that finds
// any section would pass), a secret that leaks into the public export, or a reimport that loses one of the four
// secrets. No stronger test: this is the only case that reads the public export per section.
static void test_secrets(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s; char *pub, *full; cJSON *root, *wifi, *ha, *printer;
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
    CHECK(!strcmp(s.printer.pr_code, "abcd1234") && !strcmp(s.ha_pass, "mqttpw"));
    // Export without credentials omits every secret and writes each *_set flag in its own section.
    pub = json_now(false);
    CHECK(!strstr(pub, "homepass1") && !strstr(pub, "hotspot99") && !strstr(pub, "abcd1234") && !strstr(pub, "mqttpw"));
    CHECK(!strstr(pub, "\"password\"") && !strstr(pub, "\"ap_password\"") && !strstr(pub, "\"access_code\""));
    root = cJSON_Parse(pub);
    CHECK(root != NULL);
    wifi = cJSON_GetObjectItemCaseSensitive(root, "wifi");
    ha = cJSON_GetObjectItemCaseSensitive(root, "ha");
    printer = cJSON_GetObjectItemCaseSensitive(root, "printer");
    CHECK(cJSON_IsObject(wifi) && cJSON_IsObject(ha) && cJSON_IsObject(printer));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(wifi, "password_set")));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(wifi, "ap_password_set")));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(printer, "access_code_set")));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ha, "password_set")));
    cJSON_Delete(root);
    // An export without credentials can be imported again without losing any of the four secrets.
    CHECK(apply(pub, true, &mask, err, sizeof(err)) == ESP_OK && mask == 0);
    pd_settings_get(&s);
    CHECK(!strcmp(s.sta_pass, "homepass1") && !strcmp(s.ap_pass, "hotspot99") &&
          !strcmp(s.printer.pr_code, "abcd1234") && !strcmp(s.ha_pass, "mqttpw"));
    full = json_now(true);
    CHECK(strstr(full, "\"password\":\"homepass1\"") && strstr(full, "\"ap_password\":\"hotspot99\"") &&
          strstr(full, "\"access_code\":\"abcd1234\"") && strstr(full, "\"password\":\"mqttpw\""));
    free(pub); free(full);
}

// Test justification. Contract: pd.h "Settings" persist=false, pd_settings_flush(), and the failed-write rule.
// Defect that fails the test: a debounced patch writes flash, a flush repeats a write, or a failed write returns
// another reason or still changes memory, the version, the callbacks, or the flash. No stronger test: this is the only
// case that injects a flash failure or that counts writes around a flush.
static void test_persist_flags(void) {
    char err[96]; uint32_t mask = 0; int w; pd_settings_t before, after; uint32_t version;
    // A known starting record, so every later assertion is an exact value and not "some other value".
    fresh_settings();
    CHECK(apply("{\"light\":{\"brightness\":40,\"manual\":{\"speed\":11}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    // persist=false does not write flash; flush writes once; flush again is a no-op.
    w = fake_nvs_writes;
    CHECK(apply("{\"light\":{\"manual\":{\"speed\":12}}}", false, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(fake_nvs_writes == w && mask == PD_CHG_LIGHT);
    CHECK(pd_settings_flush() == ESP_OK && fake_nvs_writes == w + 1);
    CHECK(pd_settings_flush() == ESP_OK && fake_nvs_writes == w + 1);
    // A write failure returns its own error and keeps memory, the version, the callbacks, and flash unchanged.
    pd_settings_get(&before);
    version = pd_settings_version();
    g_cb_count = 0;
    w = fake_nvs_writes;
    fake_nvs_fail_write = 1;
    CHECK(apply("{\"light\":{\"brightness\":33}}", true, &mask, err, sizeof(err)) == ESP_FAIL);
    fake_nvs_fail_write = 0;
    CHECK(mask == 0 && err[0] != '\0');
    CHECK(fake_nvs_writes == w && g_cb_count == 0 && pd_settings_version() == version);
    pd_settings_get(&after);
    CHECK(same_settings(&before, &after));
    CHECK(after.light.brightness == 40 && after.light.manual.speed == 12);
    reboot();
    pd_settings_get(&after);
    CHECK(after.light.brightness == 40 && after.light.manual.speed == 12);
}

// Competes for the restart slot from inside the NVS write, before the timer can start.
static void try_upload(void) {
    CHECK(!pd_restart_reserve());
}

// An upload blocks the entire restart. A failed save keeps the retry and releases the reservation.
static void test_restart_save(void) {
    extern bool host_restart_press(void);
    extern void host_flush_due(void);
    extern uint64_t fake_restart_us;
    extern int64_t fake_now_us;
    extern void (*fake_nvs_on_write)(void);
    pd_settings_t settings;
    uint32_t mask;
    char err[96];

    fresh_settings();
    CHECK(apply("{\"light\":{\"brightness\":33}}", false, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(pd_restart_reserve()); // An upload owns the slot.
    CHECK(!host_restart_press());
    CHECK(fake_restart_us == 0 && fake_nvs_text("psfw") == NULL);
    pd_restart_cancel(); // The upload failed.

    fake_nvs_on_write = try_upload;
    fake_nvs_fail_write = 1;
    CHECK(!host_restart_press());
    CHECK(fake_restart_us == 0);
    fake_nvs_fail_write = 0;
    fake_nvs_on_write = NULL;
    fake_now_us += 2000000;
    host_flush_due();
    reboot();
    pd_settings_get(&settings);
    CHECK(settings.light.brightness == 33);

    CHECK(apply("{\"light\":{\"brightness\":42}}", false, &mask, err, sizeof(err)) == ESP_OK);
    fake_nvs_on_write = try_upload;
    CHECK(host_restart_press());
    fake_nvs_on_write = NULL;
    CHECK(fake_restart_us == 1000000);
    CHECK(!pd_restart_reserve()); // No upload during the delay before restart.
    pd_restart_cancel(); // Simulated reboot clears the reservation and the timer.
    fake_restart_us = 0;
    reboot();
    pd_settings_get(&settings);
    CHECK(settings.light.brightness == 42);
    fake_now_us += 2000000;
    host_flush_due();
}

// Justification (changed document). The contract is the settings record limit of docs/API.md: the worst-case record
// must hold every state profile, now including `heating`. The plausible defect is a limit that the seventh
// profile pushes over, which this record would show. No other test builds a record with every state changed.
// Longest text value of each full_doc member, in the printf order. The host name is first and keeps plain text,
// because a host name accepts letters, digits, and hyphens only.
static const int k_full_doc_lens[12] = {31, 32, 64, 32, 63, 47, 23, 15, 23, 63, 63, 64};

// Builds a document with every string at its full length. piece is the repeated text,
// either "x" (plain) or "\\\"" (a quote that costs two bytes in the stored record).
static void full_doc(char *doc, size_t cap, const char *piece) {
    char f[12][200]; int i, k;
    for (i = 0; i < 12; i++) {
        f[i][0] = 0;
        for (k = 0; k < k_full_doc_lens[i]; k++) strcat(f[i], i == 0 ? "x" : piece);
    }
    snprintf(doc, cap,
        "{\"device\":{\"hostname\":\"%s\"},\"wifi\":{\"ssid\":\"%s\",\"password\":\"%s\",\"ap_mode\":\"always\","
        "\"ap_ssid\":\"%s\",\"ap_password\":\"%s\",\"ap_ip\":\"223.255.255.254\"},"
        "\"printer\":{\"name\":\"%s\",\"serial\":\"%s\",\"ip\":\"255.255.255.255\",\"access_code\":\"%s\",\"model\":\"%s\"},"
        "\"ha\":{\"enabled\":true,\"host\":\"%s\",\"port\":65535,\"user\":\"%s\",\"password\":\"%s\"},"
        "\"light\":{\"color_order\":\"GRB\",\"finish_hold_min\":240,\"finish_until_next\":true,\"manual\":{\"effect\":\"color_cycle\",\"color\":\"#ffffff\",\"rest\":\"#ffffff\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"brightness\":100},"
        "\"states\":{\"idle\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},\"preparing\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},"
        "\"heating\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},\"printing\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},\"paused\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},"
        "\"finished\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"},\"error\":{\"effect\":\"color_cycle\",\"fill\":true,\"speed_fan\":true,\"speed\":100,\"rest\":\"#ffffff\"}}}}",
        f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11]);
}

// Justification (changed document). The contract is docs/API.md: every profile, including `heating`, carries
// `speed_fan` in its own object. The plausible defect is a profile that the export or the patch loop skips, so the flag
// is missing from one state or lands in another. The case reads the flag of manual and of each of the seven named
// states, and then changes `heating` together with two other profiles so the patch loop and the record are checked for
// the new profile. No other test reads the member per profile. The case resets the flash and the settings first.
static void test_speed_fan(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s; char *before, *after; int i;
    // Fresh factory defaults: every profile has speed_fan off, and the other printing fields keep their defaults.
    fresh_settings();
    pd_settings_defaults(&s);
    CHECK(!s.light.manual.speed_fan);
    for (i = 0; i < PD_ST_COUNT; i++) CHECK(!s.light.state[i].speed_fan);
    // The export lists the field in its own object for manual and for each of the seven states.
    {
        static const char *const states[7] = {"idle", "preparing", "heating", "printing", "paused", "finished", "error"};
        char *j = json_now(false);         /* Public export. */
        cJSON *root = cJSON_Parse(j);      /* Parsed export. */
        cJSON *light, *profs, *manual;     /* Sections of the export. */
        int k;                             /* State index. */

        CHECK(root != NULL);
        light = cJSON_GetObjectItemCaseSensitive(root, "light");
        CHECK(cJSON_IsObject(light));
        manual = cJSON_GetObjectItemCaseSensitive(light, "manual");
        CHECK(cJSON_IsObject(manual) && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(manual, "speed_fan")));
        profs = cJSON_GetObjectItemCaseSensitive(light, "states");
        CHECK(cJSON_IsObject(profs));
        for (k = 0; k < 7; k++) {
            cJSON *one = cJSON_GetObjectItemCaseSensitive(profs, states[k]); /* Profile object of this state. */
            if (!cJSON_IsObject(one) || !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(one, "speed_fan"))) {
                printf("speed_fan missing from state %s\n", states[k]);
            }
            CHECK(cJSON_IsObject(one) && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(one, "speed_fan")));
        }
        cJSON_Delete(root);
        free(j);
    }
    // A patch sets one profile only and reports a light change.
    CHECK(apply("{\"light\":{\"states\":{\"printing\":{\"speed_fan\":true}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.light.state[PD_ST_PRINTING].speed_fan && !s.light.state[PD_ST_PAUSED].speed_fan && !s.light.manual.speed_fan);
    CHECK(s.light.state[PD_ST_PRINTING].speed == 50 && s.light.state[PD_ST_PRINTING].fill);   // other fields stay
    // The same value again changes nothing.
    CHECK(apply("{\"light\":{\"states\":{\"printing\":{\"speed_fan\":true}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == 0);
    // A patch without the field keeps it.
    CHECK(apply("{\"light\":{\"states\":{\"printing\":{\"speed\":20}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&s);
    CHECK(s.light.state[PD_ST_PRINTING].speed_fan && s.light.state[PD_ST_PRINTING].speed == 20);
    // Survives a reboot and a round trip of the export.
    CHECK(apply("{\"light\":{\"manual\":{\"speed_fan\":true},\"states\":{\"preparing\":{\"speed_fan\":true},"
                "\"heating\":{\"speed_fan\":true},\"paused\":{\"speed_fan\":true}}}}",
                true, &mask, err, sizeof(err)) == ESP_OK);
    before = json_now(true);
    reboot();
    after = json_now(true);
    CHECK(!strcmp(before, after));
    pd_settings_get(&s);
    CHECK(s.light.manual.speed_fan && s.light.state[PD_ST_PREPARING].speed_fan && s.light.state[PD_ST_HEATING].speed_fan &&
          s.light.state[PD_ST_PRINTING].speed_fan && s.light.state[PD_ST_PAUSED].speed_fan &&
          !s.light.state[PD_ST_IDLE].speed_fan && !s.light.state[PD_ST_FINISHED].speed_fan &&
          !s.light.state[PD_ST_ERROR].speed_fan);
    CHECK(apply(after, true, &mask, err, sizeof(err)) == ESP_OK && mask == 0);
    // Turning it off is a change too.
    CHECK(apply("{\"light\":{\"manual\":{\"speed_fan\":false}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(!s.light.manual.speed_fan);
    free(before); free(after);
}

// Test justification. Contract: the settings record limit of docs/API.md and pd.h "Settings": a record above the
// limit is refused with ESP_ERR_INVALID_SIZE and leaves the record, the version, the callbacks, and the flash as they
// were. Defect that fails the test: a save that accepts an oversized record, or a refusal that reports another reason
// or changes part of the record. No stronger test: this is the only case that grows the record with escaped text. The
// limit is the literal 2048 of the non-heater build, so a production limit that shrinks cannot pass the fit check.
static void test_size_limit(void) {
    char doc[5000]; char err[96]; uint32_t mask = 0; char *before, *after; const char *rec;
    pd_settings_t before_state, after_state; /* Record before and after the refusal. */
    uint32_t version;                        /* Version before the refusal. */
    int writes;                              /* Flash writes before the refusal. */
    size_t escaped_bytes = 0;                /* Stored bytes that the escaped fixture adds. */
    size_t i;                                /* Member index. */

    for (i = 1; i < 12; i++) escaped_bytes += (size_t)k_full_doc_lens[i];
    // The stored sparse record with every string at full length and changed light settings
    // stays under the 2 KiB limit.
    fresh_settings();
    full_doc(doc, sizeof(doc), "x");
    CHECK(apply(doc, true, &mask, err, sizeof(err)) == ESP_OK);
    rec = fake_nvs_text("psfw");
    CHECK(rec != NULL);
    printf("worst-case stored record: %zu bytes (limit 2048)\n", strlen(rec));
    CHECK(strlen(rec) < 2048u);
    // The escaped fixture keeps the same members and stores one extra byte per text character, so this candidate is
    // verified oversized before the refusal is asserted.
    CHECK(strlen(rec) + escaped_bytes > 2048u);
    // Escaping blows the record up: it must be refused for the size alone, with no change.
    pd_settings_get(&before_state);
    before = json_now(true);
    version = pd_settings_version();
    writes = fake_nvs_writes;
    g_cb_count = 0;
    full_doc(doc, sizeof(doc), "\\\"");
    CHECK(apply(doc, true, &mask, err, sizeof(err)) == ESP_ERR_INVALID_SIZE);
    CHECK(mask == 0 && err[0] != '\0');
    CHECK(fake_nvs_writes == writes && g_cb_count == 0 && pd_settings_version() == version);
    pd_settings_get(&after_state);
    CHECK(same_settings(&before_state, &after_state));
    after = json_now(true);
    CHECK(!strcmp(before, after));
    free(before); free(after);
}

// Checks the printer-IP update of the SSDP follower: only a bound Bambu printer with automatic addressing takes a
// new address, the serial matches without regard to letter case, and a refused update changes nothing.
// Test justification. Contract: pd.h pd_settings_set_printer_ip(). Defect that fails the test: an update that changes
// a printer without a binding, ignores auto_address, refuses a matching serial in another letter case, changes the
// stored address without a callback and a write, or writes when the value is unchanged. No stronger test: the heater
// suite covers the first binding only; this is the only case that calls the follower update with a foreign serial, a
// non-Bambu source, and auto_address off. The expected addresses and callback counts are literals.
static void test_printer_ip_rules(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s;
    fresh_settings();
    // Bind a printer first. Invalid input is rejected, and a refused update changes nothing.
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
        CHECK(!strcmp(s.printer.pr_ip, "192.168.1.9"));
        // The matching serial is accepted, in any letter case: a lowercase serial changes the bound address.
        g_cb_count = 0;
        CHECK(pd_settings_set_printer_ip("01P00A", "192.168.1.63") == ESP_OK);
        CHECK(g_cb_count == 1 && g_cb_mask == PD_CHG_PRINTER);
        w = fake_nvs_writes;
        g_cb_count = 0;
        CHECK(pd_settings_set_printer_ip("01p00a", "192.168.1.64") == ESP_OK);
        CHECK(fake_nvs_writes == w + 1 && g_cb_count == 1 && g_cb_mask == PD_CHG_PRINTER);
        pd_settings_get(&s);
        CHECK(!strcmp(s.printer.pr_ip, "192.168.1.64"));
        // The same value writes nothing.
        w = fake_nvs_writes;
        g_cb_count = 0;
        CHECK(pd_settings_set_printer_ip("01p00a", "192.168.1.64") == ESP_OK);
        CHECK(fake_nvs_writes == w && g_cb_count == 0);
    }
    reboot();
    pd_settings_get(&s);
    CHECK(!strcmp(s.printer.pr_ip, "192.168.1.64"));
}

/* Writes the boot guard boot history key into the fake flash of the settings namespace. */
static void store_boots(const char *text);

// Contract: a factory reset deletes only the settings record "cfg" of namespace "psfw" and opens no other namespace, so
// the boot guard boot history under key "boots" survives. Defect that makes it fail: nvs_erase_all() on the light
// family, which wiped every key of the namespace and so bricked the boot guard history, or a reset that opens a
// namespace of another module. Why no stronger test covers it: the set of keys and namespaces is a property of the NVS
// boundary, which only the fake flash can observe, and the boot guard suite cannot reach the light-family factory reset.
static void test_factory_reset_keeps_boot_history(void) {
    char err[96]; uint32_t mask = 0; const char *boots; pd_settings_t s;
    CHECK(pd_settings_factory_reset() == ESP_OK);
    reboot();
    CHECK(apply("{\"light\":{\"brightness\":51}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(fake_nvs_text("psfw") != NULL);
    store_boots("{\"count\":3}");
    // The namespace log is cleared first, so only the opens of the reset and of the boot after it are checked.
    fake_nvs_opened_n = 0;
    CHECK(pd_settings_factory_reset() == ESP_OK);
    boots = fake_nvs_key_text("psfw", "boots");
    CHECK(boots != NULL && !strcmp(boots, "{\"count\":3}")); // The boot history survived the reset.
    CHECK(fake_nvs_text("psfw") == NULL);                     // The settings record did not.
    pd_settings_get(&s);
    CHECK(s.light.brightness == 50); // The running copy is the defaults before any restart.
    reboot();
    CHECK(fake_nvs_opened_n == 1 && !strcmp(fake_nvs_opened[0], "psfw")); // Only the settings namespace was opened.
    pd_settings_get(&s);
    CHECK(s.light.brightness == 50); // The next start reads the defaults.
}

/* Changes the master brightness on a candidate and refuses the whole write. */
static bool mutate_refuse(pd_settings_t *cand, void *ctx, char *err, size_t err_len) {
    (void)ctx;
    cand->light.brightness = 5;
    snprintf(err, err_len, "refused by the test");
    return false;
}

/* Changes the master brightness on a candidate and accepts. */
static bool mutate_brightness(pd_settings_t *cand, void *ctx, char *err, size_t err_len) {
    (void)ctx;
    (void)err;
    (void)err_len;
    cand->light.brightness = 33;
    return true;
}

// Contract: a typed mutator that refuses ends the write with ESP_ERR_INVALID_ARG, and the candidate change,
// version, flash writes, change callbacks, and the serialized record stay as they were. A mutator that accepts
// commits its change and reports the changed group. Defect that makes it fail: a refusal that still commits the
// partly edited candidate. Why no stronger test covers it: the refusal contract of pd_settings_update() is only
// observable at this store seam; production callers run on device tasks.
static void test_mutator_refusal(void) {
    pd_settings_t s;
    uint32_t mask = 0, version;
    char *before, *after;
    char err[96] = "";
    int writes;

    fresh_settings();
    pd_settings_get(&s);
    CHECK(s.light.brightness == 50);
    version = pd_settings_version();
    writes = fake_nvs_writes;
    g_cb_count = 0;
    before = pd_settings_to_json(true);
    CHECK(before != NULL);

    mask = 99;
    CHECK(pd_settings_update(mutate_refuse, NULL, true, &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(mask == 0 && err[0] != '\0');
    pd_settings_get(&s);
    CHECK(s.light.brightness == 50);
    CHECK(pd_settings_version() == version);
    CHECK(fake_nvs_writes == writes && g_cb_count == 0);
    after = pd_settings_to_json(true);
    CHECK(after != NULL && strcmp(before, after) == 0);
    free(after);

    // A mutator that accepts commits its change and reports the light group.
    mask = 0;
    CHECK(pd_settings_update(mutate_brightness, NULL, false, &mask, NULL, 0) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT && g_cb_count == 1);
    pd_settings_get(&s);
    CHECK(s.light.brightness == 33);
    after = json_now(true);
    CHECK(after != NULL && strstr(after, "\"brightness\":33") != NULL);
    free(before);
    free(after);
}

static void test_bad_stored_record(void) {
    // A damaged stored record falls back to defaults and does not crash.
    nvs_handle_t h; pd_settings_t s;
    CHECK(nvs_open("psfw", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_str(h, "cfg", "{\"light\":{\"brightness\":999}}") == ESP_OK);
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.brightness == 50);
    CHECK(nvs_set_str(h, "cfg", "garbage") == ESP_OK);
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.brightness == 50);
}

/* Writes a document straight into the fake flash, as an older firmware or a hand edit would. */
static void store_raw(const char *doc);

// A stored record from before light.music existed, with a non-default sibling, so a whole-record refusal shows up.
static const char *FROZEN_NO_MUSIC_RECORD =
"{\"version\":1,\"wifi\":{\"ssid\":\"OldNet\"},\"light\":{\"brightness\":63,"
"\"manual\":{\"speed\":44},\"states\":{\"paused\":{\"speed\":41}}}}";

// Contract: a stored record without light.music loads the music defaults and keeps every other stored member.
// Defect: the load refuses the whole record, so the other stored settings fall back to their defaults. The fixture is a
// frozen literal with a non-default sibling. Why no stronger test: every other old-record case keeps light.music.
static void test_music_missing(void) {
    pd_settings_t s;

    CHECK(pd_settings_factory_reset() == ESP_OK);
    store_raw(FROZEN_NO_MUSIC_RECORD);
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.music.fx == PD_MFX_PULSE && s.light.music.color.r == 0x00 && s.light.music.color.g == 0xb0 &&
          s.light.music.color.b == 0xff && s.light.music.palette == PD_MPAL_FIXED && s.light.music.brightness == 100 &&
          s.light.music.speed == 50 && s.light.music.sensitivity == 50);
    CHECK(!s.light.idle_music);
    // The stored siblings survive, so the record was loaded and not replaced by the defaults.
    CHECK(s.light.brightness == 63 && s.light.manual.speed == 44 && s.light.state[PD_ST_PAUSED].speed == 41 &&
          !strcmp(s.sta_ssid, "OldNet"));
}

// Writes a document straight into the fake flash, as an older firmware or a hand edit would.
static void store_raw(const char *doc) {
    nvs_handle_t h;
    CHECK(nvs_open("psfw", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_str(h, "cfg", doc) == ESP_OK);
    nvs_close(h);
}

// Writes the boot guard boot history straight into the fake flash of the settings namespace.
static void store_boots(const char *text) {
    nvs_handle_t h;
    CHECK(nvs_open("psfw", NVS_READWRITE, &h) == ESP_OK);
    CHECK(nvs_set_str(h, "boots", text) == ESP_OK);
    nvs_close(h);
}

// Writes n copies of one character into buf and terminates it.
static void fill_repeat(char *buf, size_t n, char ch) {
    size_t i;
    for (i = 0; i < n; i++) {
        buf[i] = ch;
    }
    buf[n] = '\0';
}

// Builds a document with every text member at its longest accepted length. Each member repeats its own character, so a
// value that is dropped or swapped with another member fails the comparison after the reload.
static void max_strings_doc(char *doc, size_t cap) {
    char host[32], ssid[33], pass[65], ap_ssid[33];
    char ap_pass[64], name[48], serial[24], code[16];
    char model[24], broker[64], user[64], ha_pass[65];

    fill_repeat(host, 31, 'h');      /* 31 of 32 bytes: a host name needs a terminator. */
    fill_repeat(ssid, 32, 's');
    fill_repeat(pass, 64, 'p');
    fill_repeat(ap_ssid, 32, 'a');
    fill_repeat(ap_pass, 63, 'b');   /* The hotspot password accepts one character less. */
    fill_repeat(name, 47, 'n');
    fill_repeat(serial, 23, 'Z');    /* The stored serial is upper case. */
    fill_repeat(code, 15, 'c');
    fill_repeat(model, 23, 'm');
    fill_repeat(broker, 63, 'q');
    fill_repeat(user, 63, 'u');
    fill_repeat(ha_pass, 64, 'w');
    snprintf(doc, cap,
             "{\"device\":{\"hostname\":\"%s\"},"
             "\"wifi\":{\"ssid\":\"%s\",\"password\":\"%s\",\"ap_ssid\":\"%s\",\"ap_password\":\"%s\","
             "\"ap_ip\":\"223.255.255.254\"},"
             "\"printer\":{\"name\":\"%s\",\"serial\":\"%s\",\"ip\":\"255.255.255.255\",\"access_code\":\"%s\","
             "\"model\":\"%s\"},"
             "\"ha\":{\"host\":\"%s\",\"user\":\"%s\",\"password\":\"%s\"}}",
             host, ssid, pass, ap_ssid, ap_pass, name, serial, code, model, broker, user, ha_pass);
}

/** The seven state profiles of the Lagoon defaults against the legacy record base, in serializer order. */
#define LAGOON_STATE_RECORD \
"\"states\":{\"idle\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"brightness\":35,\"speed\":50},\"preparing\":{\"effect\":\"lagoon\",\"color\":\"#126cef\"},\"heating\":{\"effect\":\"dual_heat\",\"color\":\"#35b5ff\"},\"printing\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"rest\":\"#000000\"},\"paused\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"speed\":50,\"fill\":true},\"finished\":{\"effect\":\"lagoon\",\"color\":\"#126cef\"},\"error\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"speed\":50}}"

static void test_sparse_record(void) {
    pd_settings_t defs, s;
    char err[96]; uint32_t mask = 0; char *rec;
    // Start from an empty flash and the default settings.
    CHECK(pd_settings_factory_reset() == ESP_OK);
    reboot();
    // Every Lagoon default state profile differs from the legacy record base, so the default record stores them.
    pd_settings_defaults(&defs);
    rec = serialize_record(&defs);
    CHECK(rec != NULL && !strcmp(rec, "{\"version\":1,\"light\":{" LAGOON_STATE_RECORD "}}"));
    printf("default stored record: %zu bytes: %s\n", strlen(rec), rec);
    free(rec);
    // One change stores one member, with no other sections and no empty objects.
    CHECK(apply("{\"light\":{\"brightness\":51}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(!strcmp(fake_nvs_text("psfw"), "{\"version\":1,\"light\":{\"brightness\":51," LAGOON_STATE_RECORD "}}"));
    // Back to the default value: the record shrinks to the default record again.
    CHECK(apply("{\"light\":{\"brightness\":50}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(!strcmp(fake_nvs_text("psfw"), "{\"version\":1,\"light\":{" LAGOON_STATE_RECORD "}}"));
    // That record loads the defaults, including the MAC-based hotspot name.
    reboot();
    pd_settings_get(&s);
    CHECK(same_settings(&s, &defs));
    // Saving an unchanged default record keeps the short text.
    CHECK(pd_settings_flush() == ESP_OK);
    CHECK(!strcmp(fake_nvs_text("psfw"), "{\"version\":1,\"light\":{" LAGOON_STATE_RECORD "}}"));
    // Nested objects keep only the changed member, and the other sections disappear.
    CHECK(apply("{\"light\":{\"states\":{\"paused\":{\"speed\":41}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(!strcmp(fake_nvs_text("psfw"),
                  "{\"version\":1,\"light\":{\"states\":{\"idle\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"brightness\":35,\"speed\":50},\"preparing\":{\"effect\":\"lagoon\",\"color\":\"#126cef\"},\"heating\":{\"effect\":\"dual_heat\",\"color\":\"#35b5ff\"},\"printing\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"rest\":\"#000000\"},\"paused\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"speed\":41,\"fill\":true},\"finished\":{\"effect\":\"lagoon\",\"color\":\"#126cef\"},\"error\":{\"effect\":\"lagoon\",\"color\":\"#126cef\",\"speed\":50}}}}"));
    CHECK(apply("{\"light\":{\"states\":{\"paused\":{\"speed\":50}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(!strcmp(fake_nvs_text("psfw"), "{\"version\":1,\"light\":{" LAGOON_STATE_RECORD "}}"));
    // The palette alone is enough to store the music object.
    CHECK(apply("{\"light\":{\"music\":{\"palette\":\"beat\"}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(!strcmp(fake_nvs_text("psfw"), "{\"version\":1,\"light\":{\"music\":{\"palette\":\"beat\"}," LAGOON_STATE_RECORD "}}"));
    CHECK(apply("{\"light\":{\"music\":{\"palette\":\"fixed\"}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(!strcmp(fake_nvs_text("psfw"), "{\"version\":1,\"light\":{" LAGOON_STATE_RECORD "}}"));
}

// Returns the live Paused color as 0xrrggbb.
static uint32_t paused_rgb(void) {
    pd_settings_t s;
    pd_settings_get(&s);
    return (uint32_t)s.light.state[PD_ST_PAUSED].color.r << 16 | (uint32_t)s.light.state[PD_ST_PAUSED].color.g << 8 |
           s.light.state[PD_ST_PAUSED].color.b;
}

// Test justification. Contract: docs/API.md: the fresh Lagoon default for Paused uses #126cef, and a record of older
// firmware, which omits the amber default and the legacy state profiles, keeps those values through the load, later
// saves, and restarts. A fresh device, an unusable record, and a lighting reset give Lagoon. Defect that fails the
// test: a load or a save that uses the new defaults as the meaning of an omitted field, which silently recolors or
// reconfigures a saved profile, or a boot that rewrites the record. The records are frozen literals.
static void test_paused_default_upgrade(void) {
    char err[96]; uint32_t mask = 0; int writes; pd_settings_t s, legacy;

    CHECK(pd_settings_factory_reset() == ESP_OK);
    reboot();
    CHECK(paused_rgb() == 0x126cef);
    // An old record with a customized sibling keeps amber and the legacy state profiles, and the boot does not write.
    store_raw("{\"version\":1,\"light\":{\"states\":{\"paused\":{\"speed\":41}}}}");
    writes = fake_nvs_writes;
    reboot();
    CHECK(paused_rgb() == 0xffb000 && fake_nvs_writes == writes);
    pd_settings_get(&s);
    CHECK(s.light.state[PD_ST_PAUSED].speed == 41 && s.light.state[PD_ST_PAUSED].brightness == 70 &&
          s.light.state[PD_ST_PAUSED].fx == PD_FX_BREATHING);
    CHECK(s.light.state[PD_ST_IDLE].fx == PD_FX_BREATHING && s.light.state[PD_ST_IDLE].color.r == 0xff &&
          s.light.state[PD_ST_IDLE].brightness == 25 && s.light.state[PD_ST_IDLE].speed == 30);
    // A later unrelated save and a restart keep it.
    CHECK(apply("{\"light\":{\"brightness\":51}}", true, &mask, err, sizeof(err)) == ESP_OK);
    reboot();
    CHECK(paused_rgb() == 0xffb000);
    pd_settings_get(&s);
    CHECK(s.light.brightness == 51 && s.light.state[PD_ST_IDLE].fx == PD_FX_BREATHING);
    // The shortest old record loads every legacy state profile, so a sparse saved record keeps its old behavior.
    store_raw("{\"version\":1}");
    reboot();
    pd_settings_get(&s);
    pd_settings_defaults(&legacy);
    pd_ext_settings_record_base(&legacy);
    CHECK(same_settings(&s, &legacy));
    CHECK(paused_rgb() == 0xffb000 && s.light.state[PD_ST_HEATING].fx == PD_FX_THERMOMETER &&
          s.light.state[PD_ST_HEATING].color.r == 0xff && s.light.state[PD_ST_HEATING].color.g == 0xb0);
    CHECK(s.light.state[PD_ST_PRINTING].fx == PD_FX_STATIC && s.light.state[PD_ST_PRINTING].fill &&
          s.light.state[PD_ST_PRINTING].rest.r == 0x10 && s.light.state[PD_ST_PRINTING].rest.g == 0x10 &&
          s.light.state[PD_ST_PRINTING].rest.b == 0x10);
    CHECK(s.light.state[PD_ST_ERROR].fx == PD_FX_BREATHING && s.light.state[PD_ST_ERROR].speed == 35);
    // A lighting reset picks Lagoon, and it survives the restart.
    CHECK(pd_settings_reset_lighting() == ESP_OK);
    CHECK(paused_rgb() == 0x126cef);
    reboot();
    pd_settings_get(&s);
    CHECK(paused_rgb() == 0x126cef && s.light.state[PD_ST_IDLE].fx == PD_FX_LAGOON &&
          s.light.state[PD_ST_HEATING].fx == PD_FX_DUAL_HEAT && s.light.state[PD_ST_PRINTING].fill &&
          s.light.state[PD_ST_PAUSED].fill && s.light.state[PD_ST_FINISHED].fill == false);
    // Amber picked on this firmware survives a restart as well.
    CHECK(apply("{\"light\":{\"states\":{\"paused\":{\"color\":\"#ffb000\"}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    reboot();
    CHECK(paused_rgb() == 0xffb000);
    // An explicit stored cyan color from the previous default survives too.
    store_raw("{\"version\":1,\"light\":{\"states\":{\"paused\":{\"color\":\"#00e5ff\"}}}}");
    reboot();
    CHECK(paused_rgb() == 0x00e5ff);
    // An explicit stored color wins.
    store_raw("{\"version\":1,\"light\":{\"states\":{\"paused\":{\"color\":\"#123456\"}}}}");
    reboot();
    CHECK(paused_rgb() == 0x123456);
    // A refused record falls back to the current defaults.
    store_raw("{\"version\":1,\"light\":{\"brightness\":101}}");
    reboot();
    CHECK(paused_rgb() == 0x126cef);
    pd_settings_get(&s);
    CHECK(s.light.state[PD_ST_IDLE].fx == PD_FX_LAGOON);
}

// Test justification. Contract: docs/API.md light.finish_until_next: an older record loads it as false, a patch that
// omits it keeps it, the minutes keep their last value beside it, and it survives a restart. Defect that fails the
// test: a flag that the record, the patch, or the change detection drops. No stronger test: the random round trip
// starts from complete records and never sends a patch that omits the member.
static void test_finish_until_next(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s;

    CHECK(pd_settings_factory_reset() == ESP_OK);
    store_raw("{\"version\":1,\"light\":{\"finish_hold_min\":30}}");
    reboot();
    pd_settings_get(&s);
    CHECK(!s.light.finish_until_next && s.light.finish_hold_min == 30);
    CHECK(apply("{\"light\":{\"finish_until_next\":true}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    CHECK(apply("{\"light\":{\"brightness\":44}}", true, &mask, err, sizeof(err)) == ESP_OK);
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.finish_until_next && s.light.finish_hold_min == 30 && s.light.brightness == 44);
    CHECK(pd_settings_reset_lighting() == ESP_OK);
    pd_settings_get(&s);
    CHECK(!s.light.finish_until_next && s.light.finish_hold_min == 15);
}

// Test justification. Contract: pd.h "Settings" stored string lengths and the settings record limit of docs/API.md.
// Defect that fails the test: a text member that the sparse record drops, truncates, or swaps, or a save that accepts a
// record above the limit. The lengths and the expected values are literals, so a production capacity that shrinks
// cannot pass; each member repeats its own character, so a same-length corruption fails the exact comparison. The
// record limit is the literal 2048 of the non-heater build.
static void test_max_strings_record(void) {
    char doc[4000]; char err[128]; uint32_t mask = 0; const char *rec; pd_settings_t s;
    char want[65]; /* One expected text value. */

    CHECK(pd_settings_factory_reset() == ESP_OK);
    reboot();
    max_strings_doc(doc, sizeof(doc));
    CHECK(apply(doc, true, &mask, err, sizeof(err)) == ESP_OK);
    rec = fake_nvs_text("psfw");
    CHECK(rec != NULL);
    printf("max-strings stored record: %zu bytes (limit 2048)\n", strlen(rec));
    CHECK(strlen(rec) < 2048u);
    // Every maximum-length text survives the sparse record, with its own content.
    reboot();
    pd_settings_get(&s);
    fill_repeat(want, 31, 'h'); CHECK(!strcmp(s.hostname, want));
    fill_repeat(want, 32, 's'); CHECK(!strcmp(s.sta_ssid, want));
    fill_repeat(want, 64, 'p'); CHECK(!strcmp(s.sta_pass, want));
    fill_repeat(want, 32, 'a'); CHECK(!strcmp(s.ap_ssid, want));
    fill_repeat(want, 63, 'b'); CHECK(!strcmp(s.ap_pass, want));
    fill_repeat(want, 47, 'n'); CHECK(!strcmp(s.printer.pr_name, want));
    fill_repeat(want, 23, 'Z'); CHECK(!strcmp(s.printer.pr_serial, want));
    fill_repeat(want, 15, 'c'); CHECK(!strcmp(s.printer.pr_code, want));
    fill_repeat(want, 23, 'm'); CHECK(!strcmp(s.printer.pr_model, want));
    fill_repeat(want, 63, 'q'); CHECK(!strcmp(s.ha_host, want));
    fill_repeat(want, 63, 'u'); CHECK(!strcmp(s.ha_user, want));
    fill_repeat(want, 64, 'w'); CHECK(!strcmp(s.ha_pass, want));
    CHECK(!strcmp(s.ap_ip, "223.255.255.254") && !strcmp(s.printer.pr_ip, "255.255.255.255"));
}

/* Makes one light profile differ from its default in every member, so the sparse record keeps the whole object. */
static void bloat_profile(pd_profile_t *p) {
    p->fx = PD_FX_WAVE;
    p->color.r = 0x01; p->color.g = 0x02; p->color.b = 0x03;
    p->brightness = 11;
    p->speed = 12;
    p->fill = true;
    p->speed_fan = true;
    p->rest.r = 0x04; p->rest.g = 0x05; p->rest.b = 0x06;
}

/* Fills the candidate with long quoted strings and non-default profiles, so JSON escaping pushes the sparse record
 * past the limit. Returns true: the size check, not the mutator, must refuse this change. */
static bool mutate_oversize(pd_settings_t *cand, void *ctx, char *err, size_t err_len) {
    int st; /* State index. */

    (void)ctx;
    (void)err;
    (void)err_len;
    fill_repeat(cand->hostname, sizeof(cand->hostname) - 1, '"');
    fill_repeat(cand->sta_ssid, sizeof(cand->sta_ssid) - 1, '"');
    fill_repeat(cand->sta_pass, sizeof(cand->sta_pass) - 1, '"');
    fill_repeat(cand->ap_ssid, sizeof(cand->ap_ssid) - 1, '"');
    fill_repeat(cand->ap_pass, sizeof(cand->ap_pass) - 1, '"');
    fill_repeat(cand->printer.pr_name, sizeof(cand->printer.pr_name) - 1, '"');
    fill_repeat(cand->printer.pr_serial, sizeof(cand->printer.pr_serial) - 1, '"');
    fill_repeat(cand->printer.pr_code, sizeof(cand->printer.pr_code) - 1, '"');
    fill_repeat(cand->printer.pr_model, sizeof(cand->printer.pr_model) - 1, '"');
    fill_repeat(cand->ha_host, sizeof(cand->ha_host) - 1, '"');
    fill_repeat(cand->ha_user, sizeof(cand->ha_user) - 1, '"');
    fill_repeat(cand->ha_pass, sizeof(cand->ha_pass) - 1, '"');
    cand->light.power = false;
    cand->light.mode = PD_MODE_MANUAL;
    cand->light.brightness = 11;
    cand->light.reverse = true;
    cand->light.standby_min = 0;
    cand->light.finish_hold_min = 16;
    cand->light.finish_until_next = true;
    cand->light.led_count = 40;
    cand->light.color_order = PD_ORDER_RGB;
    cand->light.current_ma = 900;
    cand->light.idle_music = true;
    bloat_profile(&cand->light.manual);
    cand->light.music.fx = PD_MFX_BEAT;
    cand->light.music.color.r = 0x01; cand->light.music.color.g = 0x02; cand->light.music.color.b = 0x03;
    cand->light.music.palette = PD_MPAL_RAINBOW;
    cand->light.music.brightness = 11;
    cand->light.music.speed = 12;
    cand->light.music.sensitivity = 13;
    for (st = 0; st < PD_ST_COUNT; st++) {
        bloat_profile(&cand->light.state[st]);
    }
    return true;
}

// Test justification. Contract: pd.h "Settings": every write path refuses a record larger than PD_RECORD_MAX with
// ESP_ERR_INVALID_SIZE and changes nothing. Defect that fails the test: a typed update that skips the size check and
// commits the oversized record to memory, or a flash write of it. The candidate is measured with the serializer
// first, so the refusal is asserted only for a record that really exceeds the limit; the limit is the literal 2048
// of this build, so a production limit that shrinks cannot pass the fit check. No stronger test: the JSON-patch
// path already checks the size, so only the typed path reaches the store without one.
static void test_typed_update_size_limit(void) {
    pd_settings_t cand;       /* Candidate measured before the refusal. */
    char *rec;                /* Serialized candidate. */
    pd_settings_t before, after; /* Record before and after the refusal. */
    char *stored_before, *stored_after; /* Flash record before and after the refusal. */
    uint32_t version;         /* Version before the refusal. */
    uint32_t mask = 7;        /* Changed groups. */
    char err[96];             /* Mutator error, unused by this mutator. */
    int writes;               /* Flash writes before the refusal. */
    const char *flash;        /* Flash record text. */

    fresh_settings();
    pd_settings_get(&cand);
    CHECK(mutate_oversize(&cand, NULL, err, sizeof(err)));
    rec = serialize_record(&cand);
    CHECK(rec != NULL);
    printf("oversized typed record: %zu bytes (limit 2048)\n", strlen(rec));
    CHECK(strlen(rec) >= 2048u);
    free(rec);
    pd_settings_get(&before);
    version = pd_settings_version();
    writes = fake_nvs_writes;
    g_cb_count = 0;
    flash = fake_nvs_text("psfw");
    stored_before = flash != NULL ? strdup(flash) : NULL;
    CHECK(pd_settings_try_update(mutate_oversize, NULL, &mask) == ESP_ERR_INVALID_SIZE);
    CHECK(mask == 0);
    CHECK(g_cb_count == 0 && pd_settings_version() == version && fake_nvs_writes == writes);
    pd_settings_get(&after);
    CHECK(same_settings(&before, &after));
    flash = fake_nvs_text("psfw");
    stored_after = flash != NULL ? strdup(flash) : NULL;
    CHECK((stored_before == NULL && stored_after == NULL) ||
          (stored_before != NULL && stored_after != NULL && !strcmp(stored_before, stored_after)));
    free(stored_before);
    free(stored_after);
}

// A stored record in the full document shape that an older firmware wrote, with every core and light member present.
// The values are literals; test_full_record asserts them after the load, so neither the writer nor the parser of this
// tree supplies the expected settings. The stored serial is lower case to pin the upper-case rule of the load path.
static const char *FROZEN_FULL_RECORD =
"{\"version\":1,"
"\"device\":{\"hostname\":\"full-1\",\"lang\":\"zh\",\"setup_done\":true},"
"\"wifi\":{\"ssid\":\"Home\",\"password\":\"hunter2hunter2\",\"ap_mode\":\"always\",\"ap_ssid\":\"HotSpot\","
"\"ap_password\":\"hotspot99\",\"ap_ip\":\"10.2.3.4\"},"
"\"ha\":{\"enabled\":true,\"host\":\"mqtt.lan\",\"port\":8883,\"user\":\"broker\",\"password\":\"pw\","
"\"discovery\":false},"
"\"source\":\"ha\","
"\"printer\":{\"name\":\"X1\",\"serial\":\"01p00a\",\"ip\":\"192.168.1.9\",\"access_code\":\"12345678\","
"\"model\":\"X1C\",\"auto_address\":false},"
"\"light\":{\"power\":false,\"mode\":\"printer\",\"brightness\":66,\"reverse\":true,\"standby_min\":0,"
"\"finish_hold_min\":240,\"led_count\":40,\"color_order\":\"RGB\",\"current_ma\":900,"
"\"manual\":{\"effect\":\"rainbow\",\"color\":\"#102030\",\"brightness\":70,\"speed\":60,\"fill\":true,"
"\"speed_fan\":true,\"rest\":\"#405060\"},"
"\"music\":{\"effect\":\"rings\",\"color\":\"#203040\",\"palette\":\"beat\",\"brightness\":80,"
"\"speed\":30,\"sensitivity\":90},"
"\"idle_music\":true,"
"\"states\":{"
"\"idle\":{\"effect\":\"strobe\",\"color\":\"#010203\",\"brightness\":10,\"speed\":11,\"fill\":true,\"speed_fan\":true,\"rest\":\"#040506\"},"
"\"preparing\":{\"effect\":\"wave\",\"color\":\"#0a0b0c\",\"brightness\":20,\"speed\":12,\"fill\":true,\"speed_fan\":false,\"rest\":\"#0d0e0f\"},"
"\"heating\":{\"effect\":\"temperature\",\"color\":\"#111213\",\"brightness\":30,\"speed\":13,\"fill\":false,\"speed_fan\":true,\"rest\":\"#141516\"},"
"\"printing\":{\"effect\":\"static\",\"color\":\"#171819\",\"brightness\":40,\"speed\":14,\"fill\":true,\"speed_fan\":false,\"rest\":\"#1a1b1c\"},"
"\"paused\":{\"effect\":\"breathing\",\"color\":\"#1d1e1f\",\"brightness\":50,\"speed\":15,\"fill\":false,\"speed_fan\":true,\"rest\":\"#202122\"},"
"\"finished\":{\"effect\":\"color_cycle\",\"color\":\"#232425\",\"brightness\":60,\"speed\":16,\"fill\":true,\"speed_fan\":false,\"rest\":\"#262728\"},"
"\"error\":{\"effect\":\"marquee\",\"color\":\"#292a2b\",\"brightness\":100,\"speed\":17,\"fill\":false,\"speed_fan\":true,\"rest\":\"#2c2d2e\"}}}}";

// Test justification. Contract: docs/API.md "Settings document" and the load rule: a stored record in the full
// document shape loads every member. Defect that fails the test: a member that the load path drops, a section that the
// load path refuses, or a stored serial that is not upper case. The fixture is a frozen literal record, so a
// coordinated change of the writer and the parser cannot keep the test green. No stronger test: no other case loads a
// stored record with every core and light member present.
static void test_full_record(void) {
    pd_settings_t s;

    CHECK(pd_settings_factory_reset() == ESP_OK);
    store_raw(FROZEN_FULL_RECORD);
    reboot();
    pd_settings_get(&s);
    CHECK(!strcmp(s.hostname, "full-1") && !strcmp(s.lang, "zh") && s.setup_done);
    CHECK(!strcmp(s.sta_ssid, "Home") && !strcmp(s.sta_pass, "hunter2hunter2") && s.ap_mode == PD_AP_ALWAYS);
    CHECK(!strcmp(s.ap_ssid, "HotSpot") && !strcmp(s.ap_pass, "hotspot99") && !strcmp(s.ap_ip, "10.2.3.4"));
    CHECK(s.ha_enabled && !s.ha_discovery && s.ha_port == 8883 && !strcmp(s.ha_host, "mqtt.lan") &&
          !strcmp(s.ha_user, "broker") && !strcmp(s.ha_pass, "pw"));
    CHECK(s.printer.source == PD_SRC_HA && !s.printer.auto_address);
    CHECK(!strcmp(s.printer.pr_name, "X1") && !strcmp(s.printer.pr_serial, "01P00A") &&
          !strcmp(s.printer.pr_ip, "192.168.1.9") && !strcmp(s.printer.pr_code, "12345678") &&
          !strcmp(s.printer.pr_model, "X1C"));
    CHECK(!s.light.power && s.light.mode == PD_MODE_PRINTER && s.light.brightness == 66 && s.light.reverse &&
          s.light.standby_min == 0 && s.light.finish_hold_min == 240 && s.light.led_count == 40 &&
          s.light.color_order == PD_ORDER_RGB && s.light.current_ma == 900);
    CHECK(s.light.manual.fx == PD_FX_RAINBOW && s.light.manual.color.r == 0x10 && s.light.manual.color.g == 0x20 &&
          s.light.manual.color.b == 0x30 && s.light.manual.brightness == 70 && s.light.manual.speed == 60 &&
          s.light.manual.fill && s.light.manual.speed_fan && s.light.manual.rest.r == 0x40 &&
          s.light.manual.rest.g == 0x50 && s.light.manual.rest.b == 0x60);
    CHECK(s.light.music.fx == PD_MFX_RINGS && s.light.music.color.r == 0x20 && s.light.music.color.g == 0x30 &&
          s.light.music.color.b == 0x40 && s.light.music.palette == PD_MPAL_BEAT && s.light.music.brightness == 80 &&
          s.light.music.speed == 30 && s.light.music.sensitivity == 90 && s.light.idle_music);
    CHECK(s.light.state[PD_ST_IDLE].fx == PD_FX_STROBE && s.light.state[PD_ST_IDLE].brightness == 10 &&
          s.light.state[PD_ST_IDLE].speed == 11 && s.light.state[PD_ST_IDLE].speed_fan);
    CHECK(s.light.state[PD_ST_PREPARING].fx == PD_FX_WAVE && s.light.state[PD_ST_PREPARING].speed == 12 &&
          !s.light.state[PD_ST_PREPARING].speed_fan);
    CHECK(s.light.state[PD_ST_HEATING].fx == PD_FX_TEMPERATURE && s.light.state[PD_ST_HEATING].brightness == 30 &&
          s.light.state[PD_ST_HEATING].speed == 13 && s.light.state[PD_ST_HEATING].speed_fan);
    CHECK(s.light.state[PD_ST_PRINTING].fx == PD_FX_STATIC && s.light.state[PD_ST_PRINTING].speed == 14 &&
          s.light.state[PD_ST_PRINTING].fill);
    CHECK(s.light.state[PD_ST_PAUSED].fx == PD_FX_BREATHING && s.light.state[PD_ST_PAUSED].speed == 15 &&
          s.light.state[PD_ST_PAUSED].speed_fan);
    CHECK(s.light.state[PD_ST_FINISHED].fx == PD_FX_COLOR_CYCLE && s.light.state[PD_ST_FINISHED].speed == 16 &&
          s.light.state[PD_ST_FINISHED].fill);
    CHECK(s.light.state[PD_ST_ERROR].fx == PD_FX_MARQUEE && s.light.state[PD_ST_ERROR].brightness == 100 &&
          s.light.state[PD_ST_ERROR].speed == 17 && !s.light.state[PD_ST_ERROR].fill);
}

// A stored record from before the music palette and light.idle_music members existed.
// test_old_record_without_new_fields asserts its literal values and the defaults of the absent members.
static const char *FROZEN_OLD_RECORD =
"{\"version\":1,\"device\":{\"hostname\":\"old-one\"},\"wifi\":{\"ssid\":\"OldNet\"},"
"\"light\":{\"brightness\":63,\"music\":{\"effect\":\"flow\",\"color\":\"#123456\",\"brightness\":40}}}";

// Test justification. Contract: docs/API.md "Settings document": an older record without light.music.palette and
// light.idle_music loads, the absent members take their defaults, and every other member applies. Defect that fails the
// test: a load that refuses the old record, or that keeps a default in place of a stored value. The fixture is a frozen
// literal record with literal expected values, so a coordinated change of the writer and the parser cannot keep the
// test green. No stronger test: test_full_record loads the current shape only.
static void test_old_record_without_new_fields(void) {
    pd_settings_t s;

    CHECK(pd_settings_factory_reset() == ESP_OK);
    store_raw(FROZEN_OLD_RECORD);
    reboot();
    pd_settings_get(&s);
    CHECK(!strcmp(s.hostname, "old-one") && !strcmp(s.sta_ssid, "OldNet"));
    CHECK(s.light.brightness == 63);
    CHECK(s.light.music.fx == PD_MFX_FLOW && s.light.music.color.r == 0x12 && s.light.music.color.g == 0x34 &&
          s.light.music.color.b == 0x56 && s.light.music.brightness == 40);
    // The absent members take their legacy stored-record defaults.
    CHECK(s.light.music.palette == PD_MPAL_FIXED && !s.light.idle_music);
    CHECK(s.light.music.speed == 50 && s.light.music.sensitivity == 50);
    CHECK(s.light.manual.fx == PD_FX_STATIC && s.light.led_count == 25 && s.light.brightness == 63);
}

// A stored record from before the light state `heating` existed, with non-default siblings.
static const char *FROZEN_NO_HEATING_RECORD =
"{\"version\":1,\"light\":{\"states\":{\"idle\":{\"brightness\":33},\"preparing\":{\"speed\":77},"
"\"printing\":{\"speed\":61,\"fill\":true},\"paused\":{\"fill\":true}}}}";

// Light state `heating` (firmware 0.7.0).
//
// Justification. The contract is docs/API.md: the light states are idle, preparing, heating, printing,
// paused, finished, error in that wire order, and a pre-Lagoon stored record without `heating` loads the legacy
// thermometer profile (#ffb000, brightness 70, speed 50, no fill, rest #000000). The plausible defects are a state
// inserted at the wrong enum slot (every later profile shifts on the wire), a name table that is one
// entry short, a frozen stored record from before 0.7.0 that fails to load or loses the other profiles because
// "heating" is absent, and a patch of the new state that is not validated or not persisted. The fixture is a literal
// record and the expected profiles are literals, so neither the writer nor the parser supplies the expected values.
// test_full_record covers the current shape only. The refused effect is checked by the unchanged heating profile, not
// by its text, because the message is not a stable value.
static void test_heating_state(void) {
    pd_settings_t s; char err[128]; uint32_t mask = 0;
    pd_state_id_t id = PD_ST_IDLE;
    // Order and names.
    CHECK(PD_ST_HEATING == PD_ST_PREPARING + 1 && PD_ST_PRINTING == PD_ST_HEATING + 1 && PD_ST_COUNT == 7);
    CHECK(!strcmp(pd_state_name(PD_ST_HEATING), "heating"));
    CHECK(pd_state_parse("heating", &id) && id == PD_ST_HEATING);
    // A stored record without "heating" loads the legacy heating profile and keeps every other profile.
    CHECK(pd_settings_factory_reset() == ESP_OK);
    store_raw(FROZEN_NO_HEATING_RECORD);
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.state[PD_ST_IDLE].brightness == 33 && s.light.state[PD_ST_PREPARING].speed == 77 &&
          s.light.state[PD_ST_PRINTING].speed == 61 && s.light.state[PD_ST_PRINTING].fill &&
          s.light.state[PD_ST_PAUSED].fill);
    CHECK(s.light.state[PD_ST_HEATING].fx == PD_FX_THERMOMETER && s.light.state[PD_ST_HEATING].color.r == 0xff &&
          s.light.state[PD_ST_HEATING].color.g == 0xb0 && s.light.state[PD_ST_HEATING].color.b == 0x00 &&
          s.light.state[PD_ST_HEATING].brightness == 70 && s.light.state[PD_ST_HEATING].speed == 50 &&
          !s.light.state[PD_ST_HEATING].fill && s.light.state[PD_ST_HEATING].rest.r == 0x00 &&
          s.light.state[PD_ST_HEATING].rest.g == 0x00 && s.light.state[PD_ST_HEATING].rest.b == 0x00);
    // The unstored profiles keep their legacy stored-record defaults.
    CHECK(s.light.state[PD_ST_FINISHED].fx == PD_FX_STATIC && s.light.state[PD_ST_FINISHED].brightness == 80 &&
          s.light.state[PD_ST_ERROR].fx == PD_FX_BREATHING && s.light.state[PD_ST_ERROR].brightness == 100);
    // A patch of the new state is validated, applied, and survives a reboot.
    CHECK(apply("{\"light\":{\"states\":{\"heating\":{\"effect\":\"nope\"}}}}", true, &mask, err, sizeof(err)) != ESP_OK);
    CHECK(mask == 0 && err[0] != '\0');
    pd_settings_get(&s);
    CHECK(s.light.state[PD_ST_HEATING].fx == PD_FX_THERMOMETER);
    CHECK(apply("{\"light\":{\"states\":{\"heating\":{\"effect\":\"temperature\",\"speed\":20}}}}", true, &mask, err,
                sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.state[PD_ST_HEATING].fx == PD_FX_TEMPERATURE && s.light.state[PD_ST_HEATING].speed == 20 &&
          s.light.state[PD_ST_PREPARING].speed == 77 && s.light.state[PD_ST_PRINTING].speed == 61);
}

// Resets the flash and the settings, then sets the source and mode through the public patch.
static void rules_setup(const char *source, const char *mode) {
    char doc[160]; char err[96]; uint32_t mask = 0;
    CHECK(pd_settings_factory_reset() == ESP_OK);
    reboot();
    if (mode != NULL) snprintf(doc, sizeof(doc), "{\"source\":\"%s\",\"light\":{\"mode\":\"%s\"}}", source, mode);
    else snprintf(doc, sizeof(doc), "{\"source\":\"%s\"}", source);
    CHECK(apply(doc, true, &mask, err, sizeof(err)) == ESP_OK);
}

// Applies a patch that the rules refuse. Nothing may change: no change mask, no callback, no flash write, and
// the same export. The refusal text is not a stable value, so only its presence is checked.
static void refused(const char *patch) {
    char err[96]; uint32_t mask = 7; char *before, *after; uint32_t v = pd_settings_version(); int w = fake_nvs_writes;
    before = json_now(true);
    g_cb_count = 0;
    CHECK(apply(patch, true, &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
    CHECK(err[0] != '\0');
    CHECK(mask == 0 && g_cb_count == 0 && pd_settings_version() == v && fake_nvs_writes == w);
    after = json_now(true);
    CHECK(!strcmp(before, after));
    free(before); free(after);
}

// Applies a valid patch and checks the resulting source and mode.
static void accepted(const char *patch, pd_source_t src, pd_mode_t mode) {
    char err[96]; uint32_t mask = 0; pd_settings_t s;
    CHECK(apply(patch, true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&s);
    CHECK(s.printer.source == src && s.light.mode == mode);
}

// Test justification. Contract: docs/API.md "Source and mode rules", the pair table.
// Defect that fails the test: source ddp accepts printer or music (a check that treats ddp like none), a refused
// patch changes a field, reports a change, writes flash, or calls the change hook, or an explicit printer or music
// mode in a patch that changes the source to ddp is overridden by the source-change rule.
// No stronger test: the existing pair cases cover only none, bambu, and ha, so no test reaches the ddp branch.
static void test_mode_pairs(void) {
    // Valid pairs.
    rules_setup("bambu", "printer");
    accepted("{\"light\":{\"mode\":\"printer\"}}", PD_SRC_BAMBU, PD_MODE_PRINTER);
    rules_setup("ha", "printer");
    accepted("{\"light\":{\"brightness\":20}}", PD_SRC_HA, PD_MODE_PRINTER);
    rules_setup("none", "manual");
    accepted("{\"light\":{\"mode\":\"music\"}}", PD_SRC_NONE, PD_MODE_MUSIC);
    accepted("{\"light\":{\"mode\":\"manual\"}}", PD_SRC_NONE, PD_MODE_MANUAL);
    // Invalid pairs on each source: a refusal, and no change at all.
    rules_setup("bambu", NULL);
    refused("{\"light\":{\"mode\":\"manual\"}}");
    refused("{\"light\":{\"mode\":\"music\"}}");
    refused("{\"light\":{\"brightness\":7,\"mode\":\"manual\"}}");
    refused("{\"source\":\"ha\",\"light\":{\"mode\":\"music\"}}");
    refused("{\"source\":\"none\",\"light\":{\"mode\":\"printer\"},\"wifi\":{\"ssid\":\"X\"}}");
    rules_setup("ha", NULL);
    refused("{\"light\":{\"mode\":\"manual\",\"idle_music\":true}}");
    rules_setup("none", "manual");
    refused("{\"light\":{\"mode\":\"printer\"}}");
    refused("{\"light\":{\"mode\":\"printer\",\"brightness\":9}}");
    refused("{\"source\":\"none\",\"light\":{\"mode\":\"printer\"}}");
    rules_setup("none", "music");
    refused("{\"light\":{\"mode\":\"printer\"}}");
    // Source ddp allows only manual.
    rules_setup("ddp", NULL);
    accepted("{\"light\":{\"mode\":\"manual\"}}", PD_SRC_DDP, PD_MODE_MANUAL);
    refused("{\"light\":{\"mode\":\"printer\"}}");
    refused("{\"light\":{\"mode\":\"music\"}}");
    rules_setup("none", "music");
    refused("{\"source\":\"ddp\",\"light\":{\"mode\":\"printer\"}}");
    rules_setup("bambu", NULL);
    refused("{\"source\":\"ddp\",\"light\":{\"mode\":\"music\"}}");
}

// Test justification. Contract: docs/API.md "Source and mode rules", the source-change rule for ddp. Defect that
// fails the test: a change from none with music to ddp keeps music (the old none rule), a change from a printer
// source keeps printer, a change back to a printer source keeps manual, the change mask lacks PD_CHG_SOURCE so the
// printer module never starts the receiver, or the mode is not saved. No stronger test: the existing cases never
// set ddp, so they cannot see the ddp branch of the rule.
static void test_source_change(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s;
    // Printer to none: manual. The report names the source and the light.
    rules_setup("bambu", NULL);
    CHECK(apply("{\"source\":\"none\"}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == (PD_CHG_SOURCE | PD_CHG_LIGHT));
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_NONE && s.light.mode == PD_MODE_MANUAL);
    // None to a printer source: printer.
    accepted("{\"source\":\"ha\"}", PD_SRC_HA, PD_MODE_PRINTER);
    accepted("{\"source\":\"none\"}", PD_SRC_NONE, PD_MODE_MANUAL);
    accepted("{\"source\":\"bambu\"}", PD_SRC_BAMBU, PD_MODE_PRINTER);
    // Printer source to the other one: printer stays, and idle_music stays.
    accepted("{\"light\":{\"idle_music\":true}}", PD_SRC_BAMBU, PD_MODE_PRINTER);
    accepted("{\"source\":\"ha\"}", PD_SRC_HA, PD_MODE_PRINTER);
    pd_settings_get(&s);
    CHECK(s.light.idle_music);
    // Connected to none from printer: manual, and idle_music stays as it was.
    accepted("{\"source\":\"none\"}", PD_SRC_NONE, PD_MODE_MANUAL);
    pd_settings_get(&s);
    CHECK(s.light.idle_music);
    // Music stays music when the source stays none, also when the patch repeats the source.
    accepted("{\"light\":{\"mode\":\"music\"}}", PD_SRC_NONE, PD_MODE_MUSIC);
    CHECK(apply("{\"source\":\"none\"}", true, &mask, err, sizeof(err)) == ESP_OK && mask == 0);
    pd_settings_get(&s);
    CHECK(s.light.mode == PD_MODE_MUSIC);
    // Music to a printer source: printer, and idle_music is not changed by the rule.
    rules_setup("none", "music");
    accepted("{\"source\":\"bambu\"}", PD_SRC_BAMBU, PD_MODE_PRINTER);
    pd_settings_get(&s);
    CHECK(!s.light.idle_music);
    rules_setup("none", "music");
    accepted("{\"light\":{\"idle_music\":true}}", PD_SRC_NONE, PD_MODE_MUSIC);
    accepted("{\"source\":\"ha\"}", PD_SRC_HA, PD_MODE_PRINTER);
    pd_settings_get(&s);
    CHECK(s.light.idle_music);
    // A patch that names the mode wins over the rule when the pair is valid.
    rules_setup("bambu", NULL);
    accepted("{\"source\":\"none\",\"light\":{\"mode\":\"music\"}}", PD_SRC_NONE, PD_MODE_MUSIC);
    accepted("{\"source\":\"ha\",\"light\":{\"mode\":\"printer\"}}", PD_SRC_HA, PD_MODE_PRINTER);
    // A patch that changes the source and sets idle_music applies both.
    accepted("{\"source\":\"none\",\"light\":{\"idle_music\":false}}", PD_SRC_NONE, PD_MODE_MANUAL);
    // The mode survives a reboot.
    accepted("{\"light\":{\"mode\":\"music\"}}", PD_SRC_NONE, PD_MODE_MUSIC);
    reboot();
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_NONE && s.light.mode == PD_MODE_MUSIC);
    // None with music to ddp: manual, not music. The report names the source, which starts the receiver.
    rules_setup("none", "music");
    CHECK(apply("{\"source\":\"ddp\"}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK((mask & PD_CHG_SOURCE) != 0);
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_DDP && s.light.mode == PD_MODE_MANUAL);
    reboot();
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_DDP && s.light.mode == PD_MODE_MANUAL);
    // Printer source to ddp: manual. Ddp back to a printer source: printer.
    rules_setup("bambu", NULL);
    accepted("{\"source\":\"ddp\"}", PD_SRC_DDP, PD_MODE_MANUAL);
    accepted("{\"source\":\"ha\"}", PD_SRC_HA, PD_MODE_PRINTER);
}

// Stores a fresh record with device.setup_done and a source in one patch, for each source, and checks that the record
// and the derived mode survive a reboot.
// Test justification. Contract: docs/API.md "Source and mode rules" and pd.h "Settings": one patch may hold members of
// different groups and applies them together on a factory-fresh record. Defect that fails the test: a patch that holds
// a device and a source member is refused, or the source-change rule gives the wrong mode on a fresh record. No
// stronger test: the source and device patches are sent separately everywhere else, so only this case proves that the
// store applies them together. The setup wizard writes device.setup_done in its own request after the source, a
// sequence this combined patch does not model.
static void test_fresh_record_combined_patch(void) {
    static const char *const names[4] = {"none", "bambu", "ha", "ddp"};
    static const pd_source_t srcs[4] = {PD_SRC_NONE, PD_SRC_BAMBU, PD_SRC_HA, PD_SRC_DDP};
    int i;
    // The first-run page patches the source on a factory-fresh record, with other fields beside it.
    for (i = 0; i < 4; i++) {
        char doc[160]; char err[96]; uint32_t mask = 0; pd_settings_t s;
        CHECK(pd_settings_factory_reset() == ESP_OK);
        reboot();
        snprintf(doc, sizeof(doc), "{\"device\":{\"setup_done\":true},\"source\":\"%s\"}", names[i]);
        CHECK(apply(doc, true, &mask, err, sizeof(err)) == ESP_OK);
        pd_settings_get(&s);
        CHECK(s.printer.source == srcs[i] && s.setup_done);
        CHECK(s.light.mode == ((srcs[i] == PD_SRC_NONE || srcs[i] == PD_SRC_DDP) ? PD_MODE_MANUAL : PD_MODE_PRINTER));
        reboot();
        pd_settings_get(&s);
        CHECK(s.printer.source == srcs[i] && s.setup_done);
        CHECK(s.light.mode == ((srcs[i] == PD_SRC_NONE || srcs[i] == PD_SRC_DDP) ? PD_MODE_MANUAL : PD_MODE_PRINTER));
    }
}

// Stores a record, loads it, and returns the settings. *writes is the number of flash writes of the load.
static void load_stored(const char *doc, pd_settings_t *s, int *writes) {
    int w;
    CHECK(pd_settings_factory_reset() == ESP_OK);
    store_raw(doc);
    w = fake_nvs_writes;
    reboot();
    *writes = fake_nvs_writes - w;
    pd_settings_get(s);
}

// Test justification. Contract: docs/API.md "Source and mode rules", the migration at load. Defect that fails the
// test: a stored ddp record with printer, music, or no mode loads with that mode, the migrated record is not saved
// once, the migration runs again at each boot, or a valid ddp/manual record is rewritten. No stronger test: the
// existing cases name no ddp record, and the load path has its own migration function that only these cases reach.
static void test_migration(void) {
    pd_settings_t s; int w; char *rec;
    // Printer source with music: printer with idle music on.
    load_stored("{\"version\":1,\"source\":\"bambu\",\"light\":{\"mode\":\"music\"}}", &s, &w);
    CHECK(s.printer.source == PD_SRC_BAMBU && s.light.mode == PD_MODE_PRINTER && s.light.idle_music && w == 1);
    rec = strdup(fake_nvs_text("psfw"));
    CHECK(strstr(rec, "\"mode\"") == NULL && strstr(rec, "\"idle_music\":true") != NULL);
    free(rec);
    // The migrated record loads without another write, on the boot right after the migration.
    w = fake_nvs_writes;
    reboot();
    CHECK(fake_nvs_writes == w);
    pd_settings_get(&s);
    CHECK(s.light.mode == PD_MODE_PRINTER && s.light.idle_music);
    w = fake_nvs_writes; reboot(); CHECK(fake_nvs_writes == w);
    // Home Assistant source with music, and idle music already set.
    load_stored("{\"version\":1,\"source\":\"ha\",\"light\":{\"mode\":\"music\",\"idle_music\":true}}", &s, &w);
    CHECK(s.printer.source == PD_SRC_HA && s.light.mode == PD_MODE_PRINTER && s.light.idle_music && w == 1);
    // Printer source with manual: printer, and idle_music stays off.
    load_stored("{\"version\":1,\"source\":\"ha\",\"light\":{\"mode\":\"manual\"}}", &s, &w);
    CHECK(s.light.mode == PD_MODE_PRINTER && !s.light.idle_music && w == 1);
    rec = strdup(fake_nvs_text("psfw"));
    CHECK(strstr(rec, "\"mode\"") == NULL);
    free(rec);
    // The default mode is printer, so a record with source none and no mode gets manual.
    load_stored("{\"version\":1,\"source\":\"none\"}", &s, &w);
    CHECK(s.printer.source == PD_SRC_NONE && s.light.mode == PD_MODE_MANUAL && w == 1);
    rec = strdup(fake_nvs_text("psfw"));
    CHECK(strstr(rec, "\"mode\":\"manual\"") != NULL);
    free(rec);
    w = fake_nvs_writes; reboot(); CHECK(fake_nvs_writes == w);
    // Source none with an explicit printer mode: manual.
    load_stored("{\"version\":1,\"source\":\"none\",\"light\":{\"mode\":\"printer\"}}", &s, &w);
    CHECK(s.light.mode == PD_MODE_MANUAL && w == 1);
    // Valid pairs are not migrated and cause no write.
    load_stored("{\"version\":1,\"source\":\"none\",\"light\":{\"mode\":\"music\"}}", &s, &w);
    CHECK(s.light.mode == PD_MODE_MUSIC && w == 0);
    load_stored("{\"version\":1,\"source\":\"none\",\"light\":{\"mode\":\"manual\"}}", &s, &w);
    CHECK(s.light.mode == PD_MODE_MANUAL && w == 0);
    load_stored("{\"version\":1,\"source\":\"bambu\"}", &s, &w);
    CHECK(s.light.mode == PD_MODE_PRINTER && !s.light.idle_music && w == 0);
    load_stored("{\"version\":1}", &s, &w);
    CHECK(s.light.mode == PD_MODE_PRINTER && w == 0);
    // Source ddp with printer, music, or no mode: manual, saved once, and loaded again without a write.
    load_stored("{\"version\":1,\"source\":\"ddp\",\"light\":{\"mode\":\"printer\"}}", &s, &w);
    CHECK(s.printer.source == PD_SRC_DDP && s.light.mode == PD_MODE_MANUAL && w == 1);
    rec = strdup(fake_nvs_text("psfw"));
    CHECK(strstr(rec, "\"source\":\"ddp\"") != NULL && strstr(rec, "\"mode\":\"manual\"") != NULL);
    free(rec);
    w = fake_nvs_writes; reboot(); CHECK(fake_nvs_writes == w);
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_DDP && s.light.mode == PD_MODE_MANUAL);
    load_stored("{\"version\":1,\"source\":\"ddp\",\"light\":{\"mode\":\"music\"}}", &s, &w);
    CHECK(s.printer.source == PD_SRC_DDP && s.light.mode == PD_MODE_MANUAL && w == 1);
    load_stored("{\"version\":1,\"source\":\"ddp\"}", &s, &w);
    CHECK(s.printer.source == PD_SRC_DDP && s.light.mode == PD_MODE_MANUAL && w == 1);
    load_stored("{\"version\":1,\"source\":\"ddp\",\"light\":{\"mode\":\"manual\"}}", &s, &w);
    CHECK(s.printer.source == PD_SRC_DDP && s.light.mode == PD_MODE_MANUAL && w == 0);
    // A failed migration write keeps the migrated settings and retries at the next flush.
    CHECK(pd_settings_factory_reset() == ESP_OK);
    store_raw("{\"version\":1,\"source\":\"bambu\",\"light\":{\"mode\":\"music\"}}");
    fake_nvs_fail_write = 1;
    reboot();
    fake_nvs_fail_write = 0;
    pd_settings_get(&s);
    CHECK(s.light.mode == PD_MODE_PRINTER && s.light.idle_music && s_dirty);
    w = fake_nvs_writes;
    CHECK(pd_settings_flush() == ESP_OK);
    CHECK(fake_nvs_writes == w + 1 && !s_dirty);
    // The retry saved the migrated record itself: no mode member and idle music on.
    rec = strdup(fake_nvs_text("psfw"));
    CHECK(rec != NULL);
    CHECK(strstr(rec, "\"mode\"") == NULL && strstr(rec, "\"idle_music\":true") != NULL);
    free(rec);
    w = fake_nvs_writes;
    reboot();
    CHECK(fake_nvs_writes == w);
    pd_settings_get(&s);
    CHECK(s.light.mode == PD_MODE_PRINTER && s.light.idle_music);
}

// Test justification. Contract: docs/API.md "Source and mode rules", the reset lighting rule. Defect that fails the
// test: a lighting reset with source ddp sets printer (the default mode), which the next load then migrates; a reset
// keeps a stale profile, mode, or Wi-Fi setting; or the source or the manual mode is lost after a reboot. No stronger
// test: this is the only case that resets the light from source none, from a printer source, and from ddp, and it owns
// the whole reset field set; test_printer_ip_rules does not reset the light.
static void test_reset_lighting_rule(void) {
    char err[96]; uint32_t mask = 0; pd_settings_t s;
    // Source none: reset restores every light default and keeps the Wi-Fi setting.
    rules_setup("none", "music");
    CHECK(apply("{\"light\":{\"brightness\":12,\"reverse\":true,\"led_count\":40,\"idle_music\":true,"
                "\"music\":{\"effect\":\"level\",\"palette\":\"rainbow\",\"color\":\"#ff0000\","
                "\"brightness\":5,\"speed\":5,\"sensitivity\":100},\"manual\":{\"speed\":5}},"
                "\"wifi\":{\"ssid\":\"Keep\"}}", true, &mask, err, sizeof(err)) == ESP_OK);
    g_cb_count = 0;
    CHECK(pd_settings_reset_lighting() == ESP_OK);
    CHECK(g_cb_count == 1 && g_cb_mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_NONE && s.light.mode == PD_MODE_MANUAL && s.light.brightness == 50);
    CHECK(!s.light.reverse && s.light.led_count == 25 && !s.light.idle_music && s.light.manual.speed == 50);
    CHECK(s.light.music.fx == PD_MFX_PULSE && s.light.music.color.r == 0x00 && s.light.music.color.g == 0xb0 &&
          s.light.music.color.b == 0xff && s.light.music.palette == PD_MPAL_FIXED && s.light.music.brightness == 100 &&
          s.light.music.speed == 50 && s.light.music.sensitivity == 50);
    CHECK(!strcmp(s.sta_ssid, "Keep")); /* A lighting reset does not touch the Wi-Fi settings. */
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.mode == PD_MODE_MANUAL);
    // A second reset changes nothing.
    g_cb_count = 0;
    CHECK(pd_settings_reset_lighting() == ESP_OK && g_cb_count == 0);
    // A printer source: reset gives printer.
    rules_setup("ha", NULL);
    CHECK(apply("{\"light\":{\"brightness\":12,\"idle_music\":true}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(pd_settings_reset_lighting() == ESP_OK);
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_HA && s.light.mode == PD_MODE_PRINTER && s.light.brightness == 50 && !s.light.idle_music);
    // Source ddp: reset gives manual and keeps the source.
    rules_setup("ddp", NULL);
    CHECK(apply("{\"light\":{\"brightness\":12,\"idle_music\":true,\"manual\":{\"speed\":5}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    g_cb_count = 0;
    CHECK(pd_settings_reset_lighting() == ESP_OK);
    CHECK(g_cb_count == 1 && g_cb_mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_DDP && s.light.mode == PD_MODE_MANUAL && s.light.brightness == 50 && !s.light.idle_music && s.light.manual.speed == 50);
    reboot();
    pd_settings_get(&s);
    CHECK(s.printer.source == PD_SRC_DDP && s.light.mode == PD_MODE_MANUAL);
    // Source none with the default mode from a factory-fresh record cannot occur, but a reset on none from manual keeps a valid pair.
    rules_setup("none", "manual");
    CHECK(pd_settings_reset_lighting() == ESP_OK);
    pd_settings_get(&s);
    CHECK(s.light.mode == PD_MODE_MANUAL);
}

// Test justification. Contract: docs/API.md "Source and mode rules" (stored record of source ddp) and pd.h
// "Settings": load(store(s)) equals s for every field. Defect that fails the test: a field that the sparse record
// drops, a wire name that serializes to another value, or a valid ddp/manual record that the load path migrates or
// rejects. The candidate and its expected values come from the generator, not from the serializer: the serializer only
// encodes the patch document, so an omission there fails the equality check instead of shrinking the draw. No stronger
// test: the explicit migration cases load only hand-written records of ddp, and the maximum string lengths are covered
// by test_max_strings_record.
static void test_sparse_property(void) {
    int iter;
    char err[128];
    // Store and load many random settings: load(store(s)) must equal s for every field.
    g_rng = 0x9e3779b9u;
    for (iter = 0; iter < 120; iter++) { // 120 keeps the test under its 50 ms target with the sanitizers.
        pd_settings_t cand, now, loaded;
        char *doc, *stored;
        uint32_t mask = 0;
        rnd_storable_settings(&cand);
        doc = full_document(&cand);
        if (apply(doc, true, &mask, err, sizeof(err)) != ESP_OK) {
            printf("iteration %d: %s\ndocument: %s\n", iter, err, doc);
            CHECK(0);
        }
        pd_settings_get(&now);
        if (!same_settings(&cand, &now)) {
            printf("iteration %d: the applied settings differ from the candidate\n", iter);
            CHECK(0);
        }
        stored = strdup(fake_nvs_text("psfw"));
        CHECK(stored != NULL);
        free(doc);
        reboot();
        pd_settings_get(&loaded);
        if (!same_settings(&cand, &loaded)) {
            printf("iteration %d: the stored record does not load back\nrecord: %s\n", iter, stored);
            CHECK(0);
        }
        free(stored);
    }
    printf("property test: 120 random settings stored and loaded\n");
}

/* Wire names of the effects in the contract order of docs/API.md "profile effect". The index is the wire value. */
static const char *const k_fx_wire[21] = {
    "static", "breathing", "strobe", "wave", "marquee", "color_cycle", "rainbow", "temperature",
    "thermometer", "cylon", "chase", "twin_chase", "rainbow_chase", "lagoon", "sunset", "arcade",
    "prism", "dual_heat", "match_theme", "sweep", "reveal",
};

/* Wire names of the music effects in the contract order of docs/API.md "light.music.effect". */
static const char *const k_music_fx_wire[7] = {"pulse", "level", "beat", "bloom", "rings", "flow", "spark"};

/* Wire names of the music palettes in the contract order of docs/API.md "light.music.palette". */
static const char *const k_music_palette_wire[3] = {"fixed", "beat", "rainbow"};

// Test justification. Contract: pd_light.h "Name tables" and pd_printer.h pd_stage_text, with the wire names and
// order in docs/API.md. Defect that fails the test: a name table with a swapped, missing, or duplicated entry, so the
// parser and the printer disagree with the wire contract, or a stage text that overruns its caller buffer. No stronger
// test: the settings and HA code only call these functions, and no other case reads the whole effect and music tables.
// The expected names and indexes are literals, so the case does not read them back from the code under test.
static void test_names_and_log(void) {
    char buf[40]; pd_fx_t fx; pd_state_id_t st; pd_phase_t ph; pd_music_fx_t mfx;
    pd_music_palette_t pal; pd_event_t ev[40];
    int i; size_t n;
    CHECK(!pd_fx_parse("x", &fx) && !pd_fx_parse(NULL, &fx));
    // Each wire name maps to its own value in both directions. The expected names and indexes are the literal
    // contract order, so a swapped or missing table entry fails; a round trip through the two production functions
    // would pass a swap because both read the same table.
    for (i = 0; i < (int)(sizeof(k_fx_wire) / sizeof(k_fx_wire[0])); i++) {
        CHECK(!strcmp(pd_fx_name((pd_fx_t)i), k_fx_wire[i]));
        CHECK(pd_fx_parse(k_fx_wire[i], &fx) && (int)fx == i);
    }
    CHECK(pd_state_parse("finished", &st) && st == PD_ST_FINISHED && !strcmp(pd_state_name(PD_ST_ERROR), "error"));
    CHECK(pd_phase_parse("failed", &ph) && ph == PD_PHASE_FAILED);
    CHECK(!strcmp(pd_link_name(PD_LINK_AUTH_FAILED), "auth_failed") && !strcmp(pd_source_name(PD_SRC_HA), "ha"));
    CHECK(!pd_music_fx_parse("x", &mfx) && !pd_music_fx_parse(NULL, &mfx));
    for (i = 0; i < (int)(sizeof(k_music_fx_wire) / sizeof(k_music_fx_wire[0])); i++) {
        CHECK(!strcmp(pd_music_fx_name((pd_music_fx_t)i), k_music_fx_wire[i]));
        CHECK(pd_music_fx_parse(k_music_fx_wire[i], &mfx) && (int)mfx == i);
    }
    CHECK(!strcmp(pd_music_fx_name((pd_music_fx_t)PD_MFX_COUNT), "pulse"));
    CHECK(!pd_music_palette_parse("nope", &pal) && !pd_music_palette_parse(NULL, &pal));
    for (i = 0; i < (int)(sizeof(k_music_palette_wire) / sizeof(k_music_palette_wire[0])); i++) {
        CHECK(!strcmp(pd_music_palette_name((pd_music_palette_t)i), k_music_palette_wire[i]));
        CHECK(pd_music_palette_parse(k_music_palette_wire[i], &pal) && (int)pal == i);
    }
    CHECK(!strcmp(pd_music_palette_name((pd_music_palette_t)PD_MPAL_COUNT), "fixed"));
    // Stage text is display copy, so only the buffer contract is checked: the caller buffer is returned, the text stays
    // terminated inside the capacity, no byte behind the capacity is written, and a zero length or a null buffer writes
    // nothing. A known stage covers the table branch and an unknown stage the fallback branch, and the short capacity is
    // derived from the full text, so a copy edit cannot fail the truncation case.
    {
        static const int16_t stages[] = {1, 100}; /* A known stage and an unknown stage: both write branches. */
        char guarded[64]; /* Short buffer with guard bytes behind the capacity. */
        size_t cap;       /* Capacity that is shorter than the full text. */
        size_t s;         /* Stage index. */

        CHECK(pd_stage_text(0, buf, sizeof(buf)) == buf && buf[0] == '\0');
        CHECK(pd_stage_text(255, buf, sizeof(buf)) == buf && buf[0] == '\0');
        for (s = 0; s < sizeof(stages) / sizeof(stages[0]); s++) {
            CHECK(pd_stage_text(stages[s], buf, sizeof(buf)) == buf);
            CHECK(strlen(buf) > 2); /* Precondition: the full text is longer than the short capacity below. */
            cap = strlen(buf) / 2 + 1;
            memset(guarded, '#', sizeof(guarded));
            CHECK(pd_stage_text(stages[s], guarded, cap) == guarded);
            CHECK(strlen(guarded) == cap - 1 && memcmp(guarded, buf, cap - 1) == 0); /* A prefix of the full text. */
            CHECK(guarded[cap] == '#' && guarded[sizeof(guarded) - 1] == '#');
        }
        guarded[0] = 'x';
        CHECK(pd_stage_text(100, guarded, 0) != NULL && guarded[0] == 'x');
        CHECK(pd_stage_text(100, NULL, sizeof(guarded)) != NULL);
    }
    // Event ring: 32 entries, oldest first, sequence numbers keep counting.
    pd_state_init();
    CHECK(pd_log_seq() == 0);
    {
        uint32_t v = pd_state_version();
        for (i = 1; i <= 40; i++) pd_log_event(PD_LOG_INFO, "event %d", i);
        CHECK(pd_state_version() >= v + 40);
    }
    CHECK(pd_log_seq() == 40);
    {
        uint32_t snap_seq = 0;
        n = pd_log_get(ev, 40, &snap_seq);
        CHECK(n == 32 && snap_seq == 40 && !strcmp(ev[0].msg, "event 9") && !strcmp(ev[31].msg, "event 40"));
    }
    n = pd_log_get(ev, 3, NULL);
    CHECK(n == 3 && !strcmp(ev[0].msg, "event 38") && !strcmp(ev[2].msg, "event 40"));
    pd_log_clear();
    CHECK(pd_log_seq() == 0 && pd_log_get(ev, 40, NULL) == 0);
    pd_log_event(PD_LOG_WARN, "after clear");
    CHECK(pd_log_seq() == 41 && pd_log_get(ev, 40, NULL) == 1);
    {
        int64_t t0 = pd_activity_time();
        pd_activity();
        CHECK(pd_activity_time() > t0);
    }
}

// Switches the product descriptor and starts from factory settings, as a fresh boot of that product.
static void use_product(const pd_product_t *product) {
    pd_product_set(product);
    CHECK(pd_settings_factory_reset() == ESP_OK);
    reboot();
}

// Returns true when a rejected patch left the settings export byte for byte unchanged and reported no change.
static bool rejected(const char *patch) {
    char err[128] = {0}; uint32_t mask = 7; char *before, *after; bool same; esp_err_t r;
    before = json_now(true);
    r = apply(patch, true, &mask, err, sizeof(err));
    after = json_now(true);
    same = strcmp(before, after) == 0;
    free(before); free(after);
    if (r == ESP_OK || mask != 0 || err[0] == 0 || !same) printf("not rejected cleanly: %s\n", patch);
    return r != ESP_OK && mask == 0 && err[0] != 0 && same;
}

// Justification. Contract: jetpack-light-contract.md "Settings": every profile effect must be in pd_product()->fx_mask.
// Defect caught: a status unit that accepts chase, twin_chase, rainbow_chase, or a logo-only effect in the manual or a
// state profile would store an effect that its UI and Home Assistant list never offer, and the light module would
// render it, and a regression of the mask check back to "any known effect" would pass every older test, which only
// use effects that exist on status. No stronger test covers it: the render and the HA list are other modules, and
// only this layer can reject the value before it reaches NVS.
static void test_status_effect_mask(void) {
    char err[128]; uint32_t mask = 0; pd_settings_t s;
    use_product(&k_test_product);
    CHECK(rejected("{\"light\":{\"manual\":{\"effect\":\"chase\"}}}"));
    CHECK(rejected("{\"light\":{\"manual\":{\"effect\":\"twin_chase\"}}}"));
    CHECK(rejected("{\"light\":{\"states\":{\"printing\":{\"effect\":\"rainbow_chase\"}}}}"));
    CHECK(rejected("{\"light\":{\"manual\":{\"effect\":\"match_theme\"}}}"));
    CHECK(rejected("{\"light\":{\"states\":{\"idle\":{\"effect\":\"sweep\"}}}}"));
    CHECK(rejected("{\"light\":{\"states\":{\"error\":{\"effect\":\"reveal\"}}}}"));
    CHECK(apply("{\"light\":{\"manual\":{\"effect\":\"sunset\"},\"states\":{\"idle\":{\"effect\":\"lagoon\"},"
                "\"preparing\":{\"effect\":\"arcade\"},\"heating\":{\"effect\":\"dual_heat\"},"
                "\"printing\":{\"effect\":\"prism\"},\"paused\":{\"effect\":\"cylon\"}}}}", true,
                &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.light.manual.fx == PD_FX_SUNSET && s.light.state[PD_ST_IDLE].fx == PD_FX_LAGOON &&
          s.light.state[PD_ST_PREPARING].fx == PD_FX_ARCADE && s.light.state[PD_ST_HEATING].fx == PD_FX_DUAL_HEAT &&
          s.light.state[PD_ST_PRINTING].fx == PD_FX_PRISM && s.light.state[PD_ST_PAUSED].fx == PD_FX_CYLON);
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.manual.fx == PD_FX_SUNSET && s.light.state[PD_ST_IDLE].fx == PD_FX_LAGOON &&
          s.light.state[PD_ST_HEATING].fx == PD_FX_DUAL_HEAT && s.light.state[PD_ST_PRINTING].fx == PD_FX_PRISM);
}

// Justification. Contract: jetpack-light-contract.md "Settings": the Jetpack mask has the chase effects, the four
// themes, and dual heat, but no cylon or logo-only effect, and every profile effect must be in it. Defect caught: a
// mask check that is applied only to the manual profile or only to one state, which accepts cylon on the Jetpack
// through the other profiles, a main profile that accepts the logo-only effects, or a mask that is hard-coded to the
// status set and refuses chase. No stronger test covers it: the mask is a product value, so only a test that changes
// the descriptor can show that the check reads it instead of a constant.
static void test_jetpack_effect_mask(void) {
    char err[128]; uint32_t mask = 0; pd_settings_t s;
    use_product(&k_jet_product);
    CHECK(rejected("{\"light\":{\"manual\":{\"effect\":\"cylon\"}}}"));
    CHECK(rejected("{\"light\":{\"states\":{\"idle\":{\"effect\":\"cylon\"}}}}"));
    CHECK(rejected("{\"light\":{\"states\":{\"error\":{\"effect\":\"cylon\"}}}}"));
    CHECK(rejected("{\"light\":{\"manual\":{\"effect\":\"match_theme\"}}}"));
    CHECK(rejected("{\"light\":{\"states\":{\"idle\":{\"effect\":\"sweep\"}}}}"));
    CHECK(rejected("{\"light\":{\"states\":{\"printing\":{\"effect\":\"reveal\"}}}}"));
    CHECK(apply("{\"light\":{\"manual\":{\"effect\":\"chase\"},\"states\":{\"printing\":{\"effect\":\"twin_chase\"},"
                "\"idle\":{\"effect\":\"rainbow_chase\"},\"preparing\":{\"effect\":\"sunset\"},"
                "\"heating\":{\"effect\":\"dual_heat\"},\"paused\":{\"effect\":\"arcade\"},"
                "\"error\":{\"effect\":\"prism\"}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    pd_settings_get(&s);
    CHECK(s.light.manual.fx == PD_FX_CHASE && s.light.state[PD_ST_PRINTING].fx == PD_FX_TWIN_CHASE &&
          s.light.state[PD_ST_IDLE].fx == PD_FX_RAINBOW_CHASE && s.light.state[PD_ST_PREPARING].fx == PD_FX_SUNSET &&
          s.light.state[PD_ST_HEATING].fx == PD_FX_DUAL_HEAT && s.light.state[PD_ST_PAUSED].fx == PD_FX_ARCADE &&
          s.light.state[PD_ST_ERROR].fx == PD_FX_PRISM);
    // The new effects survive a reboot through the sparse record, including rainbow_chase on the idle profile.
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.manual.fx == PD_FX_CHASE && s.light.state[PD_ST_PRINTING].fx == PD_FX_TWIN_CHASE &&
          s.light.state[PD_ST_IDLE].fx == PD_FX_RAINBOW_CHASE && s.light.state[PD_ST_PREPARING].fx == PD_FX_SUNSET &&
          s.light.state[PD_ST_HEATING].fx == PD_FX_DUAL_HEAT && s.light.state[PD_ST_ERROR].fx == PD_FX_PRISM);
}

// Justification. Contract: jetpack-light-contract.md "Settings": light.logo is {power, effect, color, brightness,
// speed}, defaults on, match_theme, #ffffff, 50, 50, a logo change is PD_CHG_LIGHT, and the logo effect must be in
// logo->fx_mask. Defects caught: a logo field that is read but not written (or the reverse), so it is lost on
// reboot; a missing diff entry, so a logo-only edit reports no change and the light never updates; a default that
// differs from the contract; and a logo effect check that uses the main-string mask, which would accept wave on
// four pixels. No stronger test covers it: the HTTP and HA layers only call this function, and this is the only
// place where the NVS record is visible.
static void test_jetpack_logo(void) {
    char err[128]; uint32_t mask = 0; pd_settings_t s, got; char *doc, *rec;
    use_product(&k_jet_product);
    pd_settings_get(&s);
    CHECK(s.light.logo.power && s.light.logo.fx == PD_FX_MATCH_THEME && s.light.logo.color.r == 0xff && s.light.logo.color.g == 0xff &&
          s.light.logo.color.b == 0xff && s.light.logo.brightness == 50 && s.light.logo.speed == 50);
    doc = json_now(true);
    CHECK(strstr(doc, "\"logo\":{\"power\":true,\"effect\":\"match_theme\",\"color\":\"#ffffff\",\"brightness\":50,"
                      "\"speed\":50}") != NULL);
    free(doc);
    // The default logo effect differs from the legacy record base, so a fresh record stores that effect only.
    rec = serialize_record(&s);
    CHECK(rec != NULL && !strcmp(rec, "{\"version\":1,\"light\":{\"logo\":{\"effect\":\"match_theme\"}," LAGOON_STATE_RECORD "}}"));
    free(rec);
    // A single field reports one light change and stores only that field.
    CHECK(apply("{\"light\":{\"logo\":{\"power\":false}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    CHECK(!strcmp(fake_nvs_text("psfw"),
                  "{\"version\":1,\"light\":{\"logo\":{\"power\":false,\"effect\":\"match_theme\"}," LAGOON_STATE_RECORD "}}"));
    pd_settings_get(&s);
    CHECK(!s.light.logo.power && s.light.logo.fx == PD_FX_MATCH_THEME);
    // An unchanged patch reports nothing.
    CHECK(apply("{\"light\":{\"logo\":{\"power\":false}}}", true, &mask, err, sizeof(err)) == ESP_OK && mask == 0);
    // The stored power value off survives a reboot, so the field is read from the record and not from the defaults.
    reboot();
    pd_settings_get(&got);
    CHECK(!got.light.logo.power && got.light.logo.fx == PD_FX_MATCH_THEME);
    // The whole group round-trips through the NVS record.
    CHECK(apply("{\"light\":{\"logo\":{\"power\":true,\"effect\":\"rainbow\",\"color\":\"#12ab56\","
                "\"brightness\":77,\"speed\":13}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    CHECK(mask == PD_CHG_LIGHT);
    rec = (char *)fake_nvs_text("psfw");
    CHECK(rec != NULL && strstr(rec, "\"logo\":{\"effect\":\"rainbow\",\"color\":\"#12ab56\",\"brightness\":77,"
                                     "\"speed\":13}") != NULL);
    reboot();
    pd_settings_get(&got);
    CHECK(got.light.logo.power && got.light.logo.fx == PD_FX_RAINBOW && got.light.logo.color.r == 0x12 && got.light.logo.color.g == 0xab &&
          got.light.logo.color.b == 0x56 && got.light.logo.brightness == 77 && got.light.logo.speed == 13);
    // The three logo-only effects are offered by the logo, selected independently of the theme, and persist.
    CHECK(apply("{\"light\":{\"logo\":{\"effect\":\"sweep\"}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    reboot();
    pd_settings_get(&got);
    CHECK(got.light.logo.fx == PD_FX_SWEEP && got.light.state[PD_ST_PRINTING].fx == PD_FX_LAGOON);
    CHECK(apply("{\"light\":{\"logo\":{\"effect\":\"reveal\"}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&got);
    CHECK(got.light.logo.fx == PD_FX_REVEAL && got.light.state[PD_ST_PRINTING].fx == PD_FX_LAGOON);
    CHECK(apply("{\"light\":{\"logo\":{\"effect\":\"match_theme\"}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    // A logo effect outside the logo mask fails, including main-string effects, and leaves the settings unchanged.
    CHECK(rejected("{\"light\":{\"logo\":{\"effect\":\"wave\"}}}"));
    CHECK(rejected("{\"light\":{\"logo\":{\"effect\":\"chase\"}}}"));
    CHECK(rejected("{\"light\":{\"logo\":{\"effect\":\"lagoon\"}}}"));
    CHECK(rejected("{\"light\":{\"logo\":{\"effect\":\"dual_heat\"}}}"));
    CHECK(rejected("{\"light\":{\"logo\":{\"effect\":\"cylon\"}}}"));
    CHECK(rejected("{\"light\":{\"logo\":{\"brightness\":101}}}"));
    CHECK(rejected("{\"light\":{\"logo\":{\"speed\":0}}}"));
    CHECK(rejected("{\"light\":{\"logo\":{\"color\":\"red\"}}}"));
    CHECK(rejected("{\"light\":{\"logo\":{\"power\":1}}}"));
    CHECK(rejected("{\"light\":{\"logo\":\"x\"}}"));
}

// Justification. Contract: jetpack-light-contract.md "Settings": without audio, light.music and light.idle_music are
// not written, mode "music" and idle_music true are refused, and a music group in a patch is refused. Defects
// caught: the export still carries a music block (the UI would show music controls for a product with no
// microphone); a patch that selects music mode or idle music is stored and the light module then waits for an
// audio task that never runs; a music group is silently accepted and stored. No stronger test covers it: the
// refusal and the omission live only here, and the web and HA layers rely on them.
static void test_jetpack_no_audio(void) {
    char err[128]; uint32_t mask = 0; char *doc; pd_settings_t s;
    use_product(&k_jet_product);
    doc = json_now(true);
    CHECK(strstr(doc, "\"music\"") == NULL && strstr(doc, "idle_music") == NULL);
    free(doc);
    // Switching the source to none works and picks manual, never music. It comes first, so the music rows below are
    // refused by the missing audio and not by the printer source rule.
    CHECK(apply("{\"source\":\"none\"}", true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&s);
    CHECK(s.light.mode == PD_MODE_MANUAL && !s.light.idle_music);
    CHECK(rejected("{\"light\":{\"mode\":\"music\"}}"));
    CHECK(rejected("{\"light\":{\"idle_music\":true}}"));
    CHECK(rejected("{\"light\":{\"music\":{\"effect\":\"beat\"}}}"));
    CHECK(rejected("{\"light\":{\"music\":{}}}"));
    doc = (char *)fake_nvs_text("psfw");
    CHECK(doc != NULL && strstr(doc, "music") == NULL);
}

// Justification. Contract: jetpack-light-contract.md "Settings": a logo group on a product without a logo fails
// validation, light.logo is written only with a logo, and status keeps music. Defects caught: status exposes or
// stores light.logo, which would change the status wire contract and the stored record; the logo check reads the
// stored defaults instead of the descriptor, so the group is accepted; the audio gating removes music from status.
// No stronger test covers it: the status export is also compared with API.md in test_defaults, but that does not try a
// patch with a logo group; test_music proves that music applies, and only this case reads the export after a
// Jetpack-like product was set.
static void test_status_no_logo_keeps_music(void) {
    char *doc;
    use_product(&k_test_product);
    doc = json_now(true);
    CHECK(strstr(doc, "\"logo\"") == NULL && strstr(doc, "\"music\"") != NULL && strstr(doc, "idle_music") != NULL);
    free(doc);
    CHECK(rejected("{\"light\":{\"logo\":{\"power\":false}}}"));
    CHECK(rejected("{\"light\":{\"logo\":{}}}"));
}

// Test justification. Contract: docs/API.md product sections; the light family has no pwr section. Defect that fails
// the test: the API or the load path accepts a root "pwr" member, or a refusal still writes flash or changes the
// record. No stronger test: no other light-family case sends a foreign root member. Precedence between two errors is
// not asserted, because the API exposes prose and no stable reason value.
static void test_pwr_section_rejected(void) {
    static const char *bad[] = {
        "{\"pwr\":{}}", "{\"pwr\":null}", "{\"pwr\":{\"relay_boot\":\"on\"}}", "{\"pwr\":1}", "{\"pwr\":[]}",
        "{\"pwr\":\"x\"}", "{\"pwr\":false}", "{\"device\":{\"lang\":\"zh\"},\"pwr\":{}}",
        "{\"light\":{\"brightness\":10},\"pwr\":null}", "{\"pwr\":{},\"light\":{\"brightness\":10}}",
        "{\"source\":\"none\",\"pwr\":{}}", "{\"ha\":{\"port\":1884},\"pwr\":{}}",
        "{\"heater\":{}}", "{\"heater\":null}", "{\"foo\":1}",
    };
    char err[96]; uint32_t mask = 7; char *before, *after; size_t i; uint32_t v; pd_settings_t s; int writes;
    CHECK(pd_settings_factory_reset() == ESP_OK);
    reboot();
    v = pd_settings_version();
    before = json_now(true);
    writes = fake_nvs_writes;
    g_cb_count = 0;
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        mask = 7; err[0] = 0;
        // Every row is checked on its own: exact result, fresh reason, and no change to any observable state.
        CHECK(apply(bad[i], true, &mask, err, sizeof(err)) == ESP_ERR_INVALID_ARG);
        CHECK(mask == 0 && err[0] != '\0');
        CHECK(pd_settings_version() == v && g_cb_count == 0 && fake_nvs_writes == writes);
        {
            char *row_after = json_now(true); /* Record after this refused row. */
            CHECK(!strcmp(before, row_after));
            free(row_after);
        }
    }
    // The same refusal without flash writes (the HA debounce path) and with the credentials view unchanged.
    CHECK(apply("{\"pwr\":{}}", false, &mask, err, sizeof(err)) != ESP_OK && mask == 0);
    after = json_now(true);
    CHECK(!strcmp(before, after));
    CHECK(strstr(after, "pwr") == NULL);
    CHECK(g_cb_count == 0 && pd_settings_version() == v && fake_nvs_writes == writes);
    free(before); free(after);
    // A document without pwr still applies.
    CHECK(apply("{\"light\":{\"brightness\":11}}", true, &mask, err, sizeof(err)) == ESP_OK && mask == PD_CHG_LIGHT);

    // Load path: a stored record with pwr is invalid as a whole and falls back to the defaults without a flash write.
    CHECK(apply("{\"light\":{\"brightness\":12}}", true, &mask, err, sizeof(err)) == ESP_OK);
    writes = fake_nvs_writes;
    store_raw("{\"light\":{\"brightness\":77},\"pwr\":{\"relay_boot\":\"on\"}}");
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.brightness == 50);
    store_raw("{\"light\":{\"brightness\":77},\"pwr\":null}");
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.brightness == 50);
    store_raw("{\"light\":{\"brightness\":77}}");
    reboot();
    pd_settings_get(&s);
    CHECK(s.light.brightness == 77);
    CHECK(fake_nvs_writes == writes + 3);  // Only the three store_raw calls wrote. Loading never writes.
}

// Contract: the settings parser refuses a body nested deeper than the cJSON nesting limit that the product build sets,
// and the deepest real settings path is still accepted. Defect: a missing nesting limit lets a deeply nested body
// overflow the 6144-byte HTTP task stack, or a limit above the stack budget does the same at a smaller depth.
// Why no stronger test: the limit is a compile-time build property. run.sh reads it from every product CMakeLists.txt,
// fails when one product omits it or the products disagree, and compiles this suite with that value, so this case sends
// the deep body to the parser configuration of the firmware itself.
static void test_nesting_limit(void)
{
    static const int k_stack_budget = 16; /* Highest nesting that the 6144-byte HTTP task stack can parse. */
    pd_settings_t before, after; /* Settings before and after the deep body. */
    char err[128];               /* Refusal message. */
    uint32_t mask = 0;           /* Changed groups. */
    char deep[256];              /* Deep body. */
    size_t at;                   /* Write offset of deep. */
    int i;                       /* Nesting counter. */

    /* The build value must stay within the stack budget, whichever product build supplied it. */
    CHECK(CJSON_NESTING_LIMIT >= 1 && CJSON_NESTING_LIMIT <= k_stack_budget);
    CHECK(pd_settings_factory_reset() == ESP_OK);
    reboot();
    pd_settings_get(&before);
    CHECK(before.light.brightness != 42);
    /* The deep body lives in an unknown member of a known profile, which the patch ignores, so only the nesting limit
     * can refuse this document; without the limit the patch would apply light.brightness. */
    at = (size_t)snprintf(deep, sizeof(deep), "{\"light\":{\"brightness\":42,\"states\":{\"idle\":{\"x\":");
    for (i = 0; i < CJSON_NESTING_LIMIT && at + 2 < sizeof(deep); i++) {
        deep[at++] = '[';
    }
    while (i > 0) {
        deep[at++] = ']';
        i--;
    }
    at += (size_t)snprintf(deep + at, sizeof(deep) - at, "}}}}");
    CHECK(apply(deep, true, &mask, err, sizeof(err)) != ESP_OK);
    pd_settings_get(&after);
    CHECK(same_settings(&before, &after));
    /* The deepest real path, light.states.<profile>.<field>, is still accepted. */
    CHECK(apply("{\"light\":{\"states\":{\"preparing\":{\"speed\":77}}}}", true, &mask, err, sizeof(err)) == ESP_OK);
    pd_settings_get(&after);
    CHECK(after.light.state[PD_ST_PREPARING].speed == 77);
}

int main(void) {
    pd_product_set(&k_test_product);
    // Init once so every case can start from a factory reset, whatever its position in the list.
    CHECK(pd_settings_init() == ESP_OK);
    test_names_and_log();
    test_defaults();
    test_roundtrip_persist();
    test_invalid_rejected();
    test_music();
    test_music_invalid();
    test_secrets();
    test_persist_flags();
    test_restart_save();
    test_speed_fan();
    test_size_limit();
    test_typed_update_size_limit();
    test_printer_ip_rules();
    test_factory_reset_keeps_boot_history();
    test_mutator_refusal();
    test_mode_pairs();
    test_source_change();
    test_fresh_record_combined_patch();
    test_migration();
    test_reset_lighting_rule();
    test_bad_stored_record();
    test_music_missing();
    test_sparse_record();
    test_paused_default_upgrade();
    test_finish_until_next();
    test_max_strings_record();
    test_full_record();
    test_old_record_without_new_fields();
    test_heating_state();
    test_sparse_property();
    test_status_effect_mask();
    test_jetpack_effect_mask();
    test_jetpack_logo();
    test_jetpack_no_audio();
    test_status_no_logo_keeps_music();
    test_pwr_section_rejected();
    test_nesting_limit();
    printf("OK: %d checks passed\n", g_checks);
    return 0;
}
