/**
 * Light extension settings: defaults, validation, source and mode rules, JSON members, change detection,
 * the printer source and binding section, the light reset, and the printer IP update. The core settings
 * store calls these functions through the pd_ext.h hooks.
 * Owner: light extension. Contract: pd_ext.h "settings hooks". The code was moved from pd_settings.c.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_settings_codec.h"

/** Wire names of the sources, indexed by pd_source_t. */
static const char *const s_sources[] = {"none", "bambu", "ha", "ddp"};
/** Wire names of the light modes, indexed by pd_mode_t. */
static const char *const s_modes[] = {"printer", "manual", "music"};
/** Wire names of the LED channel orders, indexed by pd_color_order_t. */
static const char *const s_orders[] = {"GRB", "RGB", "BRG", "RBG", "GBR", "BGR"};
/** Number of elements of a static array. */
#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

/* ------------------------------------------------------------------------------------------
 * Defaults
 * ---------------------------------------------------------------------------------------- */

/** Sets one profile to the given values. Used by the defaults tables. */
static void set_profile(pd_profile_t *p, pd_fx_t fx, uint32_t color, uint8_t bright, uint8_t speed,
                        bool fill, uint32_t rest)
{
    memset(p, 0, sizeof(*p));
    p->fx = fx;
    p->color.r = (uint8_t)(color >> 16);
    p->color.g = (uint8_t)(color >> 8);
    p->color.b = (uint8_t)color;
    p->brightness = bright;
    p->speed = speed;
    p->fill = fill;
    p->rest.r = (uint8_t)(rest >> 16);
    p->rest.g = (uint8_t)(rest >> 8);
    p->rest.b = (uint8_t)rest;
}

/** Fills the light group of s with defaults. Other groups stay unchanged. */
static void light_defaults(pd_settings_t *s)
{
    s->light.power = true;
    s->light.mode = PD_MODE_PRINTER;
    s->light.brightness = 50;
    set_profile(&s->light.manual, PD_FX_STATIC, 0xffffff, 100, 50, false, 0x000000);
    set_profile(&s->light.state[PD_ST_IDLE], PD_FX_BREATHING, 0xffffff, 25, 30, false, 0x000000);
    set_profile(&s->light.state[PD_ST_PREPARING], PD_FX_WAVE, 0xffb000, 70, 50, false, 0x000000);
    set_profile(&s->light.state[PD_ST_HEATING], PD_FX_THERMOMETER, 0xffb000, 70, 50, false, 0x000000);
    set_profile(&s->light.state[PD_ST_PRINTING], PD_FX_STATIC, 0xffffff, 80, 50, true, 0x101010);
    set_profile(&s->light.state[PD_ST_PAUSED], PD_FX_BREATHING, 0xffb000, 70, 40, false, 0x000000);
    set_profile(&s->light.state[PD_ST_FINISHED], PD_FX_STATIC, 0x00c853, 80, 50, false, 0x000000);
    set_profile(&s->light.state[PD_ST_ERROR], PD_FX_BREATHING, 0xff1a1a, 100, 35, false, 0x000000);
    s->light.music.fx = PD_MFX_PULSE;
    s->light.music.color.r = 0x00;
    s->light.music.color.g = 0xb0;
    s->light.music.color.b = 0xff;
    s->light.music.palette = PD_MPAL_FIXED;
    s->light.music.brightness = 100;
    s->light.music.speed = 50;
    s->light.music.sensitivity = 50;
    s->light.logo.power = true;
    s->light.logo.fx = PD_FX_STATIC;
    s->light.logo.color.r = 0xff;
    s->light.logo.color.g = 0xff;
    s->light.logo.color.b = 0xff;
    s->light.logo.brightness = 50;
    s->light.logo.speed = 50;
    s->light.idle_music = false;
    s->light.reverse = false;
    s->light.standby_min = 120;
    s->light.finish_hold_min = 15;
    s->light.led_count = pd_product()->led_count_default;
    s->light.color_order = PD_ORDER_GRB;
    s->light.current_ma = 600;
}

/** Fills the printer and light groups of s with defaults. Other groups stay unchanged. */
void pd_ext_settings_defaults(pd_settings_t *s)
{
    s->printer.source = PD_SRC_BAMBU;
    s->printer.auto_address = true;
    light_defaults(s);
}

/* ------------------------------------------------------------------------------------------
 * Validation
 * ---------------------------------------------------------------------------------------- */

