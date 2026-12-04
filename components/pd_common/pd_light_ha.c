/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Light extension Home Assistant parts: light, logo, mode, speed, standby, reverse, idle music, and identify
 * commands, the printer input and availability, the light state, printer state, and logo state documents, the
 * light and printer discovery components, and the topic suffixes.
 * The core Home Assistant module calls them through the pd_ext.h hooks.
 * Owner: light extension. Contract: pd_ext.h. The code was moved from pd_ha.c.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_ha_internal.h"

/** Log tag for every message from this module. It is the tag that pd_ha.c used before the split. */
static const char *TAG = "ps_ha";

/** Options of the HA Printer state sensor, in phase order. */
static const char *const s_phase_options[] = {
    "idle", "preparing", "printing", "paused", "finished", "failed",
};

/** Number of entries in the printer state option table. */
static const size_t s_phase_option_count = sizeof(s_phase_options) / sizeof(s_phase_options[0]);

/** Online state of the last printer-availability publish: 1 online, 0 offline, -1 none. Only LIVE counts as
 * online; every other link means offline, so reconnect attempts within offline do not republish. */
static int s_last_online = -1;

/** Display names of the HA light effects, in effect order. */
static const char *const s_effect_names[] = {
    "Printer status",
    "Static",
    "Breathing",
    "Strobe",
    "Wave",
    "Marquee",
    "Color cycle",
    "Rainbow",
    "Temperature (Hotend)",
    "Thermometer (Bed)",
    "Cylon",
    "Chase",
    "Twin chase",
    "Rainbow chase",
    "Music pulse",
    "Music level",
    "Music beat",
    "Music bloom",
    "Music rings",
    "Music flow",
    "Music spark",
};

/** Number of entries in the effect name table. */
static const size_t s_effect_count = sizeof(s_effect_names) / sizeof(s_effect_names[0]);

/** Largest number of entries in the effect name table, as a constant for local arrays. */
#define HA_EFFECT_NAMES_MAX (sizeof(s_effect_names) / sizeof(s_effect_names[0]))

/** Index in the effect name table of the first music effect, "Music pulse". */
#define HA_EFFECT_MUSIC_FIRST (1 + (int)PD_FX_COUNT)

/** The name table holds Printer status, every manual effect, and every music effect, in that order. */
_Static_assert(HA_EFFECT_NAMES_MAX == (size_t)(1 + PD_FX_COUNT + PD_MFX_COUNT),
               "HA effect name table does not match the effect enums");

/** Display options of the HA Mode select, which exists only with source none, in wire order of manual and music. */
static const char *const s_mode_options[] = {"My color", "Music"};

/** Number of entries in the mode option table. */
static const size_t s_mode_option_count = sizeof(s_mode_options) / sizeof(s_mode_options[0]);

/** Color modes advertised by the HA light entity with source none. */
static const char *const s_color_modes_rgb[] = {"rgb"};

/** Number of entries in the table of color modes with source none. */
static const size_t s_color_mode_rgb_count = sizeof(s_color_modes_rgb) / sizeof(s_color_modes_rgb[0]);

/** Color modes advertised by the HA light entity with a printer source or ddp: on/off and brightness only. */
static const char *const s_color_modes_brightness[] = {"brightness"};

/** Number of entries in the table of color modes with a printer source or ddp. */
static const size_t s_color_mode_brightness_count =
    sizeof(s_color_modes_brightness) / sizeof(s_color_modes_brightness[0]);

/** Parses a whole decimal payload within a range. */
static bool ha_parse_long(const char *text, long min, long max, long *out)
{
    char *end = NULL; /* First character after the parsed number. */
    long value = 0;   /* Parsed number. */
    if (text == NULL || out == NULL) {
        return false;
    }
    errno = 0;
    value = strtol(text, &end, 10);
    if (end == text || errno != 0) {
        return false;
    }
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') {
        end++;
    }
    if (*end != '\0' || value < min || value > max) {
        return false;
    }
    *out = value;
    return true;
}

/** Maps a light effect name to 0 for Printer status, 1..PD_FX_COUNT for an effect, or -1. */
static int ha_effect_index(const char *name)
{
    size_t index = 0; /* Loop index over the effect names. */
    if (name == NULL) {
        return -1;
    }
    for (index = 0; index < s_effect_count; index++) {
        if (pd_ha_text_equals(name, s_effect_names[index])) {
            return (int)index;
        }
    }
    return -1;
}

/** Returns the display name of a manual effect. */
static const char *ha_effect_display(pd_fx_t fx)
{
    int index = (int)fx + 1; /* Index of the effect in the display table. */
    if (index < 1 || (size_t)index >= s_effect_count) {
        return s_effect_names[1];
    }
    return s_effect_names[index];
}

/** Returns the display name of a music effect. */
static const char *ha_music_effect_display(pd_music_fx_t fx)
{
    int index = HA_EFFECT_MUSIC_FIRST + (int)fx; /* Index of the effect in the display table. */
    if ((int)fx < 0 || index < HA_EFFECT_MUSIC_FIRST || index >= (int)s_effect_count) {
        return s_effect_names[HA_EFFECT_MUSIC_FIRST];
    }
    return s_effect_names[index];
}

/** Returns true when the main light offers the effect at a name table index: Printer status always, a manual effect in the product mask, a music effect with audio. */
static bool ha_main_effect_offered(int index)
{
    if (index == 0) {
        return true;
    }
    if (index < HA_EFFECT_MUSIC_FIRST) {
        return (pd_product()->fx_mask & PD_FX_BIT((pd_fx_t)(index - 1))) != 0;
    }
    return pd_product()->audio != NULL;
}

/** Returns true when the logo offers the effect at a name table index, which is a manual effect in the logo mask. */
static bool ha_logo_effect_offered(int index)
{
    const pd_logo_hw_t *logo = pd_product()->logo; /* Logo hardware of the product. */
    if (logo == NULL || index < 1 || index >= HA_EFFECT_MUSIC_FIRST) {
        return false;
    }
    return (logo->fx_mask & PD_FX_BIT((pd_fx_t)(index - 1))) != 0;
}

/** Fills the effect list of the main light or the logo and returns the entry count. The main list skips Printer status, and it adds the music effects with audio. */
static size_t ha_effect_list(const char **out, bool logo)
{
    size_t count = 0; /* Number of entries written. */
    size_t index = 0; /* Loop index over the name table. */
    for (index = 1; index < s_effect_count; index++) {
        bool offered = logo ? ha_logo_effect_offered((int)index)
                            : ha_main_effect_offered((int)index); /* True when the light offers the entry. */
        if (offered) {
            out[count++] = s_effect_names[index];
        }
    }
    return count;
}

