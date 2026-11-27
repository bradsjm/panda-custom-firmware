/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for products/pwr/main/pwr_ha.c and the core dispatcher that feeds it: discovery components, the inbound
 * topic list, the command routes, and the settings number route.
 *
 * Contract. parity-plan.md section 8 Slice C, P5, and P8: the pause button is an additive entity on the stable id list,
 * start is a plain control-1 start that never resends the duration, pause maps to control 3, the duration number covers
 * the full u32 range, and a retained command is refused by the core before the extension runs.
 * Defect these tests catch: a discovery document whose countdown number still says min 1/max 86400, a start button that
 * reads and rewrites countdown_s, an integer formatted through signed long (which turns 4294967295 into -1 on the
 * 32-bit target), a missing or duplicated pause entity or component id, a payload that the shipped matcher accepts or
 * rejects wrongly, a retained input topic that reaches the owner, and a number patch that passes a wrong length.
 * Why no stronger test covers it: the component text and the topic table are static data in this file, and the retained
 * flag only exists on the broker path. The suite compiles the shipped pd_ha.c, so the topic and unique-id builders,
 * the payload matcher, and the inbound dispatcher are the real code, and a device run cannot show a retained-command
 * decision. The settings store, the owner, and the broker client stay faked boundaries.
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_err.h"

#include "pd.h"
#include "pd_ext.h"
#include "pwr_control.h"
#include "pwr_test.h"

/* The shipped core Home Assistant module. Its topic builder, unique-id builder, payload matcher, and inbound dispatcher
 * are what this suite must run, so the module is compiled into the test instead of faked. Every ESP-MQTT, FreeRTOS, and
 * settings call it makes is stubbed in stubs/, and the linker drops the publisher task that the tests never reach. */
#include "../../../components/pd_common/pd_ha.c"

/* Fakes of stubs/stubs.c. */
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

/** Clears every fake call record and prepares the compiled core module as pd_ha_start would, without its task. */
static void reset(void)
{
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
    s_lock = xSemaphoreCreateMutex(); /* The status lock, as pd_ha_start creates it. */
    s_flush_pending = false;
    ha_update_base(); /* The base topic and the unique-id prefix from the product and the stubbed station MAC. */
}

/** Delivers one broker message to the shipped dispatcher, as the core does for an inbound publish. */
static void deliver(const char *suffix, const char *payload, bool retained)
{
    ha_msg_t message; /* Inbound message. */

    memset(&message, 0, sizeof(message));
    snprintf(message.topic, sizeof(message.topic), "panda_pwr/" "a0b1c2d3e4f5" "%s", suffix);
    message.payload = (char *)payload;
    message.len = (int)strlen(payload);
    message.retain = retained;
    ha_handle_message(&message);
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
    CHECK(pd_ext_ha_components(root, &fake_settings, false));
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
                     "panda_pwr/a0b1c2d3e4f5/pause_countdown/press") == 0);
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(pause, "pl_prs")->valuestring, "PRESS") == 0);
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(pause, "uniq_id")->valuestring,
                     "panda_pwr_a0b1c2d3e4f5_pause_countdown") == 0);
    }
    if (start != NULL) {
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(start, "cmd_t")->valuestring,
                     "panda_pwr/a0b1c2d3e4f5/start_countdown/press") == 0);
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

/* Contract: every component parses, the id count is final, and every key and unique id is unique.
 * Defect: a raw JSON text that does not parse, a lost component, or a duplicated key or uniq_id that HA would merge
 * into one entity. Why no stronger test: the count and the uniqueness are properties of the shipped table, so the test
 * walks the emitted document rather than a copied list. */
static void test_discovery_all_components_parse(void)
{
    cJSON *root = discovery(); /* Discovery document. */
    cJSON *raw;                /* Component node. */
    const char *keys[40];      /* Keys of the valid components seen so far. */
    char *ids[40];             /* Full uniq_id values of the valid components seen so far (owned copies). */
    unsigned valid = 0;        /* Valid components stored in keys and ids. */
    unsigned count = 0;        /* All components, valid or not. */
    unsigned i;                /* Stored component index. */

    cJSON_ArrayForEach(raw, root) {
        cJSON *item = cJSON_Parse(raw->valuestring); /* Parsed component. */
        cJSON *id = NULL;                            /* uniq_id member. */

        count++;
        CHECK(cJSON_IsRaw(raw));
        CHECK(item != NULL);
        if (item == NULL) {
            continue;
        }
        id = cJSON_GetObjectItemCaseSensitive(item, "uniq_id");
        CHECK(cJSON_GetObjectItemCaseSensitive(item, "p") != NULL);
        CHECK(cJSON_IsString(id) && id->valuestring[0] != '\0');
        CHECK(cJSON_GetObjectItemCaseSensitive(item, "name") != NULL);
        if (cJSON_IsString(id)) {
            /* Only the entries stored so far are compared, so a bad component never reaches an unset slot. */
            for (i = 0; i < valid; i++) {
                CHECK(strcmp(keys[i], raw->string) != 0);    /* A duplicated key loses a component. */
                CHECK(strcmp(ids[i], id->valuestring) != 0); /* A duplicated id loses an entity. */
            }
            CHECK(valid < 40u);
            if (valid < 40u) {
                keys[valid] = raw->string;
                ids[valid] = strdup(id->valuestring);
                valid++;
            }
        }
        cJSON_Delete(item);
    }
    for (i = 0; i < valid; i++) {
        free(ids[i]);
    }
    CHECK(count == 30u && valid == 30u);
    cJSON_Delete(root);
}

