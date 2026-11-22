/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure protection logic. See pwr_protect.h.
 * Owner: PWR logic.
 */
#include <string.h>

#include "pwr_protect.h"

/** Clears one timer. */
static void timer_reset(pwr_timer_t *t)
{
    t->have_ts = false;
    t->last_ts_us = 0;
    t->accrued_us = 0;
}

/**
 * Feeds one new valid sample to a timer. A sample below the threshold resets it. The first qualifying sample
 * starts it. A later one adds the interval only when the gap is positive and within the sampling tolerance,
 * and always rebases the timestamp, so a missing interval adds nothing.
 */
static void timer_feed(pwr_timer_t *t, bool above, int64_t ts_us)
{
    int64_t dt; /* Interval to the previous qualifying sample. */

    if (!above) {
        timer_reset(t);
        return;
    }
    if (!t->have_ts) {
        t->have_ts = true;
        t->last_ts_us = ts_us;
        return;
    }
    dt = ts_us - t->last_ts_us;
    if (dt > 0 && dt <= PWR_SAMPLE_TOLERANCE_US) {
        t->accrued_us += dt;
    }
    t->last_ts_us = ts_us;
}

/** Returns the start of the P8 age: the later of the last valid sample and the relay-on edge. */
static int64_t meter_baseline(const pwr_protect_t *p)
{
    if (p->have_valid && p->last_valid_us > p->relay_on_us) {
        return p->last_valid_us;
    }
    return p->relay_on_us;
}

/** Returns the alert bits at now_us. */
static uint32_t compute_alerts(const pwr_protect_t *p, int64_t now_us)
{
    uint32_t a = 0; /* Alert bits. */

    if (!p->relay_on && p->p5.accrued_us >= PWR_P5_DELAY_US) {
        a |= PWR_ALERT_WELDED_RELAY;
    }
    if (p->relay_on && now_us - meter_baseline(p) >= PWR_P8_DELAY_US) {
        a |= PWR_ALERT_METER_FAIL;
    }
    return a | p->latched;
}

/** Clears a request. */
static void req_clear(pwr_trip_request_t *req)
{
    memset(req, 0, sizeof(*req));
}

/** Fills a request. */
static void req_set(pwr_trip_request_t *req, pwr_check_t check, double value, pwr_unit_t unit, int64_t now_us)
{
    req->trip = true;
    req->check = check;
    req->value = value;
    req->unit = unit;
    req->uptime_us = now_us;
}

/** Resets the running profile timers, not the maxima. */
static void prof_timers_reset(pwr_protect_t *p)
{
    timer_reset(&p->prof_limit);
    timer_reset(&p->prof_sust);
}

/** Initializes protection. */
void pwr_protect_init(pwr_protect_t *p, const pwr_protect_settings_t *settings, int64_t now_us)
{
    memset(p, 0, sizeof(*p));
    p->cfg = *settings;
    p->relay_on = false;
    p->relay_on_us = now_us;
}

/** Records a relay edge. */
void pwr_protect_relay_edge(pwr_protect_t *p, bool relay_on, int64_t now_us)
{
    timer_reset(&p->p1);
    timer_reset(&p->p1b);
    timer_reset(&p->p2);
    timer_reset(&p->p5);
    prof_timers_reset(p);
    p->relay_on = relay_on;
    if (relay_on) {
        p->relay_on_us = now_us;
    }
    p->alerts = compute_alerts(p, now_us);
}

/** Applies new settings; a changed check resets its timer and duration profile. */
void pwr_protect_reconfigure(pwr_protect_t *p, const pwr_protect_settings_t *settings, int64_t now_us)
{
    if (settings->limit_w != p->cfg.limit_w || settings->limit_s != p->cfg.limit_s) {
        timer_reset(&p->p1);
        timer_reset(&p->prof_limit);
        p->prof_limit_max_us = 0;
    }
    if (settings->sustained_w != p->cfg.sustained_w || settings->sustained_min != p->cfg.sustained_min) {
        timer_reset(&p->p1b);
        timer_reset(&p->prof_sust);
        p->prof_sust_max_us = 0;
    }
    p->cfg = *settings;
    p->alerts = compute_alerts(p, now_us);
}

