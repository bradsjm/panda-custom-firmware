/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_protect.c and its trip path through pwr_control_logic.c and pwr_persist.c, driven by generated
 * power traces in the owner-loop simulator. Every trace runs on a generated monotonic clock. Physical button and
 * Touch are only logical command sources here.
 *
 * Contract: P2 trips on five continuous seconds of current at or above the ceiling; P1 and P1b trip on elapsed time at
 * or above their configured limits, and a sample below a threshold restarts only that timer; every elapsed timer
 * accrues wall-clock time within the five-second sample tolerance, ignores invalid, repeated, and older samples, and
 * restarts on a relay edge or on a change of its own setting; a trip latches one lockout record that outranks every
 * relay_boot value and survives a reboot, fails closed when the record is damaged, is cleared only by an explicit ON
 * admitted after the trip, and is written before relay_last; P5 reports a welded relay after three continuous seconds
 * of current while off; P7 reports an emergency off even when the relay is already off; P8 reports missing meter data
 * at 30 s and trips only when meter_fail_off is set; and the profile keeps the peak, the time-weighted one-minute
 * average, and the longest runs without touching the safety state.
 *
 * Defects these tests catch: a sample count in place of elapsed time, a below-threshold sample that banks the earlier
 * run, a spike or an outage that accrues more than the tolerance, a timer that a sibling setting or a relay edge does
 * not reset, a reconfigure that restarts every timer, a lockout that a reboot or a boot mode drops, a damaged record
 * that boots the relay on, a queued ON that clears a trip it predates, a stale write that erases or resurrects a
 * generation, an alert that clears without a reboot, a trip that keeps the relay on or loses its record, an emergency
 * that needs an output change, a P8 age measured from the wrong baseline, and a profile fed by samples the safety layer
 * ignores.
 *
 * Why no stronger test covers it: the GPIO, NVS, and task plumbing need ESP-IDF or a device. The whole protection and
 * trip decision runs here. The shipped owner that applies it (output alert latch, emergency admission, OTA gate, record
 * write order) runs against host stubs in test/host/pwr_control/test_pwr_owner.c. */
#include <string.h>

#include "pwr_sim.h"

/* Boots with the relay on and the given protection settings. */
static void boot_on(sim_t *s, double limit_w, int limit_s, double sustained_w, int sustained_min)
{
    sim_new(s);
    s->cfg.relay_boot = PWR_BOOT_ON;
    s->cfg.protect.limit_w = limit_w;
    s->cfg.protect.limit_s = (uint16_t)limit_s;
    s->cfg.protect.sustained_w = sustained_w;
    s->cfg.protect.sustained_min = (uint16_t)sustained_min;
    sim_boot(s, false, false);
}

/* Feeds n samples of constant current and power at 1 Hz starting at t0 + 0 s. Returns the index of the sample at which
 * the relay went off, or -1 when it never did. */
static int trace(sim_t *s, int64_t t0, int n, double a, double w)
{
    for (int i = 0; i < n; i++) {
        sim_sample(s, t0 + US(i), a, w);
        if (!s->gpio_relay) {
            return i;
        }
    }
    return -1;
}

static int64_t T0(sim_t *s) { return s->now + US(1); }

/* ---------------------------------------------------------------- P2
 * Contract: P2 alone trips on five continuous seconds at or above 8.1 A; a valid sample below the ceiling restarts
 * it, and elapsed time (within the sample tolerance) is what counts, not a sample count.
 * Defect: a five-sample test that a slower or faster poll defeats, or a dip that banks the earlier run.
 * Why no stronger test: the five-second window is a pure elapsed-time decision; the owner's poll loop is device-only. */

static void test_p2_boundaries_elapsed_not_samples(void)
{
    sim_t s;
    int idx;
    int64_t t0;
    /* 1 Hz samples at t=0..4 do not trip; t=5 trips. */
    boot_on(&s, 0, 30, 0, 20);
    idx = trace(&s, T0(&s), 100, 8.1, 100);
    CHECK(idx == 5);
    CHECK(s.trips == 1 && s.l.lockout && s.l.trip.check == PWR_CHECK_P2 && s.l.trip.unit == PWR_UNIT_A && s.l.trip.value_milli == 8100);
    /* Just below the ceiling never trips. */
    boot_on(&s, 0, 30, 0, 20);
    CHECK(trace(&s, T0(&s), 200, 8.0999, 100) == -1 && s.trips == 0);
    /* P2 is always on, with no power limit configured. */
    boot_on(&s, 0, 30, 0, 20);
    CHECK(trace(&s, T0(&s), 6, 20.0, 5) == 5);
    /* An inrush burst that ends on the boundary sample is no trip: five samples inside five seconds. */
    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    for (int i = 0; i < 5; i++) sim_sample(&s, t0 + US(i), 20.0, 1500);
    sim_sample(&s, t0 + US(5), 0.4, 40);
    CHECK(s.gpio_relay && s.trips == 0);
}

static void test_p2_dip_resets_timer(void)
{
    sim_t s;
    boot_on(&s, 0, 30, 0, 20);
    int64_t t0 = T0(&s);
    for (int i = 0; i < 4; i++) sim_sample(&s, t0 + US(i), 9.0, 990);
    CHECK(s.p.p2.accrued_us == US(3) && s.gpio_relay);
    sim_sample(&s, t0 + US(4), 8.0, 880);             /* One valid sample below the ceiling resets. */
    CHECK(s.p.p2.accrued_us == 0 && !s.p.p2.have_ts); /* The earlier run is discarded, not banked. */
    for (int i = 5; i < 9; i++) sim_sample(&s, t0 + US(i), 9.0, 990);
    CHECK(s.gpio_relay && s.p.p2.accrued_us == US(3)); /* Only the time since the restart at t=5 counts. */
    sim_sample(&s, t0 + US(9), 9.0, 990);
    CHECK(s.gpio_relay);                              /* 4 s since the new start. */
    sim_sample(&s, t0 + US(10), 9.0, 990);
    CHECK(!s.gpio_relay);                             /* 5 s since the restart at t=5: the first run never returned. */
}

/* One failed poll cycle between good ones leaves valid samples 2 s apart. The elapsed time still accrues, so a
 * continuous 9 A overload trips at the first valid sample with at least 5 s accrued.
 * Contract: P2 trips on elapsed overload time when meter reads fail intermittently (review F-04).
 * Defect caught: a sample tolerance below 2 s drops every interval, so the overload never trips.
 * No other case feeds samples 2 s apart. */
static void test_p2_alternate_failed_polls_trip(void)
{
    sim_t s;
    int64_t t0; /* Start of the trace. */

    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    for (int k = 0; k <= 6; k++) {
        if (k % 2 == 1) {
            s.now = t0 + US(k);
            sim_iter(&s, NULL);                                                /* Odd second: the meter gives no sample. */
        } else {
            sim_sample(&s, t0 + US(k), 9.0, 900);                              /* Even second: valid, 2 s later. */
        }
        if (k == 4) CHECK(s.gpio_relay && s.p.p2.accrued_us == 4000000);        /* 4 s: below the P2 delay. */
    }
    CHECK(!s.gpio_relay && s.trips == 1);                                      /* 6 s accrued at t=6: the trip lands. */
    CHECK(s.l.trip.check == PWR_CHECK_P2 && s.l.trip.value_milli == 9000);
}

/* ---------------------------------------------------------------- P1 and P1b
 * Contract: P1 trips at limit_w for limit_s seconds and P1b at sustained_w for sustained_min minutes, both inclusive at
 * the threshold; a sample below the threshold restarts only that timer, and P2 outranks both when they become due on
 * the same sample. Defect: an exclusive comparison that misses the documented boundary, a disabled check that still
 * trips, a dip that does not restart, or a priority order that reports the wrong reason. Why no stronger test: these
 * are the pure elapsed-time comparisons; the owner's sample cadence is device-only. */

