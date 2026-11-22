/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Shared printer settings: the "source" member and the "printer" section of the settings document, their JSON form,
 * their change bits, and the printer-IP update of the SSDP follower. The light settings delegate here and keep their
 * source and mode rules; the heater settings delegate here and accept Bambu or none only.
 * Owner: shared printer module. Contract: system contract 7.1 and 10.3; docs/API.md "Settings document".
 * The code was moved from pd_light_settings.c without a change of behavior.
 */
#include <ctype.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"

#include "pd.h"
#include "pd_printer_settings.h"
#include "pd_settings_codec.h"

/** Wire names of the sources, indexed by pd_source_t. */
static const char *const s_sources[] = {"none", "bambu", "ha", "ddp"};
/** Number of entries of s_sources. */
#define SOURCE_COUNT (sizeof(s_sources) / sizeof((s_sources)[0]))

/** Applies the "printer" section of a patch. */
static bool patch_printer(pd_settings_t *s, const cJSON *sec, verr_t *e)
{
    if (sec == NULL) {
        return true;
    }
    if (!pd_codec_rd_str(sec, "printer.", "name", s->printer.pr_name, sizeof(s->printer.pr_name), 0, true, e) ||
        !pd_codec_rd_str(sec, "printer.", "serial", s->printer.pr_serial, sizeof(s->printer.pr_serial), 0, true,
                         e)) {
        return false;
    }
    /* The MQTT topic device/<serial>/report is case sensitive, so the stored serial is upper case. */
    for (char *c = s->printer.pr_serial; *c != '\0'; c++) {
        *c = (char)toupper((unsigned char)*c);
    }
    return pd_codec_rd_ip(sec, "printer.", "ip", s->printer.pr_ip, sizeof(s->printer.pr_ip), false, e) &&
           pd_codec_rd_secret(sec, "printer.", "access_code", s->printer.pr_code, sizeof(s->printer.pr_code), 1, e) &&
           pd_codec_rd_str(sec, "printer.", "model", s->printer.pr_model, sizeof(s->printer.pr_model), 0, true, e) &&
           pd_codec_rd_bool(sec, "printer.", "auto_address", &s->printer.auto_address, e);
}

/** Reads one source value against the accepted mask. owner holds the value, pre is the error prefix. */
static bool read_source(const cJSON *owner, const char *pre, uint32_t sources, pd_source_t *out, verr_t *e)
{
    const char *names[SOURCE_COUNT]; /* Wire names of the accepted sources. */
    int values[SOURCE_COUNT];        /* Source enum values, same order as names. */
    size_t count = 0;                /* Number of accepted sources. */
    size_t i;                        /* Source index. */
    int pick = 0;                    /* Index into the accepted list. */

    for (i = 0; i < SOURCE_COUNT; i++) {
        if ((sources & PD_PRINTER_SRC_BIT((pd_source_t)i)) != 0u) {
            names[count] = s_sources[i];
            values[count] = (int)i;
            count++;
        }
    }
    if (count == 0u) {
        return pd_codec_bad(e, "%ssource is not accepted by this product", pre);
    }
    if (!pd_codec_rd_enum(owner, pre, "source", names, count, &pick, e)) {
        return false;
    }
    *out = (pd_source_t)values[pick];
    return true;
}

bool pd_printer_settings_patch(pd_settings_t *s, const cJSON *root, uint32_t sources, char *err, size_t err_len)
{
    verr_t ve = {err, err_len}; /* Error message destination. */
    const cJSON *sec = NULL;    /* The printer section or NULL. */

    if (s == NULL) {
        return false;
    }
    if (root == NULL) {
        return true;
    }
    if (cJSON_GetObjectItemCaseSensitive(root, "source") != NULL) {
        pd_source_t source; /* Parsed source. */

        if (!read_source(root, "", sources, &source, &ve)) {
            return false;
        }
        s->printer.source = source;
    }
    return pd_codec_rd_section(root, "printer", &sec, &ve) && patch_printer(s, sec, &ve);
}

