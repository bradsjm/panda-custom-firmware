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
    pwr_hub_t hub;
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
    pwr_hub_init(&s->hub);
    pwr_hub_set_trip_generation(&s->hub, s->l.admission_epoch);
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
    pwr_hub_set_trip_generation(&s->hub, s->l.admission_epoch); /* Published after every logic call, as the adapter does (tested by test_emergency_during_lockout_invalidates_queued_on). */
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
        pwr_hub_set_trip_generation(&s->hub, s->l.admission_epoch);
        s->last_trip_check = fx->trip_record.check;
    }
    if (fx->persist_trip_clear) {
        pwr_persist_trip_clear(&s->ps, fx->trip_clear_generation, s->now);
    }
    if (fx->persist_relay) {
        pwr_persist_relay_changed(&s->ps, fx->relay_on, s->now);
    }
    if (fx->settings_apply) {
        s->cfg = fx->settings;
        s->settings_saves++;
    }
    if (fx->profile_reset) {
        pwr_protect_profile_reset(&s->p);
    }
    if (fx->energy_reset) {
        bool ok = !s->fail_energy;
        s->energy_attempts++;
        if (ok) { s->nvs.energy_present = true; s->nvs.energy_error = false; s->nvs.energy_mwh = 0; s->writes_energy++; }
        pwr_persist_complete_energy_reset(&s->ps, &s->e, ok, s->now);
        s->last_energy_reset_ok = ok;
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

/* Executes one command that the hub handed out, with persistence and result rules. Returns the result. */
static pwr_result_t sim_exec(sim_t *s, const pwr_command_t *cp)
{
    pwr_result_t res = {0, PWR_REASON_OK};
    pwr_command_t c = *cp;
    pwr_effects_t fx;
    res = pwr_logic_command(&s->l, &c, s->now, &fx);
    s->last_fx = fx;
    sim_apply(s, &fx);
    if (pwr_command_commit_first(res, &fx)) {
        /* An off change must be committed before the result returns. */
        sim_flush(s, s->l.ota);
    }
    res = pwr_command_final_result(res, &fx, pwr_persist_relay_ok(&s->ps), s->last_energy_reset_ok, true);
    s->writes_relay_at_result = s->writes_relay;
    s->relay_present_at_result = s->nvs.relay_present;
    s->relay_val_at_result = s->nvs.relay_val;
    pwr_hub_finish(&s->hub, &c, res);
    sim_flush(s, s->l.ota);
    return res;
}

/* Submits a command through the hub and runs it at once, as one owner iteration would. Returns the result. */
static pwr_result_t sim_cmd(sim_t *s, pwr_cmd_kind_t kind, pwr_cmd_source_t src, bool on, uint32_t seconds)
{
    pwr_result_t rej;
    pwr_command_t c;
    if (!pwr_hub_submit(&s->hub, kind, src, on, seconds, s->now, PWR_SLOT_NONE, 0, &rej)) {
        return rej;
    }
    if (!pwr_hub_next(&s->hub, s->now, &c)) {
        return pwr_result_make(503, PWR_REASON_EXPIRED);
    }
    return sim_exec(s, &c);
}

/* One owner iteration at the current time with an optional new sample. */
static void sim_iter(sim_t *s, const pwr_sample_t *sample)
{
    pwr_trip_request_t req;
    pwr_effects_t fx;
    memset(&req, 0, sizeof(req));
    if (s->l.ready) {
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
            pwr_command_t c;
            while (pwr_hub_next(&s->hub, s->now, &c)) {   /* The owner drains its queue after the trip checks. */
                sim_exec(s, &c);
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
