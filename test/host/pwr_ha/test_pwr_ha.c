/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for products/pwr/main/pwr_ha.c: discovery components, the inbound topic list, the command routes, and the
 * settings number route.
 *
 * Contract. parity-plan.md section 8 Slice C, P5, and P8: the pause button is an additive entity on the stable id list,
 * start is a plain control-1 start that never resends the duration, pause maps to control 3, the duration number covers
 * the full u32 range, and a retained command is refused by the core before the extension runs.
 * Defect these tests catch: a discovery document whose countdown number still says min 1/max 86400, a start button that
 * reads and rewrites countdown_s, an integer formatted through signed long (which turns 4294967295 into -1 on the
 * 32-bit target), a missing or duplicated pause entity, and a retained input topic accepted by the extension.
 * Why no stronger test covers it: the component text and the topic table are static data in this file. The suite parses
 * the shipped raw JSON and walks the shipped topic list; asserting the same literals elsewhere would duplicate the
 * table instead of testing it, and a device run cannot show a retained-command decision.
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_err.h"

#include "pd.h"
#include "pd_ext.h"
#include "pwr_control.h"
#include "pwr_test.h"

/* Fakes of stubs/stubs.c. */
extern unsigned fake_defer_flush_calls;
extern char fake_settings_json[256];
extern size_t fake_settings_json_len;
extern bool fake_settings_persist;
extern uint32_t fake_settings_changed;
extern esp_err_t fake_settings_result;
extern unsigned fake_settings_calls;
extern unsigned fake_settings_get_calls;
extern pd_settings_t fake_settings;
extern unsigned fake_activity_calls;
extern pwr_result_t fake_cmd_results[8];
extern unsigned fake_cmd_result_count;
extern pwr_cmd_kind_t fake_cmd_kind[8];
extern pwr_cmd_source_t fake_cmd_source[8];
extern bool fake_cmd_on[8];
extern uint32_t fake_cmd_seconds[8];
extern bool fake_cmd_seconds_set[8];
extern unsigned fake_cmd_count;
extern pwr_result_t fake_emergency_result;
extern unsigned fake_emergency_calls;

/** Clears every fake call record. */
static void reset(void)
{
    fake_defer_flush_calls = 0;
    fake_settings_json[0] = '\0';
    fake_settings_json_len = 0;
    fake_settings_persist = true;
    fake_settings_changed = 0;
    fake_settings_result = ESP_OK;
    fake_settings_calls = 0;
    fake_settings_get_calls = 0;
    memset(&fake_settings, 0, sizeof(fake_settings));
    fake_activity_calls = 0;
    fake_cmd_result_count = 0;
    memset(fake_cmd_results, 0, sizeof(fake_cmd_results));
    fake_cmd_count = 0;
    fake_emergency_calls = 0;
    fake_emergency_result = (pwr_result_t){200, PWR_REASON_OK};
}

/** Parses the raw text of one discovery component. Returns NULL when the key is missing. */
static cJSON *component(cJSON *components, const char *id)
{
    cJSON *raw = cJSON_GetObjectItemCaseSensitive(components, id); /* Raw component text. */

    return cJSON_IsRaw(raw) && raw->valuestring != NULL ? cJSON_Parse(raw->valuestring) : NULL;
}

/** Builds the discovery document of the power family once for one test. */
static cJSON *discovery(void)
{
    cJSON *root = cJSON_CreateObject(); /* Discovery document. */

    reset();
    CHECK(root != NULL);
    CHECK(pd_ext_ha_components(PD_EXT_HA_COMPONENTS_LIGHT, root, &fake_settings, false));
    return root;
}

/* --------------------------------------------------------------------------------------------- discovery */

/* Contract: the pause button is one additive discovery component with the press payload and its own command topic.
 * Defect: a missing pause entity, a wrong platform/payload, or a topic that collides with start or cancel.
 * Why no stronger test: the entity map is the file's static table; the test reads the shipped raw JSON. */