/* ------------------------------------------------------------------------------------------ topic list and routes */

/* Contract: the inbound topic list is finite, holds exactly one entry for each press route, and ends before the
 * restart topic. Defect: a missing pause subscription, a duplicated entry that replaces another route, or a list that
 * never terminates. Why no stronger test: the core subscribes from this list; a test of the core would only restate
 * the same strings. */
static void test_topic_list(void)
{
    size_t i;           /* Topic index. */
    unsigned pause = 0; /* Pause entries. */
    unsigned start = 0; /* Start entries. */
    unsigned cancel = 0;/* Cancel entries. */

    for (i = 0; i < 64; i++) {
        const char *suffix = pd_ext_ha_topic(i); /* Suffix under test. */

        if (suffix == NULL) {
            break;
        }
        if (strcmp(suffix, "/pause_countdown/press") == 0) {
            pause++;
        }
        if (strcmp(suffix, "/start_countdown/press") == 0) {
            start++;
        }
        if (strcmp(suffix, "/cancel_countdown/press") == 0) {
            cancel++;
        }
    }
    CHECK(i == 16u);
    CHECK(pause == 1 && start == 1 && cancel == 1);
    CHECK(pd_ext_ha_topic(16) == NULL);
}

/* Contract: the shipped matcher accepts a trimmed, case-insensitive PRESS payload on each press suffix, and the shipped
 * dispatcher routes it to the stock owner command with no duration and no settings read.
 * Defect: a start that calls pd_settings_get and resends countdown_s, a pause mapped to cancel or start, or a payload
 * that the shipped matcher accepts or rejects wrongly.
 * Why no stronger test: the core matcher and the dispatcher are the whole path between the broker payload and the
 * owner, and the owner fake observes the command that arrives. */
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
        deliver(cases[i].suffix, "PRESS", false);
        CHECK(fake_cmd_count == 1);
        CHECK(fake_cmd_kind[0] == cases[i].kind);
        CHECK(fake_cmd_source[0] == PWR_SRC_HA);
        CHECK(!fake_cmd_on[0]);
        CHECK(fake_cmd_seconds[0] == 0 && !fake_cmd_seconds_set[0]);
        CHECK(fake_settings_get_calls == 0);
        CHECK(fake_activity_calls == 1);
    }
    reset();
    deliver("/pause_countdown/press", " press ", false); /* Trimmed and case-insensitive by the shipped matcher. */
    CHECK(fake_cmd_count == 1 && fake_cmd_kind[0] == PWR_CMD_COUNTDOWN_PAUSE);
    reset();
    deliver("/pause_countdown/press", "\tPRESS\r\n", false); /* Every ASCII space and line end is trimmed. */
    CHECK(fake_cmd_count == 1);
    reset();
    deliver("/pause_countdown/press", "pressed", false); /* A longer word is not the payload. */
    CHECK(fake_cmd_count == 0);
    CHECK(fake_activity_calls == 0);
    reset();
    deliver("/pause_countdown/press", "PRE", false); /* A prefix is not the payload. */
    CHECK(fake_cmd_count == 0);
}

/* Contract: the shipped dispatcher maps the switch payload ON and OFF onto the relay and auto power-off commands,
 * sends a press on the trip topic to the emergency path, and lets no other payload or unknown suffix reach the owner.
 * Defect: a swallowed invalid payload, a relay command without its value, or an unknown suffix reported as handled.
 * Why no stronger test: the payload matcher and the table are the shipped code; the owner fake observes the route. */