/** Clears the RAM profile only. */
void pwr_protect_profile_reset(pwr_protect_t *p)
{
    prof_timers_reset(p);
    p->prof_limit_max_us = 0;
    p->prof_sust_max_us = 0;
    p->have_peak = false;
    p->peak_w = 0;
    p->ring_start = 0;
    p->ring_count = 0;
}

/** Appends one valid sample to the average ring, dropping the oldest entry when full. */
static void ring_push(pwr_protect_t *p, int64_t ts_us, double power_w)
{
    unsigned idx; /* Slot of the new entry. */

    if (p->ring_count == PWR_AVG_ENTRIES) {
        p->ring_start = (uint8_t)((p->ring_start + 1u) % PWR_AVG_ENTRIES);
        p->ring_count--;
    }
    idx = ((unsigned)p->ring_start + p->ring_count) % PWR_AVG_ENTRIES;
    p->ring[idx].ts_us = ts_us;
    p->ring[idx].power_w = power_w;
    p->ring_count++;
}

/** Updates the profile with one new valid sample. */
static void profile_feed(pwr_protect_t *p, const pwr_sample_t *s)
{
    bool above_limit = p->cfg.limit_w > 0 && s->power_w >= p->cfg.limit_w;        /* At or above limit_w. */
    bool above_sust = p->cfg.sustained_w > 0 && s->power_w >= p->cfg.sustained_w; /* At or above sustained_w. */

    if (!p->have_peak || s->power_w > p->peak_w) {
        p->peak_w = s->power_w;
        p->have_peak = true;
    }
    ring_push(p, s->ts_us, s->power_w);
    timer_feed(&p->prof_limit, above_limit, s->ts_us);
    timer_feed(&p->prof_sust, above_sust, s->ts_us);
    if (p->prof_limit.accrued_us > p->prof_limit_max_us) {
        p->prof_limit_max_us = p->prof_limit.accrued_us;
    }
    if (p->prof_sust.accrued_us > p->prof_sust_max_us) {
        p->prof_sust_max_us = p->prof_sust.accrued_us;
    }
}

/** Feeds one completed sample. */
void pwr_protect_sample(pwr_protect_t *p, const pwr_sample_t *s, bool relay_on, int64_t now_us,
                        pwr_trip_request_t *req)
{
    bool above1;  /* P1 condition. */
    bool above1b; /* P1b condition. */

    req_clear(req);
    if (relay_on != p->relay_on) {
        pwr_protect_relay_edge(p, relay_on, now_us);
    }
    if (!s->valid || (p->have_sample_ts && s->ts_us <= p->last_sample_ts_us)) {
        p->alerts = compute_alerts(p, now_us);
        return; /* Invalid, repeated, and stale samples neither add nor reset. */
    }
    p->have_sample_ts = true;
    p->last_sample_ts_us = s->ts_us;
    p->have_valid = true;
    p->last_valid_us = s->ts_us;
    profile_feed(p, s);

    if (relay_on) {
        above1 = p->cfg.limit_w > 0 && s->power_w >= p->cfg.limit_w;
        above1b = p->cfg.sustained_w > 0 && s->power_w >= p->cfg.sustained_w;
        timer_feed(&p->p2, s->current_a >= PWR_P2_CURRENT_A, s->ts_us);
        timer_feed(&p->p1, above1, s->ts_us);
        timer_feed(&p->p1b, above1b, s->ts_us);
        if (p->p2.accrued_us >= PWR_P2_DELAY_US) {
            req_set(req, PWR_CHECK_P2, s->current_a, PWR_UNIT_A, now_us);
        } else if (above1 && p->p1.accrued_us >= (int64_t)p->cfg.limit_s * 1000000) {
            req_set(req, PWR_CHECK_P1, s->power_w, PWR_UNIT_W, now_us);
        } else if (above1b && p->p1b.accrued_us >= (int64_t)p->cfg.sustained_min * 60000000) {
            req_set(req, PWR_CHECK_P1B, s->power_w, PWR_UNIT_W, now_us);
        }
    } else {
        timer_feed(&p->p5, s->current_a > PWR_P5_CURRENT_A, s->ts_us);
    }
    p->alerts = compute_alerts(p, now_us);
}

