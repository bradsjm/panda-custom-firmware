/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pd_net_policy.c: legal channels, the bind manager timelines (quiesce, dwell acknowledgement, set
 * failure, release), the release that keeps a station where it is, the background-join gate, the Wi-Fi driver restart
 * rule, and the failure generation that the status publishes.
 *
 * Contract: products/pwr/API.md and pd_net_policy.h define the bind lease and the background-join gate. A bound Touch
 * never changes the station, so the policy has no selection, pin, scan, or reconciliation path. The manager quiesces
 * the station and scans, sets the bind channel, acknowledges only a successful set, and reports one failure per
 * generation and channel. Only a replacement timeout requests one legal channel restoration on an idle radio.
 * Defect that makes these tests fail: a missed or repeated restoration, a release that disconnects, a bind that sets the channel
 * while the station is joined or a scan runs, an early acknowledgement, a retry storm, or a background-join gate that
 * stays closed while the hotspot is idle, or a driver restart that drops a working link or repeats within its wait.
 * Why no stronger test covers it: pd_net.c needs the ESP-IDF driver, so the pure policy is the whole reachable
 * decision layer on the host. A device check is the only way to see the radio. */
#include <stdint.h>
#include <string.h>

#include "pd_net_policy.h"
#include "pwr_test.h"

/* ---------------------------------------------------------------- channels */

/* Invariant: the legal list holds only channels 1 to 14 of the country range, in order, at most the table size.
 * Defect caught: an off-by-one, a missing clamp, or channel 0 accepted, so the radio could be set to an illegal
 * channel or a bind sweep could skip a legal one. */
static void test_legal_channels(void)
{
    uint8_t l[PD_NETPOL_CH_MAX];
    size_t n = pd_netpol_legal_channels(1, 11, l);
    CHECK(n == 11 && l[0] == 1 && l[10] == 11 && l[11] == 0);
    n = pd_netpol_legal_channels(1, 13, l);
    CHECK(n == 13 && l[12] == 13);
    n = pd_netpol_legal_channels(1, 14, l);
    CHECK(n == 14 && l[13] == 14);
    n = pd_netpol_legal_channels(1, 40, l); /* Clamped to the table. */
    CHECK(n == 14);
    n = pd_netpol_legal_channels(12, 5, l); /* Range past channel 14 stops at 14. */
    CHECK(n == 3 && l[0] == 12 && l[2] == 14);
    CHECK(pd_netpol_legal_channels(0, 5, l) == 0);
    CHECK(pd_netpol_legal_channels(1, 0, l) == 0);
    n = pd_netpol_legal_channels(1, 11, l);
    CHECK(pd_netpol_channel_legal(l, n, 1) && pd_netpol_channel_legal(l, n, 11));
    CHECK(!pd_netpol_channel_legal(l, n, 0) && !pd_netpol_channel_legal(l, n, 12) && !pd_netpol_channel_legal(l, n, 255));
    CHECK(!pd_netpol_channel_legal(NULL, 0, 6));
}

/* ---------------------------------------------------------------- manager timelines */

/* Small model of the driver that the network module owns. */
typedef struct {
    pd_netpol_mgr_t m;                  /**< Manager under test. */
    pd_netpol_request_t req;            /**< Latest request. */
    pd_netpol_in_t in;                  /**< Station and radio facts. */
    uint8_t legal[PD_NETPOL_CH_MAX];    /**< Legal channels. */
    size_t legal_n;                     /**< Number of legal channels. */
    int set_calls;                      /**< Channel set calls. */
    int disc_calls;                     /**< Disconnect calls. */
    int cancel_calls;                   /**< Scan cancel calls. */
    bool set_fails;                     /**< The driver refuses the next channel set. */
    uint8_t set_log[64];                /**< Channels of the set calls. */
} sim_t;

static void sim_init(sim_t *s)
{
    memset(s, 0, sizeof(*s));
    pd_netpol_mgr_init(&s->m);
    s->legal_n = pd_netpol_legal_channels(1, 13, s->legal);
    s->in.radio_channel = 1;
}