/** Reads an optional "#rrggbb" color member. */
static bool rd_color(const cJSON *o, const char *pre, const char *key, pd_rgb_t *dst, verr_t *e)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(o, key); /* Member or NULL. */
    const char *s;                                                /* Text of the member. */
    unsigned long v;                                              /* Parsed color value. */
    char *end = NULL;                                             /* End of the parsed digits. */
    size_t i;                                                     /* Character index. */

    if (item == NULL) {
        return true;
    }
    s = cJSON_IsString(item) ? item->valuestring : NULL;
    if (s == NULL || strlen(s) != 7 || s[0] != '#') {
        return pd_codec_bad(e, "%s%s must be a color like #ff8800", pre, key);
    }
    for (i = 1; i < 7; i++) {
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f') || (s[i] >= 'A' && s[i] <= 'F'))) {
            return pd_codec_bad(e, "%s%s must be a color like #ff8800", pre, key);
        }
    }
    v = strtoul(s + 1, &end, 16);
    dst->r = (uint8_t)(v >> 16);
    dst->g = (uint8_t)(v >> 8);
    dst->b = (uint8_t)v;
    return true;
}

/**
 * Reads the optional "effect" member of a profile object. Only the effects in mask are accepted, so an
 * effect that the product does not offer fails with the list of the ones it does. An absent member keeps
 * the current value, which must be in mask too.
 */
static bool rd_fx(const cJSON *o, const char *pre, pd_fx_t *dst, uint32_t mask, verr_t *e)
{
    int pick = 0;                    /* Index into the allowed list. */
    int count = 0;                   /* Number of allowed effects. */
    int i;                           /* Effect index. */
    const char *names[PD_FX_COUNT];  /* Wire names of the allowed effects. */
    pd_fx_t fx[PD_FX_COUNT];         /* Allowed effects, same order as names. */

    for (i = 0; i < PD_FX_COUNT; i++) {
        if ((mask & PD_FX_BIT(i)) != 0) {
            names[count] = pd_fx_name((pd_fx_t)i);
            fx[count] = (pd_fx_t)i;
            count++;
        }
    }
    if (cJSON_GetObjectItemCaseSensitive(o, "effect") == NULL) {
        return (mask & PD_FX_BIT(*dst)) != 0 ? true : pd_codec_bad(e, "%seffect is not offered by this product", pre);
    }
    if (!pd_codec_rd_enum(o, pre, "effect", names, (size_t)count, &pick, e)) {
        return false;
    }
    *dst = fx[pick];
    return true;
}

/** Reads an optional profile object. pre is the dotted path of the object, ending with a dot. */
static bool rd_profile(const cJSON *o, const char *pre, pd_profile_t *p, verr_t *e)
{
    if (o == NULL) {
        return true;
    }
    if (!rd_fx(o, pre, &p->fx, pd_product()->fx_mask, e)) {
        return false;
    }
    return rd_color(o, pre, "color", &p->color, e) && pd_codec_rd_u8(o, pre, "brightness", 0, 100, &p->brightness, e) &&
           pd_codec_rd_u8(o, pre, "speed", 1, 100, &p->speed, e) && pd_codec_rd_bool(o, pre, "fill", &p->fill, e) &&
           pd_codec_rd_bool(o, pre, "speed_fan", &p->speed_fan, e) &&
           rd_color(o, pre, "rest", &p->rest, e);
}

/** Reads an optional logo object. pre is the dotted path of the object, ending with a dot. */
static bool rd_logo(const cJSON *o, const char *pre, pd_settings_t *s, verr_t *e)
{
    if (o == NULL) {
        return true;
    }
    if (!pd_codec_rd_bool(o, pre, "power", &s->light.logo.power, e) || !rd_fx(o, pre, &s->light.logo.fx, pd_product()->logo->fx_mask, e)) {
        return false;
    }
    return rd_color(o, pre, "color", &s->light.logo.color, e) &&
           pd_codec_rd_u8(o, pre, "brightness", 0, 100, &s->light.logo.brightness, e) &&
           pd_codec_rd_u8(o, pre, "speed", 1, 100, &s->light.logo.speed, e);
}

