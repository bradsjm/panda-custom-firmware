/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Owner-loop simulator for the pwr_* host suites. It wires the pure units together the way pwr_control.c
 * will: effects are applied GPIO first, then persistence, and a fake NVS holds the three records. */
#pragma once
#include "pwr_control_logic.h"
#include "pwr_test.h"

typedef struct {
    bool relay_present, relay_val;       /* relay_last record. */
    bool relay_error;                    /* relay_last unreadable. */
    bool trip_present;                   /* protect_trip record present. */
    bool trip_error;                     /* protect_trip unreadable. */
    uint8_t trip_blob[PWR_TRIP_BLOB_LEN];/* protect_trip bytes. */
    size_t trip_len;                     /* Length of trip_blob. */
    bool energy_present, energy_error;   /* energy record state. */
    uint64_t energy_mwh;                 /* energy value. */
    bool runtime_present, runtime_error; /* pwr_runtime checkpoint state. */
    uint8_t runtime_blob[PWR_RUNTIME_BLOB_LEN]; /* Checkpoint bytes. */
    size_t runtime_len;                  /* Length of runtime_blob. */
} fake_nvs_t;

typedef struct {
    pwr_logic_t l;
    pwr_protect_t p;
    pwr_persist_state_t ps;
    pwr_event_ring_t events;
    pwr_ticket_pool_t tickets;
    pwr_energy_t e;
    pwr_meter_view_t mv;
    pwr_settings_t cfg;
    fake_nvs_t nvs;
    int64_t now;
    bool gpio_relay, gpio_usb;           /* Simulated outputs. */
    bool fail_relay, fail_trip, fail_energy; /* Fault injection for the writes. */
    int writes_relay, writes_trip, writes_energy, relay_attempts, trip_attempts, energy_attempts;
    int writes_relay_at_result;          /* relay_last writes visible when the command result was formed. */
    bool relay_present_at_result;        /* Stored relay_last presence when the result was formed. */
    bool relay_val_at_result;            /* Stored relay_last value when the result was formed. */
    int trips;                           /* Trip log events. */
    int trip_clears;                     /* Trip clear log events. */
    pwr_cmd_source_t last_clear_source;  /* Source of the latest trip clear. */
    int relay_on_events, relay_off_events; /* GPIO7 edges seen. */
    int settings_saves;                  /* settings_apply effects. */
    pwr_check_t last_trip_check;         /* Check of the latest trip effect. */
    bool last_energy_reset_ok;
    pwr_effects_t last_fx;               /* Effects of the latest sim_cmd. */
} sim_t;

static void sim_apply(sim_t *s, const pwr_effects_t *fx);

/* Copies the one store into the logic cache the way the owner does before each event and each safety pass. */
static void sim_settings_refresh(sim_t *s)
{
    if (pwr_logic_settings_refresh(&s->l, &s->cfg)) {
        pwr_protect_reconfigure(&s->p, &s->l.settings.protect, s->now);
    }
}

/* Boots the simulator from the fake NVS. Time continues from s->now. */
static void sim_boot(sim_t *s, bool safe_mode, bool init_failed)
{
    pwr_boot_records_t r;
    memset(&r, 0, sizeof(r));
    r.safe_mode = safe_mode;
    r.init_failed = init_failed;
    r.relay_last_state = s->nvs.relay_error ? PWR_REC_ERROR : (s->nvs.relay_present ? PWR_REC_OK : PWR_REC_MISSING);
    r.relay_last_on = s->nvs.relay_val;
    if (s->nvs.trip_error) {
        r.trip_state = PWR_REC_ERROR;
    } else if (s->nvs.trip_present) {
        r.trip_state = pwr_trip_decode(s->nvs.trip_blob, s->nvs.trip_len, &r.trip);
    } else {
        r.trip_state = PWR_REC_MISSING;
    }
    r.energy_state = s->nvs.energy_error ? PWR_REC_ERROR : (s->nvs.energy_present ? PWR_REC_OK : PWR_REC_MISSING);
    r.energy_mwh = s->nvs.energy_mwh;
    if (s->nvs.runtime_error) {
        r.runtime_state = PWR_REC_ERROR;
    } else if (s->nvs.runtime_present) {
        r.runtime_state = pwr_runtime_decode(s->nvs.runtime_blob, s->nvs.runtime_len, &r.runtime);
    } else {
        r.runtime_state = PWR_REC_MISSING;
    }
    s->gpio_relay = false;
    s->gpio_usb = false;
    pwr_logic_init(&s->l, &s->cfg, &r, s->now);
    pwr_persist_init(&s->ps, &r, s->now);
    pwr_protect_init(&s->p, &s->cfg.protect, s->now);
    pwr_event_ring_init(&s->events);
    pwr_ticket_pool_init(&s->tickets);
    pwr_energy_init(&s->e, PWR_ENERGY_UNKNOWN);
    s->e.total_mwh = s->ps.energy_ram_mwh;
    pwr_meter_view_init(&s->mv);
    sim_apply(s, &s->l.boot_effects);
    /* The boot policy is not a user change: the persist state must stay clean. */
}