static void test_p1_threshold_equality_and_below_resets(void)
{
    sim_t s;
    int64_t t0;
    boot_on(&s, 500, 30, 0, 20);
    CHECK(trace(&s, T0(&s), 31, 3.0, 500.0) == 30);                 /* >= limit_w for limit_s: trips at t=30. */
    CHECK(s.l.trip.check == PWR_CHECK_P1 && s.l.trip.unit == PWR_UNIT_W && s.l.trip.value_milli == 500000);
    boot_on(&s, 500, 30, 0, 20);
    t0 = T0(&s);
    for (int i = 0; i < 30; i++) sim_sample(&s, t0 + US(i), 3.0, 500.0);    /* t=0..29: accrued 29 s. */
    CHECK(s.gpio_relay);
    sim_sample(&s, t0 + US(30), 3.0, 500.0);                                 /* t=30: accrued 30 s. */
    CHECK(!s.gpio_relay);
    /* Just below the limit resets the timer: 29 s above, one below, then 30 s of timing again. */
    boot_on(&s, 500, 30, 0, 20);
    t0 = T0(&s);
    for (int i = 0; i < 30; i++) sim_sample(&s, t0 + US(i), 3.0, 500.0);
    sim_sample(&s, t0 + US(30), 3.0, 499.99);                                /* Below: reset. */
    for (int i = 31; i < 61; i++) sim_sample(&s, t0 + US(i), 3.0, 500.0);    /* t=31..60: accrued 29 s. */
    CHECK(s.gpio_relay && s.trips == 0);
    sim_sample(&s, t0 + US(61), 3.0, 500.0);                                 /* Timer began at t=31: 30 s at t=61. */
    CHECK(!s.gpio_relay);
}

static void test_p1_limit_s_extremes_and_disabled(void)
{
    sim_t s;
    boot_on(&s, 10, 5, 0, 20);
    CHECK(trace(&s, T0(&s), 20, 0.1, 10.0) == 5);                         /* Minimum delay and minimum limit. */
    boot_on(&s, 3000, 600, 0, 20);
    CHECK(trace(&s, T0(&s), 601, 7.0, 3000.0) == 600);
    boot_on(&s, 0, 5, 0, 20);                                             /* limit_w off: 7 A is below P2, any power passes. */
    CHECK(trace(&s, T0(&s), 2000, 7.0, 1500.0) == -1 && s.trips == 0);
}

static void test_p1b_sustained(void)
{
    sim_t s;
    boot_on(&s, 0, 30, 300, 1);
    CHECK(trace(&s, T0(&s), 100, 2.0, 300.0) == 60);                      /* 1 min. */
    CHECK(s.l.trip.check == PWR_CHECK_P1B && s.l.trip.value_milli == 300000);
    boot_on(&s, 0, 30, 300, 1);
    CHECK(trace(&s, T0(&s), 100, 2.0, 299.9) == -1);                      /* Below: nothing. */
    /* Default 20 minutes. */
    boot_on(&s, 0, 30, 300, 20);
    CHECK(trace(&s, T0(&s), 1300, 2.0, 400.0) == 1200);
    /* A heat-up that ends in time resets: 59 s above, a dip, 59 s above. */
    boot_on(&s, 0, 30, 300, 1);
    {
        int64_t t0 = T0(&s);
        for (int i = 0; i < 60; i++) sim_sample(&s, t0 + US(i), 2.0, 350.0);
        sim_sample(&s, t0 + US(60), 1.0, 100.0);
        for (int i = 61; i < 120; i++) sim_sample(&s, t0 + US(i), 2.0, 350.0);
        CHECK(s.gpio_relay && s.trips == 0);
    }
}

static void test_simultaneous_checks_priority(void)
{
    sim_t s;
    /* P2 before P1: both due at t=5. */
    boot_on(&s, 100, 5, 0, 20);
    CHECK(trace(&s, T0(&s), 10, 9.0, 500.0) == 5);
    CHECK(s.l.trip.check == PWR_CHECK_P2);
    /* P1 before P1b: both due at t=60. */
    boot_on(&s, 100, 60, 100, 1);
    CHECK(trace(&s, T0(&s), 100, 1.0, 500.0) == 60);
    CHECK(s.l.trip.check == PWR_CHECK_P1);
    /* Contract: when P2 and P1b become due on the same sample, P2 is reported. Defect it catches: swapped
     * priority, which the old 1 A trace could not detect because P2 never became due. P1 is disabled and
     * P1b needs 60 s at or above 100 W. The current stays below 8.1 A until t=55, so P2 has exactly the
     * 5 s delay at t=60, the sample where P1b reaches 60 s. */
    boot_on(&s, 0, 30, 100, 1);
    {
        int64_t t0 = T0(&s);
        int i = 0;
        for (; i <= 54; i++) {
            sim_sample(&s, t0 + US(i), 1.0, 200.0);
            CHECK(s.gpio_relay);
        }
        for (; i <= 59; i++) {
            sim_sample(&s, t0 + US(i), 9.0, 200.0);   /* P1b keeps accruing; P2 has under 5 s. */
            CHECK(s.gpio_relay);
        }
        sim_sample(&s, t0 + US(60), 9.0, 200.0);      /* Both due: P2 wins. */
    }
    CHECK(!s.gpio_relay && s.l.trip.check == PWR_CHECK_P2 && s.l.trip.value_milli == 9000);
    /* The first latched reason is kept: a later check or emergency cannot replace it. */
    boot_on(&s, 100, 5, 0, 20);
    trace(&s, T0(&s), 10, 1.0, 500.0);
    CHECK(s.l.trip.check == PWR_CHECK_P1 && s.trips == 1);
    {
        pwr_trip_record_t first = s.l.trip;
        pwr_effects_t fx;
        pwr_logic_emergency_request(&s.l);
        pwr_logic_tick(&s.l, s.now + US(1), &fx);
        sim_apply(&s, &fx);
        CHECK(memcmp(&first, &s.l.trip, sizeof(first)) == 0 && s.trips == 1 && !fx.persist_trip_set);
        CHECK(fx.relay_apply && !fx.relay_on);                              /* The output is driven off again. */
        CHECK(s.l.trip_generation == first.generation);
    }
}

/* ---------------------------------------------------------------- timer rules
 * Contract: one timer accrues the interval to its previous qualifying sample, capped at the five-second tolerance;
 * invalid, repeated, and older samples neither add nor reset; only a relay edge resets every elapsed timer.
 * Defect: a gap interpolated as full elapsed time, unknown data treated as zero, a repeated timestamp that adds, or a
 * first sample in a run that accrues before it starts the run. Why no stronger test: the owner's meter cadence is
 * device-only; this pure timer decides the outcome. */

static void test_repeated_stale_invalid_samples(void)
{
    sim_t s;
    pwr_sample_t x;
    int64_t t0;
    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    for (int i = 0; i < 4; i++) sim_sample(&s, t0 + US(i), 9.0, 900);       /* Accrued 3 s. */
    CHECK(s.p.p2.accrued_us == US(3));
    /* A repeated timestamp adds nothing. */
    sim_sample(&s, t0 + US(3), 9.0, 900);
    CHECK(s.p.p2.accrued_us == US(3));
    /* An older timestamp adds nothing and, even when it is below the threshold, does not reset. */
    x = smp(t0 + US(1), 0.1, 10);
    s.now = t0 + US(3.5);
    sim_iter(&s, &x);
    CHECK(s.p.p2.accrued_us == US(3) && s.gpio_relay);
    /* An invalid sample neither adds nor resets. */
    x = smp(t0 + US(4), 9.0, 900);
    x.valid = false;
    s.now = t0 + US(4);
    sim_iter(&s, &x);
    CHECK(s.p.p2.accrued_us == US(3));
    x = smp(t0 + US(4), 0.1, 10);
    x.valid = false;
    sim_iter(&s, &x);
    CHECK(s.p.p2.accrued_us == US(3) && s.p.p2.have_ts);                   /* Unknown is never treated as zero. */
    /* The next valid sample is 6 s after the last counted one: over the tolerance, adds 5 s. */
    sim_sample(&s, t0 + US(9), 9.0, 900);
    CHECK(!s.gpio_relay);                                                  /* 3 s + 5 s = 8 s at t=9. */
}