/** Reads an optional music profile object. pre is the dotted path of the object, ending with a dot. */
static bool rd_music(const cJSON *o, const char *pre, pd_music_t *m, verr_t *e)
{
    int fx = (int)m->fx;             /* Effect index. */
    int pal = (int)m->palette;       /* Palette index. */
    const char *names[PD_MFX_COUNT]; /* Wire names of all music effects. */
    const char *pals[PD_MPAL_COUNT]; /* Wire names of all music palettes. */
    int i;                           /* Table index for the name tables. */

    if (o == NULL) {
        return true;
    }
    for (i = 0; i < PD_MFX_COUNT; i++) {
        names[i] = pd_music_fx_name((pd_music_fx_t)i);
    }
    for (i = 0; i < PD_MPAL_COUNT; i++) {
        pals[i] = pd_music_palette_name((pd_music_palette_t)i);
    }
    if (!pd_codec_rd_enum(o, pre, "effect", names, PD_MFX_COUNT, &fx, e) ||
        !pd_codec_rd_enum(o, pre, "palette", pals, PD_MPAL_COUNT, &pal, e)) {
        return false;
    }
    m->fx = (pd_music_fx_t)fx;
    m->palette = (pd_music_palette_t)pal;
    return rd_color(o, pre, "color", &m->color, e) &&
           pd_codec_rd_u8(o, pre, "brightness", 0, 100, &m->brightness, e) &&
           pd_codec_rd_u8(o, pre, "speed", 1, 100, &m->speed, e) &&
           pd_codec_rd_u8(o, pre, "sensitivity", 1, 100, &m->sensitivity, e);
}

/** Returns true when a source is a printer data source, which is Bambu or Home Assistant. */
static bool source_connected(pd_source_t src)
{
    return src == PD_SRC_BAMBU || src == PD_SRC_HA;
}

/** Returns the plain error for a light mode that the source does not allow, or NULL when the pair is valid. */
static const char *mode_error(pd_source_t src, pd_mode_t mode)
{
    if (source_connected(src) && mode != PD_MODE_PRINTER) {
        return "light.mode must be printer while a printer source is set";
    }
    if (src == PD_SRC_DDP && mode != PD_MODE_MANUAL) {
        return "light.mode must be manual while the source is ddp";
    }
    if (src == PD_SRC_NONE && mode == PD_MODE_PRINTER) {
        return "light.mode must be manual or music while the source is none";
    }
    return NULL;
}

/**
 * Fixes a source and mode pair that the rules refuse, as the load path needs. A printer source with
 * music becomes printer with idle music on, a printer source with manual becomes printer, source
 * none with printer becomes manual, and source ddp with printer or music becomes manual. Returns true
 * when s changed.
 */
bool pd_ext_settings_migrate(pd_settings_t *s)
{
    if (source_connected(s->printer.source) && s->light.mode == PD_MODE_MUSIC) {
        s->light.mode = PD_MODE_PRINTER;
        s->light.idle_music = true;
        return true;
    }
    if (source_connected(s->printer.source) && s->light.mode == PD_MODE_MANUAL) {
        s->light.mode = PD_MODE_PRINTER;
        return true;
    }
    if (s->printer.source == PD_SRC_NONE && s->light.mode == PD_MODE_PRINTER) {
        s->light.mode = PD_MODE_MANUAL;
        return true;
    }
    if (s->printer.source == PD_SRC_DDP && s->light.mode != PD_MODE_MANUAL) {
        s->light.mode = PD_MODE_MANUAL;
        return true;
    }
    return false;
}