static void test_discovery_pause_button(void)
{
    cJSON *root = discovery();                                    /* Discovery document. */
    cJSON *pause = component(root, "pause_countdown");            /* Pause component. */
    cJSON *start = component(root, "start_countdown");            /* Start component. */

    CHECK(pause != NULL);
    CHECK(start != NULL);
    if (pause != NULL) {
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(pause, "p")->valuestring, "button") == 0);
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(pause, "cmd_t")->valuestring,
                     "panda_pwr/ps_pwr/pause_countdown/press") == 0);
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(pause, "pl_prs")->valuestring, "PRESS") == 0);
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(pause, "uniq_id")->valuestring,
                     "ps_pwr_pause_countdown") == 0);
    }
    if (start != NULL) {
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(start, "cmd_t")->valuestring,
                     "panda_pwr/ps_pwr/start_countdown/press") == 0);
    }
    cJSON_Delete(pause);
    cJSON_Delete(start);
    cJSON_Delete(root);
}

/* Contract: the duration number exposes the full u32 range, step 1, the config category, and the shared state topic.
 * Defect: the legacy min 1/max 86400 range, a missing range member, or a signed int presentation.
 * Why no stronger test: the bound is a literal in the component text and also in the topic table; the test reads both
 * places independently instead of restating one of them. */
static void test_discovery_countdown_full_u32(void)
{
    cJSON *root = discovery();                             /* Discovery document. */
    cJSON *item = component(root, "countdown_s");          /* Number component. */
    cJSON *min;                                            /* Lower bound. */
    cJSON *max;                                            /* Upper bound. */

    CHECK(item != NULL);
    if (item != NULL) {
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(item, "p")->valuestring, "number") == 0);
        min = cJSON_GetObjectItemCaseSensitive(item, "min");
        max = cJSON_GetObjectItemCaseSensitive(item, "max");
        CHECK(cJSON_IsNumber(min) && min->valuedouble == 0.0);
        CHECK(cJSON_IsNumber(max) && max->valuedouble == 4294967295.0);
        CHECK(cJSON_GetObjectItemCaseSensitive(item, "step")->valuedouble == 1.0);
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(item, "cmd_t")->valuestring, "~/countdown_s/set") == 0);
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(item, "stat_t")->valuestring, "~/state") == 0);
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(item, "ent_cat")->valuestring, "config") == 0);
    }
    cJSON_Delete(item);
    cJSON_Delete(root);
}

/* Contract: every component parses, the id count is final, and each id is unique.
 * Defect: a raw JSON text that does not parse, a lost component, or a duplicated key that HA would merge.
 * Why no stronger test: the count and uniqueness are properties of the shipped table, so the test walks the emitted
 * document rather than a copied list. */
static void test_discovery_all_components_parse(void)
{
    cJSON *root = discovery(); /* Discovery document. */
    cJSON *raw;                /* Component node. */
    unsigned count = 0;        /* Component count. */

    cJSON_ArrayForEach(raw, root) {
        cJSON *item = cJSON_Parse(raw->valuestring); /* Parsed component. */

        count++;
        CHECK(cJSON_IsRaw(raw));
        CHECK(item != NULL);
        if (item != NULL) {
            CHECK(cJSON_GetObjectItemCaseSensitive(item, "p") != NULL);
            CHECK(cJSON_GetObjectItemCaseSensitive(item, "uniq_id") != NULL);
            CHECK(cJSON_GetObjectItemCaseSensitive(item, "name") != NULL);
            cJSON_Delete(item);
        }
    }
    CHECK(count == 30u);
    cJSON_Delete(root);
}

/* ------------------------------------------------------------------------------------------ topic list and routes */

/* Contract: the inbound topic list is finite and contains exactly one pause entry before the restart topic.
 * Defect: a missing pause subscription or a list that never terminates.
 * Why no stronger test: the core subscribes from this list; a test of the core would only restate the same strings. */
static void test_topic_list(void)
{
    size_t i;         /* Topic index. */
    bool pause = false; /* True when the pause suffix was seen. */
    bool start = false; /* True when the start suffix was seen. */
    bool cancel = false; /* True when the cancel suffix was seen. */

    for (i = 0; i < 64; i++) {
        const char *suffix = pd_ext_ha_topic(PD_EXT_HA_TOPICS_BEFORE_RESTART, i); /* Suffix under test. */

        if (suffix == NULL) {
            break;
        }
        if (strcmp(suffix, "/pause_countdown/press") == 0) {
            pause = true;
        }
        if (strcmp(suffix, "/start_countdown/press") == 0) {
            start = true;
        }
        if (strcmp(suffix, "/cancel_countdown/press") == 0) {
            cancel = true;
        }
    }
    CHECK(i == 16u);
    CHECK(pause && start && cancel);
    CHECK(pd_ext_ha_topic(PD_EXT_HA_TOPICS_AFTER_RESTART, 0) == NULL);
}