static void test_jitter_intervals_use_elapsed_time(void)
{
    sim_t s;
    /* Irregular spacing within the tolerance: accrued time equals real elapsed time. */
    static const double ts[] = {0, 1.4, 2.0, 2.6, 4.1, 4.9, 5.0, 6.0};
    boot_on(&s, 0, 30, 0, 20);
    int64_t t0 = T0(&s);
    int trip_at = -1;
    for (size_t i = 0; i < sizeof(ts) / sizeof(ts[0]); i++) {
        sim_sample(&s, t0 + US(ts[i]), 9.0, 900);
        if (!s.gpio_relay && trip_at < 0) trip_at = (int)i;
    }
    CHECK(trip_at == 6);                                                    /* First sample at 5.0 s: accrued exactly 5 s. */
    /* A gap of exactly 5 s adds 5 s; 5 s plus 1 us adds 5 s too. Boundary on the P1 timer: 1 A keeps P2 idle, and
     * limit_s 30 keeps P1 from tripping. */
    boot_on(&s, 500, 30, 0, 20);
    t0 = T0(&s);
    sim_sample(&s, t0, 1.0, 500);
    sim_sample(&s, t0 + 5000000, 1.0, 500);
    CHECK(s.p.p1.accrued_us == 5000000);
    sim_sample(&s, t0 + 5000000 + 5000001, 1.0, 500);
    CHECK(s.p.p1.accrued_us == 10000000);
    /* Fast samples (0.2 s) add their real elapsed time, not one second each. */
    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    for (int i = 0; i <= 20; i++) sim_sample(&s, t0 + 200000 * i, 9.0, 900);  /* 4 s of fast samples. */
    CHECK(s.gpio_relay && s.p.p2.accrued_us == US(4));
    sim_sample(&s, t0 + US(5), 9.0, 900);
    CHECK(!s.gpio_relay);                                                   /* 4.0 s at t=4 plus 1.0 s: 5 s elapsed at t=5. */
}

static void test_outage_adds_at_most_tolerance(void)
{
    sim_t s;
    int64_t t0;
    pwr_sample_t bad;
    /* 60 s of invalid data between two qualifying P1 samples adds 5 s, not 60 s: limit_s 30 does not trip. */
    sim_new(&s);
    s.cfg.relay_boot = PWR_BOOT_ON;
    s.cfg.protect.limit_w = 500;
    s.cfg.protect.limit_s = 30;
    s.cfg.protect.meter_fail_off = false;                                   /* P8 is not the subject: a 60 s outage would trip it. */
    sim_boot(&s, false, false);
    t0 = T0(&s);
    sim_sample(&s, t0, 1.0, 600);                                           /* First qualifying sample. */
    for (int i = 1; i < 60; i++) {
        bad = smp(t0 + US(i), 0, 0);
        bad.valid = false;
        s.now = t0 + US(i);
        sim_iter(&s, &bad);
    }
    sim_sample(&s, t0 + US(60), 1.0, 600);
    CHECK(s.gpio_relay && s.p.p1.accrued_us == 5000000);
    /* Accrued time survives an outage: 3 s before, then the gap adds 5 s and P2 trips at the first sample after it. */
    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    for (int i = 0; i <= 3; i++) sim_sample(&s, t0 + US(i), 9.0, 900);
    CHECK(s.p.p2.accrued_us == US(3) && s.gpio_relay);
    sim_sample(&s, t0 + US(63), 9.0, 900);
    CHECK(!s.gpio_relay && s.trips == 1 && s.l.trip.check == PWR_CHECK_P2);
}

/* A sustained overload sampled only every 10 s still trips P2: the second sample adds the 5 s tolerance. Before
 * the cap, each 10 s gap added nothing and P2 never tripped. */
static void test_p2_sparse_samples_trip(void)
{
    sim_t s;
    int64_t t0;
    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    sim_sample(&s, t0, 9.0, 900);
    CHECK(s.gpio_relay);
    sim_sample(&s, t0 + 10000000, 9.0, 900);
    CHECK(!s.gpio_relay && s.trips == 1 && s.l.trip.check == PWR_CHECK_P2 && s.l.trip.value_milli == 9000);
}

/* Contract: a changed check resets only its own elapsed timer and profile, and a relay edge resets every elapsed
 * timer. Each timer accrues again immediately before the transition that must leave it alone, so a reset of the wrong
 * timer is visible. Defect it catches: a reconfigure that resets the whole timer group (so a valid elapsed overload
 * restarts) or that misses the timer of the setting it changed. */
static void test_relay_edge_and_setting_change_reset_timers(void)
{
    sim_t s;
    int64_t t0;
    pwr_protect_settings_t c;
    boot_on(&s, 500, 30, 400, 1);
    t0 = T0(&s);
    for (int i = 0; i < 3; i++) sim_sample(&s, t0 + US(i), 9.0, 600);
    CHECK(s.p.p2.accrued_us == US(2) && s.p.p1.accrued_us == US(2) && s.p.p1b.accrued_us == US(2));
    /* P1's ceiling changes: P1 restarts, P2 and P1b keep their elapsed time. */
    c = s.cfg.protect;
    c.limit_w = 600;
    pwr_protect_reconfigure(&s.p, &c, s.now);
    CHECK(s.p.p1.accrued_us == 0 && !s.p.p1.have_ts);
    CHECK(s.p.p2.accrued_us == US(2) && s.p.p1b.accrued_us == US(2));
    sim_sample(&s, t0 + US(3), 9.0, 600);
    CHECK(s.p.p1.accrued_us == 0 && s.p.p1.have_ts);                        /* Restarted: the first sample rebases. */
    CHECK(s.p.p2.accrued_us == US(3) && s.p.p1b.accrued_us == US(3));
    /* P1's duration changes: P1 restarts again; P2 and P1b are still untouched. */
    c.limit_s = 31;
    pwr_protect_reconfigure(&s.p, &c, s.now);
    CHECK(s.p.p1.accrued_us == 0 && !s.p.p1.have_ts);
    CHECK(s.p.p2.accrued_us == US(3) && s.p.p1b.accrued_us == US(3));
    sim_sample(&s, t0 + US(4), 9.0, 600);
    CHECK(s.p.p1.accrued_us == 0 && s.p.p1.have_ts);
    CHECK(s.p.p2.accrued_us == US(4) && s.p.p1b.accrued_us == US(4));
    /* The sustained level changes: only P1b restarts. */
    c.sustained_min = 2;
    pwr_protect_reconfigure(&s.p, &c, s.now);
    CHECK(s.p.p1b.accrued_us == 0 && !s.p.p1b.have_ts);
    CHECK(s.p.p1.have_ts && s.p.p1.accrued_us == 0);                        /* P1 is unchanged, not restarted. */
    CHECK(s.p.p2.accrued_us == US(4));
    /* An unrelated setting keeps every timer, including its elapsed time. */
    c.meter_fail_off = false;
    pwr_protect_reconfigure(&s.p, &c, s.now);
    CHECK(s.p.p2.accrued_us == US(4) && s.p.p1.have_ts && !s.p.p1b.have_ts);
    /* Accrue every timer again, so the relay edge below has elapsed time to lose on each of them. */
    sim_sample(&s, t0 + US(5), 2.0, 600);                                   /* Below P2's current: P2 rebases. */
    CHECK(s.p.p1.accrued_us == US(1) && s.p.p1b.have_ts && s.p.p1b.accrued_us == 0 && s.p.p2.accrued_us == 0);
    sim_sample(&s, t0 + US(6), 9.0, 600);
    CHECK(s.p.p1.accrued_us == US(2) && s.p.p1b.accrued_us == US(1) && s.p.p2.have_ts);
    /* A relay edge off and on resets all of them. */
    pwr_protect_relay_edge(&s.p, false, s.now);
    CHECK(s.p.p1.accrued_us == 0 && !s.p.p1.have_ts && s.p.p2.accrued_us == 0 && !s.p.p2.have_ts &&
          s.p.p1b.accrued_us == 0 && !s.p.p1b.have_ts);
    pwr_protect_relay_edge(&s.p, true, s.now);
    CHECK(s.p.p2.accrued_us == 0 && !s.p.p2.have_ts && !s.p.p1b.have_ts);
}

