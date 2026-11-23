/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * ESP-IDF glue of the boot-loop guard: retained state, slot fallback, saved boot history, healthy timer.
 * Owner: core. Contract: pd.h "Boot guard" and pd_bootguard.h.
 */
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "soc/soc_caps.h"

#include "pd.h"
#include "pd_bootguard.h"

/** Log tag of this module. */
static const char *TAG = "ps_guard";
/** NVS namespace shared with the settings module. */
#define GUARD_NVS_NS "psfw"
/** NVS key of the saved boot history. */
#define GUARD_NVS_KEY "boots"
/** Value of s_hang_mark that says the last restart followed a web server hang. */
#define GUARD_HANG_MAGIC 0x48414e47u
/** Delay of the healthy check in microseconds: a startup that lasts this long counts as stable. */
#define GUARD_HEALTHY_US 60000000ULL
/**
 * Storage attribute of the guard state that must survive a restart.
 * A target with RTC memory keeps the state in RTC memory. The ESP32-C2 has none, so it keeps the state
 * in .noinit, which the startup code does not clear.
 */
#ifdef SOC_RTC_MEM_SUPPORTED
#define GUARD_KEEP_ATTR RTC_NOINIT_ATTR
#else
#define GUARD_KEEP_ATTR __NOINIT_ATTR
#endif

/** Layout of the boot history blob in NVS. */
typedef struct {
    uint8_t count;                           /**< Number of valid entries in entry[]. */
    pd_boot_entry_t entry[PD_GUARD_HISTORY]; /**< Saved entries, oldest first. */
} pd_boot_blob_t;

/** The blob is stored raw, so it must not gain padding. */
_Static_assert(sizeof(pd_boot_blob_t) == 1 + PD_GUARD_HISTORY * sizeof(pd_boot_entry_t),
               "pd_boot_blob_t must not have padding");

/** Guard state that survives panic and watchdog resets; the magic rejects garbage after power-on. */
GUARD_KEEP_ATTR static pd_guard_t s_guard;
/** Hang mark that survives the restart of the liveness check; any other value means no mark. */
GUARD_KEEP_ATTR static uint32_t s_hang_mark;
/** True when this boot runs in safe mode. */
static bool s_safe;
/** Text of the safe-mode reason, empty when this boot is normal. */
static char s_safe_reason[96];
/** Boot history loaded at startup and replayed after pd_state_init(). */
static pd_boot_entry_t s_history[PD_GUARD_HISTORY];
/** Number of valid entries in s_history. */
static size_t s_history_count;
/** Reset kind of the current boot. */
static pd_reset_t s_reset;

/** Maps an ESP-IDF reset reason to the reset kind of the guard. */
static pd_reset_t map_reason(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:
        return PD_RST_POWER_ON;
    case ESP_RST_SW:
        return PD_RST_NORMAL;
    case ESP_RST_PANIC:
        return PD_RST_PANIC;
    case ESP_RST_INT_WDT:
        return PD_RST_INT_WDT;
    case ESP_RST_TASK_WDT:
        return PD_RST_TASK_WDT;
    case ESP_RST_WDT:
        return PD_RST_OTHER_WDT;
    case ESP_RST_BROWNOUT:
        return PD_RST_BROWNOUT;
    default:
        return PD_RST_NORMAL;
    }
}

/** Returns 0 for app0 and 1 for app1; any other or missing slot counts as app0. */
static uint8_t running_slot(const esp_partition_t *running)
{
    if (running != NULL && running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) {
        return 1;
    }
    return 0;
}

/** Fills the entry version with the running app version, truncated to fit the entry. */
static void entry_version(pd_boot_entry_t *e)
{
    snprintf(e->version, sizeof(e->version), "%.*s", (int)(sizeof(e->version) - 1),
             esp_app_get_description()->version);
}

/** Reads the saved boot history; a missing blob or one of the wrong size or count is ignored. */
static void history_load(void)
{
    pd_boot_blob_t blob; /* Blob read from NVS. */
    nvs_handle_t h;      /* NVS handle of the namespace. */
    size_t size;         /* Size of the blob read. */
    esp_err_t err;       /* Result of the NVS calls. */
    size_t i;            /* Loop index over the saved entries. */

    s_history_count = 0;
    err = nvs_open(GUARD_NVS_NS, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return; /* No history yet, or NVS is unavailable. */
    }
    size = sizeof(blob);
    err = nvs_get_blob(h, GUARD_NVS_KEY, &blob, &size);
    nvs_close(h);
    if (err != ESP_OK || size != sizeof(blob) || blob.count > PD_GUARD_HISTORY) {
        return;
    }
    for (i = 0; i < blob.count; i++) {
        blob.entry[i].version[sizeof(blob.entry[i].version) - 1] = '\0';
        s_history[i] = blob.entry[i];
    }
    s_history_count = blob.count;
}

/** Writes the current boot history to NVS; a failure leaves the previous blob in place. */
static void history_save(void)
{
    pd_boot_blob_t blob; /* Blob to write. */
    nvs_handle_t h;      /* NVS handle of the namespace. */
    esp_err_t err;       /* Result of the NVS calls. */

    memset(&blob, 0, sizeof(blob));
    blob.count = (uint8_t)s_history_count;
    memcpy(blob.entry, s_history, s_history_count * sizeof(blob.entry[0]));
    err = nvs_open(GUARD_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "boot history open failed: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_blob(h, GUARD_NVS_KEY, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "boot history write failed: %s", esp_err_to_name(err));
    }
}