/* Factory defaults of the pwr section, repeated here so the simulator links without the JSON codec
 * (test_defaults in pwr_settings pins the codec to the same values). */
static void sim_defaults(pwr_settings_t *c)
{
    memset(c, 0, sizeof(*c));
    c->relay_boot = PWR_BOOT_LAST;
    c->countdown_s = 60;
    c->link_priority = PWR_LINK_WIFI;
    c->protect.limit_s = 30;
    c->protect.sustained_min = 20;
    c->protect.meter_fail_off = true;
}

static void sim_new(sim_t *s)
{
    memset(s, 0, sizeof(*s));
    sim_defaults(&s->cfg);
    s->now = US(1000);
}

/* Applies the effects of one logic call: GPIO first, then persistence, then publish. */
static void sim_apply(sim_t *s, const pwr_effects_t *fx)
{
    if (fx->relay_apply) {
        if (fx->relay_on != s->gpio_relay) {
            if (fx->relay_on) s->relay_on_events++; else s->relay_off_events++;
            pwr_protect_relay_edge(&s->p, fx->relay_on, s->now);
        }
        s->gpio_relay = fx->relay_on;
    }
    if (fx->usb1_apply) {
        s->gpio_usb = fx->usb1_on;
    }
    if (fx->persist_trip_set) {
        pwr_persist_trip_set(&s->ps, &fx->trip_record, s->now);
        s->last_trip_check = fx->trip_record.check;
    }
    if (fx->persist_trip_clear) {
        pwr_persist_trip_clear(&s->ps, fx->trip_clear_generation, s->now);
    }
    if (fx->persist_relay) {
        pwr_persist_relay_changed(&s->ps, fx->relay_on, s->now);
    }
    if (fx->settings_apply) {
        /* The owner saves one sparse field group, so a sibling field that another writer changed stays. */
        switch (fx->settings_kind) {
        case PWR_CMD_FOLLOW_SET:
            s->cfg.usb1_follow = fx->settings.usb1_follow;
            break;
        case PWR_CMD_DURATION_SET:
            s->cfg.countdown_s = fx->settings.countdown_s;
            break;
        case PWR_CMD_AUTO_OFF_SET:
        default:
            s->cfg.auto_off = fx->settings.auto_off;
            break;
        }
        s->settings_saves++;
        sim_settings_refresh(s); /* The owner adopts what the store accepted; a failed write would revert here. */
    }
    if (fx->profile_reset) {
        pwr_protect_profile_reset(&s->p);
    }
    if (fx->energy_reset) {
        /* One writer owns the energy key: the armed plan runs in the flush loop, as in the owner. */
        pwr_persist_energy_reset(&s->ps, s->now);
        s->last_energy_reset_ok = true;
    }
    if (fx->log == PWR_LOG_TRIP) {
        s->trips++;
    }
    if (fx->log == PWR_LOG_TRIP_CLEAR) {
        s->trip_clears++;
        s->last_clear_source = fx->log_source;
    }
}