/** Returns true when the source is Bambu or Home Assistant, the only sources with a printer link, phases, and idle music. */
static bool ha_printer_source(const pd_settings_t *settings)
{
    return settings->printer.source == PD_SRC_BAMBU || settings->printer.source == PD_SRC_HA;
}

/** Returns true when the light has on/off and brightness only, which is the case with a printer source or with ddp. */
static bool ha_basic_light(const pd_settings_t *settings)
{
    return settings->printer.source != PD_SRC_NONE;
}

/** Returns the wire name of a light mode used by the HA Mode select. */
static const char *ha_mode_name(pd_mode_t mode)
{
    if (mode == PD_MODE_PRINTER) {
        return "printer";
    }
    if (mode == PD_MODE_MUSIC) {
        return "music";
    }
    return "manual";
}

/** Request of one light command: the parsed values that the mutator writes. */
typedef struct {
    bool has_power;      /**< True when the command sets the master power. */
    bool power;          /**< Requested master power. */
    bool has_brightness; /**< True when the command sets the master brightness. */
    uint8_t brightness;  /**< Requested master brightness 0..100. */
    bool has_color;      /**< True when the command sets an RGB color. */
    pd_rgb_t color;      /**< Requested color. */
    int effect;          /**< -1 none, 0 Printer status, 1.. a manual or music effect. */
} ha_light_req_t;

/** Request of one mode command. */
typedef struct {
    pd_mode_t mode; /**< Requested light mode. */
} ha_mode_req_t;

/** Request of one speed command. */
typedef struct {
    uint8_t speed; /**< Requested profile speed 1..100. */
} ha_speed_req_t;

/** Request of one standby command. */
typedef struct {
    uint16_t minutes; /**< Requested idle minutes before standby. */
} ha_standby_req_t;

/** Request of one reverse-direction command. */
typedef struct {
    bool reverse; /**< Requested strip direction. */
} ha_reverse_req_t;

/** Request of one idle-music command. */
typedef struct {
    bool idle_music; /**< Requested idle music setting. */
} ha_idle_req_t;

/** Request of one logo command: the parsed values that the mutator writes. */
typedef struct {
    bool has_power;      /**< True when the command sets the logo power. */
    bool power;          /**< Requested logo power. */
    bool has_brightness; /**< True when the command sets the logo brightness. */
    uint8_t brightness;  /**< Requested logo brightness 0..100. */
    bool has_color;      /**< True when the command sets the logo color. */
    pd_rgb_t color;      /**< Requested logo color. */
    int fx;              /**< Logo effect, -1 when none. */
} ha_logo_req_t;

/** Request of one logo speed command. */
typedef struct {
    uint8_t speed; /**< Requested logo speed 1..100. */
} ha_logo_speed_req_t;

/**
 * Writes one light command to the candidate. It refuses a color or effect for a source that has
 * on/off and brightness only, the Printer status effect without a printer source, and any result
 * whose source and mode pair the settings codec refuses.
 */
static bool ha_light_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    const ha_light_req_t *r = ctx;      /* Parsed command. */
    bool basic = cand->printer.source != PD_SRC_NONE; /* True for every source with a printer or DDP. */
    bool music_target;                  /* True when the color writes the music profile. */
    const char *bad;                    /* Refusal text of the source and mode rule. */

    if (basic && (r->has_color || r->effect >= 0)) {
        snprintf(err, err_len, "this source allows only on/off and brightness");
        return false;
    }
    if (!basic && r->effect == 0) {
        snprintf(err, err_len, "the Printer status effect needs a printer source");
        return false;
    }
    /* Brightness is the master brightness in every mode, so only a color can target the music profile. */
    music_target = r->effect >= HA_EFFECT_MUSIC_FIRST ||
                   (r->effect < 0 && r->has_color && cand->light.mode == PD_MODE_MUSIC);
    if (r->has_power) {
        cand->light.power = r->power;
    }
    if (r->has_brightness) {
        cand->light.brightness = r->brightness;
    }
    if (r->effect > 0 && r->effect < HA_EFFECT_MUSIC_FIRST) {
        cand->light.mode = PD_MODE_MANUAL;
        cand->light.manual.fx = (pd_fx_t)(r->effect - 1);
    }
    if (r->effect >= HA_EFFECT_MUSIC_FIRST) {
        cand->light.mode = PD_MODE_MUSIC;
        cand->light.music.fx = (pd_music_fx_t)(r->effect - HA_EFFECT_MUSIC_FIRST);
    }
    if (r->has_color) {
        cand->light.mode = music_target ? PD_MODE_MUSIC : PD_MODE_MANUAL;
        if (music_target) {
            cand->light.music.color = r->color;
        } else {
            cand->light.manual.color = r->color;
        }
    }
    bad = pd_light_mode_error(cand->printer.source, cand->light.mode);
    if (bad != NULL) {
        snprintf(err, err_len, "%s", bad);
        return false;
    }
    return true;
}

/** Writes one mode command. It refuses DDP and a mode that does not match the printer source. */
static bool ha_mode_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    const ha_mode_req_t *r = ctx; /* Parsed command. */

    if (cand->printer.source == PD_SRC_DDP || ha_printer_source(cand) != (r->mode == PD_MODE_PRINTER)) {
        snprintf(err, err_len, "mode %s does not fit the current source", ha_mode_name(r->mode));
        return false;
    }
    cand->light.mode = r->mode;
    return true;
}

/** Writes one speed command to the music profile in music mode, else to the manual profile. */
static bool ha_speed_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    const ha_speed_req_t *r = ctx; /* Parsed command. */

    if (ha_basic_light(cand)) {
        snprintf(err, err_len, "this source has no effect speed");
        return false;
    }
    if (cand->light.mode == PD_MODE_MUSIC) {
        cand->light.music.speed = r->speed;
    } else {
        cand->light.manual.speed = r->speed;
    }
    return true;
}

/** Writes one standby command. */
static bool ha_standby_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    const ha_standby_req_t *r = ctx; /* Parsed command. */

    (void)err;
    (void)err_len;
    cand->light.standby_min = r->minutes;
    return true;
}

