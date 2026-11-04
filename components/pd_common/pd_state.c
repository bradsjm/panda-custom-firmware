/**
 * Shared runtime state: name tables, state version, event log, user activity, delayed restart.
 * Owner: core. Contract: pd.h "Name tables", "Shared runtime state and event log", "System helpers".
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "pd.h"

/** Log tag of this module. */
static const char *TAG = "ps_state";

/** Product descriptor of this build. Set once by pd_product_set() before any other module runs. */
static const pd_product_t *s_product;

/** Number of entries in the event log ring. */
#define PD_LOG_RING 32

void pd_product_set(const pd_product_t *product)
{
    s_product = product;
}

const pd_product_t *pd_product(void)
{
    return s_product;
}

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

/** Wire names of the phases, indexed by pd_phase_t. */
static const char *const s_phase_names[] = {
    "unknown", "idle", "preparing", "printing", "paused", "finished", "failed",
};

/** Wire names of the link states, indexed by pd_link_t. */
static const char *const s_link_names[] = {
    "off", "connecting", "live", "stale", "offline", "auth_failed", "waiting",
};

/** Wire names of the printer-data sharing roles, indexed by pd_relay_role_t. */
static const char *const s_relay_role_names[] = {
    "off", "listen", "claim", "direct", "follow",
};

/** Wire names of the sources, indexed by pd_source_t. */
static const char *const s_source_names[] = {"none", "bambu", "ha", "ddp"};

/** Wire names of the music effects, indexed by pd_music_fx_t. */
static const char *const s_music_fx_names[PD_MFX_COUNT] = {
    "pulse", "level", "beat", "bloom", "rings", "flow", "spark",
};

/** Wire names of the music palettes, indexed by pd_music_palette_t. */
static const char *const s_music_palette_names[PD_MPAL_COUNT] = {"fixed", "beat", "rainbow"};

/** Number of elements of a static array. */
#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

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

const char *pd_phase_name(pd_phase_t p)
{
    return ((unsigned)p < COUNT_OF(s_phase_names)) ? s_phase_names[p] : "unknown";
}

bool pd_phase_parse(const char *name, pd_phase_t *out)
{
    int idx = name_index(s_phase_names, COUNT_OF(s_phase_names), name); /* Table index or -1. */

    if (idx < 0 || out == NULL) {
        return false;
    }
    *out = (pd_phase_t)idx;
    return true;
}

const char *pd_link_name(pd_link_t l)
{
    return ((unsigned)l < COUNT_OF(s_link_names)) ? s_link_names[l] : "off";
}

const char *pd_relay_role_name(pd_relay_role_t r)
{
    return ((unsigned)r < COUNT_OF(s_relay_role_names)) ? s_relay_role_names[r] : "off";
}