/** Applies the "light" section of a patch. */
static bool patch_light(pd_settings_t *s, const cJSON *sec, verr_t *e)
{
    const cJSON *states = NULL;    /* The "states" section or NULL. */
    const cJSON *manual = NULL;    /* The "manual" section or NULL. */
    const cJSON *music = NULL;     /* The "music" section or NULL. */
    const cJSON *logo = NULL;      /* The "logo" section or NULL. */
    const cJSON *one = NULL;       /* One per-state section or NULL. */
    int mode = (int)s->light.mode;       /* Light mode index. */
    int order = (int)s->light.color_order; /* Channel order index. */
    int st;                        /* State index. */
    char pre[40];                  /* Dotted path prefix for messages. */

    if (sec == NULL) {
        return true;
    }
    if (!pd_codec_rd_bool(sec, "light.", "power", &s->light.power, e) ||
        !pd_codec_rd_enum(sec, "light.", "mode", s_modes, COUNT_OF(s_modes), &mode, e) ||
        !pd_codec_rd_u8(sec, "light.", "brightness", 0, 100, &s->light.brightness, e) ||
        !pd_codec_rd_bool(sec, "light.", "idle_music", &s->light.idle_music, e) ||
        !pd_codec_rd_bool(sec, "light.", "reverse", &s->light.reverse, e) ||
        !pd_codec_rd_u16(sec, "light.", "standby_min", 0, 240, &s->light.standby_min, e) ||
        !pd_codec_rd_u16(sec, "light.", "finish_hold_min", 0, 240, &s->light.finish_hold_min, e) ||
        !pd_codec_rd_u8(sec, "light.", "led_count", 1, PD_LED_MAX, &s->light.led_count, e) ||
        !pd_codec_rd_enum(sec, "light.", "color_order", s_orders, COUNT_OF(s_orders), &order, e) ||
        !pd_codec_rd_u16(sec, "light.", "current_ma", 100, 1200, &s->light.current_ma, e)) {
        return false;
    }
    if (s->light.standby_min != 0 && s->light.standby_min < 5) {
        return pd_codec_bad(e, "light.standby_min must be 0 (off) or 5 to 240");
    }
    if (!pd_product()->audio) {
        if (mode == (int)PD_MODE_MUSIC) {
            return pd_codec_bad(e, "light.mode cannot be music: this product has no microphone");
        }
        if (s->light.idle_music) {
            return pd_codec_bad(e, "light.idle_music cannot be on: this product has no microphone");
        }
        if (cJSON_GetObjectItemCaseSensitive(sec, "music") != NULL) {
            return pd_codec_bad(e, "light.music is not available: this product has no microphone");
        }
    }
    if (pd_product()->logo == NULL && cJSON_GetObjectItemCaseSensitive(sec, "logo") != NULL) {
        return pd_codec_bad(e, "light.logo is not available: this product has no logo light");
    }
    s->light.mode = (pd_mode_t)mode;
    s->light.color_order = (pd_color_order_t)order;

    if (!pd_codec_rd_section(sec, "manual", &manual, e) || !rd_profile(manual, "light.manual.", &s->light.manual, e) ||
        !pd_codec_rd_section(sec, "music", &music, e) || !rd_music(music, "light.music.", &s->light.music, e) ||
        !pd_codec_rd_section(sec, "logo", &logo, e) || !rd_logo(logo, "light.logo.", s, e) ||
        !pd_codec_rd_section(sec, "states", &states, e)) {
        return false;
    }
    if (states != NULL) {
        for (st = 0; st < PD_ST_COUNT; st++) {
            if (!pd_codec_rd_section(states, pd_state_name((pd_state_id_t)st), &one, e)) {
                return false;
            }
            snprintf(pre, sizeof(pre), "light.states.%s.", pd_state_name((pd_state_id_t)st));
            if (!rd_profile(one, pre, &s->light.state[st], e)) {
                return false;
            }
        }
    }
    return true;
}