/* ---------------------------------------------------------------- P4 lockout, clearing, generations
 * Contract: a trip latches one record that outranks every relay_boot value, a damaged or unreadable record fails closed,
 * only an ON admitted after the trip clears it and the log names the source, and a stale plan never erases or resurrects
 * a newer generation. Defect: a boot mode that re-energizes under a lockout, a corrupt record read as missing, a queued
 * ON that clears a trip it predates, or a stale retry that overwrites the newer record. Why no stronger test: NVS and
 * the flash retry timer are device-level; these are the record states and orderings the owner acts on. */

/* Trips P2 in the simulator and returns the generation of the trip. */
static uint32_t trip_p2(sim_t *s)
{
    int64_t t0 = s->now + US(1);
    for (int i = 0; i < 6; i++) sim_sample(s, t0 + US(i), 9.0, 900);
    return s->l.trip_generation;
}

static void test_lockout_across_reboot_each_relay_boot_mode(void)
{
    for (int mode = 0; mode < 3; mode++) {
        sim_t s;
        uint32_t gen;
        boot_on(&s, 0, 30, 0, 20);
        gen = trip_p2(&s);
        CHECK(gen == 1 && s.nvs.trip_present && s.nvs.trip_len == PWR_TRIP_BLOB_LEN && !s.nvs.relay_val);
        CHECK(s.ps.trip_kind == PWR_WRITE_NONE && pwr_persist_trip_ok(&s.ps));
        s.cfg.relay_boot = (pwr_relay_boot_t)mode;
        sim_boot(&s, false, false);
        CHECK(!s.gpio_relay && !s.l.relay && s.l.lockout && s.l.trip_known);       /* Lockout overrides every relay_boot value. */
        CHECK(s.l.trip.check == PWR_CHECK_P2 && s.l.trip.value_milli == 9000 && s.l.trip_generation == 1);
        /* No automatic path clears it: ticks, countdown, OTA, and idle time. */
        for (int i = 0; i < 100; i++) { s.now += US(1); sim_iter(&s, NULL); }
        pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now);
        pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, s.now);
        /* The stock countdown start is never refused (it only stores control 1), so the contract checked here is that the
         * start cannot turn the relay on or clear the lockout. A defect that let a countdown start clear the trip fails
         * the next line. */
        (void)sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 5);
        CHECK(!s.gpio_relay && s.l.lockout && s.nvs.trip_present);
    }
}

static void test_malformed_and_unreadable_lockout_records_fail_closed(void)
{
    sim_t base;
    boot_on(&base, 0, 30, 0, 20);
    trip_p2(&base);
    for (int variant = 0; variant < 6; variant++) {
        for (int mode = 0; mode < 3; mode++) {
            sim_t s = base;
            s.cfg.relay_boot = (pwr_relay_boot_t)mode;
            switch (variant) {
            case 0: s.nvs.trip_blob[5] ^= 0x80; break;                    /* Damaged payload (CRC fails). */
            case 1: s.nvs.trip_len = PWR_TRIP_BLOB_LEN - 1; break;        /* Truncated. */
            case 2: s.nvs.trip_len = PWR_TRIP_BLOB_LEN + 1; break;        /* Too long. */
            case 3: s.nvs.trip_blob[1] = 2; break;                        /* Unsupported version. */
            case 4: s.nvs.trip_error = true; break;                       /* NVS read error. */
            default: memset(s.nvs.trip_blob, 0, sizeof(s.nvs.trip_blob)); break;   /* Blank blob. */
            }
            s.now += US(10);
            sim_boot(&s, false, false);
            CHECK(!s.gpio_relay && s.l.lockout && !s.l.trip_known);
            CHECK(s.l.trip.check == PWR_CHECK_P4);
        }
    }
    /* Missing record: no lockout, relay_boot rules. */
    {
        sim_t s = base;
        s.nvs.trip_present = false;
        s.cfg.relay_boot = PWR_BOOT_ON;
        sim_boot(&s, false, false);
        CHECK(s.gpio_relay && !s.l.lockout);
    }
}

static void test_clear_by_each_source(void)
{
    const pwr_cmd_source_t srcs[] = {PWR_SRC_WEB, PWR_SRC_HA, PWR_SRC_BUTTON, PWR_SRC_TOUCH};
    for (size_t i = 0; i < 4; i++) {
        sim_t s;
        pwr_result_t r;
        boot_on(&s, 0, 30, 0, 20);
        trip_p2(&s);
        CHECK(s.l.lockout && !s.gpio_relay);
        r = sim_cmd(&s, PWR_CMD_RELAY_SET, srcs[i], true, 0);              /* Admitted after the trip. */
        CHECK(r.status == 200 && s.gpio_relay && s.l.relay && !s.l.lockout);
        CHECK(s.trip_clears == 1 && s.last_clear_source == srcs[i]);       /* The log names the source. */
        CHECK(!s.nvs.trip_present && s.ps.trip_kind == PWR_WRITE_NONE);    /* Record deleted. */
        CHECK(s.l.trip_generation == 1);
        /* The next trip is a new generation. */
        s.now += US(10);
        trip_p2(&s);
        CHECK(s.l.lockout && s.l.trip_generation == 2 && s.nvs.trip_present);
        CHECK(pwr_trip_decode(s.nvs.trip_blob, s.nvs.trip_len, &(pwr_trip_record_t){0}) == PWR_REC_OK);
    }
    /* Clearing a lockout read at boot. */
    {
        sim_t s;
        boot_on(&s, 0, 30, 0, 20);
        trip_p2(&s);
        sim_boot(&s, false, false);
        CHECK(s.l.lockout && s.nvs.trip_present);
        CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_TOUCH, true, 0).status == 200);
        CHECK(s.gpio_relay && !s.nvs.trip_present && s.trip_clears == 1 && s.last_clear_source == PWR_SRC_TOUCH);
        sim_boot(&s, false, false);
        CHECK(!s.l.lockout);                                                  /* Next boot: no lockout. */
    }
    /* An OFF command does not clear a lockout. */
    {
        sim_t s;
        boot_on(&s, 0, 30, 0, 20);
        trip_p2(&s);
        CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0).status == 200);
        CHECK(s.l.lockout && s.nvs.trip_present && s.trip_clears == 0);
    }
}

static void test_pretrip_queued_on_cannot_clear_trip(void)
{
    const pwr_cmd_source_t srcs[] = {PWR_SRC_WEB, PWR_SRC_HA, PWR_SRC_BUTTON, PWR_SRC_TOUCH};
    for (size_t i = 0; i < 4; i++) {
        sim_t s;
        pwr_event_t ev;
        pwr_result_t r;
        int64_t t0;
        boot_on(&s, 0, 30, 0, 20);
        t0 = T0(&s);
        for (int k = 0; k < 5; k++) sim_sample(&s, t0 + US(k), 9.0, 900);        /* P2 accrued 4 s: one second to the trip. */
        /* An ON is admitted 300 ms before the trip sample and waits in the ring (not yet executed). */
        s.now = t0 + US(4.7);
        CHECK(sim_push_cmd(&s, PWR_CMD_RELAY_SET, srcs[i], true, 0, false));
        {
            pwr_sample_t x = smp(t0 + US(5), 9.0, 900);
            pwr_trip_request_t req;
            pwr_effects_t fx;
            s.now = t0 + US(5);
            pwr_protect_sample(&s.p, &x, true, s.now, &req);
            CHECK(req.trip && req.check == PWR_CHECK_P2);
            memset(&fx, 0, sizeof(fx));
            pwr_logic_trip(&s.l, &req, s.now, &fx);
            sim_apply(&s, &fx);
        }
        CHECK(s.l.lockout && !s.gpio_relay);
        /* The owner now applies the queued ON: it predates the trip. */
        CHECK(sim_next(&s, &ev) && ev.kind == PWR_EVENT_COMMAND);
        r = sim_exec(&s, &ev.payload.command);
        CHECK(r.status == 503 && r.reason == PWR_REASON_PRETRIP);
        CHECK(s.l.lockout && !s.gpio_relay && !s.l.relay && s.trip_clears == 0 && s.nvs.trip_present);
        /* An ON admitted after the trip works. */
        CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, srcs[i], true, 0).status == 200);
        CHECK(s.gpio_relay && !s.l.lockout && s.trip_clears == 1 && s.last_clear_source == srcs[i]);
    }
}

