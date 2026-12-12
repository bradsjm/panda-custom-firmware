/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Printer data owner: the snapshot and its mutex, the selected source, the 60 s stale rule,
 * and the HA input path. The Bambu client (pd_bambu.c) and SSDP (pd_ssdp.c) feed it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "pd.h"
#include "pd_bambu_parse.h"
#include "pd_relay.h"
#include "pd_ssdp.h"

/** Log tag of this module. */
static const char *TAG = "ps_printer";

/** Period of the housekeeping task in milliseconds. */
#define TICK_MS 250
/** Minimum time between two full-report requests on a follower, in microseconds: the printer's 5 min pushall rule. */
#define PD_FULL_INTERVAL_US (300LL * 1000000)

/** Protects every variable below. Never held while calling another module. */
static SemaphoreHandle_t s_lock;
/** Merge state with the snapshot. Source, link, and last_report_us are set here. */
static pd_bp_state_t s_bp;
/** True while the HA MQTT client is connected. */
static bool s_ha_up;
/** Connection epoch. Increments when the source or the printer target changes. */
static uint32_t s_epoch;
/** Source and printer target that the running connection uses. */
static struct {
    pd_source_t source;         /**< Selected source. */
    char serial[PD_LEN_SERIAL]; /**< Bound serial. */
    char ip[PD_LEN_IP];         /**< Bound IP. */
    char code[PD_LEN_CODE];     /**< Access code. */
    bool direct;                /**< True while this device holds the Bambu connection itself. */
} s_cur;
/** Housekeeping task handle. */
static TaskHandle_t s_task;
/** Set under s_lock by the task's producers when it has to re-read the settings. Cleared under s_lock by the task. */
static volatile bool s_reconf;
/** Set under s_lock with s_reconf when the change group includes the printer binding. */
static volatile bool s_retry;
/** True while the relay task allows the direct Bambu connection. Written under s_lock, read by reconfigure(). */
static volatile bool s_direct;
/** Time of the last accepted full-report request on a follower, 0 when none was made. Under s_lock. */
static int64_t s_follow_full_us;

/** Sets the link under the lock. Returns true on a change and gives the old value. Lock held. */
static bool set_link_locked(pd_link_t link, pd_link_t *old)
{
    *old = s_bp.snap.link;
    if (*old == link) {
        return false;
    }
    s_bp.snap.link = link;
    return true;
}

/** Writes the event log line for a link change. Bambu lines name the printer IP and serial. Called without the lock. */
static void announce_link(pd_source_t src, pd_link_t old, pd_link_t now)
{
    /* Printer suffix for Bambu lines, for example " (192.168.1.42, SN 01P00A3B1234567)". Empty for HA. */
    char who[PD_LEN_IP + PD_LEN_SERIAL + 12] = "";
    if (src == PD_SRC_BAMBU) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        snprintf(who, sizeof(who), " (%s, SN %s)", s_cur.ip, s_cur.serial);
        xSemaphoreGive(s_lock);
    }
    switch (now) {
    case PD_LINK_LIVE:
        if (old == PD_LINK_STALE) {
            pd_log_event(PD_LOG_INFO, "Printer data is flowing again%s", who);
        } else if (src == PD_SRC_HA) {
            pd_log_event(PD_LOG_INFO, "Printer data received from Home Assistant");
        } else {
            pd_log_event(PD_LOG_INFO, "Printer connected%s", who);
        }
        break;
    case PD_LINK_STALE:
        pd_log_event(PD_LOG_WARN, "No printer data for %d s%s", PD_STALE_S, who);
        break;
    case PD_LINK_OFFLINE:
        if (old == PD_LINK_LIVE || old == PD_LINK_STALE) {
            if (src == PD_SRC_HA) {
                pd_log_event(PD_LOG_WARN, "Home Assistant reports the printer offline");
            } else {
                pd_log_event(PD_LOG_WARN, "Printer connection lost%s", who);
            }
        }
        break;
    case PD_LINK_AUTH_FAILED:
        pd_log_event(PD_LOG_ERROR, "Printer rejected the access code%s. Check Printer access code", who);
        break;
    /* WAITING has no line: the bar is connected and only waits for the first report. */
    default:
        break;
    }
}