/* One manager pass with the driver model: a disconnect takes effect on the next pass. */
static pd_netpol_out_t sim_step(sim_t *s)
{
    pd_netpol_out_t o;
    pd_netpol_mgr_step(&s->m, &s->req, &s->in, s->legal, s->legal_n, &o);
    if (o.cancel_scan) {
        s->cancel_calls++;
        s->in.scan_running = false;
    }
    if (o.disconnect) {
        s->disc_calls++;
        s->in.sta_up = false;
        s->in.sta_connecting = false;
        s->in.sta_channel = 0;
    }
    if (o.set_channel) {
        bool ok = !s->set_fails;
        if (s->set_calls < 64) {
            s->set_log[s->set_calls] = o.channel;
        }
        s->set_calls++;
        if (ok) {
            s->in.radio_channel = o.channel;
        }
        pd_netpol_mgr_channel_result(&s->m, s->req.generation, o.channel, ok);
    }
    return o;
}

/* Invariant: binding never sets the channel while the station is joined or a scan runs, acknowledges the generation
 * and channel only after the set, and repairs a moved radio.
 * Defect caught: a channel set while associated, an acknowledgement before the set, or no repair after a hotspot
 * mode change moved the radio. */
static void test_bind_quiesce_then_ack(void)
{
    sim_t s;
    pd_netpol_out_t o;
    sim_init(&s);
    s.in.sta_up = true;
    s.in.sta_channel = 6;
    s.in.scan_running = true;
    s.req.generation = 5;
    s.req.mode = PD_NETPOL_MODE_BIND;
    s.req.channel = 3;
    o = sim_step(&s);
    CHECK(o.disconnect && o.cancel_scan && !o.set_channel);
    CHECK(s.m.phase == PD_NETPOL_PHASE_QUIESCE && !s.m.ready && s.set_calls == 0);
    o = sim_step(&s);
    CHECK(o.set_channel && o.channel == 3);
    CHECK(s.m.phase == PD_NETPOL_PHASE_HELD && s.m.ready && s.m.ack_generation == 5 && s.m.ack_channel == 3);
    CHECK(s.m.error == PD_NETPOL_ERR_NONE);
    o = sim_step(&s);
    CHECK(!o.set_channel && !o.disconnect && !o.cancel_scan && s.set_calls == 1);
    s.in.radio_channel = 1;
    o = sim_step(&s);
    CHECK(o.set_channel && o.channel == 3 && s.m.ready);
}

/* Invariant: every new dwell channel needs its own set and acknowledgement under the same generation.
 * Defect caught: a missing re-acknowledgement, so the owner would advertise on a channel the radio never reached. */
static void test_bind_dwell_steps(void)
{
    sim_t s;
    int ch;
    sim_init(&s);
    s.req.generation = 9;
    s.req.mode = PD_NETPOL_MODE_BIND;
    for (ch = 1; ch <= 13; ch++) {
        pd_netpol_out_t o;
        s.req.channel = (uint8_t)ch;
        o = sim_step(&s);
        CHECK(s.m.ready && s.m.ack_channel == ch && s.m.ack_generation == 9);
        CHECK(o.set_channel);
        (void)o;
    }
    CHECK(s.set_calls == 13);
    CHECK(s.set_log[s.set_calls - 1] == 13);
}

/* Invariant: a refused or illegal channel is reported, is not retried for the same generation and channel, never
 * claims ready, and recovers on the next dwell or generation.
 * Defect caught: a silent failure that reports ready, a retry storm each pass, or an error that never clears. */
static void test_bind_set_failure_and_illegal_channel(void)
{
    sim_t s;
    pd_netpol_out_t o;
    sim_init(&s);
    s.req.generation = 2;
    s.req.mode = PD_NETPOL_MODE_BIND;
    s.req.channel = 4;
    s.set_fails = true;
    o = sim_step(&s);
    CHECK(o.set_channel && s.m.phase == PD_NETPOL_PHASE_FAILED && s.m.error == PD_NETPOL_ERR_SET && !s.m.ready);
    CHECK(s.m.ack_channel != 4);
    o = sim_step(&s);
    CHECK(!o.set_channel && s.set_calls == 1 && s.m.error == PD_NETPOL_ERR_SET);
    s.req.channel = 5;
    s.set_fails = false;
    o = sim_step(&s);
    CHECK(o.set_channel && s.m.ready && s.m.phase == PD_NETPOL_PHASE_HELD && s.m.error == PD_NETPOL_ERR_NONE);
    s.req.channel = 14;
    o = sim_step(&s);
    CHECK(!o.set_channel && s.m.phase == PD_NETPOL_PHASE_FAILED && s.m.error == PD_NETPOL_ERR_CHANNEL && !s.m.ready);
    s.req.channel = 0;
    o = sim_step(&s);
    CHECK(s.m.error == PD_NETPOL_ERR_CHANNEL && !o.set_channel);
    s.req.generation = 3;
    s.req.channel = 5;
    s.set_fails = true;
    o = sim_step(&s);
    CHECK(o.set_channel && s.m.error == PD_NETPOL_ERR_SET);
}