/** Applies the "printer" section of a patch. */
static bool patch_printer(pd_settings_t *s, const cJSON *sec, verr_t *e)
{
    if (sec == NULL) {
        return true;
    }
    if (!pd_codec_rd_str(sec, "printer.", "name", s->printer.pr_name, sizeof(s->printer.pr_name), 0, true, e) ||
        !pd_codec_rd_str(sec, "printer.", "serial", s->printer.pr_serial, sizeof(s->printer.pr_serial), 0, true, e)) {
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

/** Applies the source member and the "printer" section of a patch, before the Home Assistant section. */
static bool patch_source_printer(pd_settings_t *s, const cJSON *root, verr_t *ve)
{
    const cJSON *sec = NULL; /* The printer section or NULL. */

    if (cJSON_GetObjectItemCaseSensitive(root, "source") != NULL) {
        int src = (int)s->printer.source; /* Source index. */
        if (!pd_codec_rd_enum(root, "", "source", s_sources, COUNT_OF(s_sources), &src, ve)) {
            return false;
        }
        s->printer.source = (pd_source_t)src;
    }
    return pd_codec_rd_section(root, "printer", &sec, ve) && patch_printer(s, sec, ve);
}

/** Applies the light section of a settings patch, with the source and mode rules of the core patch. */
static bool patch_light_section(pd_settings_t *s, const pd_settings_t *before, const cJSON *root, bool load,
                                verr_t *ve)
{
    const cJSON *sec = NULL;                       /* The light section or NULL. */
    pd_source_t old_source = before->printer.source;       /* Source before the patch. */
    pd_mode_t old_mode = before->light.mode;       /* Light mode before the patch. */
    const char *merr;                              /* Mode and source pair error or NULL. */

    if (!pd_codec_rd_section(root, "light", &sec, ve) || !patch_light(s, sec, ve)) {
        return false;
    }
    if (!load) {
        if (s->printer.source != old_source && cJSON_GetObjectItemCaseSensitive(sec, "mode") == NULL) {
            /* A source change without light.mode picks the mode that the new source allows. */
            if (source_connected(s->printer.source)) {
                s->light.mode = PD_MODE_PRINTER;
            } else if (s->printer.source == PD_SRC_DDP) {
                s->light.mode = PD_MODE_MANUAL; /* Source ddp allows only the manual mode. */
            } else {
                s->light.mode = old_mode == PD_MODE_MUSIC ? PD_MODE_MUSIC : PD_MODE_MANUAL;
            }
        }
        merr = mode_error(s->printer.source, s->light.mode);
        if (merr != NULL) {
            return pd_codec_bad(ve, "%s", merr);
        }
    }
    return true;
}

/** Applies the source and printer members before the Home Assistant section, or the light section after it. After the light section it refuses a power section. */
bool pd_ext_settings_patch(pd_ext_settings_stage_t stage, pd_settings_t *s, const pd_settings_t *before,
                           const cJSON *root, bool load, char *err, size_t err_len)
{
    verr_t ve = {err, err_len}; /* Error message destination. */

    if (stage == PD_EXT_SETTINGS_BEFORE_HA) {
        return patch_source_printer(s, root, &ve);
    }
    if (!patch_light_section(s, before, root, load, &ve)) {
        return false;
    }
    /* The power section belongs to the other product family. Any value is refused, also null and an empty object. */
    if (cJSON_GetObjectItemCaseSensitive(root, "pwr") != NULL) {
        return pd_codec_bad(&ve, "pwr is not a setting of this product");
    }
    return true;
}

/* ------------------------------------------------------------------------------------------
 * Serialization
 * ---------------------------------------------------------------------------------------- */

/** Formats a color as "#rrggbb" into out, which holds at least 8 bytes. */
static void color_text(const pd_rgb_t *c, char *out)
{
    snprintf(out, 8, "#%02x%02x%02x", c->r, c->g, c->b);
}

/** Builds the JSON object of one profile. Returns NULL on allocation failure. */
static cJSON *profile_json(const pd_profile_t *p)
{
    cJSON *o = cJSON_CreateObject(); /* Profile object. */
    char col[8];                     /* Color text. */
    bool ok;                         /* True while every member was added. */

    if (o == NULL) {
        return NULL;
    }
    ok = cJSON_AddStringToObject(o, "effect", pd_fx_name(p->fx)) != NULL;
    color_text(&p->color, col);
    ok = ok && cJSON_AddStringToObject(o, "color", col) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "brightness", p->brightness) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "speed", p->speed) != NULL;
    ok = ok && cJSON_AddBoolToObject(o, "fill", p->fill) != NULL;
    ok = ok && cJSON_AddBoolToObject(o, "speed_fan", p->speed_fan) != NULL;
    color_text(&p->rest, col);
    ok = ok && cJSON_AddStringToObject(o, "rest", col) != NULL;
    if (!ok) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

/** Builds the JSON object of the music profile. Returns NULL on allocation failure. */
static cJSON *music_json(const pd_music_t *m)
{
    cJSON *o = cJSON_CreateObject(); /* Music profile object. */
    char col[8];                     /* Color text. */
    bool ok;                         /* True while every member was added. */

    if (o == NULL) {
        return NULL;
    }
    ok = cJSON_AddStringToObject(o, "effect", pd_music_fx_name(m->fx)) != NULL;
    color_text(&m->color, col);
    ok = ok && cJSON_AddStringToObject(o, "color", col) != NULL;
    ok = ok && cJSON_AddStringToObject(o, "palette", pd_music_palette_name(m->palette)) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "brightness", m->brightness) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "speed", m->speed) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "sensitivity", m->sensitivity) != NULL;
    if (!ok) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