/** Writes one reverse-direction command. */
static bool ha_reverse_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    const ha_reverse_req_t *r = ctx; /* Parsed command. */

    (void)err;
    (void)err_len;
    cand->light.reverse = r->reverse;
    return true;
}

/** Writes one idle-music command. It refuses a source that has no printer link. */
static bool ha_idle_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    const ha_idle_req_t *r = ctx; /* Parsed command. */

    if (!ha_printer_source(cand)) {
        snprintf(err, err_len, "only a printer source has idle music");
        return false;
    }
    cand->light.idle_music = r->idle_music;
    return true;
}

/** Writes one logo command. Every field is independent of the printer state. */
static bool ha_logo_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    const ha_logo_req_t *r = ctx; /* Parsed command. */

    (void)err;
    (void)err_len;
    if (r->has_power) {
        cand->light.logo.power = r->power;
    }
    if (r->has_brightness) {
        cand->light.logo.brightness = r->brightness;
    }
    if (r->has_color) {
        cand->light.logo.color = r->color;
    }
    if (r->fx >= 0) {
        cand->light.logo.fx = (pd_fx_t)r->fx;
    }
    return true;
}

/** Writes one logo speed command. */
static bool ha_logo_speed_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    const ha_logo_speed_req_t *r = ctx; /* Parsed command. */

    (void)err;
    (void)err_len;
    cand->light.logo.speed = r->speed;
    return true;
}

/**
 * Runs one typed Home Assistant settings write. A refusal is logged with the reason from the mutator.
 * A success counts as user activity and defers the flash flush when a group changed.
 */
static bool ha_apply(pd_settings_mutate_fn fn, void *req, const char *what)
{
    uint32_t changed = 0;      /* Changed groups reported by the store. */
    char error[96] = {0};      /* Refusal text of the mutator or the store. */
    esp_err_t err;             /* Result of the store. */

    err = pd_settings_update(fn, req, false, &changed, error, sizeof(error));
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "%s ignored: %s", what, error[0] != '\0' ? error : esp_err_to_name(err));
        return false;
    }
    pd_activity();
    if (changed != 0) {
        pd_ha_defer_flush();
    }
    return true;
}