/**
 * Appends one entry with the running version to the RAM history and saves it.
 * An entry equal to the newest one is dropped, so a crash loop that no slot can fix does not wear the flash.
 */
static void history_add(pd_reset_t kind, uint8_t slot)
{
    pd_boot_entry_t e; /* Entry under construction. */

    memset(&e, 0, sizeof(e));
    e.kind = (uint8_t)kind;
    e.slot = slot;
    entry_version(&e);
    if (s_history_count > 0) {
        const pd_boot_entry_t *last = &s_history[s_history_count - 1]; /* Newest saved entry. */

        if (last->kind == e.kind && last->slot == e.slot && strcmp(last->version, e.version) == 0) {
            return;
        }
    }
    s_history_count = pd_boot_push(s_history, s_history_count, PD_GUARD_HISTORY, &e);
    history_save();
}

void pd_bootguard_start(void)
{
    const esp_partition_t *running; /* Partition this image runs from. */
    const esp_partition_t *other;   /* The other app slot. */
    esp_app_desc_t desc;            /* Description read from the other slot. */
    pd_guard_action_t action;       /* Decision of the pure guard. */
    uint8_t slot;                   /* Slot that is running now. */
    bool valid;                     /* True when the other slot holds a valid app. */
    bool record;                    /* True when this boot goes into the saved boot history. */
    esp_err_t err;                  /* Result of the boot-slot call. */

    s_reset = map_reason(esp_reset_reason());
    /* Only a software restart can follow a hang mark; power-on leaves garbage in the retained memory. */
    if (s_reset == PD_RST_NORMAL && s_hang_mark == GUARD_HANG_MAGIC) {
        s_reset = PD_RST_HANG;
    }
    s_hang_mark = 0;
    running = esp_ota_get_running_partition();
    slot = running_slot(running);
    history_load();
    action = pd_guard_step(&s_guard, s_reset, &record);
    /* The guard decides the history, so garbage that looks like a fallback mark does not hide a reset. */
    if (record) {
        history_add(s_reset, slot);
    }
    s_safe = s_guard.safe != 0;
    if (s_safe) {
        pd_guard_reason(&s_guard, s_safe_reason, sizeof(s_safe_reason));
    }
    if (action != PD_GUARD_SWITCH) {
        return;
    }
    /* Same validity rule as the boot_inactive command in pd_web.c. */
    other = esp_ota_get_next_update_partition(NULL);
    valid = other != NULL && other->type == ESP_PARTITION_TYPE_APP &&
            (running == NULL || other->address != running->address) &&
            esp_ota_get_partition_description(other, &desc) == ESP_OK;
    if (!valid) {
        ESP_LOGW(TAG, "no valid app in the other slot, staying here");
        return;
    }
    err = esp_ota_set_boot_partition(other);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cannot set the boot slot: %s", esp_err_to_name(err));
        return;
    }
    /* The switch is saved only now, so the history never reports a switch that did not happen. */
    history_add(PD_RST_SWITCHED, slot);
    ESP_LOGW(TAG, "switching to %s after repeated crashes in safe mode", other->label);
    esp_restart();
}

bool pd_bootguard_safe_mode(void)
{
    return s_safe;
}

const char *pd_bootguard_safe_reason(void)
{
    return s_safe_reason;
}

void pd_bootguard_mark_hang(void)
{
    s_hang_mark = GUARD_HANG_MAGIC;
}

void pd_bootguard_log(void)
{
    size_t i; /* Loop index over the saved history. */

    for (i = 0; i < s_history_count; i++) {
        const pd_boot_entry_t *e = &s_history[i]; /* Entry being logged. */

        if (e->kind == PD_RST_SWITCHED) {
            pd_log_event(PD_LOG_WARN, "Switched to the other version after repeated crashes (app%u %s)",
                         (unsigned)e->slot, e->version);
        } else {
            pd_log_event(PD_LOG_WARN, "Earlier restart: %s in %s (app%u)",
                         pd_reset_name((pd_reset_t)e->kind), e->version, (unsigned)e->slot);
        }
    }
    if (s_reset != PD_RST_POWER_ON && s_reset != PD_RST_NORMAL) {
        pd_log_event(PD_LOG_INFO, "Restart reason: %s", pd_reset_name(s_reset));
    }
    if (s_safe) {
        pd_log_event(PD_LOG_WARN, "Safe mode: %s", s_safe_reason);
    }
}

/** Healthy-check timer, kept so the callback can re-arm it. */
static esp_timer_handle_t s_healthy_timer;

/**
 * Timer callback of the healthy check. A startup that lasted 60 s with a working web server clears the
 * guard marks. While the web server has not answered its liveness check, the check repeats every 10 s,
 * so a server that hangs on every boot keeps its crash count until the liveness restart counts the hang.
 */
static void healthy_cb(void *arg)
{
    (void)arg;
    if (!pd_web_alive()) {
        esp_timer_start_once(s_healthy_timer, 10000000ULL);
        return;
    }
    pd_guard_healthy(&s_guard);
}

void pd_bootguard_arm(void)
{
    esp_timer_create_args_t args = {
        .callback = healthy_cb,
        .name = "ps_guard",
    };                         /* One-shot timer description. */
    esp_err_t err;             /* Result of the timer calls. */

    err = esp_timer_create(&args, &s_healthy_timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "healthy timer create failed: %s", esp_err_to_name(err));
        return;
    }
    err = esp_timer_start_once(s_healthy_timer, GUARD_HEALTHY_US);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "healthy timer start failed: %s", esp_err_to_name(err));
    }
}