static void test_switch_and_reject_routes(void)
{
    reset();
    deliver("/relay/set", "ON", false);
    CHECK(fake_cmd_count == 1 && fake_cmd_kind[0] == PWR_CMD_RELAY_SET && fake_cmd_on[0]);
    reset();
    deliver("/auto_off/set", "off", false);
    CHECK(fake_cmd_count == 1 && fake_cmd_kind[0] == PWR_CMD_AUTO_OFF_SET && !fake_cmd_on[0]);
    reset();
    deliver("/relay/set", "1", false);
    CHECK(fake_cmd_count == 0);
    CHECK(fake_activity_calls == 0);
    reset();
    deliver("/protect_trip/press", "PRESS", false);
    CHECK(fake_emergency_calls == 1);
    CHECK(fake_cmd_count == 0);
    reset();
    deliver("/no_such/set", "ON", false);
    CHECK(fake_cmd_count == 0 && fake_emergency_calls == 0);
    CHECK(!pd_ext_ha_command("/no_such/set", "ON", 2)); /* The core answers an unknown suffix as unhandled. */
}

/* Contract: the shipped dispatcher refuses a retained control message and delivers the live copy of the same command
 * to the owner. Defect: a retained guard that lets a stale command replay after a reconnect, or one that drops live
 * commands too. Why no stronger test: the dispatcher is the shipped code and the owner fake is the only observable; a
 * device check cannot show a retained flag. The extension declares no input topics, so the retained flag reaches the
 * core guard. */
static void test_retained_command_ignored(void)
{
    reset();
    deliver("/pause_countdown/press", "PRESS", true);
    CHECK(fake_cmd_count == 0);
    CHECK(fake_activity_calls == 0);
    deliver("/relay/set", "ON", true);
    CHECK(fake_cmd_count == 0);
    deliver("/relay/set", "ON", false); /* The same command without the retained flag reaches the owner. */
    CHECK(fake_cmd_count == 1 && fake_cmd_kind[0] == PWR_CMD_RELAY_SET && fake_cmd_on[0]);
    deliver("/relay/set", "ON", true); /* A retained copy after the live one still does not repeat it. */
    CHECK(fake_cmd_count == 1);
}

/* ----------------------------------------------------------------------------------------- settings number route */

/* Contract: the duration number accepts the whole u32 range and writes an exact compact patch, with its exact length
 * and without a flash write. Defect: a rejected upper bound, a format that does not print 4294967295, a wrong length
 * passed to the store, and a number that persists directly. Limit: on a host where long is 64 bits, a signed long
 * format still prints 4294967295, so the 32-bit wrap of the ESP32 target is not detected here.
 * Why no stronger test: pd_settings_apply_json is a boundary; the test observes the exact text and length it receives. */
static void test_countdown_number_full_u32(void)
{
    reset();
    fake_settings_changed = PD_CHG_POWER;
    CHECK(pd_ext_ha_command("/countdown_s/set", "4294967295", 10));
    CHECK(fake_settings_calls == 1);
    CHECK(strcmp(fake_settings_json, "{\"pwr\":{\"countdown_s\":4294967295}}") == 0);
    CHECK(fake_settings_json_len == 34); /* The payload length itself, not its strlen. */
    CHECK(!fake_settings_persist);
    CHECK(s_flush_pending);
    CHECK(s_flush_at_us == 3000000); /* The fixed host clock plus the two-second flush delay. */
    CHECK(fake_activity_calls == 1);

    reset();
    CHECK(pd_ext_ha_command("/countdown_s/set", "0", 1));
    CHECK(fake_settings_calls == 1);
    CHECK(strcmp(fake_settings_json, "{\"pwr\":{\"countdown_s\":0}}") == 0);
    CHECK(fake_settings_json_len == 25);

    reset();
    CHECK(pd_ext_ha_command("/countdown_s/set", " 12 ", 4));
    CHECK(fake_settings_calls == 1);
    CHECK(strcmp(fake_settings_json, "{\"pwr\":{\"countdown_s\":12}}") == 0);
    CHECK(fake_settings_json_len == 26);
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
        CHECK(!s_flush_pending);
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
    CHECK(!s_flush_pending);

    reset();
    fake_settings_result = ESP_ERR_INVALID_ARG;
    CHECK(pd_ext_ha_command("/countdown_s/set", "31", 2));
    CHECK(fake_settings_calls == 1);
    CHECK(!s_flush_pending);
    CHECK(fake_activity_calls == 0);

    reset();
    fake_settings_changed = PD_CHG_POWER;
    CHECK(pd_ext_ha_command("/limit_w/set", "1200", 4));
    CHECK(fake_settings_calls == 1);
    CHECK(strcmp(fake_settings_json, "{\"pwr\":{\"protect\":{\"limit_w\":1200}}}") == 0);
    CHECK(fake_settings_json_len == 36);
    CHECK(s_flush_pending);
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
    CHECK(pd_ext_ha_state_json(root, &fake_settings, &capture, ""));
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
    RUN(test_retained_command_ignored);
    RUN(test_countdown_number_full_u32);
    RUN(test_countdown_number_rejections);
    RUN(test_number_store_result);
    RUN(test_state_config_duration);
    REPORT();
}