/* Invariant: a bind that needs the radio waits while the hotspot is up, so the channel change never races the
 * hotspot. Defect caught: a channel set while the hotspot still owns the radio. */
static void test_bind_waits_for_hotspot_off(void)
{
    sim_t s;
    pd_netpol_out_t o;
    sim_init(&s);
    s.req.generation = 1;
    s.req.mode = PD_NETPOL_MODE_BIND;
    s.req.channel = 3;
    s.in.ap_on = true;
    o = sim_step(&s);
    CHECK(!o.set_channel && s.m.phase == PD_NETPOL_PHASE_QUIESCE);
    s.in.ap_on = false; /* The caller turned the hotspot off. */
    o = sim_step(&s);
    CHECK(o.set_channel && o.channel == 3 && s.m.ready);
}

/* A replacement timeout restores the old channel once, before normal Wi-Fi resumes. A skipped or failed
 * restoration must not retry, disconnect a station, or block release. The link tests stop at the request. */
static void test_replacement_release(void)
{
    const struct {
        pd_netpol_in_t in;
        uint8_t channel;
        bool refuse;
        int calls;
    } cases[] = {
        {{0}, 6, false, 2}, {{0}, 6, true, 2}, {{0}, 14, false, 1}, {{0}, 7, false, 1},
        {{.sta_up = true}, 6, false, 1}, {{.sta_channel = 7}, 6, false, 1},
        {{.sta_connecting = true}, 6, false, 1}, {{.scan_running = true}, 6, false, 1},
        {{.ap_on = true}, 6, false, 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        sim_t s;
        sim_init(&s);
        s.req = (pd_netpol_request_t){1, PD_NETPOL_MODE_BIND, 7};
        sim_step(&s);
        CHECK(s.in.radio_channel == 7);
        s.in = cases[i].in;
        s.in.radio_channel = 7;
        s.set_fails = cases[i].refuse;
        s.req = (pd_netpol_request_t){2, PD_NETPOL_MODE_RELEASE, cases[i].channel};
        sim_step(&s);
        CHECK(s.set_calls == cases[i].calls && s.disc_calls == 0 && s.cancel_calls == 0);
        if (cases[i].calls == 2) {
            CHECK(s.set_log[1] == 6);
        }
        CHECK(s.m.phase == PD_NETPOL_PHASE_NONE && s.m.ready && s.m.ack_generation == 2);
        CHECK(s.m.error == PD_NETPOL_ERR_NONE && s.m.ack_channel == 0);
        s.in = (pd_netpol_in_t){.radio_channel = 11};
        sim_step(&s);
        CHECK(s.set_calls == cases[i].calls && s.in.radio_channel == 11);
    }
}

/* Invariant: release without a previous peer makes no driver call and is idempotent. It leaves a station that is
 * up, joining, or scanning where it is, whatever channel the radio moved to and however often the
 * request repeats: a release request is what the keep window and the explicit release both send.
 * Defect caught: a release that disconnects, re-sets the channel, or quiesces the station like the stepping bind;
 * or one that leaves joins blocked. */
static void test_release(void)
{
    sim_t s;
    pd_netpol_out_t o;
    int i;

    sim_init(&s);
    s.req.generation = 1;
    s.req.mode = PD_NETPOL_MODE_BIND;
    s.req.channel = 7;
    sim_step(&s);
    CHECK(s.m.phase == PD_NETPOL_PHASE_HELD);
    s.req.generation = 2;
    s.req.mode = PD_NETPOL_MODE_RELEASE;
    s.req.channel = 0;
    o = sim_step(&s);
    CHECK(!o.set_channel && !o.disconnect && !o.cancel_scan);
    CHECK(s.m.phase == PD_NETPOL_PHASE_NONE && s.m.ready && s.m.ack_generation == 2);
    o = sim_step(&s);
    CHECK(s.m.phase == PD_NETPOL_PHASE_NONE && s.set_calls == 1);
    /* The keep window and the explicit release send the same request: a joined, joining, or scanning station stays
     * where it is, also when the radio sits on another channel. */
    s.in.sta_up = true;
    s.in.radio_channel = 6;
    for (i = 0; i < 3; i++) {
        s.req.generation = (uint32_t)(10 + i);
        s.in.sta_up = i != 1;                       /* The station drops in the middle of the window. */
        s.in.sta_connecting = i == 1;
        s.in.scan_running = i == 2;
        s.in.radio_channel = i == 2 ? 11 : 6;       /* The radio moved: a release does not touch it. */
        o = sim_step(&s);
        CHECK(!o.set_channel && !o.disconnect && !o.cancel_scan);
        CHECK(s.m.phase == PD_NETPOL_PHASE_NONE && s.m.ready && s.m.ack_generation == s.req.generation);
        CHECK(s.set_calls == 1 && s.disc_calls == 0 && s.cancel_calls == 0);
        CHECK(s.in.sta_up == (i != 1) && s.in.sta_connecting == (i == 1) && s.in.scan_running == (i == 2));
    }
}

/* Invariant: the background-join gate of the power family opens for an always-on hotspot that never had a client,
 * whether a saved network exists and whether setup finished, because the predicate receives neither: it stays closed
 * while a client is on the hotspot or the hotspot was busy within the quiet delay.
 * Defect caught: a gate that holds the station off while the hotspot is idle, or one that joins through a client or a
 * recent hotspot visit.
 * Why no stronger test exists: this is the whole gate decision; test_join_due covers how pd_net.c combines it with
 * the saved network, the station state, the backoff, and the bind lease. */
static void test_background_join_gate(void)
{
    const int64_t quiet_delay = 30LL * 1000000LL; /* AP_OFF_DELAY_US of pd_net.c. */
    /* Gate: hotspot on, no clients, never busy (quiet time 0), 40 s after boot. */
    CHECK(pd_netpol_background_join_ok(true, 0, 40LL * 1000000LL, 0, quiet_delay));
    CHECK(pd_netpol_background_join_ok(false, 3, 40LL * 1000000LL, 0, quiet_delay));        /* Hotspot off: never held. */
    CHECK(!pd_netpol_background_join_ok(true, 1, 40LL * 1000000LL, 0, quiet_delay));        /* A phone is on the hotspot. */
    CHECK(!pd_netpol_background_join_ok(true, 0, 40LL * 1000000LL, 20LL * 1000000LL, quiet_delay)); /* Busy 20 s ago. */
    CHECK(pd_netpol_background_join_ok(true, 0, 51LL * 1000000LL, 20LL * 1000000LL, quiet_delay));
}

/* Invariant: the status publishes the failed request generation while a channel change or an illegal channel failed,
 * and the accepted generation otherwise, so the Touch logic can consume a terminal failure. Defect it catches:
 * publishing only the last accepted generation, which no request ever matched after a failure. */
static void test_status_generation_publishes_failure(void)
{
    pd_netpol_mgr_t m;
    pd_netpol_request_t req;
    pd_netpol_in_t in;
    pd_netpol_out_t out;
    uint8_t legal[3] = {1, 6, 11};
    pd_netpol_mgr_init(&m);
    memset(&in, 0, sizeof(in));
    in.radio_channel = 6;
    memset(&req, 0, sizeof(req));
    req.generation = 4;
    req.mode = PD_NETPOL_MODE_BIND;
    req.channel = 1;
    pd_netpol_mgr_step(&m, &req, &in, legal, 3, &out);
    CHECK(out.set_channel && pd_netpol_mgr_status_generation(&m) == 0);
    pd_netpol_mgr_channel_result(&m, 4, 1, false);
    CHECK(!m.ready && m.error == PD_NETPOL_ERR_SET && pd_netpol_mgr_status_generation(&m) == 4);
    req.generation = 5;
    req.channel = 6;
    pd_netpol_mgr_step(&m, &req, &in, legal, 3, &out);
    CHECK(pd_netpol_mgr_status_generation(&m) == 4);               /* The older failure still shows until the new result. */
    pd_netpol_mgr_channel_result(&m, 5, 6, true);
    CHECK(m.ready && pd_netpol_mgr_status_generation(&m) == 5);
    /* An illegal channel fails without a set and publishes its own generation. */
    req.generation = 7;
    req.channel = 13;
    pd_netpol_mgr_step(&m, &req, &in, legal, 3, &out);
    CHECK(!out.set_channel && m.error == PD_NETPOL_ERR_CHANNEL && pd_netpol_mgr_status_generation(&m) == 7);
}

/* Contract: a pass starts a station join only with a saved network, an idle station, and a passed backoff, and then
 * either for an explicit request or through the open background gate; an explicit request bypasses a closed gate; a
 * Touch bind lease blocks every join. The decision has no setup input, so a saved network joins before setup is done.
 * Defect caught: a join that ignores the backoff, starts while a join runs or the station is up, waits for the gate on
 * an explicit request, joins with no saved network, joins during a bind lease, or never joins in the background.
 * Why no stronger test exists: pd_net.c passes its state to this function and acts on the result; the Wi-Fi driver
 * around it needs ESP-IDF. Each row flips one input of a joining base row, with a literal expected result. */
static void test_join_due(void)
{
    static const struct {
        pd_netpol_join_in_t in; /**< Decision inputs. */
        bool join;              /**< Expected decision. */
    } rows[] = {
        /* has_ssid sta_up connecting retry_due join_now background bind_lease */
        {{true, false, false, true, false, true, false}, true},   /* Background join of a saved network. */
        {{true, false, false, true, true, false, false}, true},   /* An explicit request bypasses a closed gate. */
        {{true, false, false, true, false, false, false}, false}, /* Gate closed and no request. */
        {{false, false, false, true, true, true, false}, false},  /* No saved network. */
        {{true, true, false, true, true, true, false}, false},    /* Station already up. */
        {{true, false, true, true, true, true, false}, false},    /* A join already runs. */
        {{true, false, false, false, true, true, false}, false},  /* Backoff not passed, even for a request. */
        {{true, false, false, true, true, true, true}, false},    /* The bind lease owns the radio. */
    };
    size_t i; /* Row index. */

    for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        CHECK(pd_netpol_join_due(&rows[i].in) == rows[i].join);
    }
}