/** Builds the JSON object of the logo light. Returns NULL on allocation failure. */
static cJSON *logo_json(const pd_settings_t *s)
{
    cJSON *o = cJSON_CreateObject(); /* Logo object. */
    char col[8];                     /* Color text. */
    bool ok;                         /* True while every member was added. */

    if (o == NULL) {
        return NULL;
    }
    ok = cJSON_AddBoolToObject(o, "power", s->light.logo.power) != NULL;
    ok = ok && cJSON_AddStringToObject(o, "effect", pd_fx_name(s->light.logo.fx)) != NULL;
    color_text(&s->light.logo.color, col);
    ok = ok && cJSON_AddStringToObject(o, "color", col) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "brightness", s->light.logo.brightness) != NULL;
    ok = ok && cJSON_AddNumberToObject(o, "speed", s->light.logo.speed) != NULL;
    if (!ok) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

/** Appends the source member and the printer section to the settings document under construction. Returns false on allocation failure. */
static bool source_printer_json(cJSON *root, const pd_settings_t *s, bool credentials)
{
    cJSON *pr;        /* Printer section object. */
    bool ok = true;   /* True while no allocation failed. */

    ok = ok && cJSON_AddStringToObject(root, "source", s_sources[s->printer.source]);

    pr = cJSON_AddObjectToObject(root, "printer");
    ok = ok && pr != NULL && cJSON_AddStringToObject(pr, "name", s->printer.pr_name) &&
         cJSON_AddStringToObject(pr, "serial", s->printer.pr_serial) && cJSON_AddStringToObject(pr, "ip", s->printer.pr_ip) &&
         pd_codec_add_secret(pr, "access_code", s->printer.pr_code, credentials) &&
         cJSON_AddStringToObject(pr, "model", s->printer.pr_model) && cJSON_AddBoolToObject(pr, "auto_address", s->printer.auto_address);
    return ok;
}

/** Appends the light section to the settings document under construction. Returns false on allocation failure. */
static bool light_json(cJSON *root, const pd_settings_t *s)
{
    cJSON *light, *states; /* Section objects. */
    cJSON *prof;           /* One profile object. */
    bool ok = true;        /* True while no allocation failed. */
    int st;                /* State index. */

    light = cJSON_AddObjectToObject(root, "light");
    ok = ok && light != NULL && cJSON_AddBoolToObject(light, "power", s->light.power) &&
         cJSON_AddStringToObject(light, "mode", s_modes[s->light.mode]) &&
         cJSON_AddNumberToObject(light, "brightness", s->light.brightness) &&
         cJSON_AddBoolToObject(light, "reverse", s->light.reverse) &&
         cJSON_AddNumberToObject(light, "standby_min", s->light.standby_min) &&
         cJSON_AddNumberToObject(light, "finish_hold_min", s->light.finish_hold_min) &&
         cJSON_AddNumberToObject(light, "led_count", s->light.led_count) &&
         cJSON_AddStringToObject(light, "color_order", s_orders[s->light.color_order]) &&
         cJSON_AddNumberToObject(light, "current_ma", s->light.current_ma);
    if (ok) {
        prof = profile_json(&s->light.manual);
        ok = prof != NULL;
        if (ok) {
            cJSON_AddItemToObject(light, "manual", prof);
        }
    }
    if (ok && pd_product()->audio) {
        prof = music_json(&s->light.music);
        ok = prof != NULL;
        if (ok) {
            cJSON_AddItemToObject(light, "music", prof);
            ok = cJSON_AddBoolToObject(light, "idle_music", s->light.idle_music) != NULL;
        }
    }
    if (ok && pd_product()->logo != NULL) {
        prof = logo_json(s);
        ok = prof != NULL;
        if (ok) {
            cJSON_AddItemToObject(light, "logo", prof);
        }
    }
    states = ok ? cJSON_AddObjectToObject(light, "states") : NULL;
    ok = ok && states != NULL;
    for (st = 0; ok && st < PD_ST_COUNT; st++) {
        prof = profile_json(&s->light.state[st]);
        ok = prof != NULL;
        if (ok) {
            cJSON_AddItemToObject(states, pd_state_name((pd_state_id_t)st), prof);
        }
    }
    return ok;
}

/** Appends the source and printer members before the Home Assistant section, or the light section after it. */
bool pd_ext_settings_json(pd_ext_settings_stage_t stage, cJSON *root, const pd_settings_t *s, bool credentials)
{
    if (stage == PD_EXT_SETTINGS_BEFORE_HA) {
        return source_printer_json(root, s, credentials);
    }
    (void)credentials; /* The light section holds no secrets. */
    return light_json(root, s);
}