/* Runs the persistence plans that are due, as the owner does after each iteration. */
static void sim_flush(sim_t *s, bool ota)
{
    for (int guard = 0; guard < 8; guard++) {
        pwr_write_plan_t plan = pwr_persist_due(&s->ps, s->now, ota);
        bool ok;
        if (plan.kind == PWR_WRITE_NONE) {
            return;
        }
        switch (plan.kind) {
        case PWR_WRITE_TRIP_SET:
            s->trip_attempts++;
            ok = !s->fail_trip;
            if (ok) { pwr_trip_encode(&plan.trip, s->nvs.trip_blob); s->nvs.trip_len = PWR_TRIP_BLOB_LEN; s->nvs.trip_present = true; s->nvs.trip_error = false; s->writes_trip++; }
            break;
        case PWR_WRITE_TRIP_CLEAR:
            s->trip_attempts++;
            ok = !s->fail_trip;
            if (ok) { s->nvs.trip_present = false; s->nvs.trip_error = false; s->writes_trip++; }
            break;
        case PWR_WRITE_RELAY_LAST:
            s->relay_attempts++;
            ok = !s->fail_relay;
            if (ok) { s->nvs.relay_present = true; s->nvs.relay_val = plan.relay_on; s->nvs.relay_error = false; s->writes_relay++; }
            break;
        case PWR_WRITE_ENERGY_RESET:
            s->energy_attempts++;
            ok = !s->fail_energy;
            if (ok) { s->nvs.energy_present = true; s->nvs.energy_error = false; s->nvs.energy_mwh = 0; s->writes_energy++; }
            pwr_persist_complete_energy_reset(&s->ps, &s->e, false, ok, s->now); /* Native reset: RAM clears on success. */
            s->last_energy_reset_ok = s->last_energy_reset_ok && ok;
            break;
        default:
            s->energy_attempts++;
            ok = !s->fail_energy;
            if (ok) { s->nvs.energy_present = true; s->nvs.energy_error = false; s->nvs.energy_mwh = plan.energy_mwh; s->writes_energy++; }
            break;
        }
        pwr_persist_complete(&s->ps, &plan, ok, s->now);
        if (!ok) {
            /* Failed writes move their due time out, so the loop ends; avoid spinning on the same plan. */
            pwr_write_plan_t again = pwr_persist_due(&s->ps, s->now, ota);
            if (again.kind == plan.kind && again.generation == plan.generation) {
                return;
            }
        }
    }
}

/* Executes one command event, with persistence and result rules. Returns the result. */
static pwr_result_t sim_exec(sim_t *s, const pwr_command_t *cp)
{
    pwr_result_t res = {0, PWR_REASON_OK};
    pwr_command_t c = *cp;
    pwr_effects_t fx;
    res = pwr_logic_command(&s->l, &c, s->now, &fx);
    s->last_fx = fx;
    sim_apply(s, &fx);
    if (pwr_command_commit_first(res, &fx) || fx.energy_reset) {
        /* An off change and an armed reset must be committed before the result returns. */
        sim_flush(s, s->l.ota);
    }
    res = pwr_command_final_result(res, &fx, pwr_persist_relay_ok(&s->ps), s->last_energy_reset_ok, true);
    s->writes_relay_at_result = s->writes_relay;
    s->relay_present_at_result = s->nvs.relay_present;
    s->relay_val_at_result = s->nvs.relay_val;
    sim_flush(s, s->l.ota);
    return res;
}

/* Pushes one native command event with the admission epoch observed now. */
static bool sim_push_cmd(sim_t *s, pwr_cmd_kind_t kind, pwr_cmd_source_t src, bool on, uint32_t seconds,
                         bool have_seconds)
{
    pwr_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_COMMAND;
    ev.epoch = s->l.admission_epoch;
    ev.arrival_us = s->now;
    ev.ticket = PWR_TICKET_NONE;
    ev.payload.command.kind = kind;
    ev.payload.command.source = src;
    ev.payload.command.on = on;
    ev.payload.command.seconds = seconds;
    ev.payload.command.have_seconds = have_seconds;
    ev.payload.command.observed_trip_generation = s->l.admission_epoch;
    return pwr_event_ring_push(&s->events, &ev);
}

/* Commits one settings record the way an external writer does. The store is the only copy and no event is admitted: the
 * owner reads it at the next refresh. */
static bool sim_settings_write(sim_t *s, const pwr_settings_t *next)
{
    s->cfg = *next;
    return true;
}

/* Admits one payload-free explicit duration event, as the settings store hook does. */
static bool sim_push_duration(sim_t *s)
{
    pwr_event_t ev;

    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_DURATION_SET;
    ev.epoch = s->l.admission_epoch;
    ev.arrival_us = s->now;
    ev.ticket = PWR_TICKET_NONE;
    return pwr_event_ring_push(&s->events, &ev);
}

/* Admits one OTA gate request (active) or release at the ring tail, as the OTA caller does. */
static bool sim_push_ota(sim_t *s, bool active)
{
    pwr_event_t ev;

    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_EVENT_OTA;
    ev.ota_active = active;
    ev.epoch = s->l.admission_epoch;
    ev.arrival_us = s->now;
    ev.ticket = PWR_TICKET_NONE;
    return pwr_event_ring_push(&s->events, &ev);
}

/* Pops the oldest event. */
static bool sim_next(sim_t *s, pwr_event_t *ev)
{
    return pwr_event_ring_pop(&s->events, ev);
}