/** Runs the wall-clock checks. */
void pwr_protect_tick(pwr_protect_t *p, bool relay_on, int64_t now_us, pwr_trip_request_t *req)
{
    int64_t age; /* Age of the meter data while the relay is on. */

    req_clear(req);
    if (relay_on != p->relay_on) {
        pwr_protect_relay_edge(p, relay_on, now_us);
    }
    p->alerts = compute_alerts(p, now_us);
    /* The P8 trip uses the same fixed age as the meter_fail alert. */
    if (relay_on && p->cfg.meter_fail_off) {
        age = now_us - meter_baseline(p);
        if (age >= PWR_P8_DELAY_US) {
            req_set(req, PWR_CHECK_P8, (double)age / 1e6, PWR_UNIT_S, now_us);
        }
    }
}

/** Fills the P7 request. */
void pwr_protect_emergency(const pwr_protect_t *p, int64_t now_us, pwr_trip_request_t *req)
{
    (void)p;
    req_set(req, PWR_CHECK_P7, 0.0, PWR_UNIT_NONE, now_us);
}

/** Returns the active alert bits. */
uint32_t pwr_protect_alerts(const pwr_protect_t *p, int64_t now_us)
{
    return compute_alerts(p, now_us);
}

/** Latches one alert bit until reboot and refreshes the reported mask. */
void pwr_protect_alert_latch(pwr_protect_t *p, uint32_t bit, int64_t now_us)
{
    p->latched |= bit;
    p->alerts = compute_alerts(p, now_us);
}

/** Reads the profile as of now_us. */
void pwr_protect_profile(const pwr_protect_t *p, int64_t now_us, pwr_profile_t *out)
{
    int64_t win_start = now_us - PWR_AVG_WINDOW_US; /* Oldest instant that counts. */
    double sum = 0;                                 /* Sum of power times seconds. */
    double wsum = 0;                                /* Sum of seconds. */
    bool any = false;                               /* True when an entry lies in the window. */
    double last_in = 0;                             /* Newest entry value in the window. */
    const pwr_avg_entry_t *prev = NULL;             /* Previous entry of the ring. */
    unsigned i;                                     /* Ring index. */

    memset(out, 0, sizeof(*out));
    out->peak_valid = p->have_peak;
    out->peak_w = p->have_peak ? p->peak_w : 0;
    out->above_limit_s = (double)p->prof_limit_max_us / 1e6;
    out->above_sustained_min = (double)p->prof_sust_max_us / 6e7;
    for (i = 0; i < p->ring_count; i++) {
        const pwr_avg_entry_t *e = &p->ring[(p->ring_start + i) % PWR_AVG_ENTRIES]; /* Entry. */
        int64_t dt;    /* Interval to the previous entry. */
        int64_t start; /* Start of the counted part of the interval. */

        if (e->ts_us > win_start) {
            any = true;
            last_in = e->power_w;
        }
        if (prev != NULL && e->ts_us > win_start) {
            dt = e->ts_us - prev->ts_us;
            start = prev->ts_us > win_start ? prev->ts_us : win_start;
            if (dt > 0 && dt <= PWR_SAMPLE_TOLERANCE_US && e->ts_us > start) {
                sum += e->power_w * (double)(e->ts_us - start);
                wsum += (double)(e->ts_us - start);
            }
        }
        prev = e;
    }
    if (wsum > 0) {
        out->avg_valid = true;
        out->avg_1m_w = sum / wsum;
    } else if (any) {
        out->avg_valid = true;
        out->avg_1m_w = last_in;
    }
}