/** Parses one HA JSON light command into a request and applies it. */
static bool ha_cmd_light(const char *payload)
{
    cJSON *root = cJSON_Parse(payload); /* Parsed HA light command. */
    cJSON *item = NULL;                 /* Current command field. */
    ha_light_req_t req = {.effect = -1}; /* Parsed request. */
    bool ok = true;                     /* True while the command is valid. */

    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        ESP_LOGD(TAG, "Light command is not a JSON object");
        return false;
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "state");
    if (item != NULL) {
        if (!cJSON_IsString(item)) {
            ok = false;
        } else if (pd_ha_text_equals(item->valuestring, "ON")) {
            req.has_power = true;
            req.power = true;
        } else if (pd_ha_text_equals(item->valuestring, "OFF")) {
            req.has_power = true;
            req.power = false;
        } else {
            ok = false;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (ok && item != NULL) {
        if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > 255) {
            ok = false;
        } else {
            /* The wire brightness is 0..255: report it as master brightness 0..100. */
            int brightness = (int)((item->valuedouble * 100.0 + 127.5) / 255.0);

            req.has_brightness = true;
            req.brightness = (uint8_t)(brightness < 0 ? 0 : brightness > 100 ? 100 : brightness);
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "color");
    if (ok && item != NULL) {
        cJSON *red = cJSON_GetObjectItemCaseSensitive(item, "r");   /* Red channel. */
        cJSON *green = cJSON_GetObjectItemCaseSensitive(item, "g"); /* Green channel. */
        cJSON *blue = cJSON_GetObjectItemCaseSensitive(item, "b");  /* Blue channel. */
        if (!cJSON_IsObject(item) || !cJSON_IsNumber(red) || !cJSON_IsNumber(green) ||
            !cJSON_IsNumber(blue) || red->valuedouble < 0 || red->valuedouble > 255 ||
            green->valuedouble < 0 || green->valuedouble > 255 || blue->valuedouble < 0 ||
            blue->valuedouble > 255) {
            ok = false;
        } else {
            req.has_color = true;
            req.color.r = (uint8_t)red->valueint;
            req.color.g = (uint8_t)green->valueint;
            req.color.b = (uint8_t)blue->valueint;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "effect");
    if (ok && item != NULL) {
        if (!cJSON_IsString(item)) {
            ok = false;
        } else {
            req.effect = ha_effect_index(item->valuestring);
            if (req.effect < 0 || !ha_main_effect_offered(req.effect)) {
                ok = false;
            }
        }
    }

    cJSON_Delete(root);
    if (!ok) {
        ESP_LOGD(TAG, "Light command ignored: invalid value");
        return false;
    }
    return ha_apply(ha_light_mutate, &req, "Light command");
}

/** Parses one HA JSON logo command into a request and applies it. */
static bool ha_cmd_logo(const char *payload)
{
    cJSON *root = cJSON_Parse(payload); /* Parsed HA logo command. */
    cJSON *item = NULL;                 /* Current command field. */
    ha_logo_req_t req = {.fx = -1};     /* Parsed request. */
    bool ok = true;                     /* True while the command is valid. */
    bool any = false;                   /* True when at least one field is present. */

    if (pd_product()->logo == NULL) {
        cJSON_Delete(root);
        ESP_LOGI(TAG, "Logo command ignored: this product has no logo");
        return false;
    }
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        ESP_LOGD(TAG, "Logo command is not a JSON object");
        return false;
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "state");
    if (item != NULL) {
        any = true;
        if (cJSON_IsString(item) && pd_ha_text_equals(item->valuestring, "ON")) {
            req.has_power = true;
            req.power = true;
        } else if (cJSON_IsString(item) && pd_ha_text_equals(item->valuestring, "OFF")) {
            req.has_power = true;
            req.power = false;
        } else {
            ok = false;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (ok && item != NULL) {
        any = true;
        if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > 255) {
            ok = false;
        } else {
            int percent = (int)((item->valuedouble * 100.0 + 127.5) / 255.0); /* Brightness in 0..100. */

            req.has_brightness = true;
            req.brightness = (uint8_t)(percent > 100 ? 100 : percent);
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "color");
    if (ok && item != NULL) {
        cJSON *red = cJSON_GetObjectItemCaseSensitive(item, "r");   /* Red channel. */
        cJSON *green = cJSON_GetObjectItemCaseSensitive(item, "g"); /* Green channel. */
        cJSON *blue = cJSON_GetObjectItemCaseSensitive(item, "b");  /* Blue channel. */

        any = true;
        if (!cJSON_IsObject(item) || !cJSON_IsNumber(red) || !cJSON_IsNumber(green) ||
            !cJSON_IsNumber(blue) || red->valuedouble < 0 || red->valuedouble > 255 ||
            green->valuedouble < 0 || green->valuedouble > 255 || blue->valuedouble < 0 ||
            blue->valuedouble > 255) {
            ok = false;
        } else {
            req.has_color = true;
            req.color.r = (uint8_t)red->valueint;
            req.color.g = (uint8_t)green->valueint;
            req.color.b = (uint8_t)blue->valueint;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "effect");
    if (ok && item != NULL) {
        int effect = cJSON_IsString(item) ? ha_effect_index(item->valuestring) : -1; /* Name table index. */

        any = true;
        if (!ha_logo_effect_offered(effect)) {
            ok = false;
        } else {
            req.fx = effect - 1;
        }
    }

    cJSON_Delete(root);
    if (!ok || !any) {
        ESP_LOGD(TAG, "Logo command ignored: invalid or empty");
        return false;
    }
    return ha_apply(ha_logo_mutate, &req, "Logo command");
}

/** Parses one HA logo speed command into a request and applies it. */
static bool ha_cmd_logo_speed(const char *payload)
{
    long speed = 0;                     /* Requested logo speed. */
    ha_logo_speed_req_t req;            /* Parsed request. */

    if (pd_product()->logo == NULL) {
        ESP_LOGI(TAG, "Logo speed command ignored: this product has no logo");
        return false;
    }
    if (!ha_parse_long(payload, 1, 100, &speed)) {
        ESP_LOGD(TAG, "Logo speed command ignored: invalid value");
        return false;
    }
    req.speed = (uint8_t)speed;
    return ha_apply(ha_logo_speed_mutate, &req, "Logo speed command");
}

/** Parses one HA mode command into a request and applies it. */
static bool ha_cmd_mode(const char *payload)
{
    ha_mode_req_t req; /* Parsed request. */

    if (pd_product()->audio == NULL) {
        /* Without audio there is no music mode and no Mode select. */
        ESP_LOGI(TAG, "Mode command ignored: this product has no music mode");
        return false;
    }
    if (pd_ha_text_equals(payload, "printer")) {
        req.mode = PD_MODE_PRINTER;
    } else if (pd_ha_text_equals(payload, "manual")) {
        req.mode = PD_MODE_MANUAL;
    } else if (pd_ha_text_equals(payload, "music")) {
        req.mode = PD_MODE_MUSIC;
    } else {
        ESP_LOGD(TAG, "Mode command ignored: invalid value");
        return false;
    }
    return ha_apply(ha_mode_mutate, &req, "Mode command");
}

/** Parses one HA speed command into a request and applies it. */
static bool ha_cmd_speed(const char *payload)
{
    long speed = 0;          /* Requested profile speed. */
    ha_speed_req_t req;      /* Parsed request. */

    if (!ha_parse_long(payload, 1, 100, &speed)) {
        ESP_LOGD(TAG, "Speed command ignored: invalid value");
        return false;
    }
    req.speed = (uint8_t)speed;
    return ha_apply(ha_speed_mutate, &req, "Speed command");
}

/** Parses one HA standby-minutes command into a request and applies it. */
static bool ha_cmd_standby(const char *payload)
{
    long minutes = 0;          /* Requested standby timeout. */
    ha_standby_req_t req;      /* Parsed request. */

    if (!ha_parse_long(payload, 0, 240, &minutes) || (minutes > 0 && minutes < 5)) {
        ESP_LOGD(TAG, "Standby command ignored: invalid value");
        return false;
    }
    req.minutes = (uint16_t)minutes;
    return ha_apply(ha_standby_mutate, &req, "Standby command");
}

/** Parses one HA reverse-direction command into a request and applies it. */
static bool ha_cmd_reverse(const char *payload)
{
    ha_reverse_req_t req; /* Parsed request. */

    if (pd_ha_text_equals(payload, "ON")) {
        req.reverse = true;
    } else if (pd_ha_text_equals(payload, "OFF")) {
        req.reverse = false;
    } else {
        ESP_LOGD(TAG, "Reverse command ignored: invalid value");
        return false;
    }
    return ha_apply(ha_reverse_mutate, &req, "Reverse command");
}

/** Parses one HA idle-music command into a request and applies it. */
static bool ha_cmd_idle_music(const char *payload)
{
    ha_idle_req_t req; /* Parsed request. */

    if (pd_product()->audio == NULL) {
        ESP_LOGI(TAG, "Idle music command ignored: this product has no audio");
        return false;
    }
    if (pd_ha_text_equals(payload, "ON")) {
        req.idle_music = true;
    } else if (pd_ha_text_equals(payload, "OFF")) {
        req.idle_music = false;
    } else {
        ESP_LOGD(TAG, "Idle music command ignored: invalid value");
        return false;
    }
    return ha_apply(ha_idle_mutate, &req, "Idle music command");
}

/** Runs the LED channel-order test after one Home Assistant request. */
static bool ha_cmd_identify(const char *payload)
{
    esp_err_t err = ESP_OK; /* Result of the color test. */
    if (!pd_ha_text_equals(payload, "PRESS")) {
        ESP_LOGD(TAG, "Identify command ignored: invalid value");
        return false;
    }
    err = pd_light_color_test();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Identify failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

/** Adds the bar and printer availability lists with mode "all" and reports success. */
static bool ha_add_printer_availability(cJSON *object, const char *bar_topic,
                                        const char *printer_topic)
{
    cJSON *list = cJSON_AddArrayToObject(object, "availability"); /* Availability list owned by object. */
    return list != NULL && pd_ha_add_availability_entry(list, bar_topic) &&
           pd_ha_add_availability_entry(list, printer_topic) &&
           pd_ha_add_str(object, "availability_mode", "all");
}

/** Adds a removal stub for a component: only its platform, which tells HA to remove the entity. Returns false on failure. */
static bool ha_add_removal_stub(cJSON *components, const char *key, const char *platform)
{
    cJSON *component = cJSON_AddObjectToObject(components, key); /* Stub object. */
    return component != NULL && pd_ha_add_str(component, "platform", platform);
}

/** Builds the JSON state document of the Logo light for the logo state topic. Returns NULL on failure. */
char *pd_ext_ha_logo_state(void)
{
    pd_settings_t settings;     /* Snapshot of the current settings. */
    cJSON *root = NULL;         /* State document root. */
    cJSON *color_object = NULL; /* Color object. */
    int brightness = 0;         /* Reported brightness scaled to 0..255. */
    bool ok = true;             /* True while the document is complete. */
    char *json = NULL;          /* Serialized state document. */

    pd_settings_get(&settings);
    brightness = (int)settings.light.logo.brightness;
    if (brightness > 100) {
        brightness = 100;
    }
    brightness = (brightness * 255 + 50) / 100;

    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    /* The logo power is independent of the master power, standby, and the printer state. */
    ok = pd_ha_add_str(root, "state", settings.light.logo.power ? "ON" : "OFF");
    ok = ok && pd_ha_add_num(root, "brightness", brightness);
    color_object = ok ? cJSON_AddObjectToObject(root, "color") : NULL;
    ok = ok && color_object != NULL;
    ok = ok && pd_ha_add_num(color_object, "r", settings.light.logo.color.r);
    ok = ok && pd_ha_add_num(color_object, "g", settings.light.logo.color.g);
    ok = ok && pd_ha_add_num(color_object, "b", settings.light.logo.color.b);
    ok = ok && pd_ha_add_str(root, "color_mode", "rgb");
    ok = ok && pd_ha_add_str(root, "effect", ha_effect_display(settings.light.logo.fx));
    ok = ok && pd_ha_add_num(root, "speed", settings.light.logo.speed);
    if (ok) {
        json = cJSON_PrintUnformatted(root);
    }
    cJSON_Delete(root);
    return json;
}

/** Copies the printer snapshot and then the light status for the Home Assistant state document. */
void pd_ext_ha_capture(pd_ext_ha_capture_t *out, const pd_settings_t *settings)
{
    (void)settings;
    pd_printer_get(&out->printer);
    pd_light_status(&out->status);
}

/** Appends the light fields to the Home Assistant state document. Defined below. */
static bool ha_light_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture);

/** Appends the printer object to the Home Assistant state document: phase, progress, remaining time, stage, link, name, ip, and last event. */
static bool ha_printer_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture,
                                  const char *last_event)
{
    const pd_printer_snapshot_t *printer = &capture->printer; /* Printer snapshot copied by the core. */
    cJSON *printer_object = NULL;   /* Printer object. */
    const char *stage = "";         /* Human-readable stage text. */
    char stage_buf[48] = {0};       /* Buffer for the stage text. */
    bool ok = true;                 /* True while the object is complete. */

    if (printer->stage > 0 && printer->stage != 255) {
        stage = pd_stage_text(printer->stage, stage_buf, sizeof(stage_buf));
        if (stage == NULL) {
            stage = "";
        }
    }
    printer_object = cJSON_AddObjectToObject(root, "printer");
    ok = printer_object != NULL;
    ok = ok && pd_ha_add_str(printer_object, "phase", pd_phase_name(printer->phase));
    if (printer->progress >= 0) {
        ok = ok && pd_ha_add_num(printer_object, "progress", printer->progress);
    } else {
        ok = ok && pd_ha_add_null(printer_object, "progress");
    }
    if (printer->remaining_min >= 0) {
        ok = ok && pd_ha_add_num(printer_object, "remaining_min", printer->remaining_min);
    } else {
        ok = ok && pd_ha_add_null(printer_object, "remaining_min");
    }
    ok = ok && pd_ha_add_str(printer_object, "stage", stage);
    ok = ok && pd_ha_add_str(printer_object, "link", pd_link_name(printer->link));
    ok = ok && pd_ha_add_str(printer_object, "name", settings->printer.pr_name);
    ok = ok && pd_ha_add_str(printer_object, "ip", settings->printer.pr_ip);
    ok = ok && pd_ha_add_str(printer_object, "last_event", last_event);
    return ok;
}

/** Appends the light fields first and then the printer object to the Home Assistant state document. Returns false on allocation failure. */
bool pd_ext_ha_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture,
                          const char *last_event)
{
    if (!ha_light_state_json(root, settings, capture)) {
        return false;
    }
    return ha_printer_state_json(root, settings, capture, last_event);
}

/** Handles the printer input topic. Returns true for that topic, also when the message is retained or invalid. */
bool pd_ext_ha_input(const char *suffix, const char *payload, size_t len, bool retained)
{
    if (strcmp(suffix, "/printer/input") != 0) {
        return false;
    }
    if (retained) {
        ESP_LOGD(TAG, "Ignored retained printer snapshot");
        return true;
    }
    esp_err_t err = pd_printer_ha_input(payload, len); /* Snapshot result. */
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Printer snapshot rejected: %s", esp_err_to_name(err));
    }
    return true;
}

/** Marks the MQTT client as connected or disconnected for the Home Assistant printer source. */
void pd_ext_ha_up(bool up)
{
    pd_printer_ha_up(up);
}

/** Publishes the printer-link availability when its online state changed, or when forced. */
void pd_ext_ha_availability(bool force)
{
    pd_printer_snapshot_t snapshot; /* Current printer snapshot. */
    char topic[64];                 /* Printer availability topic. */
    int online = 0;                 /* 1 when the link is live, else 0. */
    const char *payload = NULL;     /* Availability word for the online state. */
    pd_printer_get(&snapshot);
    online = snapshot.link == PD_LINK_LIVE ? 1 : 0;
    if (!force && s_last_online == online) {
        return;
    }
    payload = online ? "online" : "offline";
    pd_ha_topic(topic, sizeof(topic), "/printer/availability");
    if (pd_ha_publish(topic, payload, 1, 1)) {
        s_last_online = online;
    }
}

/** Forgets the last published printer-link availability. */
void pd_ext_ha_reset(void)
{
    s_last_online = -1;
}

/** Appends the light fields to the Home Assistant state document: state, brightness, color, effect, mode, speed, standby, reverse, and idle music. */
static bool ha_light_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture)
{
    cJSON *color_object = NULL;     /* Color object. */
    pd_rgb_t color = {0, 0, 0};     /* Base color of the selected profile. */
    int brightness = 0;             /* Reported brightness scaled to 0..255. */
    bool ok = true;                 /* True while the document is complete. */
    bool on = false;                /* Reported light power state. */
    bool music_mode = false;        /* True while the music profile is the shown profile. */

    music_mode = pd_product()->audio != NULL && settings->light.mode == PD_MODE_MUSIC;
    /* Brightness is the master brightness in every mode: music mode reports the same value it writes. */
    brightness = (int)settings->light.brightness;
    if (brightness > 100) {
        brightness = 100;
    }
    brightness = (brightness * 255 + 50) / 100;
    on = settings->light.power && !capture->status.standby;

    /* The color is reported with source none only: the manual or the music base color. */
    color = music_mode ? settings->light.music.color : settings->light.manual.color;

    ok = pd_ha_add_str(root, "state", on ? "ON" : "OFF");
    ok = ok && pd_ha_add_num(root, "brightness", brightness);
    if (ha_basic_light(settings)) {
        /* A printer source or ddp gives the light on/off and brightness only. */
        ok = ok && pd_ha_add_str(root, "color_mode", "brightness");
    } else {
        color_object = ok ? cJSON_AddObjectToObject(root, "color") : NULL;
        ok = ok && color_object != NULL;
        ok = ok && pd_ha_add_num(color_object, "r", color.r);
        ok = ok && pd_ha_add_num(color_object, "g", color.g);
        ok = ok && pd_ha_add_num(color_object, "b", color.b);
        ok = ok && pd_ha_add_str(root, "color_mode", "rgb");
        if (music_mode) {
            ok = ok && pd_ha_add_str(root, "effect", ha_music_effect_display(settings->light.music.fx));
        } else {
            ok = ok && pd_ha_add_str(root, "effect", ha_effect_display(settings->light.manual.fx));
        }
        if (pd_product()->audio != NULL) {
            /* Only a product with audio has the Mode select that reads this field. */
            ok = ok && pd_ha_add_str(root, "mode", ha_mode_name(settings->light.mode));
        }
        ok = ok && pd_ha_add_num(root, "speed", music_mode ? settings->light.music.speed : settings->light.manual.speed);
    }
    ok = ok && pd_ha_add_num(root, "standby_min", settings->light.standby_min);
    ok = ok && pd_ha_add_str(root, "reverse", settings->light.reverse ? "ON" : "OFF");
    if (ha_printer_source(settings) && pd_product()->audio != NULL) {
        ok = ok && pd_ha_add_str(root, "idle_music", settings->light.idle_music ? "ON" : "OFF");
    }
    ok = ok && pd_ha_add_bool(root, "standby", capture->status.standby);
    return ok;
}