/* ------------------------------------------------------------------------------------------
 * Change detection and reset
 * ---------------------------------------------------------------------------------------- */

/** Returns true when two profiles hold the same values. */
static bool profile_eq(const pd_profile_t *a, const pd_profile_t *b)
{
    return a->fx == b->fx && a->color.r == b->color.r && a->color.g == b->color.g && a->color.b == b->color.b &&
           a->brightness == b->brightness && a->speed == b->speed && a->fill == b->fill &&
           a->speed_fan == b->speed_fan &&
           a->rest.r == b->rest.r && a->rest.g == b->rest.g && a->rest.b == b->rest.b;
}

/** Returns true when two music profiles hold the same values. */
static bool music_eq(const pd_music_t *a, const pd_music_t *b)
{
    return a->fx == b->fx && a->color.r == b->color.r && a->color.g == b->color.g &&
           a->color.b == b->color.b && a->palette == b->palette && a->brightness == b->brightness &&
           a->speed == b->speed && a->sensitivity == b->sensitivity;
}

/** Returns true when two logo lights hold the same values. */
static bool logo_eq(const pd_settings_t *a, const pd_settings_t *b)
{
    return a->light.logo.power == b->light.logo.power && a->light.logo.fx == b->light.logo.fx && a->light.logo.color.r == b->light.logo.color.r &&
           a->light.logo.color.g == b->light.logo.color.g && a->light.logo.color.b == b->light.logo.color.b &&
           a->light.logo.brightness == b->light.logo.brightness && a->light.logo.speed == b->light.logo.speed;
}

/** Returns the PD_CHG_SOURCE, PD_CHG_PRINTER, and PD_CHG_LIGHT bits of the groups in which a and b differ. */
uint32_t pd_ext_settings_diff(const pd_settings_t *a, const pd_settings_t *b)
{
    uint32_t m = 0;  /* Changed groups. */
    int st;          /* State index. */
    bool light_same; /* True while all light fields match. */

    if (a->printer.source != b->printer.source) {
        m |= PD_CHG_SOURCE;
    }
    if (strcmp(a->printer.pr_name, b->printer.pr_name) || strcmp(a->printer.pr_serial, b->printer.pr_serial) ||
        strcmp(a->printer.pr_ip, b->printer.pr_ip) || strcmp(a->printer.pr_code, b->printer.pr_code) ||
        strcmp(a->printer.pr_model, b->printer.pr_model) || a->printer.auto_address != b->printer.auto_address) {
        m |= PD_CHG_PRINTER;
    }
    light_same = a->light.power == b->light.power && a->light.mode == b->light.mode && a->light.brightness == b->light.brightness &&
                 a->light.idle_music == b->light.idle_music && a->light.reverse == b->light.reverse &&
                 a->light.standby_min == b->light.standby_min &&
                 a->light.finish_hold_min == b->light.finish_hold_min && a->light.led_count == b->light.led_count &&
                 a->light.color_order == b->light.color_order && a->light.current_ma == b->light.current_ma &&
                 profile_eq(&a->light.manual, &b->light.manual) && music_eq(&a->light.music, &b->light.music) && logo_eq(a, b);
    for (st = 0; light_same && st < PD_ST_COUNT; st++) {
        light_same = profile_eq(&a->light.state[st], &b->light.state[st]);
    }
    if (!light_same) {
        m |= PD_CHG_LIGHT;
    }
    return m;
}

/** Resets the light section of s to defaults and picks the manual mode when the source has no printer link. */
void pd_ext_settings_reset(pd_settings_t *s)
{
    light_defaults(s); /* Not pd_ext_settings_defaults(): the lighting reset keeps the printer binding. */
    if (!source_connected(s->printer.source)) {
        s->light.mode = PD_MODE_MANUAL; /* The default mode is printer, which source none and ddp do not allow. */
    }
}

/** Applies a new printer IP to a candidate when the binding matches. Sets *changed only after a mutation. */
esp_err_t pd_ext_settings_printer_ip(pd_settings_t *candidate, const char *serial, const char *ip, bool *changed)
{
    *changed = false;
    if (serial == NULL || ip == NULL || strlen(ip) >= PD_LEN_IP || !pd_codec_valid_ipv4(ip, NULL)) {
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
    *changed = true;
    return ESP_OK;
}