static void test_failed_lockout_write_and_retry(void)
{
    sim_t s;
    pwr_snapshot_t snap;
    boot_on(&s, 0, 30, 0, 20);
    s.fail_trip = true;
    trip_p2(&s);
    CHECK(!s.gpio_relay && s.l.lockout);                                      /* The trip is latched in RAM regardless. */
    CHECK(!s.nvs.trip_present && !pwr_persist_trip_ok(&s.ps));
    CHECK(s.writes_relay >= 1 && !s.nvs.relay_val);                            /* relay_last off still lands. */
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now, &snap);
    CHECK(snap.lockout && snap.trip_present && snap.trip_check == PWR_CHECK_P2 && !snap.persist_ok && snap.relay_persist_ok);
    {
        int attempts = s.trip_attempts;
        for (int i = 1; i <= 14; i++) { s.now += US(1); sim_iter(&s, NULL); }
        CHECK(s.trip_attempts == attempts + 2);                               /* Every 5 s: 2 retries in 14 s. */
    }
    s.fail_trip = false;
    for (int i = 0; i < 6; i++) { s.now += US(1); sim_iter(&s, NULL); }
    CHECK(s.nvs.trip_present && pwr_persist_trip_ok(&s.ps));
    {
        pwr_trip_record_t rec;
        CHECK(pwr_trip_decode(s.nvs.trip_blob, s.nvs.trip_len, &rec) == PWR_REC_OK && rec.generation == 1 && rec.check == PWR_CHECK_P2);
    }
}

static void test_g21_window_trip_not_yet_written_then_power_cut(void)
{
    /* Retained risk: the trip is latched in RAM before flash; a power cut inside that window loses the lockout. */
    sim_t s;
    boot_on(&s, 0, 30, 0, 20);
    s.fail_trip = true;
    s.fail_relay = true;
    trip_p2(&s);
    CHECK(!s.nvs.trip_present && s.nvs.relay_present == false);
    s.cfg.relay_boot = PWR_BOOT_ON;
    sim_boot(&s, false, false);
    CHECK(s.gpio_relay && !s.l.lockout);                                      /* Documented G21 window, not claimed closed. */
}

static void test_failed_lockout_delete_locks_out_next_boot(void)
{
    sim_t s;
    pwr_snapshot_t snap;
    boot_on(&s, 0, 30, 0, 20);
    trip_p2(&s);
    s.fail_trip = true;
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0).status == 200);   /* On for this boot. */
    CHECK(s.gpio_relay && !s.l.lockout && s.nvs.trip_present && !pwr_persist_trip_ok(&s.ps));
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now, &snap);
    CHECK(!snap.lockout && !snap.persist_ok);
    sim_boot(&s, false, false);
    CHECK(s.l.lockout && !s.gpio_relay);                                       /* The next boot locks out. */
    /* Once the flash works again, an explicit ON clears the record and the following boot is free. */
    s.fail_trip = false;
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_HA, true, 0).status == 200 && !s.nvs.trip_present);
    s.cfg.relay_boot = PWR_BOOT_ON;
    sim_boot(&s, false, false);
    CHECK(!s.l.lockout && s.gpio_relay);
}

static void test_generation_race_stale_retry_cannot_erase_or_resurrect(void)
{
    sim_t s;
    pwr_trip_record_t rec;
    boot_on(&s, 0, 30, 0, 20);
    s.fail_trip = true;
    trip_p2(&s);                                                              /* Generation 1, write failing. */
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0).status == 200);   /* Clear of generation 1 (delete failing too). */
    CHECK(s.gpio_relay && !s.l.lockout);
    s.now += US(2);
    trip_p2(&s);                                                              /* Generation 2 before any write succeeded. */
    CHECK(s.l.trip_generation == 2 && s.ps.trip_kind == PWR_WRITE_TRIP_SET && s.ps.trip_gen == 2);
    s.fail_trip = false;
    for (int i = 0; i < 12; i++) { s.now += US(1); sim_iter(&s, NULL); }
    CHECK(s.nvs.trip_present && pwr_trip_decode(s.nvs.trip_blob, s.nvs.trip_len, &rec) == PWR_REC_OK && rec.generation == 2);
    CHECK(pwr_persist_trip_ok(&s.ps));
    sim_boot(&s, false, false);
    CHECK(s.l.lockout && s.l.trip_generation == 2);                           /* The old clear never erased the newer lockout. */
}

/* ---------------------------------------------------------------- P5
 * Contract: with the relay off, current above 0.05 A for three continuous valid seconds reports
 * PWR_ALERT_WELDED_RELAY and never trips; the alert follows the condition, and a relay edge resets it.
 * Defect: a welded report from one sample, an inclusive threshold, or an alert that cannot clear.
 * Why no stronger test: the current sample is the only input; the meter read is device-only. */

static void test_p5_welded_relay_alert(void)
{
    sim_t s;
    int64_t t0;
    pwr_sample_t x;
    sim_new(&s);
    s.cfg.relay_boot = PWR_BOOT_OFF;
    sim_boot(&s, false, false);
    t0 = T0(&s);
    /* Relay off, current above 0.05 A: alert after 3 continuous valid seconds, never a trip. */
    for (int i = 0; i < 3; i++) { sim_sample(&s, t0 + US(i), 0.06, 14); CHECK(pwr_protect_alerts(&s.p, t0 + US(i)) == 0); }
    sim_sample(&s, t0 + US(3), 0.06, 14);
    CHECK(pwr_protect_alerts(&s.p, s.now) == PWR_ALERT_WELDED_RELAY);
    CHECK(s.trips == 0 && !s.l.lockout && !s.gpio_relay);
    /* The alert persists while the condition holds and clears when it stops. */
    sim_sample(&s, t0 + US(4), 0.06, 14);
    CHECK(pwr_protect_alerts(&s.p, s.now) == PWR_ALERT_WELDED_RELAY);
    sim_sample(&s, t0 + US(5), 0.05, 12);                                       /* Exactly 0.05 A is not above. */
    CHECK(pwr_protect_alerts(&s.p, s.now) == 0);
    /* Threshold: 0.05 exactly never accrues. */
    for (int i = 6; i < 30; i++) sim_sample(&s, t0 + US(i), 0.05, 12);
    CHECK(pwr_protect_alerts(&s.p, s.now) == 0);
    /* Same timer rules: invalid does not reset, a long gap adds at most the tolerance. */
    for (int i = 30; i < 33; i++) sim_sample(&s, t0 + US(i), 0.2, 40);
    x = smp(t0 + US(33), 0.0, 0);
    x.valid = false;
    s.now = t0 + US(33);
    sim_iter(&s, &x);
    CHECK(pwr_protect_alerts(&s.p, s.now) == 0);
    sim_sample(&s, t0 + US(39), 0.2, 40);                                       /* Gap 7 s adds the 5 s tolerance: 2 s + 5 s. */
    CHECK(pwr_protect_alerts(&s.p, s.now) == PWR_ALERT_WELDED_RELAY);
    /* A relay edge resets it: switching on clears the alert. */
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0).status == 200);
    CHECK(pwr_protect_alerts(&s.p, s.now) == 0);
    /* The order of two simultaneous alert bits in the state document is built in pwr_web.c, which needs
     * cJSON and is not host-tested here. The bits themselves are the contract asserted above. */
}

/* Contract: an output read-back mismatch latches PWR_ALERT_OUTPUT_MISMATCH until reboot, so power.protect.alerts
 * shows it; a later relay edge or a valid sample does not clear it, and only a reboot does.
 * Defect it catches: an alert that disappears on the next computed-alert refresh, and a latch that survives a reboot
 * (which would report an output fault that no live write observed).
 * Why no stronger test: the GPIO write and the pin read-back live in pwr_control.c at the IDF boundary; the shipped
 * latch site runs in test/host/pwr_control/test_pwr_owner.c, and this case covers the latch, the sample, and the boot. */