/* Applies one event the way the owner does: commands and settings in ring order. Returns the result. */
static pwr_result_t sim_event(sim_t *s, const pwr_event_t *ev)
{
    pwr_effects_t fx;
    pwr_result_t res = {200, PWR_REASON_OK};

    sim_settings_refresh(s); /* Every event applies with the store's committed settings. */
    switch (ev->kind) {
    case PWR_EVENT_COMMAND:
        return sim_exec(s, &ev->payload.command);
    case PWR_EVENT_DURATION_SET:
        /* Payload free: the time left reloads from the duration the event refresh just copied from the store. */
        memset(&fx, 0, sizeof(fx));
        pwr_logic_countdown_duration(&s->l, s->l.settings.countdown_s, &fx);
        fx.runtime_save = true;
        sim_apply(s, &fx);
        return res;
    case PWR_EVENT_OTA:
        pwr_logic_pause(&s->l, PWR_PAUSE_OTA, ev->ota_active, s->now);
        return res;
    case PWR_EVENT_EMERGENCY:
        pwr_logic_emergency_request(&s->l);
        memset(&fx, 0, sizeof(fx));
        pwr_logic_tick(&s->l, s->now, &fx);
        s->last_fx = fx;
        sim_apply(s, &fx);
        return res;
    case PWR_EVENT_TOUCH_RX:
    case PWR_EVENT_TOUCH_HTTP_FRAME:
    case PWR_EVENT_TOUCH_HTTP_STATUS:
    default:
        return res;
    }
}

/* Submits a command event and runs it at once, as one owner iteration would. Returns the result. */
static pwr_result_t sim_cmd_seconds(sim_t *s, pwr_cmd_kind_t kind, pwr_cmd_source_t src, bool on, uint32_t seconds,
                                    bool have_seconds)
{
    pwr_event_t ev;
    if (!sim_push_cmd(s, kind, src, on, seconds, have_seconds)) {
        return pwr_result_make(503, PWR_REASON_BUSY);
    }
    if (!sim_next(s, &ev)) {
        return pwr_result_make(503, PWR_REASON_BUSY);
    }
    return sim_event(s, &ev);
}

/* Submits a command and runs it at once; a nonzero countdown seconds value carries an explicit duration. */
static pwr_result_t sim_cmd(sim_t *s, pwr_cmd_kind_t kind, pwr_cmd_source_t src, bool on, uint32_t seconds)
{
    return sim_cmd_seconds(s, kind, src, on, seconds, kind == PWR_CMD_COUNTDOWN_START && seconds != 0);
}

/* One owner iteration at the current time with an optional new sample. */
static void sim_iter(sim_t *s, const pwr_sample_t *sample)
{
    pwr_trip_request_t req;
    pwr_effects_t fx;
    memset(&req, 0, sizeof(req));
    if (s->l.ready) {
        sim_settings_refresh(s); /* The safety pass reads the store first. */
        if (sample != NULL) {
            pwr_protect_sample(&s->p, sample, s->gpio_relay, s->now, &req);
        }
        if (!req.trip) {
            pwr_protect_tick(&s->p, s->gpio_relay, s->now, &req);
        }
        if (req.trip) {
            memset(&fx, 0, sizeof(fx));
            pwr_logic_trip(&s->l, &req, s->now, &fx);
            sim_apply(s, &fx);
        }
        pwr_logic_tick(&s->l, s->now, &fx);
        sim_apply(s, &fx);
        {
            pwr_event_t ev;
            unsigned applied; /* Events applied by this pass. */

            /* The owner applies at most one budget of events, then services the meter, protection, and publication. */
            for (applied = 0; applied < PWR_EVENT_DRAIN_BUDGET && sim_next(s, &ev); applied++) {
                sim_event(s, &ev);
            }
        }
    }
    sim_flush(s, s->l.ota);
}

/* A valid sample at time ts with the given current and power. */
static pwr_sample_t smp(int64_t ts, double a, double w)
{
    pwr_sample_t x;
    memset(&x, 0, sizeof(x));
    x.valid = true;
    x.ts_us = ts;
    x.current_a = a;
    x.power_w = w;
    x.voltage_v = 230;
    x.frequency_hz = 50;
    return x;
}

/* Advances to ts and runs one iteration with a valid sample at ts. */
static void sim_sample(sim_t *s, int64_t ts, double a, double w)
{
    pwr_sample_t x = smp(ts, a, w);
    s->now = ts;
    sim_iter(s, &x);
}