/** Adds the printer state, progress, remaining time, stage, and printer connection components to the discovery component map. */
static bool ha_printer_components(cJSON *components)
{
    cJSON *component = NULL;                  /* Component under construction. */
    char state_topic[64];                     /* Shared state topic. */
    char availability_topic[64];              /* Bar availability topic. */
    char printer_availability_topic[64];      /* Printer availability topic. */
    char uid[48];                             /* Unique id under construction. */
    bool ok = true;                           /* True while every member was added. */

    pd_ha_topic(state_topic, sizeof(state_topic), "/state");
    pd_ha_topic(availability_topic, sizeof(availability_topic), "/availability");
    pd_ha_topic(printer_availability_topic, sizeof(printer_availability_topic),
             "/printer/availability");

    component = cJSON_AddObjectToObject(components, "printer_state");
    pd_ha_unique_id(uid, sizeof(uid), "printer_state");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "Printer state") &&
         pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "device_class", "enum") &&
         pd_ha_add_array(component, "options", s_phase_options, s_phase_option_count) &&
         pd_ha_add_str(component, "value_template",
                    "{{ None if value_json.printer.phase == 'unknown' "
                    "else value_json.printer.phase }}") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        return false;
    }

    component = cJSON_AddObjectToObject(components, "progress");
    pd_ha_unique_id(uid, sizeof(uid), "progress");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "Progress") && pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "value_template", "{{ value_json.printer.progress }}") &&
         pd_ha_add_str(component, "unit_of_measurement", "%") &&
         pd_ha_add_str(component, "state_class", "measurement") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        return false;
    }

    component = cJSON_AddObjectToObject(components, "remaining");
    pd_ha_unique_id(uid, sizeof(uid), "remaining");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "Remaining time") &&
         pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "value_template", "{{ value_json.printer.remaining_min }}") &&
         pd_ha_add_str(component, "device_class", "duration") &&
         pd_ha_add_str(component, "unit_of_measurement", "min") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        return false;
    }

    component = cJSON_AddObjectToObject(components, "stage");
    pd_ha_unique_id(uid, sizeof(uid), "stage");
    ok = component != NULL && pd_ha_add_str(component, "platform", "sensor") &&
         pd_ha_add_str(component, "name", "Stage") && pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "value_template", "{{ value_json.printer.stage }}") &&
         ha_add_printer_availability(component, availability_topic,
                                     printer_availability_topic);
    if (!ok) {
        return false;
    }

    component = cJSON_AddObjectToObject(components, "printer_link");
    pd_ha_unique_id(uid, sizeof(uid), "printer_link");
    ok = component != NULL && pd_ha_add_str(component, "platform", "binary_sensor") &&
         pd_ha_add_str(component, "name", "Printer connection") &&
         pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "device_class", "connectivity") &&
         pd_ha_add_str(component, "entity_category", "diagnostic") &&
         pd_ha_add_str(component, "value_template",
                    "{{ 'ON' if value_json.printer.link == 'live' else 'OFF' }}") &&
         pd_ha_add_str(component, "json_attributes_topic", state_topic) &&
         pd_ha_add_str(component, "json_attributes_template", "{{ value_json.printer | tojson }}");
    if (!ok) {
        return false;
    }
    return true;
}