static void test_output_mismatch_alert_latch(void)
{
    sim_t s;
    pwr_snapshot_t snap;

    sim_new(&s);
    s.cfg.relay_boot = PWR_BOOT_ON;
    sim_boot(&s, false, false);
    pwr_protect_alert_latch(&s.p, PWR_ALERT_OUTPUT_MISMATCH, s.now);
    CHECK(pwr_protect_alerts(&s.p, s.now) == PWR_ALERT_OUTPUT_MISMATCH);
    CHECK(s.p.alerts == PWR_ALERT_OUTPUT_MISMATCH);
    /* A valid sample and a relay edge do not clear it. */
    sim_sample(&s, s.now + US(1), 0.5, 100);
    CHECK(pwr_protect_alerts(&s.p, s.now + US(2)) == PWR_ALERT_OUTPUT_MISMATCH);
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0).status == 200);
    CHECK(pwr_protect_alerts(&s.p, s.now) == PWR_ALERT_OUTPUT_MISMATCH);
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now, &snap);
    CHECK((snap.alerts & PWR_ALERT_OUTPUT_MISMATCH) != 0);
    /* Reboot clears it: the alert describes one observed write, not a durable fault. */
    sim_boot(&s, false, false);
    CHECK(pwr_protect_alerts(&s.p, s.now) == 0);
    CHECK((s.p.latched & PWR_ALERT_OUTPUT_MISMATCH) == 0);
}

/* ---------------------------------------------------------------- P7 */

/* Justification. Invariant: an emergency off is admitted into a ring whose eight ordinary slots are full, applied
 * before the queued commands, and wakes protection for the trip. Defect it catches: an emergency that waits for
 * ordinary capacity (the old test freed a slot first, which hid it). The capacities are literal so a changed production
 * limit cannot move the expectation with it. Why no stronger test covers it: the owner admission loop is device-only;
 * the ring and the simulator enforce the reserved slot. */
static void test_p7_with_full_queue_and_ota(void)
{
    sim_t s;
    pwr_snapshot_t snap;
    int ok = 0;
    boot_on(&s, 0, 30, 0, 20);
    s.cfg.usb1_follow = true;
    sim_boot(&s, false, false);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 500);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, s.now);
    for (int i = 0; i < 8; i++) {
        if (sim_push_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_HA, i % 2, 0, false)) ok++;
    }
    /* Ordinary capacity is full; the emergency slot stays reserved beside the OTA slot. */
    CHECK(ok == 8 && pwr_event_ring_count(&s.events) == 8);
    {
        pwr_event_t ev; /* Emergency. */

        memset(&ev, 0, sizeof(ev));
        ev.kind = PWR_EVENT_EMERGENCY;
        CHECK(pwr_event_ring_push_front(&s.events, &ev, NULL, 0)); /* A full ordinary ring still admits it. */
        CHECK(pwr_event_ring_count(&s.events) == 9);
    }
    s.now += US(10);
    sim_iter(&s, NULL);                                                         /* One budget: emergency first, then events. */
    CHECK(!s.gpio_relay && !s.gpio_usb && s.l.lockout && s.l.trip.check == PWR_CHECK_P7 && s.trips == 1);
    CHECK(s.l.countdown.control == 0 && s.l.ota);                               /* Trip during OTA cancels the countdown, gate stays. */
    CHECK(s.nvs.trip_present && !s.nvs.relay_val);                              /* Both records written during the OTA. */
    {
        pwr_event_t ev; /* Remaining queued command. */

        while (sim_next(&s, &ev)) {
            (void)sim_event(&s, &ev); /* One bounded pass per iteration; drain the rest for the single-command checks. */
        }
    }
    pwr_snapshot_build(&s.l, &s.p, &s.ps, &s.e, &s.mv, s.now, &snap);
    CHECK(snap.lockout && snap.trip_check == PWR_CHECK_P7 && snap.trip_unit == PWR_UNIT_NONE && snap.persist_ok && snap.ota &&
          snap.countdown == PWR_CD_IDLE);
    /* While the gate is closed an ON is refused; after it opens the ON clears the lockout. */
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0).status == 409);
    CHECK(!s.gpio_relay && s.l.lockout);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, s.now);
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0).status == 200 && s.gpio_relay && !s.l.lockout);
}

/* Contract: an emergency request with the relay already off still latches P7, records the trip, and leaves the
 * output alone. Defect it catches: an emergency that only acts when an output change is needed, so an off relay never
 * latches the lockout or writes the trip record.
 * Why no stronger test covers it: the owner-side admission of the emergency runs in
 * test/host/pwr_control/test_pwr_owner.c; this case pins the logic result of the same request. */
static void test_p7_with_relay_already_off_still_latches(void)
{
    sim_t s;
    sim_new(&s);
    s.cfg.relay_boot = PWR_BOOT_OFF;
    sim_boot(&s, false, false);
    pwr_logic_emergency_request(&s.l);
    sim_iter(&s, NULL);
    CHECK(s.l.lockout && s.trips == 1 && s.nvs.trip_present && !s.gpio_relay);
}

/* Contract: a trip requests the relay off, persists the first trip record and the relay change, logs the
 * trip, cancels the countdown, and leaves USB1 alone unless follow mode is on. Defect it catches: a trip
 * that keeps the relay on, loses the record, or drives USB1 without follow mode. The order in which the
 * owner applies the effects lives in pwr_control.c and needs FreeRTOS and NVS, so no host test observes it;
 * this test checks the effect values only. */
static void test_trip_effects_and_follow(void)
{
    sim_t s;
    pwr_effects_t fx;
    pwr_trip_request_t req = {.trip = true, .check = PWR_CHECK_P1, .value = 1234.5678, .unit = PWR_UNIT_W, .uptime_us = US(5678.9)};
    boot_on(&s, 0, 30, 0, 20);
    sim_cmd(&s, PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 100);
    CHECK(s.gpio_usb);
    memset(&fx, 0, sizeof(fx));
    pwr_logic_trip(&s.l, &req, s.now, &fx);
    sim_apply(&s, &fx);
    CHECK(fx.relay_apply && !fx.relay_on);                                       /* The trip requests the relay off. */
    CHECK(!fx.usb1_apply && s.l.usb1 && s.gpio_usb);                             /* USB1 follows only with follow on. */
    CHECK(fx.persist_trip_set && fx.trip_record.check == PWR_CHECK_P1 && fx.trip_record.value_milli == 1234568);
    CHECK(fx.trip_record.uptime_s == 5678 && fx.trip_record.generation == 1 && fx.persist_relay && !fx.relay_on);
    CHECK(fx.publish && fx.log == PWR_LOG_TRIP);
    CHECK(s.l.countdown.control == 0 && !s.l.relay);
    /* With follow on, USB1 goes off too. */
    sim_cmd(&s, PWR_CMD_FOLLOW_SET, PWR_SRC_WEB, true, 0);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    CHECK(s.gpio_usb && s.gpio_relay);
    memset(&fx, 0, sizeof(fx));
    req.check = PWR_CHECK_P2;
    pwr_logic_trip(&s.l, &req, s.now, &fx);
    CHECK(fx.usb1_apply && !fx.usb1_on && !s.l.usb1);
    CHECK(fx.persist_trip_set && fx.trip_record.generation == 2);
    /* A trip value beyond int32 saturates instead of wrapping. */
    {
        sim_t u;
        pwr_effects_t fx2;
        pwr_trip_request_t big = {.trip = true, .check = PWR_CHECK_P8, .value = 1e12, .unit = PWR_UNIT_S, .uptime_us = US(1)};
        boot_on(&u, 0, 30, 0, 20);
        memset(&fx2, 0, sizeof(fx2));
        pwr_logic_trip(&u.l, &big, u.now, &fx2);
        CHECK(fx2.trip_record.value_milli == INT32_MAX);
    }
}

