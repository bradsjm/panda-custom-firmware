/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Wire names of the light effects, light states, music effects, and music palettes, with their parsers.
 * Owner: light extension. Contract: pd_light.h "Name tables".
 */
#include <string.h>

#include "pd_light.h"

/* ------------------------------------------------------------------------------------------
 * Name tables
 * ---------------------------------------------------------------------------------------- */

/** Wire names of the effects, indexed by pd_fx_t. */
static const char *const s_fx_names[PD_FX_COUNT] = {
    "static", "breathing", "strobe", "wave", "marquee", "color_cycle", "rainbow", "temperature",
    "thermometer", "cylon", "chase", "twin_chase", "rainbow_chase",
};

/** Wire names of the light states, indexed by pd_state_id_t. */
static const char *const s_state_names[PD_ST_COUNT] = {
    "idle", "preparing", "heating", "printing", "paused", "finished", "error",
};

/** Wire names of the music effects, indexed by pd_music_fx_t. */
static const char *const s_music_fx_names[PD_MFX_COUNT] = {
    "pulse", "level", "beat", "bloom", "rings", "flow", "spark",
};

/** Wire names of the music palettes, indexed by pd_music_palette_t. */
static const char *const s_music_palette_names[PD_MPAL_COUNT] = {"fixed", "beat", "rainbow"};

/** Wire names of the light modes, indexed by pd_mode_t. */
static const char *const s_mode_names[3] = {"printer", "manual", "music"};

/**
 * Finds a name in a table and returns its index, or -1 when the name is absent.
 * Used by every parse function below.
 */
static int name_index(const char *const *table, size_t count, const char *name)
{
    size_t i; /* Table index. */

    if (name == NULL) {
        return -1;
    }
    for (i = 0; i < count; i++) {
        if (strcmp(table[i], name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

const char *pd_fx_name(pd_fx_t fx)
{
    return ((unsigned)fx < PD_FX_COUNT) ? s_fx_names[fx] : "static";
}

bool pd_fx_parse(const char *name, pd_fx_t *out)
{
    int idx = name_index(s_fx_names, PD_FX_COUNT, name); /* Table index or -1. */

    if (idx < 0 || out == NULL) {
        return false;
    }
    *out = (pd_fx_t)idx;
    return true;
}

const char *pd_state_name(pd_state_id_t st)
{
    return ((unsigned)st < PD_ST_COUNT) ? s_state_names[st] : "idle";
}

bool pd_state_parse(const char *name, pd_state_id_t *out)
{
    int idx = name_index(s_state_names, PD_ST_COUNT, name); /* Table index or -1. */

    if (idx < 0 || out == NULL) {
        return false;
    }
    *out = (pd_state_id_t)idx;
    return true;
}

const char *pd_music_fx_name(pd_music_fx_t fx)
{
    return ((unsigned)fx < PD_MFX_COUNT) ? s_music_fx_names[fx] : "pulse";
}

bool pd_music_fx_parse(const char *name, pd_music_fx_t *out)
{
    int idx = name_index(s_music_fx_names, PD_MFX_COUNT, name); /* Table index or -1. */

    if (idx < 0 || out == NULL) {
        return false;
    }
    *out = (pd_music_fx_t)idx;
    return true;
}

/** Returns the wire name of a music palette, or "fixed" for an out-of-range value. */
const char *pd_music_palette_name(pd_music_palette_t pal)
{
    return ((unsigned)pal < PD_MPAL_COUNT) ? s_music_palette_names[pal] : "fixed";
}

/** Parses a music palette wire name. Returns false for an unknown name. */
bool pd_music_palette_parse(const char *name, pd_music_palette_t *out)
{
    int idx = name_index(s_music_palette_names, PD_MPAL_COUNT, name); /* Table index or -1. */

    if (idx < 0 || out == NULL) {
        return false;
    }
    *out = (pd_music_palette_t)idx;
    return true;
}

const char *pd_mode_name(pd_mode_t mode)
{
    return ((unsigned)mode < 3) ? s_mode_names[mode] : "manual";
}

bool pd_mode_from_name(const char *name, pd_mode_t *out)
{
    int idx = name_index(s_mode_names, 3, name); /* Table index or -1. */

    if (idx < 0 || out == NULL) {
        return false;
    }
    *out = (pd_mode_t)idx;
    return true;
}