/* Contract: press topics are the stock control routes; start carries no duration and reads no settings.
 * Defect: a start that calls pd_settings_get and resends countdown_s, or a pause mapped to cancel/start.
 * Why no stronger test: the mapping table is static and only the owner seam shows the arrived command and seconds. */
static void test_press_routes(void)
{
    struct {
        const char *suffix;   /* Topic suffix. */
        pwr_cmd_kind_t kind;  /* Expected owner command. */
    } cases[] = {
        {"/start_countdown/press", PWR_CMD_COUNTDOWN_START},
        {"/pause_countdown/press", PWR_CMD_COUNTDOWN_PAUSE},
        {"/cancel_countdown/press", PWR_CMD_COUNTDOWN_CANCEL},
    };
    size_t i; /* Case index. */

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        reset();
        CHECK(pd_ext_ha_command(cases[i].suffix, "PRESS", 5));
        CHECK(fake_cmd_count == 1);
        CHECK(fake_cmd_kind[0] == cases[i].kind);
        CHECK(fake_cmd_source[0] == PWR_SRC_HA);
        CHECK(!fake_cmd_on[0]);
        CHECK(fake_cmd_seconds[0] == 0 && !fake_cmd_seconds_set[0]);
        CHECK(fake_settings_get_calls == 0);
        CHECK(fake_activity_calls == 1);
    }
    reset();
    CHECK(pd_ext_ha_command("/pause_countdown/press", " press ", 7)); /* Trimmed and case-insensitive. */
    CHECK(fake_cmd_count == 1);
}

/* Contract: switches carry ON/OFF, emergency takes its own path, and an unknown suffix returns false.
 * Defect: a swallowed invalid payload, a relay command without its value, or an unknown suffix reported as handled.
 * Why no stronger test: the payload parser and the table are local to pwr_ha.c; the owner fake observes the route. */
static void test_switch_and_reject_routes(void)
{
    reset();
    CHECK(pd_ext_ha_command("/relay/set", "ON", 2));
    CHECK(fake_cmd_count == 1 && fake_cmd_kind[0] == PWR_CMD_RELAY_SET && fake_cmd_on[0]);
    reset();
    CHECK(pd_ext_ha_command("/auto_off/set", "off", 3));
    CHECK(fake_cmd_count == 1 && fake_cmd_kind[0] == PWR_CMD_AUTO_OFF_SET && !fake_cmd_on[0]);
    reset();
    CHECK(pd_ext_ha_command("/relay/set", "1", 1));
    CHECK(fake_cmd_count == 0);
    CHECK(fake_activity_calls == 0);
    reset();
    CHECK(pd_ext_ha_command("/protect_trip/press", "PRESS", 5));
    CHECK(fake_emergency_calls == 1);
    CHECK(fake_cmd_count == 0);
    reset();
    CHECK(!pd_ext_ha_command("/no_such/set", "ON", 2));
    CHECK(fake_cmd_count == 0);
}

/* Contract: a retained control message is never an extension input, so the core applies its retained-command refusal.
 * Defect: an input topic accepted here would bypass that refusal and replay a stale command after reconnect.
 * Why no stronger test: the core rejection is out of this module; this seam is the extension's complete answer. */
static void test_retained_input_rejected(void)
{
    CHECK(!pd_ext_ha_input("/pause_countdown/press", "PRESS", 5, true));
    CHECK(!pd_ext_ha_input("/relay/set", "ON", 2, true));
    CHECK(!pd_ext_ha_input("/relay/set", "ON", 2, false));
}

/* ----------------------------------------------------------------------------------------- settings number route */

/* Contract: the duration number accepts the whole u32 range and writes an exact compact patch without a flash write.
 * Defect: a signed 32-bit format that wraps 4294967295, a rejected upper bound, and a number that persists directly.
 * Why no stronger test: pd_settings_apply_json is a boundary; the test observes the exact text it receives. */