/* Contract: a pass restarts the Wi-Fi driver only when a saved network has had no address for the full wait, the last
 * join failed in the key handshake, no join runs, nothing else uses the radio, and no restart ran within the wait. The
 * wait starts at the later of the address loss and the last restart, so a router that stays broken gets at most one
 * restart per wait. Defect caught: a restart while the station is up or a join runs (it drops a working link), a restart
 * for other failures, a restart one microsecond early, a restart that ignores the hotspot client or Touch bind lease,
 * a restart storm that measures from the address loss only, or no restart at all for the stuck handshake.
 * Why no stronger test exists: pd_net.c passes its state to this function and acts on the result; the driver restart
 * itself needs the device. Each row flips one input of a restarting base row; the wait is 600 s. */
static void test_driver_restart_due(void)
{
    static const struct {
        pd_netpol_restart_in_t in; /**< Decision inputs. */
        bool restart;              /**< Expected decision. */
    } rows[] = {
        /* has_ssid sta_up connecting handshake busy now down_since last_restart */
        {{true, false, false, true, false, 700000000, 100000000, 0}, true},          /* Stuck for exactly 600 s. */
        {{true, false, false, true, false, 699999999, 100000000, 0}, false},         /* One microsecond early. */
        {{false, false, false, true, false, 700000000, 100000000, 0}, false},        /* No saved network. */
        {{true, true, false, true, false, 700000000, 100000000, 0}, false},          /* Station up. */
        {{true, false, true, true, false, 700000000, 100000000, 0}, false},          /* A join runs. */
        {{true, false, false, false, false, 700000000, 100000000, 0}, false},        /* Other failure, such as no router. */
        {{true, false, false, true, true, 700000000, 100000000, 0}, false},          /* Scan, hotspot client, or bind. */
        {{true, false, false, true, false, 700000000, 0, 0}, false},                 /* Address held: no loss time. */
        {{true, false, false, true, false, 900000000, 100000000, 400000000}, false}, /* Restarted 500 s ago. */
        {{true, false, false, true, false, 1000000000, 100000000, 400000000}, true}, /* Restarted 600 s ago. */
    };
    size_t i; /* Row index. */

    for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        CHECK(pd_netpol_driver_restart_due(&rows[i].in, 600000000) == rows[i].restart);
    }
}

int main(void)
{
    RUN(test_legal_channels);
    RUN(test_bind_quiesce_then_ack);
    RUN(test_bind_dwell_steps);
    RUN(test_bind_set_failure_and_illegal_channel);
    RUN(test_bind_waits_for_hotspot_off);
    RUN(test_release);
    RUN(test_replacement_release);
    RUN(test_background_join_gate);
    RUN(test_join_due);
    RUN(test_driver_restart_due);
    RUN(test_status_generation_publishes_failure);
    REPORT();
}