/* ---------------------------------------------------------------- P8
 * Contract: while the relay is on, the meter age counts from the newer of the last valid sample and the relay-on edge;
 * at 30 s the meter_fail alert reports, and the check trips only when meter_fail_off is set. Defect: an age measured
 * from boot or from stale data, or a missing-data trip that ignores the setting. Why no stronger test: this wall-clock
 * check is the whole decision; the owner runs it in test/host/pwr_control/test_pwr_owner.c. */

static void test_p8_first_valid_missing_alert_at_30s(void)
{
    sim_t s;
    int64_t t_on;
    sim_new(&s);
    s.cfg.relay_boot = PWR_BOOT_ON;
    s.cfg.protect.meter_fail_off = false;                                       /* Alert only: the meter-failure trip stays off. */
    sim_boot(&s, false, false);
    t_on = s.now;                                                               /* Relay on at boot: the baseline. */
    CHECK(pwr_protect_alerts(&s.p, t_on + US(29.999999)) == 0);
    CHECK(pwr_protect_alerts(&s.p, t_on + US(30)) == PWR_ALERT_METER_FAIL);
    s.now = t_on + US(30);
    sim_iter(&s, NULL);
    CHECK(s.p.alerts == PWR_ALERT_METER_FAIL && s.gpio_relay);                  /* Alert only: meter_fail_off is off. */
    for (int i = 0; i < 5000; i++) { s.now += US(1); sim_iter(&s, NULL); }
    CHECK(s.gpio_relay && s.trips == 0);
    /* A new valid sample clears it. */
    sim_sample(&s, s.now + US(1), 0.5, 100);
    CHECK(s.p.alerts == 0);
    /* A repeated or stale sample does not refresh the age. */
    {
        int64_t base = s.now;
        s.now = base + US(70);
        sim_iter(&s, NULL);
        CHECK(s.p.alerts == PWR_ALERT_METER_FAIL);
        {
            pwr_sample_t again = smp(base, 0.5, 100);                            /* Same timestamp as the newest counted sample. */
            sim_iter(&s, &again);
            CHECK(s.p.alerts == PWR_ALERT_METER_FAIL);
            again = smp(base - US(5), 0.5, 100);                                 /* Older still. */
            sim_iter(&s, &again);
            CHECK(s.p.alerts == PWR_ALERT_METER_FAIL);
        }
    }
    /* Relay off clears it; a new relay-on edge restarts the baseline. */
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0).status == 200);
    CHECK(s.p.alerts == 0);
    s.now += US(100);
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0).status == 200);
    CHECK(pwr_protect_alerts(&s.p, s.now + US(29)) == 0 && pwr_protect_alerts(&s.p, s.now + US(30)) == PWR_ALERT_METER_FAIL);
}

static void test_p8_fail_off_trips_without_valid_samples(void)
{
    sim_t s;
    int64_t t_on;
    /* Fixed 30 s delay: no trip before 30 s, then P8 with the age in the trip record. */
    sim_new(&s);
    s.cfg.relay_boot = PWR_BOOT_ON;
    s.cfg.protect.meter_fail_off = true;
    sim_boot(&s, false, false);
    t_on = s.now;
    s.now = t_on + US(29.999999);
    sim_iter(&s, NULL);
    CHECK(s.gpio_relay);
    s.now = t_on + US(30);
    sim_iter(&s, NULL);
    CHECK(!s.gpio_relay && s.l.lockout && s.l.trip.check == PWR_CHECK_P8 && s.l.trip.unit == PWR_UNIT_S && s.l.trip.value_milli == 30000);
    /* Samples that stop: the age counts from the newest valid sample, not the relay-on edge. */
    sim_new(&s);
    s.cfg.relay_boot = PWR_BOOT_ON;
    s.cfg.protect.meter_fail_off = true;
    sim_boot(&s, false, false);
    t_on = s.now;
    for (int i = 1; i <= 100; i++) sim_sample(&s, t_on + US(i), 0.5, 100);
    CHECK(s.gpio_relay);
    s.now = t_on + US(100) + US(29.999999);
    sim_iter(&s, NULL);
    CHECK(s.gpio_relay);
    s.now = t_on + US(100) + US(30);
    sim_iter(&s, NULL);
    CHECK(!s.gpio_relay && s.l.trip.check == PWR_CHECK_P8);
    /* Continuous valid samples never trip, however long. */
    sim_new(&s);
    s.cfg.relay_boot = PWR_BOOT_ON;
    s.cfg.protect.meter_fail_off = true;
    sim_boot(&s, false, false);
    t_on = s.now;
    for (int i = 1; i <= 3000; i++) sim_sample(&s, t_on + US(i), 0.5, 100);
    CHECK(s.gpio_relay && s.trips == 0);
}

static void test_p8_baseline_ignores_samples_from_before_relay_on(void)
{
    sim_t s;
    int64_t t0;
    sim_new(&s);
    s.cfg.relay_boot = PWR_BOOT_OFF;
    s.cfg.protect.meter_fail_off = true;
    sim_boot(&s, false, false);
    t0 = s.now;
    for (int i = 1; i <= 10; i++) sim_sample(&s, t0 + US(i), 0.0, 0);            /* Valid samples while off. */
    s.now = t0 + US(500);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    s.now += US(29);
    sim_iter(&s, NULL);
    CHECK(s.gpio_relay);                                                         /* The old samples do not make the age 490 s. */
    s.now += US(1);
    sim_iter(&s, NULL);
    CHECK(!s.gpio_relay && s.l.trip.check == PWR_CHECK_P8);
}

/* ---------------------------------------------------------------- profile
 * Contract: the profile reports the peak, a time-weighted one-minute average, and the longest run at or above each check
 * limit; it keeps a maximum run across a dip, resets only the profile on a setting change or a profile reset, and
 * ignores every sample the safety layer ignores. Defect: a sample-weighted average, a peak or run that a dip resets, a
 * rollover that keeps stale entries, or a reset that clears a safety timer with it. Why no stronger test: the profile is
 * a pure projection; the snapshot that publishes it is covered by the control suite, and the HTTP document by pwr_web. */

static void test_profile_peak_and_durations(void)
{
    sim_t s;
    pwr_profile_t pr;
    int64_t t0;
    boot_on(&s, 200, 600, 100, 240);                                             /* Long delays: no trip during the trace. */
    t0 = T0(&s);
    pwr_protect_profile(&s.p, t0, &pr);
    CHECK(!pr.peak_valid && !pr.avg_valid && pr.above_limit_s == 0 && pr.above_sustained_min == 0);
    /* 100 W for 10 s, 300 W for 40 s, 150 W for 5 s, then 300 W for 20 s. */
    int i = 0;
    for (; i < 10; i++) sim_sample(&s, t0 + US(i), 0.5, 100);
    for (; i < 50; i++) sim_sample(&s, t0 + US(i), 1.5, 300);
    for (; i < 55; i++) sim_sample(&s, t0 + US(i), 0.8, 150);
    for (; i < 75; i++) sim_sample(&s, t0 + US(i), 1.5, 300);
    pwr_protect_profile(&s.p, t0 + US(74), &pr);
    CHECK(pr.peak_valid && pr.peak_w == 300);
    CHECK_NEAR(pr.above_limit_s, 39.0, 1e-9);                                    /* Longest run at >=200 W: t=10..49. */
    CHECK_NEAR(pr.above_sustained_min, 74.0 / 60.0, 1e-9);                       /* Every sample is >= 100 W: 74 s of accrued time. */
}