/** Changes the link from a Bambu session or the housekeeping task, with logging and touch. */
static void change_link(uint32_t epoch, bool check_epoch, pd_link_t link)
{
    /* Old link, source, and the touch decision. */
    pd_link_t old = PD_LINK_OFF;
    pd_source_t src;
    bool changed, touch = false;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    src = s_bp.snap.source;
    if (check_epoch && (epoch != s_epoch || src != PD_SRC_BAMBU)) {
        xSemaphoreGive(s_lock);
        return;
    }
    if ((link == PD_LINK_CONNECTING || link == PD_LINK_WAITING) && s_bp.snap.link == PD_LINK_STALE) {
        /* A silent printer stays stale while the session reconnects. */
        xSemaphoreGive(s_lock);
        return;
    }
    changed = set_link_locked(link, &old);
    if (changed) {
        touch = true;
    }
    xSemaphoreGive(s_lock);
    if (touch) {
        pd_state_touch();
    }
    if (changed) {
        announce_link(src, old, link);
    }
}

uint32_t pd_printer_bambu_epoch(void)
{
    /* Value read under the lock. */
    uint32_t e;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    e = s_epoch;
    xSemaphoreGive(s_lock);
    return e;
}

void pd_printer_bambu_link(uint32_t epoch, pd_link_t link)
{
    change_link(epoch, true, link);
}

void pd_printer_bambu_session_start(uint32_t epoch)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (epoch != s_epoch || s_bp.snap.source != PD_SRC_BAMBU) {
        xSemaphoreGive(s_lock);
        return;
    }
    /* The display keeps the last values, but heat needs confirmation in this session. */
    pd_bp_session_start(&s_bp, esp_timer_get_time());
    xSemaphoreGive(s_lock);
    change_link(epoch, true, PD_LINK_CONNECTING);
}

bool pd_printer_bambu_feed(uint32_t epoch, const char *json, size_t len)
{
    /* Working copy of the merge state in static storage: the state is large (the AMS cache) and the Bambu
     * task stack is small. Only this one task feeds reports, so the buffer is never shared between calls. */
    static pd_bp_state_t w;
    /* Merge outcome. */
    bool changed = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (epoch != s_epoch || s_bp.snap.source != PD_SRC_BAMBU) {
        xSemaphoreGive(s_lock);
        return false;
    }
    w = s_bp;
    xSemaphoreGive(s_lock);

    /* Merge result. */
    pd_bp_result_t res = pd_bp_merge(&w, json, len, &changed);
    if (res == PD_BP_REJECTED) {
        ESP_LOGW(TAG, "Report rejected (%u bytes)", (unsigned)len);
        return false;
    }
    if (res == PD_BP_IGNORED) {
        return false;
    }

    /* Old link, new link, and touch decision. */
    pd_link_t old = PD_LINK_OFF, link, want;
    bool link_changed, touch = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (epoch != s_epoch || s_bp.snap.source != PD_SRC_BAMBU) {
        xSemaphoreGive(s_lock);
        return false;
    }
    link = s_bp.snap.link;
    s_bp = w;
    s_bp.snap.link = link;
    s_bp.snap.last_report_us = esp_timer_get_time();
    if (s_bp.snap.bed_field.state == PD_FIELD_FRESH) {
        /* Equal readings still confirm the measurement, even when the snapshot did not change. */
        s_bp.snap.bed_received_us = s_bp.snap.last_report_us;
        s_bp.snap.bed_lag_s = 0;
    }
    /* A report without a fresh phase keeps CONNECTING, WAITING, or STALE until the session reports one. */
    want = pd_bp_link_after_report(&s_bp, link);
    link_changed = set_link_locked(want, &old);
    if (changed || link_changed) {
        touch = true;
    }
    xSemaphoreGive(s_lock);
    if (touch) {
        pd_state_touch();
    }
    if (link_changed) {
        announce_link(PD_SRC_BAMBU, old, PD_LINK_LIVE);
    }
    return want == PD_LINK_LIVE;
}