/** Adds the identify button to the discovery component map. Returns false on allocation failure. */
static bool ha_identify_component(cJSON *components)
{
    cJSON *component = cJSON_AddObjectToObject(components, "identify"); /* Component under construction. */
    char command_topic[64];                                             /* Command topic under construction. */
    char uid[48];                                                       /* Unique id under construction. */

    pd_ha_unique_id(uid, sizeof(uid), "identify");
    pd_ha_topic(command_topic, sizeof(command_topic), "/identify");
    return component != NULL && pd_ha_add_str(component, "platform", "button") &&
           pd_ha_add_str(component, "name", "Identify") && pd_ha_add_str(component, "unique_id", uid) &&
           pd_ha_add_str(component, "device_class", "identify") &&
           pd_ha_add_str(component, "entity_category", "config") &&
           pd_ha_add_str(component, "command_topic", command_topic) &&
           pd_ha_add_str(component, "payload_press", "PRESS");
}

/** Adds the light components, then the printer components, and then the identify button to the discovery component map. */
bool pd_ext_ha_components(cJSON *components, const pd_settings_t *settings, bool removal_stubs)
{
    cJSON *component = NULL;                  /* Component under construction. */
    char state_topic[64];                     /* Shared state topic. */
    char command_topic[64];                   /* Command topic under construction. */
    char uid[48];                             /* Unique id under construction. */
    bool ok = true;                           /* True while every member was added. */
    bool basic_light = ha_basic_light(settings);       /* True with a printer source or ddp: brightness light only. */
    bool printer_source = ha_printer_source(settings); /* True with a printer source: the idle music switch exists. */
    bool audio = pd_product()->audio != NULL;                  /* True with audio: the Mode select and the idle music switch can exist. */
    const pd_logo_hw_t *logo = pd_product()->logo;     /* Logo hardware, or NULL without a logo. */
    const char *effects[HA_EFFECT_NAMES_MAX];          /* Effect names offered by one light. */
    size_t effect_count = 0;                           /* Number of entries in the effect list. */

    effect_count = ha_effect_list(effects, false);
    pd_ha_topic(state_topic, sizeof(state_topic), "/state");
    component = cJSON_AddObjectToObject(components, "light");
    pd_ha_unique_id(uid, sizeof(uid), "light");
    pd_ha_topic(command_topic, sizeof(command_topic), "/light/set");
    ok = component != NULL && pd_ha_add_str(component, "platform", "light") &&
         pd_ha_add_null(component, "name") && pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "schema", "json") && pd_ha_add_bool(component, "brightness", true) &&
         pd_ha_add_num(component, "brightness_scale", 255) &&
         (basic_light ? pd_ha_add_array(component, "supported_color_modes", s_color_modes_brightness,
                                   s_color_mode_brightness_count)
                    : pd_ha_add_array(component, "supported_color_modes", s_color_modes_rgb,
                                   s_color_mode_rgb_count)) &&
         /* The effect list skips "Printer status", which only a printer source has. */
         (basic_light || (pd_ha_add_bool(component, "effect", true) &&
                        pd_ha_add_array(component, "effect_list", effects, effect_count))) &&
         pd_ha_add_str(component, "command_topic", command_topic) &&
         pd_ha_add_str(component, "state_topic", state_topic);
    if (!ok) {
        return false;
    }

    if (!basic_light && audio) {
        component = cJSON_AddObjectToObject(components, "mode");
        pd_ha_unique_id(uid, sizeof(uid), "mode");
        pd_ha_topic(command_topic, sizeof(command_topic), "/mode/set");
        ok = component != NULL && pd_ha_add_str(component, "platform", "select") &&
             pd_ha_add_str(component, "name", "Mode") && pd_ha_add_str(component, "unique_id", uid) &&
             pd_ha_add_str(component, "command_topic", command_topic) &&
             pd_ha_add_str(component, "state_topic", state_topic) &&
             pd_ha_add_array(component, "options", s_mode_options, s_mode_option_count) &&
             pd_ha_add_str(component, "value_template",
                        "{{ 'Music' if value_json.mode == 'music' else 'My color' }}") &&
             pd_ha_add_str(component, "command_template",
                        "{{ 'music' if value == 'Music' else 'manual' }}");
        if (!ok) {
            return false;
        }
    } else if (removal_stubs && audio) {
        if (!ha_add_removal_stub(components, "mode", "select")) {
            return false;
        }
    }

    if (!basic_light) {
        component = cJSON_AddObjectToObject(components, "speed");
        pd_ha_unique_id(uid, sizeof(uid), "speed");
        pd_ha_topic(command_topic, sizeof(command_topic), "/speed/set");
        ok = component != NULL && pd_ha_add_str(component, "platform", "number") &&
             pd_ha_add_str(component, "name", "Effect speed") &&
             pd_ha_add_str(component, "unique_id", uid) &&
             pd_ha_add_str(component, "command_topic", command_topic) &&
             pd_ha_add_str(component, "state_topic", state_topic) &&
             pd_ha_add_str(component, "value_template", "{{ value_json.speed }}") &&
             pd_ha_add_num(component, "min", 1) && pd_ha_add_num(component, "max", 100) &&
             pd_ha_add_num(component, "step", 1) && pd_ha_add_str(component, "mode", "slider") &&
             pd_ha_add_str(component, "entity_category", "config");
        if (!ok) {
            return false;
        }
    } else if (removal_stubs) {
        if (!ha_add_removal_stub(components, "speed", "number")) {
            return false;
        }
    }

    component = cJSON_AddObjectToObject(components, "standby");
    pd_ha_unique_id(uid, sizeof(uid), "standby");
    pd_ha_topic(command_topic, sizeof(command_topic), "/standby/set");
    ok = component != NULL && pd_ha_add_str(component, "platform", "number") &&
         pd_ha_add_str(component, "name", "Standby timeout") &&
         pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "command_topic", command_topic) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "value_template", "{{ value_json.standby_min }}") &&
         pd_ha_add_str(component, "device_class", "duration") &&
         pd_ha_add_str(component, "unit_of_measurement", "min") &&
         pd_ha_add_num(component, "min", 0) && pd_ha_add_num(component, "max", 240) &&
         pd_ha_add_num(component, "step", 5) && pd_ha_add_str(component, "mode", "box") &&
         pd_ha_add_str(component, "entity_category", "config");
    if (!ok) {
        return false;
    }

    component = cJSON_AddObjectToObject(components, "reverse");
    pd_ha_unique_id(uid, sizeof(uid), "reverse");
    pd_ha_topic(command_topic, sizeof(command_topic), "/reverse/set");
    ok = component != NULL && pd_ha_add_str(component, "platform", "switch") &&
         pd_ha_add_str(component, "name", "Reverse") && pd_ha_add_str(component, "unique_id", uid) &&
         pd_ha_add_str(component, "command_topic", command_topic) &&
         pd_ha_add_str(component, "state_topic", state_topic) &&
         pd_ha_add_str(component, "value_template", "{{ value_json.reverse }}") &&
         pd_ha_add_str(component, "payload_on", "ON") &&
         pd_ha_add_str(component, "payload_off", "OFF") &&
         pd_ha_add_str(component, "state_on", "ON") &&
         pd_ha_add_str(component, "state_off", "OFF") &&
         pd_ha_add_str(component, "entity_category", "config");
    if (!ok) {
        return false;
    }

    if (printer_source && audio) {
        component = cJSON_AddObjectToObject(components, "idle_music");
        pd_ha_unique_id(uid, sizeof(uid), "idle_music");
        pd_ha_topic(command_topic, sizeof(command_topic), "/idle_music/set");
        ok = component != NULL && pd_ha_add_str(component, "platform", "switch") &&
             pd_ha_add_str(component, "name", "Music when idle") &&
             pd_ha_add_str(component, "unique_id", uid) &&
             pd_ha_add_str(component, "command_topic", command_topic) &&
             pd_ha_add_str(component, "state_topic", state_topic) &&
             pd_ha_add_str(component, "value_template", "{{ value_json.idle_music }}") &&
             pd_ha_add_str(component, "payload_on", "ON") &&
             pd_ha_add_str(component, "payload_off", "OFF") &&
             pd_ha_add_str(component, "state_on", "ON") &&
             pd_ha_add_str(component, "state_off", "OFF") &&
             pd_ha_add_str(component, "entity_category", "config");
        if (!ok) {
            return false;
        }
    } else if (removal_stubs && audio) {
        if (!ha_add_removal_stub(components, "idle_music", "switch")) {
            return false;
        }
    }

    if (logo != NULL) {
        /* The Logo light and its speed number depend on no source, and they read the logo state topic. */
        char logo_state_topic[64]; /* Logo state topic. */
        pd_ha_topic(logo_state_topic, sizeof(logo_state_topic), "/logo/state");
        effect_count = ha_effect_list(effects, true);
        component = cJSON_AddObjectToObject(components, "logo_light");
        pd_ha_unique_id(uid, sizeof(uid), "logo_light");
        pd_ha_topic(command_topic, sizeof(command_topic), "/logo/set");
        ok = component != NULL && pd_ha_add_str(component, "platform", "light") &&
             pd_ha_add_str(component, "name", "Logo") && pd_ha_add_str(component, "unique_id", uid) &&
             pd_ha_add_str(component, "schema", "json") && pd_ha_add_bool(component, "brightness", true) &&
             pd_ha_add_num(component, "brightness_scale", 255) &&
             pd_ha_add_array(component, "supported_color_modes", s_color_modes_rgb, s_color_mode_rgb_count) &&
             pd_ha_add_bool(component, "effect", true) &&
             pd_ha_add_array(component, "effect_list", effects, effect_count) &&
             pd_ha_add_str(component, "command_topic", command_topic) &&
             pd_ha_add_str(component, "state_topic", logo_state_topic);
        if (!ok) {
            return false;
        }

        component = cJSON_AddObjectToObject(components, "logo_speed");
        pd_ha_unique_id(uid, sizeof(uid), "logo_speed");
        pd_ha_topic(command_topic, sizeof(command_topic), "/logo/speed/set");
        ok = component != NULL && pd_ha_add_str(component, "platform", "number") &&
             pd_ha_add_str(component, "name", "Logo effect speed") &&
             pd_ha_add_str(component, "unique_id", uid) &&
             pd_ha_add_str(component, "command_topic", command_topic) &&
             pd_ha_add_str(component, "state_topic", logo_state_topic) &&
             pd_ha_add_str(component, "value_template", "{{ value_json.speed }}") &&
             pd_ha_add_num(component, "min", 1) && pd_ha_add_num(component, "max", 100) &&
             pd_ha_add_num(component, "step", 1) && pd_ha_add_str(component, "mode", "slider") &&
             pd_ha_add_str(component, "entity_category", "config");
        if (!ok) {
            return false;
        }
    }
    if (!ha_printer_components(components)) {
        return false;
    }
    return ha_identify_component(components);
}

