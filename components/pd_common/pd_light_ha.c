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

/** Printer link included in the last printer-availability publish, or -1. */
static int s_last_link = -1;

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
    return pd_product()->audio;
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

/** Formats a color as a lowercase "#rrggbb" string. */
static void ha_hex_color(char *out, size_t len, pd_rgb_t color)
{
    snprintf(out, len, "#%02x%02x%02x", color.r, color.g, color.b);
}

/** Applies a light patch and takes ownership of the light object. */
static bool ha_apply_patch(cJSON *light, const char *what)
{
    cJSON *root = cJSON_CreateObject(); /* Settings document wrapper. */
    char *json = NULL;                  /* Serialized settings patch. */
    char error[96] = {0};               /* Plain-language apply failure reason. */
    uint32_t changed = 0;               /* Change mask reported by settings. */
    esp_err_t err = ESP_OK;             /* Result of the settings apply. */
    if (root == NULL || light == NULL) {
        cJSON_Delete(root);
        cJSON_Delete(light);
        ESP_LOGE(TAG, "%s: out of memory", what);
        return false;
    }
    if (!cJSON_AddItemToObject(root, "light", light)) {
        cJSON_Delete(root);
        cJSON_Delete(light);
        ESP_LOGE(TAG, "%s: out of memory", what);
        return false;
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) {
        ESP_LOGE(TAG, "%s: out of memory", what);
        return false;
    }
    err = pd_settings_apply_json(json, strlen(json), false, &changed, error, sizeof(error));
    cJSON_free(json);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s rejected: %s", what, error[0] != '\0' ? error : esp_err_to_name(err));
        return false;
    }
    pd_activity();
    if (changed != 0) {
        pd_ha_defer_flush();
    }
    return true;
}