void pd_printer_relay_direct(bool direct)
{
    /* True when this call changes the role that the last reconfigure() saw. */
    bool changed;
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    changed = direct != s_direct;
    if (changed) {
        s_direct = direct;
        /* The task consumes the request under the same lock, so this set cannot be lost. */
        s_reconf = true;
    }
    xSemaphoreGive(s_lock);
    if (changed && s_task) {
        xTaskNotifyGive(s_task);
    }
}

void pd_printer_relay_input(const char *serial, const pd_printer_snapshot_t *in, bool new_job)
{
    if (!s_lock) {
        return;
    }
    /* Old link and the change flags. */
    pd_link_t old = PD_LINK_OFF;
    bool changed, link_changed;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* The binding may have changed since the packet passed the relay serial filter. */
    if (s_bp.snap.source != PD_SRC_BAMBU || s_cur.direct || strcasecmp(serial, s_cur.serial) != 0) {
        xSemaphoreGive(s_lock);
        return;
    }
    /* The decoder already included report lag. Only an unchanged, omitted bed can keep the previous clock. */
    if (in->bed_field.state == PD_FIELD_FRESH && in->last_report_us > 0 && in->bed > -300 && in->bed < 3000) {
        s_bp.snap.bed_received_us = esp_timer_get_time();
        s_bp.snap.bed_lag_s = in->bed_field.age_s;
    } else if (in->bed_field.state != PD_FIELD_MISSING || in->bed != s_bp.snap.bed || in->last_report_us <= 0) {
        s_bp.snap.bed_received_us = 0;
        s_bp.snap.bed_lag_s = 0;
    }
    changed = pd_bp_apply_peer(&s_bp, in, new_job);
    s_bp.snap.last_report_us = in->last_report_us;
    link_changed = set_link_locked(in->link, &old);
    xSemaphoreGive(s_lock);
    if (changed || link_changed) {
        pd_state_touch();
    }
}

esp_err_t pd_printer_ha_input(const char *json, size_t len)
{
    if (!s_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Source read under the lock. */
    pd_source_t src;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    src = s_bp.snap.source;
    xSemaphoreGive(s_lock);
    if (src != PD_SRC_HA) {
        return ESP_OK;
    }
    /* Validated input. */
    pd_ha_input_t in;
    if (!pd_bp_parse_ha_input(json, len, &in)) {
        ESP_LOGW(TAG, "HA input rejected");
        return ESP_ERR_INVALID_ARG;
    }

    /* Old link and the change flags. */
    pd_link_t old = PD_LINK_OFF, want = in.online ? PD_LINK_LIVE : PD_LINK_OFFLINE;
    bool changed = false, link_changed, touch = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_bp.snap.source != PD_SRC_HA) {
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }
    if (in.online) {
        changed = pd_bp_apply_ha(&s_bp, &in);
    }
    s_bp.snap.last_report_us = esp_timer_get_time();
    link_changed = set_link_locked(want, &old);
    if (changed || link_changed) {
        touch = true;
    }
    xSemaphoreGive(s_lock);
    if (touch) {
        pd_state_touch();
    }
    if (link_changed) {
        announce_link(PD_SRC_HA, old, want);
    }
    return ESP_OK;
}

void pd_printer_ha_up(bool up)
{
    /* Old link and the change flag. */
    pd_link_t old = PD_LINK_OFF;
    bool changed = false;
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_ha_up = up;
    if (s_bp.snap.source == PD_SRC_HA &&
        (s_bp.snap.link == PD_LINK_CONNECTING || s_bp.snap.link == PD_LINK_WAITING)) {
        changed = set_link_locked(up ? PD_LINK_WAITING : PD_LINK_CONNECTING, &old);
    }
    xSemaphoreGive(s_lock);
    if (changed) {
        pd_state_touch();
    }
}