/** Runs one light command by topic suffix. Returns true when the suffix belongs to the light extension. */
bool pd_ext_ha_command(const char *suffix, const char *payload, size_t len)
{
    (void)len;
    if (strcmp(suffix, "/light/set") == 0) {
        (void)ha_cmd_light(payload);
    } else if (strcmp(suffix, "/mode/set") == 0) {
        (void)ha_cmd_mode(payload);
    } else if (strcmp(suffix, "/speed/set") == 0) {
        (void)ha_cmd_speed(payload);
    } else if (strcmp(suffix, "/standby/set") == 0) {
        (void)ha_cmd_standby(payload);
    } else if (strcmp(suffix, "/reverse/set") == 0) {
        (void)ha_cmd_reverse(payload);
    } else if (strcmp(suffix, "/idle_music/set") == 0) {
        (void)ha_cmd_idle_music(payload);
    } else if (strcmp(suffix, "/identify") == 0) {
        (void)ha_cmd_identify(payload);
    } else if (strcmp(suffix, "/logo/set") == 0) {
        (void)ha_cmd_logo(payload);
    } else if (strcmp(suffix, "/logo/speed/set") == 0) {
        (void)ha_cmd_logo_speed(payload);
    } else {
        return false;
    }
    return true;
}

/** Returns the light and printer topic suffix at an index: the pre-restart topics first and then the post-restart topics. An empty string is a slot that this product does not have, NULL is after the last slot. */
const char *pd_ext_ha_topic(size_t index)
{
    /** Inbound topic suffixes, relative to the base topic. */
    static const char *const topics[] = {
        "/light/set", "/mode/set", "/speed/set", "/standby/set", "/reverse/set", "/idle_music/set",
        "/identify", "/printer/input", "/logo/set", "/logo/speed/set",
    };
    const char *suffix = NULL; /* Suffix of the slot. */

    if (index >= sizeof(topics) / sizeof(topics[0])) {
        return NULL;
    }
    suffix = topics[index];
    if (pd_product()->audio == NULL && (strcmp(suffix, "/mode/set") == 0 || strcmp(suffix, "/idle_music/set") == 0)) {
        return ""; /* A product without audio has no Mode select and no idle music switch. */
    }
    if (pd_product()->logo == NULL && strncmp(suffix, "/logo/", 6) == 0) {
        return ""; /* A product without a logo has no logo light. */
    }
    return suffix;
}

void pd_ext_ha_discovery_before(void)
{
    /* The light family publishes one device document and needs no migration. */
}

bool pd_ext_ha_discovery_after(bool published)
{
    (void)published; /* The light family publishes one device document and needs no migration. */
    return true;
}