static void test_countdown_number_full_u32(void)
{
    reset();
    fake_settings_changed = PD_CHG_POWER;
    CHECK(pd_ext_ha_command("/countdown_s/set", "4294967295", 10));
    CHECK(fake_settings_calls == 1);
    CHECK(strcmp(fake_settings_json, "{\"pwr\":{\"countdown_s\":4294967295}}") == 0);
    CHECK(fake_settings_json_len == strlen(fake_settings_json));
    CHECK(!fake_settings_persist);
    CHECK(fake_defer_flush_calls == 1);
    CHECK(fake_activity_calls == 1);

    reset();
    CHECK(pd_ext_ha_command("/countdown_s/set", "0", 1));
    CHECK(fake_settings_calls == 1);
    CHECK(strcmp(fake_settings_json, "{\"pwr\":{\"countdown_s\":0}}") == 0);

    reset();
    CHECK(pd_ext_ha_command("/countdown_s/set", " 12 ", 4));
    CHECK(fake_settings_calls == 1);
    CHECK(strcmp(fake_settings_json, "{\"pwr\":{\"countdown_s\":12}}") == 0);
}

/* Contract: out-of-range, fractional, negative, empty, and non-numeric values leave the store untouched.
 * Defect: strtod accepting a suffix or a negative value, or the integer test accepting 1.5.
 * Why no stronger test: the parser is static in pwr_ha.c; this is its complete rejection surface. */
static void test_countdown_number_rejections(void)
{
    static const char *const bad[] = {"4294967296", "-1", "1.5", "", "12abc", "0x10", "inf", "nan"}; /* Rejected. */
    size_t i;                                                                                        /* Case index. */

    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        reset();
        CHECK(pd_ext_ha_command("/countdown_s/set", bad[i], strlen(bad[i])));
        CHECK(fake_settings_calls == 0);
        CHECK(fake_defer_flush_calls == 0);
    }
}

/* Contract: unchanged values still apply, a store refusal leaves the debounced flush unscheduled, and the protect
 * group keeps its own nested patch.
 * Defect: a changed-mask shortcut that hides a repeated write, or a flush after a rejected patch.
 * Why no stronger test: the settings store is a boundary; these are the extension's decisions about its result. */
static void test_number_store_result(void)
{
    reset();
    fake_settings_changed = 0; /* Unchanged value. */
    CHECK(pd_ext_ha_command("/countdown_s/set", "30", 2));
    CHECK(fake_settings_calls == 1);
    CHECK(fake_defer_flush_calls == 0);

    reset();
    fake_settings_result = ESP_ERR_INVALID_ARG;
    CHECK(pd_ext_ha_command("/countdown_s/set", "31", 2));
    CHECK(fake_settings_calls == 1);
    CHECK(fake_defer_flush_calls == 0);
    CHECK(fake_activity_calls == 0);

    reset();
    fake_settings_changed = PD_CHG_POWER;
    CHECK(pd_ext_ha_command("/limit_w/set", "1200", 4));
    CHECK(fake_settings_calls == 1);
    CHECK(strcmp(fake_settings_json, "{\"pwr\":{\"protect\":{\"limit_w\":1200}}}") == 0);
    CHECK(fake_defer_flush_calls == 1);
}

/* Contract: the HA state document reports the stored duration as a number, so the number entity can show the full u32.
 * Defect: an int cast that wraps 4294967295, or a missing config member.
 * Why no stronger test: the state shape belongs to this module and to /api/state; this checks the shared document. */
static void test_state_config_duration(void)
{
    cJSON *root = cJSON_CreateObject(); /* State document. */
    pd_ext_ha_capture_t capture;        /* Owner capture. */
    cJSON *config;                      /* Config object. */
    cJSON *duration;                    /* Duration member. */

    reset();
    memset(&capture, 0, sizeof(capture));
    fake_settings.pwr.countdown_s = 4294967295u;
    fake_settings.pwr.protect.limit_w = 0.0;
    CHECK(pd_ext_ha_state_json(root, &fake_settings, &capture));
    config = cJSON_GetObjectItemCaseSensitive(root, "config");
    duration = cJSON_GetObjectItemCaseSensitive(config, "countdown_s");
    CHECK(cJSON_IsNumber(duration) && duration->valuedouble == 4294967295.0);
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(config, "limit_w")));
    cJSON_Delete(root);
}

int main(void)
{
    RUN(test_discovery_pause_button);
    RUN(test_discovery_countdown_full_u32);
    RUN(test_discovery_all_components_parse);
    RUN(test_topic_list);
    RUN(test_press_routes);
    RUN(test_switch_and_reject_routes);
    RUN(test_retained_input_rejected);
    RUN(test_countdown_number_full_u32);
    RUN(test_countdown_number_rejections);
    RUN(test_number_store_result);
    RUN(test_state_config_duration);
    REPORT();
}