void pd_printer_get(pd_printer_snapshot_t *out)
{
    if (!s_lock) {
        pd_printer_snapshot_unknown(out);
        out->source = PD_SRC_NONE;
        out->link = PD_LINK_OFF;
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_bp.snap;
    xSemaphoreGive(s_lock);
    if (out->link == PD_LINK_LIVE && esp_timer_get_time() - out->last_report_us > (int64_t)PD_STALE_S * 1000000) {
        out->link = PD_LINK_STALE;
    }
}

/** Re-reads the settings and starts, stops, or retargets the selected source. */
static void reconfigure(bool retry)
{
    /* Settings copy on the heap to keep the task stack small. */
    pd_settings_t *cfg = malloc(sizeof(*cfg));
    if (!cfg) {
        ESP_LOGE(TAG, "Out of memory reading settings");
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_reconf = true;
        xSemaphoreGive(s_lock);
        return;
    }
    pd_settings_get(cfg);

    /* The Bambu client needs a serial, an IP, and an access code. */
    bool bound = cfg->printer.source == PD_SRC_BAMBU && cfg->printer.pr_serial[0] && cfg->printer.pr_ip[0] && cfg->printer.pr_code[0];
    /* Direct connection that the relay allows, the change flags, and the touch decision. */
    bool direct, src_changed, target_changed, direct_changed, touch;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    direct = s_direct;
    src_changed = cfg->printer.source != s_cur.source || (cfg->printer.source == PD_SRC_BAMBU && strcmp(cfg->printer.pr_serial, s_cur.serial) != 0);
    target_changed = cfg->printer.source == PD_SRC_BAMBU &&
                     (strcmp(cfg->printer.pr_ip, s_cur.ip) != 0 || strcmp(cfg->printer.pr_code, s_cur.code) != 0);
    direct_changed = cfg->printer.source == PD_SRC_BAMBU && direct != s_cur.direct;
    if (retry && s_bp.snap.link == PD_LINK_AUTH_FAILED && cfg->printer.source == PD_SRC_BAMBU) {
        target_changed = true;
    }
    if (src_changed) {
        /* A new source or printer starts a new job context, so the light resets its hold. */
        uint32_t gen = s_bp.snap.job_gen + 1;
        pd_bp_reset(&s_bp);
        s_bp.snap.job_gen = gen;
        s_bp.snap.source = cfg->printer.source;
    }
    if (src_changed || target_changed) {
        s_epoch++;
        /* The new connection has to report its own phase before the link counts as live. */
        pd_bp_session_start(&s_bp, esp_timer_get_time());
        if (cfg->printer.source == PD_SRC_NONE || cfg->printer.source == PD_SRC_DDP) {
            s_bp.snap.link = PD_LINK_OFF; /* Neither none nor ddp is a printer source. */
        } else if (cfg->printer.source == PD_SRC_BAMBU) {
            s_bp.snap.link = bound ? PD_LINK_CONNECTING : PD_LINK_OFF;
        } else {
            s_bp.snap.link = s_ha_up ? PD_LINK_WAITING : PD_LINK_CONNECTING;
        }
    } else if (direct_changed) {
        /* The relay changed the role: late callbacks drop, and a new direct session starts connecting. */
        s_epoch++;
        if (direct) {
            /* The follower link state does not describe the new direct session. */
            s_bp.snap.link = bound ? PD_LINK_CONNECTING : PD_LINK_OFF;
            pd_bp_session_start(&s_bp, esp_timer_get_time());
        } else {
            /* A follower must receive its own bed confirmation, even if the displayed value matches. */
            s_bp.snap.bed_received_us = 0;
            s_bp.snap.bed_lag_s = 0;
        }
    }
    s_cur.source = cfg->printer.source;
    snprintf(s_cur.serial, sizeof(s_cur.serial), "%s", cfg->printer.pr_serial);
    snprintf(s_cur.ip, sizeof(s_cur.ip), "%s", cfg->printer.pr_ip);
    snprintf(s_cur.code, sizeof(s_cur.code), "%s", cfg->printer.pr_code);
    s_cur.direct = direct;
    touch = src_changed || target_changed || direct_changed;
    xSemaphoreGive(s_lock);

    if (touch) {
        pd_state_touch();
    }
    pd_bambu_apply(bound && direct, cfg->printer.pr_ip, cfg->printer.pr_serial, cfg->printer.pr_code, retry);
    pd_relay_apply(bound, cfg->printer.pr_serial, retry);
    free(cfg);
}

/** Housekeeping: applies setting changes and enforces the stale rule. */
static void printer_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TICK_MS));
        /* Reconfigure request and retry request. Both flags are read and cleared together under s_lock. */
        bool reconf, retry;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        reconf = s_reconf;
        retry = s_retry;
        s_reconf = false;
        s_retry = false;
        xSemaphoreGive(s_lock);
        if (reconf) {
            /* Runs without the lock: reconfigure() takes it and calls other modules. */
            reconfigure(retry);
        }

        /* Stale rule and the touch decision. */
        bool stale = false, touch = false;
        pd_source_t src;
        int64_t now = esp_timer_get_time();
        xSemaphoreTake(s_lock, portMAX_DELAY);
        src = s_bp.snap.source;
        if (s_bp.snap.link == PD_LINK_LIVE && now - s_bp.snap.last_report_us > (int64_t)PD_STALE_S * 1000000) {
            s_bp.snap.link = PD_LINK_STALE;
            stale = true;
            touch = true;
        }
        xSemaphoreGive(s_lock);
        if (touch) {
            pd_state_touch();
        }
        if (stale) {
            announce_link(src, PD_LINK_LIVE, PD_LINK_STALE);
            if (src == PD_SRC_BAMBU) {
                /* A stale but connected session reconnects. It does not poll pushall. */
                pd_bambu_reconnect();
            }
        }
    }
}