static void test_profile_sustained_duration_and_reset_on_setting_change(void)
{
    sim_t s;
    pwr_profile_t pr;
    int64_t t0;
    pwr_protect_settings_t c;
    boot_on(&s, 200, 600, 100, 240);
    t0 = T0(&s);
    for (int i = 0; i < 31; i++) sim_sample(&s, t0 + US(i), 1.5, 300);          /* 30 s above both. */
    for (int i = 31; i < 41; i++) sim_sample(&s, t0 + US(i), 0.2, 50);          /* Dip below both. */
    for (int i = 41; i < 51; i++) sim_sample(&s, t0 + US(i), 1.5, 300);         /* A shorter run. */
    pwr_protect_profile(&s.p, t0 + US(50), &pr);
    CHECK_NEAR(pr.above_limit_s, 30.0, 1e-9);                                    /* Longest run is kept. */
    CHECK_NEAR(pr.above_sustained_min, 0.5, 1e-9);
    /* Changing limit_w resets the limit profile and leaves the sustained profile. */
    c = s.cfg.protect;
    c.limit_w = 250;
    pwr_protect_reconfigure(&s.p, &c, s.now);
    pwr_protect_profile(&s.p, t0 + US(50), &pr);
    CHECK(pr.above_limit_s == 0 && pr.above_sustained_min > 0.4);
    c.sustained_w = 120;
    pwr_protect_reconfigure(&s.p, &c, s.now);
    pwr_protect_profile(&s.p, t0 + US(50), &pr);
    CHECK(pr.above_sustained_min == 0 && pr.peak_valid && pr.peak_w == 300);     /* Peak is not a check setting. */
}

static void test_profile_average_excludes_missing_data(void)
{
    sim_t s;
    pwr_profile_t pr;
    int64_t t0;
    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    for (int i = 0; i <= 10; i++) sim_sample(&s, t0 + US(i), 0.5, 100);
    for (int i = 40; i <= 50; i++) sim_sample(&s, t0 + US(i), 1.0, 200);
    pwr_protect_profile(&s.p, t0 + US(50), &pr);
    CHECK(pr.avg_valid);
    CHECK_NEAR(pr.avg_1m_w, 150.0, 1e-9);                                        /* The 30 s gap is excluded, not filled with zero. */
    /* The same average one second later: still within the window. */
    pwr_protect_profile(&s.p, t0 + US(51), &pr);
    CHECK(pr.avg_valid && fabs(pr.avg_1m_w - 150.0) < 1e-9);
    /* After more than a minute without data the average is null. */
    pwr_protect_profile(&s.p, t0 + US(50) + US(60), &pr);
    CHECK(!pr.avg_valid);
    /* A single sample is its own average. */
    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    sim_sample(&s, t0, 0.5, 123);
    pwr_protect_profile(&s.p, t0 + US(1), &pr);
    CHECK(pr.avg_valid && pr.avg_1m_w == 123);
    /* A rising ramp: 1 W per second for 30 s weights each second equally. */
    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    for (int i = 1; i <= 30; i++) sim_sample(&s, t0 + US(i), 0.5, 10.0 * i);
    pwr_protect_profile(&s.p, t0 + US(30), &pr);
    CHECK_NEAR(pr.avg_1m_w, 160.0, 1e-9);                                        /* 29 one-second intervals valued 20, 30, ..., 300: mean 160. */
}

/* Contract: after the ring rolls over, the one-minute average still covers only intervals inside the trailing
 * 60 s window, weighted by time. Defect it catches: a stale average, one sample returned as the average, or a
 * window that stops at the ring size. Why no stronger test covers it: test_profile_average_excludes_missing_data
 * never rolls the ring over. */
static void test_profile_rollover_average(void)
{
    sim_t s;
    pwr_profile_t pr;
    int64_t t0;
    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    for (int i = 0; i < 500; i++) sim_sample(&s, t0 + US(i), 0.5, 100 + (i % 7));
    pwr_protect_profile(&s.p, t0 + US(499), &pr);
    /* Hand calculation: the 59 counted intervals end at samples 441..499, whose powers run 100..106.
     * That is 8 cycles of 100+101+102+103+104+105+106 (= 5768) plus 100+101+102 (= 303), so
     * 6071 / 59 = 102.89830508474576. */
    CHECK(pr.avg_valid);
    CHECK_NEAR(pr.avg_1m_w, 102.89830508474576, 1e-9);
}

static void test_profile_reset_leaves_safety_state(void)
{
    sim_t s;
    pwr_profile_t pr;
    int64_t t0;
    boot_on(&s, 0, 30, 0, 20);
    t0 = T0(&s);
    for (int i = 0; i < 4; i++) sim_sample(&s, t0 + US(i), 9.0, 900);           /* P2 accrued 3 s. */
    CHECK(sim_cmd(&s, PWR_CMD_PROFILE_RESET, PWR_SRC_WEB, false, 0).status == 200);
    pwr_protect_profile(&s.p, s.now, &pr);
    CHECK(!pr.peak_valid && !pr.avg_valid && pr.above_limit_s == 0 && s.p.ring_count == 0);
    CHECK(s.p.p2.accrued_us == US(3) && s.gpio_relay);                           /* The safety timer survives. */
    sim_sample(&s, t0 + US(4), 9.0, 900);
    sim_sample(&s, t0 + US(5), 9.0, 900);
    sim_sample(&s, t0 + US(6), 9.0, 900);
    CHECK(!s.gpio_relay);                                                        /* Trips on schedule: 3 + 3 s. */
    /* A profile reset never unlatches a lockout. */
    CHECK(sim_cmd(&s, PWR_CMD_PROFILE_RESET, PWR_SRC_WEB, false, 0).status == 200);
    CHECK(s.l.lockout && s.nvs.trip_present);
}

/* Contract: an invalid sample adds nothing to the profile: the peak, the ring, and the run timers keep the values of
 * the last valid sample. Defect it catches: a profile fed before the validity check, so a failed poll enters a huge
 * invented power as the peak or the average. Why no stronger test covers it: test_repeated_stale_invalid_samples
 * covers the safety timers only; the profile has its own feed path. */
static void test_profile_ignores_invalid_samples(void)
{
    sim_t s;
    pwr_sample_t x;
    pwr_profile_t pr;
    boot_on(&s, 0, 30, 0, 20);
    sim_sample(&s, s.now + US(1), 0.5, 100);
    x = smp(s.now + US(1), 9.0, 99999);
    x.valid = false;
    sim_iter(&s, &x);
    pwr_protect_profile(&s.p, s.now + US(1), &pr);
    CHECK(pr.peak_w == 100 && s.p.ring_count == 1 && s.gpio_relay);
}

int main(void)
{
    RUN(test_p2_boundaries_elapsed_not_samples);
    RUN(test_p2_dip_resets_timer);
    RUN(test_p2_alternate_failed_polls_trip);
    RUN(test_p1_threshold_equality_and_below_resets);
    RUN(test_p1_limit_s_extremes_and_disabled);
    RUN(test_p1b_sustained);
    RUN(test_simultaneous_checks_priority);
    RUN(test_repeated_stale_invalid_samples);
    RUN(test_jitter_intervals_use_elapsed_time);
    RUN(test_outage_adds_at_most_tolerance);
    RUN(test_p2_sparse_samples_trip);
    RUN(test_relay_edge_and_setting_change_reset_timers);
    RUN(test_lockout_across_reboot_each_relay_boot_mode);
    RUN(test_malformed_and_unreadable_lockout_records_fail_closed);
    RUN(test_clear_by_each_source);
    RUN(test_pretrip_queued_on_cannot_clear_trip);
    RUN(test_failed_lockout_write_and_retry);
    RUN(test_g21_window_trip_not_yet_written_then_power_cut);
    RUN(test_failed_lockout_delete_locks_out_next_boot);
    RUN(test_generation_race_stale_retry_cannot_erase_or_resurrect);
    RUN(test_p5_welded_relay_alert);
    RUN(test_output_mismatch_alert_latch);
    RUN(test_p7_with_full_queue_and_ota);
    RUN(test_p7_with_relay_already_off_still_latches);
    RUN(test_trip_effects_and_follow);
    RUN(test_p8_first_valid_missing_alert_at_30s);
    RUN(test_p8_fail_off_trips_without_valid_samples);
    RUN(test_p8_baseline_ignores_samples_from_before_relay_on);
    RUN(test_profile_peak_and_durations);
    RUN(test_profile_sustained_duration_and_reset_on_setting_change);
    RUN(test_profile_average_excludes_missing_data);
    RUN(test_profile_rollover_average);
    RUN(test_profile_reset_leaves_safety_state);
    RUN(test_profile_ignores_invalid_samples);
    REPORT();
}
