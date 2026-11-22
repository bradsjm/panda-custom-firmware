/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Contract: for one settings fixture and two printer reports, the light family documents are byte-identical to the
 * documents of commit e196cc0, the last commit before the heater family work. The documents are the Home Assistant
 * state document, the extension discovery components, the web state document, and the full and public settings
 * documents of the light extension.
 *
 * Defect that makes this suite fail: a shared change in the compiled light modules or the shared printer and settings
 * code that changes a light document, for example heater behavior that leaks into the light family or a changed
 * member order.
 *
 * Why no stronger test covers it: the existing light, settings, and printer suites assert individual values. This
 * suite compares the complete serialized documents against stored baseline output from the pre-heater tree.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_timer.h"
#include "pd.h"
#include "pd_bambu_parse.h"
#include "pd_ext.h"
#include "pd_ha_internal.h"
#include "pd_printer.h"
#include "test_hooks.h"

/** Number of documents that this suite compares. */
#define DOC_COUNT 5

/** Longest suite-relative path used by this test. */
#define PATH_MAX_LEN 512

/** Name of each compared document, in output order. */
static const char *const s_doc_names[DOC_COUNT] = {
    "ha_state", "ha_components", "web_state", "settings_full", "settings_public",
};

/** Directory of this suite. */
static char s_suite_dir[PATH_MAX_LEN];

/** Reads one whole file into a heap string. Returns NULL on failure. */
static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    long size;
    char *text;

    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    text = malloc((size_t)size + 1);
    if (text == NULL) {
        fclose(f);
        return NULL;
    }
    if (fread(text, 1, (size_t)size, f) != (size_t)size) {
        free(text);
        fclose(f);
        return NULL;
    }
    fclose(f);
    text[size] = '\0';
    return text;
}

/** Builds a suite-relative path in buf. */
static const char *suite_path(char *buf, const char *relative)
{
    snprintf(buf, PATH_MAX_LEN, "%s/%s", s_suite_dir, relative);
    return buf;
}

/** Adds a string member, substituting an empty string for NULL. */
static void add_string(cJSON *object, const char *name, const char *value)
{
    cJSON_AddStringToObject(object, name, value != NULL ? value : "");
}

/** Builds the settings record from the fixture through the defaults and both extension patch stages. */
static bool build_settings(pd_settings_t *out)
{
    char path[PATH_MAX_LEN];
    char err[96] = "";
    char *text = read_file(suite_path(path, "fixtures/settings.json"));
    cJSON *root;
    pd_settings_t before;
    bool ok;

    if (text == NULL) {
        fprintf(stderr, "light_docs: cannot read fixtures/settings.json\n");
        return false;
    }
    root = cJSON_Parse(text);
    free(text);
    if (root == NULL) {
        fprintf(stderr, "light_docs: fixtures/settings.json is not valid JSON\n");
        return false;
    }
    memset(out, 0, sizeof(*out));
    pd_ext_settings_defaults(out);
    before = *out;
    ok = pd_ext_settings_patch(PD_EXT_SETTINGS_BEFORE_HA, out, &before, root, false, err, sizeof(err));
    if (ok) {
        ok = pd_ext_settings_patch(PD_EXT_SETTINGS_AFTER_HA, out, &before, root, false, err, sizeof(err));
    }
    cJSON_Delete(root);
    if (!ok) {
        fprintf(stderr, "light_docs: settings fixture rejected: %s\n", err);
    }
    return ok;
}

/** Loads the two printer reports into the printer snapshot. */
static bool feed_reports(void)
{
    char path[PATH_MAX_LEN];
    const char *const names[] = {"fixtures/report_printing.json", "fixtures/report_paused.json"};
    uint32_t epoch;

    if (pd_printer_start() != ESP_OK) {
        fprintf(stderr, "light_docs: pd_printer_start failed\n");
        return false;
    }
    /* One printer task tick reads the settings and selects the Bambu source. */
    test_printer_ticks(1);
    epoch = pd_printer_bambu_epoch();
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char *text = read_file(suite_path(path, names[i]));
        bool fed;

        if (text == NULL) {
            fprintf(stderr, "light_docs: cannot read %s\n", names[i]);
            return false;
        }
        fed = pd_printer_bambu_feed(epoch, text, strlen(text));
        free(text);
        if (!fed) {
            fprintf(stderr, "light_docs: printer report %s was not accepted\n", names[i]);
            return false;
        }
    }
    return true;
}