const char *pd_source_name(pd_source_t s)
{
    return ((unsigned)s < COUNT_OF(s_source_names)) ? s_source_names[s] : "none";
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

/** One known Bambu stg_cur value and its plain-language text. */
typedef struct {
    int16_t stage;     /**< Raw stg_cur value. */
    const char *text;  /**< Text shown to the user. */
} stage_entry_t;

/** Known stg_cur texts. Values come from community protocol observations, not from Bambu. */
static const stage_entry_t s_stages[] = {
    {1, "Auto bed leveling"},
    {2, "Heatbed preheating"},
    {3, "Sweeping XY mech mode"},
    {4, "Changing filament"},
    {5, "Paused (M400)"},
    {6, "Paused: filament ran out"},
    {7, "Heating hotend"},
    {8, "Calibrating extrusion"},
    {9, "Scanning bed surface"},
    {10, "Inspecting first layer"},
    {11, "Identifying build plate type"},
    {12, "Calibrating micro lidar"},
    {13, "Homing toolhead"},
    {14, "Cleaning nozzle tip"},
    {15, "Checking extruder temperature"},
    {16, "Paused by user"},
    {17, "Paused: front cover fell off"},
    {18, "Calibrating lidar"},
    {19, "Paused: nozzle temperature problem"},
    {20, "Paused: bed temperature problem"},
    {21, "Unloading filament"},
    {22, "Paused (skipped step)"},
    {23, "Loading filament"},
    {24, "Calibrating motor noise"},
    {25, "Paused: AMS lost"},
    {26, "Paused: heat break fan too slow"},
    {27, "Paused: chamber temperature problem"},
    {28, "Cooling chamber"},
    {29, "Paused by custom G-code"},
    {30, "Showing motor noise"},
    {31, "Paused: nozzle clumping"},
    {32, "Paused: cutter problem"},
    {33, "Paused: first layer problem"},
    {34, "Paused: nozzle clog"},
};

const char *pd_stage_text(int16_t stage, char *buf, size_t len)
{
    size_t i; /* Table index. */

    if (buf == NULL || len == 0) {
        return "";
    }
    buf[0] = '\0';
    if (stage <= 0 || stage == 255) {
        return buf;
    }
    for (i = 0; i < COUNT_OF(s_stages); i++) {
        if (s_stages[i].stage == stage) {
            snprintf(buf, len, "%s", s_stages[i].text);
            return buf;
        }
    }
    snprintf(buf, len, "Stage %d", (int)stage);
    return buf;
}

/* ------------------------------------------------------------------------------------------
 * State version, event log, activity
 * ---------------------------------------------------------------------------------------- */

/** Lock for the event log and the activity time. NULL before pd_state_init(). */
static SemaphoreHandle_t s_lock;

/** State version counter. Updated with atomic operations. */
static uint32_t s_version;

/** Event ring storage. Index is (sequence number - 1) modulo PD_LOG_RING. */
static pd_event_t s_ring[PD_LOG_RING];

/** Number of events currently held, 0..PD_LOG_RING. */
static size_t s_ring_count;

/** Sequence number the next event receives. The first event is number 1. */
static uint32_t s_next_seq = 1;

/** esp_timer time of the last user activity in microseconds. Guarded by s_lock. */
static int64_t s_activity_us;

/** True once a delayed restart is scheduled. Claimed with an atomic exchange. */
static bool s_restart_pending;

void pd_state_init(void)
{
    if (s_lock != NULL) {
        return;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        ESP_LOGE(TAG, "cannot create the state lock");
        return;
    }
    s_activity_us = esp_timer_get_time();
}

uint32_t pd_state_version(void)
{
    return __atomic_load_n(&s_version, __ATOMIC_RELAXED);
}

void pd_state_touch(void)
{
    __atomic_fetch_add(&s_version, 1, __ATOMIC_RELAXED);
}

void pd_log_event(pd_log_level_t level, const char *fmt, ...)
{
    pd_event_t ev;     /* Event under construction. */
    va_list ap;        /* Variable arguments of the message. */
    uint32_t seq;      /* Sequence number given to this event. */

    memset(&ev, 0, sizeof(ev));
    ev.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    ev.level = level;
    va_start(ap, fmt);
    vsnprintf(ev.msg, sizeof(ev.msg), fmt, ap);
    va_end(ap);

    if (level == PD_LOG_ERROR) {
        ESP_LOGE(TAG, "event: %s", ev.msg);
    } else if (level == PD_LOG_WARN) {
        ESP_LOGW(TAG, "event: %s", ev.msg);
    } else {
        ESP_LOGI(TAG, "event: %s", ev.msg);
    }

    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        seq = s_next_seq++;
        s_ring[(seq - 1) % PD_LOG_RING] = ev;
        if (s_ring_count < PD_LOG_RING) {
            s_ring_count++;
        }
        xSemaphoreGive(s_lock);
    }
    pd_state_touch();
}

size_t pd_log_get(pd_event_t *out, size_t max)
{
    size_t n = 0;       /* Number of events copied. */
    size_t i;           /* Copy index, oldest first. */
    uint32_t first_seq; /* Sequence number of the oldest event to copy. */

    if (out == NULL || max == 0 || s_lock == NULL) {
        return 0;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return 0;
    }
    n = (s_ring_count < max) ? s_ring_count : max;
    first_seq = s_next_seq - (uint32_t)n;
    for (i = 0; i < n; i++) {
        out[i] = s_ring[(first_seq + i - 1) % PD_LOG_RING];
    }
    xSemaphoreGive(s_lock);
    return n;
}

uint32_t pd_log_seq(void)
{
    uint32_t seq = 0; /* Newest sequence number, 0 when empty. */

    if (s_lock == NULL || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return 0;
    }
    if (s_ring_count > 0) {
        seq = s_next_seq - 1;
    }
    xSemaphoreGive(s_lock);
    return seq;
}

void pd_log_clear(void)
{
    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        /* The sequence counter keeps running so a later event never reuses a number. */
        s_ring_count = 0;
        xSemaphoreGive(s_lock);
    }
    pd_state_touch();
}

void pd_activity(void)
{
    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_activity_us = esp_timer_get_time();
        xSemaphoreGive(s_lock);
    }
    pd_state_touch();
}

int64_t pd_activity_time(void)
{
    int64_t t = 0; /* Last activity time in microseconds. */

    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        t = s_activity_us;
        xSemaphoreGive(s_lock);
    }
    return t;
}

/** Timer callback that restarts the chip. */
static void restart_cb(void *arg)
{
    (void)arg;
    ESP_LOGW(TAG, "restarting now");
    esp_restart();
}

void pd_restart_later(uint32_t delay_ms)
{
    esp_timer_create_args_t args = {
        .callback = restart_cb,
        .name = "ps_restart",
    };                          /* One-shot timer description. */
    esp_err_t err;              /* Result of the timer calls. */
    esp_timer_handle_t timer;   /* Timer created by this call. */

    if (__atomic_exchange_n(&s_restart_pending, true, __ATOMIC_SEQ_CST)) {
        return; /* A restart is already pending. */
    }
    err = esp_timer_create(&args, &timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "restart timer create failed: %s", esp_err_to_name(err));
        esp_restart();
        return;
    }
    err = esp_timer_start_once(timer, (uint64_t)delay_ms * 1000ULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "restart timer start failed: %s", esp_err_to_name(err));
        esp_restart();
    }
}