bool pd_printer_settings_patch_nested(pd_settings_t *s, const cJSON *root, uint32_t sources, char *err,
                                      size_t err_len)
{
    verr_t ve = {err, err_len}; /* Error message destination. */
    const cJSON *sec = NULL;    /* The printer section or NULL. */
    pd_source_t nested;         /* Nested source value. */

    if (s == NULL) {
        return false;
    }
    if (root == NULL) {
        return true;
    }
    if (!pd_codec_rd_section(root, "printer", &sec, &ve)) {
        return false;
    }
    if (!pd_printer_settings_patch(s, root, sources, err, err_len)) {
        return false;
    }
    /* The disconnect payload of amendment U10 puts the source inside the printer section; the nested value wins. */
    if (sec != NULL && cJSON_GetObjectItemCaseSensitive(sec, "source") != NULL) {
        if (!read_source(sec, "printer.", sources, &nested, &ve)) {
            return false;
        }
        s->printer.source = nested;
    }
    return true;
}

bool pd_printer_settings_json(cJSON *root, const pd_settings_t *s, bool credentials)
{
    cJSON *pr;      /* Printer section object. */
    bool ok = true; /* True while no allocation failed. */

    if (root == NULL || s == NULL) {
        return false;
    }
    ok = ok && cJSON_AddStringToObject(root, "source", s_sources[s->printer.source]) != NULL;

    pr = cJSON_AddObjectToObject(root, "printer");
    ok = ok && pr != NULL && cJSON_AddStringToObject(pr, "name", s->printer.pr_name) != NULL &&
         cJSON_AddStringToObject(pr, "serial", s->printer.pr_serial) != NULL &&
         cJSON_AddStringToObject(pr, "ip", s->printer.pr_ip) != NULL &&
         pd_codec_add_secret(pr, "access_code", s->printer.pr_code, credentials) &&
         cJSON_AddStringToObject(pr, "model", s->printer.pr_model) != NULL &&
         cJSON_AddBoolToObject(pr, "auto_address", s->printer.auto_address) != NULL;
    return ok;
}

uint32_t pd_printer_settings_diff(const pd_settings_t *a, const pd_settings_t *b)
{
    uint32_t m = 0; /* Changed groups. */

    if (a == NULL || b == NULL) {
        return PD_CHG_SOURCE | PD_CHG_PRINTER;
    }
    if (a->printer.source != b->printer.source) {
        m |= PD_CHG_SOURCE;
    }
    if (strcmp(a->printer.pr_name, b->printer.pr_name) != 0 ||
        strcmp(a->printer.pr_serial, b->printer.pr_serial) != 0 || strcmp(a->printer.pr_ip, b->printer.pr_ip) != 0 ||
        strcmp(a->printer.pr_code, b->printer.pr_code) != 0 ||
        strcmp(a->printer.pr_model, b->printer.pr_model) != 0 ||
        a->printer.auto_address != b->printer.auto_address) {
        m |= PD_CHG_PRINTER;
    }
    return m;
}

esp_err_t pd_printer_settings_printer_ip(pd_settings_t *candidate, const char *serial, const char *ip, bool *changed)
{
    if (changed != NULL) {
        *changed = false;
    }
    if (candidate == NULL || serial == NULL || ip == NULL || strlen(ip) >= PD_LEN_IP ||
        !pd_codec_valid_ipv4(ip, NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (candidate->printer.source != PD_SRC_BAMBU || !candidate->printer.auto_address ||
        candidate->printer.pr_serial[0] == '\0' || strcasecmp(candidate->printer.pr_serial, serial) != 0) {
        return ESP_ERR_INVALID_STATE;
    }
    if (strcmp(candidate->printer.pr_ip, ip) == 0) {
        return ESP_OK;
    }
    memset(candidate->printer.pr_ip, 0, sizeof(candidate->printer.pr_ip));
    memcpy(candidate->printer.pr_ip, ip, strlen(ip));
    if (changed != NULL) {
        *changed = true;
    }
    return ESP_OK;
}