/** Builds the Home Assistant state document as pd_ha.c builds it. */
static cJSON *build_ha_state(void)
{
    pd_settings_t settings;
    pd_ext_ha_capture_t capture;
    pd_net_status_t net;
    pd_event_t event = {0};
    size_t event_count;
    cJSON *root;
    cJSON *system;

    pd_settings_get(&settings);
    pd_ext_ha_printer_capture(&capture);
    pd_ext_ha_capture(&capture, &settings);
    pd_net_status(&net);
    event_count = pd_log_get(&event, 1);
    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    if (!pd_ext_ha_state_json(root, &settings, &capture) ||
        !pd_ext_ha_printer_json(root, &settings, &capture, event_count > 0 ? event.msg : "")) {
        cJSON_Delete(root);
        return NULL;
    }
    system = cJSON_AddObjectToObject(root, "system");
    if (system == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    if (net.sta_connected) {
        pd_ha_add_num(system, "rssi", net.rssi);
    } else {
        pd_ha_add_null(system, "rssi");
    }
    pd_ha_add_str(system, "ip", net.sta_ip);
    pd_ha_add_num(system, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    return root;
}

/** Builds the extension discovery components of the three extension stages. */
static cJSON *build_ha_components(void)
{
    pd_settings_t settings;
    cJSON *root;

    pd_settings_get(&settings);
    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    if (!pd_ext_ha_components(PD_EXT_HA_COMPONENTS_LIGHT, root, &settings, false) ||
        !pd_ext_ha_components(PD_EXT_HA_COMPONENTS_PRINTER, root, &settings, false) ||
        !pd_ext_ha_components(PD_EXT_HA_COMPONENTS_IDENTIFY, root, &settings, false)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

/** Builds the web state document as pd_web.c build_state_json(true) builds it. */
static cJSON *build_web_state(void)
{
    pd_ext_state_capture_t capture;
    pd_net_status_t net;
    pd_ha_status_t ha;
    pd_settings_t settings;
    int64_t now_us;
    cJSON *root;
    cJSON *node;

    pd_ext_state_printer_capture(&capture);
    pd_ext_state_status_capture(&capture);
    pd_net_status(&net);
    pd_ha_status(&ha);
    pd_ext_state_relay_capture(&capture);
    pd_settings_get(&settings);
    now_us = esp_timer_get_time();
    pd_ext_state_frame_capture(&capture);

    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "type", "state");
    cJSON_AddNumberToObject(root, "uptime_s", (double)(now_us / 1000000));
    if (!pd_ext_state_printer_json(root, &settings, &capture, now_us)) {
        cJSON_Delete(root);
        return NULL;
    }
#ifdef PD_BASELINE
    /* The baseline hook takes no settings pointer; the light renderer reads the core modules itself. */
    if (!pd_ext_state_json(root, &capture)) {
#else
    if (!pd_ext_state_json(root, &settings, &capture)) {
#endif
        cJSON_Delete(root);
        return NULL;
    }
    node = cJSON_AddObjectToObject(root, "wifi");
    if (node == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON_AddBoolToObject(node, "configured", net.sta_configured);
    cJSON_AddBoolToObject(node, "connected", net.sta_connected);
    add_string(node, "ssid", net.ssid);
    add_string(node, "ip", net.sta_ip);
    cJSON_AddNumberToObject(node, "rssi", (double)net.rssi);
    if (net.sta_connected) {
        cJSON_AddNumberToObject(node, "since_s", (double)net.sta_since_s);
    } else {
        cJSON_AddNullToObject(node, "since_s");
    }
    add_string(node, "error", net.sta_error);
    cJSON_AddBoolToObject(node, "ap_on", net.ap_on);
    add_string(node, "ap_ip", net.ap_ip);
    add_string(node, "ap_ssid", net.ap_ssid);

    node = cJSON_AddObjectToObject(root, "ha");
    if (node == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON_AddBoolToObject(node, "enabled", ha.enabled);
    cJSON_AddBoolToObject(node, "connected", ha.connected);
    add_string(node, "error", ha.error);
    add_string(node, "base", ha.base);
    cJSON_AddBoolToObject(root, "setup_done", settings.setup_done);
    cJSON_AddNumberToObject(root, "log_seq", (double)pd_log_seq());
    return root;
}

/** Builds one settings document from the extension stages. */
static cJSON *build_settings_doc(bool credentials)
{
    pd_settings_t settings;
    cJSON *root;

    pd_settings_get(&settings);
    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    if (!pd_ext_settings_json(PD_EXT_SETTINGS_BEFORE_HA, root, &settings, credentials) ||
        !pd_ext_settings_json(PD_EXT_SETTINGS_AFTER_HA, root, &settings, credentials)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

/** Returns the serialized document at an index of s_doc_names, or NULL. */
static char *build_document(size_t index)
{
    cJSON *root = NULL;
    char *json;

    switch (index) {
    case 0:
        root = build_ha_state();
        break;
    case 1:
        root = build_ha_components();
        break;
    case 2:
        root = build_web_state();
        break;
    case 3:
        root = build_settings_doc(true);
        break;
    case 4:
        root = build_settings_doc(false);
        break;
    default:
        break;
    }
    if (root == NULL) {
        return NULL;
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/** Writes one expected document. */
static bool write_document(const char *name, const char *json)
{
    char path[PATH_MAX_LEN];
    FILE *f;

    suite_path(path, "expected");
    snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s.json", name);
    f = fopen(path, "wb");
    if (f == NULL) {
        fprintf(stderr, "light_docs: cannot write %s\n", path);
        return false;
    }
    fprintf(f, "%s\n", json);
    fclose(f);
    return true;
}

/** Compares one document with its expected file. */
static bool compare_document(const char *name, const char *json)
{
    char path[PATH_MAX_LEN];
    char actual_path[] = "/tmp/light_docs_actual_XXXXXX";
    char command[PATH_MAX_LEN + 64];
    char *expected;
    FILE *f;
    int fd;
    bool same;

    suite_path(path, "expected");
    snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s.json", name);
    expected = read_file(path);
    if (expected == NULL) {
        fprintf(stderr, "light_docs: missing expected/%s.json\n", name);
        return false;
    }
    /* The stored file ends with one newline. */
    size_t len = strlen(expected);
    if (len > 0 && expected[len - 1] == '\n') {
        expected[len - 1] = '\0';
    }
    same = strcmp(expected, json) == 0;
    if (!same) {
        fd = mkstemp(actual_path);
        if (fd >= 0) {
            f = fdopen(fd, "wb");
            if (f != NULL) {
                fprintf(f, "%s\n", json);
                fclose(f);
            } else {
                close(fd);
            }
            fprintf(stderr, "light_docs: document %s differs\n", name);
            snprintf(command, sizeof(command), "diff -u '%s' '%s'", path, actual_path);
            (void)system(command);
            unlink(actual_path);
        }
    }
    free(expected);
    return same;
}

/** Runs the suite. argv[1] is this suite directory. --write stores the expected files. */
int main(int argc, char **argv)
{
    bool write = false;
    bool ok = true;

    if (argc < 2) {
        fprintf(stderr, "usage: test_light_docs <suite-dir> [--write]\n");
        return 2;
    }
    snprintf(s_suite_dir, sizeof(s_suite_dir), "%s", argv[1]);
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--write") == 0) {
            write = true;
        }
    }

    pd_settings_t settings;
    if (!build_settings(&settings)) {
        return 1;
    }
    test_settings_set(&settings);
    if (!feed_reports()) {
        return 1;
    }
    for (size_t i = 0; i < DOC_COUNT; i++) {
        char *json = build_document(i);
        if (json == NULL) {
            fprintf(stderr, "light_docs: cannot build document %s\n", s_doc_names[i]);
            return 1;
        }
        if (write) {
            ok = write_document(s_doc_names[i], json) && ok;
        } else {
            ok = compare_document(s_doc_names[i], json) && ok;
        }
        free(json);
    }
    if (ok) {
        printf("light_docs: %s %d documents\n", write ? "wrote" : "matched", DOC_COUNT);
    }
    return ok ? 0 : 1;
}