esp_err_t pd_printer_start(void)
{
    if (s_lock) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    pd_bp_reset(&s_bp);
    s_reconf = true;
    /* Results of the start calls. */
    esp_err_t err = pd_bambu_start();
    if (err != ESP_OK) {
        return err;
    }
    err = pd_ssdp_start();
    if (err != ESP_OK) {
        return err;
    }
    err = pd_relay_start();
    if (err != ESP_OK) {
        return err;
    }
    if (xTaskCreate(printer_task, "ps_printer", 3584, NULL, 4, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void pd_printer_apply(uint32_t mask)
{
    if (!(mask & (PD_CHG_SOURCE | PD_CHG_PRINTER)) || !s_task) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (mask & PD_CHG_PRINTER) {
        s_retry = true;
    }
    s_reconf = true;
    xSemaphoreGive(s_lock);
    xTaskNotifyGive(s_task);
}

esp_err_t pd_printer_request_full(void)
{
    if (!s_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Source, direct flag, and the follower throttle read under the lock. */
    pd_source_t src;
    bool direct;
    /* Current time and the follower throttle decision. */
    int64_t now = esp_timer_get_time();
    bool throttled = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    src = s_bp.snap.source;
    direct = s_cur.direct;
    throttled = !direct && s_follow_full_us != 0 && now - s_follow_full_us < PD_FULL_INTERVAL_US;
    xSemaphoreGive(s_lock);
    if (src != PD_SRC_BAMBU) {
        return ESP_ERR_INVALID_STATE;
    }
    if (throttled) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!direct) {
        /* A follower asks the relay for the full report instead of the printer, under the same 5 min rule. */
        esp_err_t err = pd_relay_request_full();
        if (err == ESP_OK) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_follow_full_us = now;
            xSemaphoreGive(s_lock);
        }
        return err;
    }
    return pd_bambu_request_full();
}

uint32_t pd_printer_full_wait_s(void)
{
    if (!s_lock) {
        return 0;
    }
    /* Direct flag and the follower request time read under the lock. */
    bool direct;
    int64_t follow_us;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    direct = s_cur.direct;
    follow_us = s_follow_full_us;
    xSemaphoreGive(s_lock);
    if (direct) {
        return pd_bambu_full_wait_s();
    }
    if (follow_us == 0) {
        return 0;
    }
    /* Whole seconds left, rounded up, 0 when the interval has passed. */
    int64_t left = PD_FULL_INTERVAL_US - (esp_timer_get_time() - follow_us);
    if (left <= 0) {
        return 0;
    }
    return (uint32_t)((left + 999999) / 1000000);
}

esp_err_t pd_printer_scan_start(void)
{
    return pd_ssdp_scan_start();
}

size_t pd_printer_scan_results(pd_found_printer_t *out, size_t max, bool *busy)
{
    return pd_ssdp_scan_results(out, max, busy);
}