/** Applies one HA JSON light command. */
static bool ha_cmd_light(const char *payload)
{
    cJSON *root = cJSON_Parse(payload); /* Parsed HA light command. */
    cJSON *light = NULL;                         /* Settings light patch. */
    cJSON *item = NULL;                          /* Current command field. */
    cJSON *manual = NULL;                        /* Manual profile patch. */
    cJSON *music = NULL;                         /* Music profile patch. */
    pd_settings_t settings;                      /* Current settings, which select the target profile. */
    bool ok = true;                              /* True while the command is valid. */
    bool has_power = false;                      /* True when the command sets power. */
    bool power = false;                          /* Requested master power. */
    bool has_brightness = false;                 /* True when the command sets brightness. */
    int brightness = 0;                          /* Requested brightness in 0..100. */
    bool has_color = false;                      /* True when the command sets an RGB color. */
    pd_rgb_t color = {0, 0, 0};                  /* Requested color. */
    int effect = -1;                             /* 0 is Printer status, 1.. is a manual or music effect. */
    bool music_target = false;                   /* True when the command writes the music profile. */
    pd_music_fx_t music_fx = PD_MFX_PULSE;       /* Requested music effect. */
    const char *mode = NULL;                     /* Mode selected by this command. */
    char hex[8] = {0};                           /* Color formatted as "#rrggbb". */

    pd_settings_get(&settings);
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        ESP_LOGD(TAG, "Light command is not a JSON object");
        return false;
    }
    light = cJSON_CreateObject();
    if (light == NULL) {
        cJSON_Delete(root);
        ESP_LOGE(TAG, "Light command: out of memory");
        return false;
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "state");
    if (item != NULL) {
        if (!cJSON_IsString(item)) {
            ok = false;
        } else if (pd_ha_text_equals(item->valuestring, "ON")) {
            has_power = true;
            power = true;
        } else if (pd_ha_text_equals(item->valuestring, "OFF")) {
            has_power = true;
            power = false;
        } else {
            ok = false;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (ok && item != NULL) {
        if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > 255) {
            ok = false;
        } else {
            has_brightness = true;
            brightness = (int)((item->valuedouble * 100.0 + 127.5) / 255.0);
            if (brightness < 0) {
                brightness = 0;
            } else if (brightness > 100) {
                brightness = 100;
            }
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
            has_color = true;
            color.r = (uint8_t)red->valueint;
            color.g = (uint8_t)green->valueint;
            color.b = (uint8_t)blue->valueint;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "effect");
    if (ok && item != NULL) {
        if (!cJSON_IsString(item)) {
            ok = false;
        } else {
            effect = ha_effect_index(item->valuestring);
            if (effect < 0 || !ha_main_effect_offered(effect)) {
                ok = false;
            }
        }
    }

    if (ok && ha_basic_light(&settings) && (has_color || effect >= 0)) {
        /* A printer source or ddp gives the light on/off and brightness only. */
        cJSON_Delete(root);
        cJSON_Delete(light);
        ESP_LOGI(TAG, "Light command ignored: this source allows only on/off and brightness");
        return false;
    }
    if (ok && !ha_basic_light(&settings) && effect == 0) {
        /* The Printer status effect needs a printer source. */
        cJSON_Delete(root);
        cJSON_Delete(light);
        ESP_LOGI(TAG, "Light command ignored: the Printer status effect needs a printer source");
        return false;
    }

    if (ok) {
        /* A music effect, or a change while music mode runs, targets the music profile. */
        music_target = effect >= HA_EFFECT_MUSIC_FIRST ||
                       (effect < 0 && (has_color || has_brightness) && settings.light.mode == PD_MODE_MUSIC);
        if (effect > 0 && effect < HA_EFFECT_MUSIC_FIRST) {
            mode = "manual";
        }
        if (effect >= HA_EFFECT_MUSIC_FIRST) {
            mode = "music";
            music_fx = (pd_music_fx_t)(effect - HA_EFFECT_MUSIC_FIRST);
        }
        if (has_color) {
            mode = music_target ? "music" : "manual";
        }
        if (has_power) {
            ok = pd_ha_add_bool(light, "power", power);
        }
        if (ok && has_brightness && !music_target) {
            ok = pd_ha_add_num(light, "brightness", brightness);
        }
        if (ok && mode != NULL) {
            ok = pd_ha_add_str(light, "mode", mode);
        }
        if (ok && music_target) {
            music = cJSON_AddObjectToObject(light, "music");
            ok = music != NULL;
            if (ok && effect >= HA_EFFECT_MUSIC_FIRST) {
                ok = pd_ha_add_str(music, "effect", pd_music_fx_name(music_fx));
            }
            if (ok && has_brightness) {
                ok = pd_ha_add_num(music, "brightness", brightness);
            }
            if (ok && has_color) {
                ha_hex_color(hex, sizeof(hex), color);
                ok = pd_ha_add_str(music, "color", hex);
            }
        }
        if (ok && !music_target && effect > 0 && effect < HA_EFFECT_MUSIC_FIRST) {
            manual = cJSON_AddObjectToObject(light, "manual");
            ok = manual != NULL;
            if (ok) {
                ok = pd_ha_add_str(manual, "effect", pd_fx_name((pd_fx_t)(effect - 1)));
            }
        }
        if (ok && !music_target && has_color) {
            if (manual == NULL) {
                manual = cJSON_AddObjectToObject(light, "manual");
                ok = manual != NULL;
            }
            if (ok) {
                ha_hex_color(hex, sizeof(hex), color);
                ok = pd_ha_add_str(manual, "color", hex);
            }
        }
    }

    cJSON_Delete(root);
    if (!ok) {
        cJSON_Delete(light);
        ESP_LOGD(TAG, "Light command ignored: invalid value");
        return false;
    }
    return ha_apply_patch(light, "Light command");
}

/** Applies one HA JSON light command of the Logo light as a light.logo patch. */
static bool ha_cmd_logo(const char *payload)
{
    cJSON *root = cJSON_Parse(payload); /* Parsed HA light command. */
    cJSON *light = NULL;                         /* Settings light patch. */
    cJSON *logo = NULL;                          /* The light.logo patch inside the light patch. */
    cJSON *item = NULL;                          /* Current command field. */
    bool ok = true;                              /* True while the command is valid. */
    char hex[8] = {0};                           /* Color formatted as "#rrggbb". */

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
    light = cJSON_CreateObject();
    logo = light != NULL ? cJSON_AddObjectToObject(light, "logo") : NULL;
    if (logo == NULL) {
        cJSON_Delete(light);
        cJSON_Delete(root);
        ESP_LOGE(TAG, "Logo command: out of memory");
        return false;
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "state");
    if (item != NULL) {
        if (cJSON_IsString(item) && pd_ha_text_equals(item->valuestring, "ON")) {
            ok = pd_ha_add_bool(logo, "power", true);
        } else if (cJSON_IsString(item) && pd_ha_text_equals(item->valuestring, "OFF")) {
            ok = pd_ha_add_bool(logo, "power", false);
        } else {
            ok = false;
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (ok && item != NULL) {
        if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > 255) {
            ok = false;
        } else {
            int percent = (int)((item->valuedouble * 100.0 + 127.5) / 255.0); /* Brightness in 0..100. */
            ok = pd_ha_add_num(logo, "brightness", percent > 100 ? 100 : percent);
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
            pd_rgb_t color = {(uint8_t)red->valueint, (uint8_t)green->valueint,
                              (uint8_t)blue->valueint}; /* Requested color. */
            ha_hex_color(hex, sizeof(hex), color);
            ok = pd_ha_add_str(logo, "color", hex);
        }
    }

    item = cJSON_GetObjectItemCaseSensitive(root, "effect");
    if (ok && item != NULL) {
        int effect = cJSON_IsString(item) ? ha_effect_index(item->valuestring) : -1; /* Name table index. */
        if (!ha_logo_effect_offered(effect)) {
            ok = false;
        } else {
            ok = pd_ha_add_str(logo, "effect", pd_fx_name((pd_fx_t)(effect - 1)));
        }
    }

    cJSON_Delete(root);
    if (!ok || logo->child == NULL) {
        cJSON_Delete(light);
        ESP_LOGD(TAG, "Logo command ignored: invalid or empty");
        return false;
    }
    return ha_apply_patch(light, "Logo command");
}

/** Applies one HA speed command to the logo profile. */
static bool ha_cmd_logo_speed(const char *payload)
{
    long speed = 0;      /* Requested logo speed. */
    cJSON *light = NULL; /* Settings light patch. */
    cJSON *logo = NULL;  /* The light.logo patch inside the light patch. */

    if (pd_product()->logo == NULL) {
        ESP_LOGI(TAG, "Logo speed command ignored: this product has no logo");
        return false;
    }
    if (!ha_parse_long(payload, 1, 100, &speed)) {
        ESP_LOGD(TAG, "Logo speed command ignored: invalid value");
        return false;
    }
    light = cJSON_CreateObject();
    logo = light != NULL ? cJSON_AddObjectToObject(light, "logo") : NULL;
    if (logo == NULL || !pd_ha_add_num(logo, "speed", speed)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Logo speed command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Logo speed command");
}

/** Applies one HA mode command. */
static bool ha_cmd_mode(const char *payload)
{
    const char *mode = NULL;     /* Wire mode name from the payload. */
    cJSON *light = NULL;         /* Settings light patch. */
    pd_settings_t settings;      /* Current settings, which decide the modes that are allowed. */
    pd_settings_get(&settings);
    if (!pd_product()->audio) {
        /* Without audio there is no music mode and no Mode select. */
        ESP_LOGI(TAG, "Mode command ignored: this product has no music mode");
        return false;
    }
    if (pd_ha_text_equals(payload, "printer")) {
        mode = "printer";
    } else if (pd_ha_text_equals(payload, "manual")) {
        mode = "manual";
    } else if (pd_ha_text_equals(payload, "music")) {
        mode = "music";
    } else {
        ESP_LOGD(TAG, "Mode command ignored: invalid value");
        return false;
    }
    if (settings.printer.source == PD_SRC_DDP || ha_printer_source(&settings) != (strcmp(mode, "printer") == 0)) {
        /* Printer mode belongs to a printer source. My color and Music belong to source none. Source ddp has no mode select. */
        ESP_LOGI(TAG, "Mode command ignored: mode %s does not fit the current source", mode);
        return false;
    }
    light = cJSON_CreateObject();
    if (light == NULL || !pd_ha_add_str(light, "mode", mode)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Mode command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Mode command");
}

/** Applies one HA speed command to the manual or music profile. */
static bool ha_cmd_speed(const char *payload)
{
    long speed = 0;              /* Requested profile speed. */
    pd_settings_t settings;      /* Current settings, which select the profile. */
    cJSON *light = NULL;         /* Settings light patch. */
    cJSON *profile = NULL;       /* Manual or music profile patch. */
    const char *section = NULL;  /* Name of the profile section. */

    pd_settings_get(&settings);
    if (ha_basic_light(&settings)) {
        ESP_LOGI(TAG, "Speed command ignored: this source has no effect speed");
        return false;
    }
    section = settings.light.mode == PD_MODE_MUSIC ? "music" : "manual";
    if (!ha_parse_long(payload, 1, 100, &speed)) {
        ESP_LOGD(TAG, "Speed command ignored: invalid value");
        return false;
    }
    light = cJSON_CreateObject();
    profile = light != NULL ? cJSON_AddObjectToObject(light, section) : NULL;
    if (profile == NULL || !pd_ha_add_num(profile, "speed", speed)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Speed command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Speed command");
}

/** Applies one HA standby-minutes command. */
static bool ha_cmd_standby(const char *payload)
{
    long minutes = 0;    /* Requested standby timeout. */
    cJSON *light = NULL; /* Settings light patch. */
    if (!ha_parse_long(payload, 0, 240, &minutes) || (minutes > 0 && minutes < 5)) {
        ESP_LOGD(TAG, "Standby command ignored: invalid value");
        return false;
    }
    light = cJSON_CreateObject();
    if (light == NULL || !pd_ha_add_num(light, "standby_min", minutes)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Standby command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Standby command");
}

/** Applies one HA reverse-direction command. */
static bool ha_cmd_reverse(const char *payload)
{
    bool reverse = false; /* Requested strip direction. */
    bool valid = false;   /* True when the payload is ON or OFF. */
    cJSON *light = NULL;  /* Settings light patch. */
    if (pd_ha_text_equals(payload, "ON")) {
        reverse = true;
        valid = true;
    } else if (pd_ha_text_equals(payload, "OFF")) {
        reverse = false;
        valid = true;
    }
    if (!valid) {
        ESP_LOGD(TAG, "Reverse command ignored: invalid value");
        return false;
    }
    light = cJSON_CreateObject();
    if (light == NULL || !pd_ha_add_bool(light, "reverse", reverse)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Reverse command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Reverse command");
}

/** Applies one HA idle-music command. */
static bool ha_cmd_idle_music(const char *payload)
{
    bool idle_music = false; /* Requested idle music setting. */
    bool valid = false;      /* True when the payload is ON or OFF. */
    cJSON *light = NULL;     /* Settings light patch. */
    pd_settings_t settings;  /* Current settings, which decide whether idle music exists. */
    pd_settings_get(&settings);
    if (!pd_product()->audio) {
        ESP_LOGI(TAG, "Idle music command ignored: this product has no audio");
        return false;
    }
    if (!ha_printer_source(&settings)) {
        ESP_LOGI(TAG, "Idle music command ignored: only a printer source has idle music");
        return false;
    }
    if (pd_ha_text_equals(payload, "ON")) {
        idle_music = true;
        valid = true;
    } else if (pd_ha_text_equals(payload, "OFF")) {
        idle_music = false;
        valid = true;
    }
    if (!valid) {
        ESP_LOGD(TAG, "Idle music command ignored: invalid value");
        return false;
    }
    light = cJSON_CreateObject();
    if (light == NULL || !pd_ha_add_bool(light, "idle_music", idle_music)) {
        cJSON_Delete(light);
        ESP_LOGE(TAG, "Idle music command: out of memory");
        return false;
    }
    return ha_apply_patch(light, "Idle music command");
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

/** Copies the printer snapshot at the position of the old printer getter of the state builder. */
void pd_ext_ha_printer_capture(pd_ext_ha_capture_t *out)
{
    pd_printer_get(&out->printer);
}

/** Appends the printer object to the Home Assistant state document: phase, progress, remaining time, stage, link, name, ip, and last event. */
bool pd_ext_ha_printer_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture,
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

/** Publishes the printer-link availability when it changed, or when forced. */
void pd_ext_ha_availability(bool force)
{
    pd_printer_snapshot_t snapshot; /* Current printer snapshot. */
    char topic[64];                 /* Printer availability topic. */
    const char *payload = NULL;     /* Availability word for the current link. */
    pd_printer_get(&snapshot);
    if (!force && s_last_link == (int)snapshot.link) {
        return;
    }
    payload = snapshot.link == PD_LINK_LIVE ? "online" : "offline";
    pd_ha_topic(topic, sizeof(topic), "/printer/availability");
    if (pd_ha_publish(topic, payload, 1, 1)) {
        s_last_link = (int)snapshot.link;
    }
}

/** Forgets the last published printer-link availability. */
void pd_ext_ha_reset(void)
{
    s_last_link = -1;
}

/** Copies the light status at the position of the old light status getter of the state builder. */
void pd_ext_ha_capture(pd_ext_ha_capture_t *out, const pd_settings_t *settings)
{
    (void)settings;
    pd_light_status(&out->status);
}

/** Appends the light fields to the Home Assistant state document: state, brightness, color, effect, mode, speed, standby, reverse, and idle music. */
bool pd_ext_ha_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture)
{
    cJSON *color_object = NULL;     /* Color object. */
    pd_rgb_t color = {0, 0, 0};     /* Base color of the selected profile. */
    int brightness = 0;             /* Reported brightness scaled to 0..255. */
    bool ok = true;                 /* True while the document is complete. */
    bool on = false;                /* Reported light power state. */
    bool music_mode = false;        /* True while the music profile is the shown profile. */

    music_mode = pd_product()->audio && settings->light.mode == PD_MODE_MUSIC;
    brightness = (int)(music_mode ? settings->light.music.brightness : settings->light.brightness);
    if (brightness < 0) {
        brightness = 0;
    } else if (brightness > 100) {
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
        if (pd_product()->audio) {
            /* Only a product with audio has the Mode select that reads this field. */
            ok = ok && pd_ha_add_str(root, "mode", ha_mode_name(settings->light.mode));
        }
        ok = ok && pd_ha_add_num(root, "speed", music_mode ? settings->light.music.speed : settings->light.manual.speed);
    }
    ok = ok && pd_ha_add_num(root, "standby_min", settings->light.standby_min);
    ok = ok && pd_ha_add_str(root, "reverse", settings->light.reverse ? "ON" : "OFF");
    if (ha_printer_source(settings) && pd_product()->audio) {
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

/** Adds the light components, the printer components, or the identify button to the discovery component map. */
bool pd_ext_ha_components(pd_ext_ha_components_stage_t stage, cJSON *components, const pd_settings_t *settings,
                          bool removal_stubs)
{
    cJSON *component = NULL;                  /* Component under construction. */
    char state_topic[64];                     /* Shared state topic. */
    char command_topic[64];                   /* Command topic under construction. */
    char uid[48];                             /* Unique id under construction. */
    bool ok = true;                           /* True while every member was added. */
    bool basic_light = ha_basic_light(settings);       /* True with a printer source or ddp: brightness light only. */
    bool printer_source = ha_printer_source(settings); /* True with a printer source: the idle music switch exists. */
    bool audio = pd_product()->audio;                  /* True with audio: the Mode select and the idle music switch can exist. */
    const pd_logo_hw_t *logo = pd_product()->logo;     /* Logo hardware, or NULL without a logo. */
    const char *effects[HA_EFFECT_NAMES_MAX];          /* Effect names offered by one light. */
    size_t effect_count = 0;                           /* Number of entries in the effect list. */

    if (stage == PD_EXT_HA_COMPONENTS_PRINTER) {
        return ha_printer_components(components);
    }
    if (stage == PD_EXT_HA_COMPONENTS_IDENTIFY) {
        component = cJSON_AddObjectToObject(components, "identify");
        pd_ha_unique_id(uid, sizeof(uid), "identify");
        pd_ha_topic(command_topic, sizeof(command_topic), "/identify");
        ok = component != NULL && pd_ha_add_str(component, "platform", "button") &&
             pd_ha_add_str(component, "name", "Identify") && pd_ha_add_str(component, "unique_id", uid) &&
             pd_ha_add_str(component, "device_class", "identify") &&
             pd_ha_add_str(component, "entity_category", "config") &&
             pd_ha_add_str(component, "command_topic", command_topic) &&
             pd_ha_add_str(component, "payload_press", "PRESS");
        return ok;
    }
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
    return true;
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

/** Returns the light and printer topic suffix at an index of one stage, an empty string for a slot that this product does not have, or NULL after the last slot. */
const char *pd_ext_ha_topic(pd_ext_ha_topics_stage_t stage, size_t index)
{
    /** Inbound topic suffixes before the restart topic, relative to the base topic. */
    static const char *const before[] = {
        "/light/set", "/mode/set", "/speed/set", "/standby/set", "/reverse/set", "/idle_music/set",
    };
    /** Inbound topic suffixes after the restart topic, relative to the base topic. */
    static const char *const after[] = {
        "/identify", "/printer/input", "/logo/set", "/logo/speed/set",
    };
    const char *suffix = NULL; /* Suffix of the slot. */

    if (stage == PD_EXT_HA_TOPICS_BEFORE_RESTART) {
        if (index >= sizeof(before) / sizeof(before[0])) {
            return NULL;
        }
        suffix = before[index];
    } else {
        if (index >= sizeof(after) / sizeof(after[0])) {
            return NULL;
        }
        suffix = after[index];
    }
    if (!pd_product()->audio && (strcmp(suffix, "/mode/set") == 0 || strcmp(suffix, "/idle_music/set") == 0)) {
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

void pd_ext_ha_discovery_after(bool published)
{
    (void)published; /* The light family publishes one device document and needs no migration. */
}
