/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Justification (all tests): pd_net_policy.c is a new unit with no earlier coverage; the existing pwr_* suites do not
 * include it, and pd_net.c needs the ESP-IDF driver so nothing else can check these decisions on the host. Each test
 * below names the invariant it protects and the defect that would fail it. No other test calls pd_netpol_reconcile
 * with Wi-Fi priority: the manager timeline tests drive the manager, not this decision. */
/* Host tests for pd_net_policy.c: legal channels, AP selection (strongest matching AP on the Touch channel, conflict,
 * priority rules, not-found), reconciliation under both priorities, the rate limit, and generated manager timelines
 * for bind quiesce, dwell acknowledgement, set failure, bound phases, and release. */
#include <stdint.h>
#include <string.h>

#include "pd_net_policy.h"
#include "pwr_test.h"

#define SSID "home-net"

/* Builds one scan record. The last BSSID byte is the id. */
static pd_netpol_ap_t ap(const char *ssid, uint8_t id, uint8_t ch, int8_t rssi, bool ok)
{
    pd_netpol_ap_t a;
    memset(&a, 0, sizeof(a));
    snprintf(a.ssid, sizeof(a.ssid), "%s", ssid);
    a.bssid[0] = 0x02;
    a.bssid[5] = id;
    a.channel = ch;
    a.rssi = rssi;
    a.compatible = ok;
    return a;
}

/* Invariant: Bind dwells and the bound channel are accepted only from the country channel range (contract 4.1, 3 s dwell over legal channels).
 * Defect caught: Range off-by-one, no clamp at the 14-entry table, or channel 0/255 accepted: the radio would be set to an illegal channel or a dwell would skip a legal one. */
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

/* Case: a stronger AP off the Touch channel does not win over a weaker AP on it. */
/* Invariant: A matching AP on the Touch channel is chosen even when a stronger AP is off-channel, under both priorities (4.1).
 * Defect caught: Selecting by signal alone: Wi-Fi would land off the Touch channel and the Touch link would be lost although coexistence was possible. */
static void test_select_prefers_touch_channel(void)
{
    pd_netpol_ap_t aps[3] = {ap(SSID, 1, 1, -40, true), ap(SSID, 2, 6, -80, true), ap(SSID, 3, 11, -55, true)};
    pd_netpol_decision_t d;
    int prefer;
    for (prefer = 0; prefer < 2; prefer++) { /* Both priorities pin when a matching AP exists on the channel. */
        pd_netpol_select(aps, 3, SSID, 6, prefer, &d);
        CHECK(d.action == PD_NETPOL_JOIN_PIN && d.channel == 6 && d.bssid[5] == 2);
        CHECK(!d.conflict && !d.not_found);
    }
}

/* Invariant: Among matching APs on the Touch channel the strongest is pinned, with a deterministic tie break.
 * Defect caught: Taking the first scan entry or an unstable tie break: a weaker AP is pinned or the pin flips between scans. */
static void test_select_strongest_on_channel_and_ties(void)
{
    pd_netpol_ap_t aps[4] = {ap(SSID, 7, 6, -70, true), ap(SSID, 8, 6, -50, true), ap(SSID, 9, 6, -50, true),
                             ap(SSID, 1, 1, -30, true)};
    pd_netpol_decision_t d;
    pd_netpol_select(aps, 4, SSID, 6, false, &d);
    CHECK(d.action == PD_NETPOL_JOIN_PIN && d.bssid[5] == 8); /* Strongest, then the lower address. */
    aps[0].rssi = -49;
    pd_netpol_select(aps, 4, SSID, 6, false, &d);
    CHECK(d.bssid[5] == 7);
}

/* Invariant: No matching AP on the channel: conflict with target and actual channel; priority wifi joins normally, priority touch holds and pins nothing (4.1).
 * Defect caught: Priorities swapped, no conflict flag, or a pin leaking into the off-channel case. */
static void test_select_conflict_by_priority(void)
{
    pd_netpol_ap_t aps[2] = {ap(SSID, 1, 1, -70, true), ap(SSID, 2, 11, -40, true)};
    pd_netpol_decision_t d;
    pd_netpol_select(aps, 2, SSID, 6, false, &d); /* Priority wifi: join normally, keep the peer, flag the conflict. */
    CHECK(d.action == PD_NETPOL_JOIN_ANY && d.conflict && !d.not_found);
    CHECK(d.target_channel == 6 && d.actual_channel == 11);
    pd_netpol_select(aps, 2, SSID, 6, true, &d); /* Priority touch: no association, hold the channel. */
    CHECK(d.action == PD_NETPOL_JOIN_HOLD && d.conflict && d.target_channel == 6 && d.actual_channel == 11);
    CHECK(d.channel == 0 && d.bssid[5] == 0); /* Nothing pinned. */
}

/* Invariant: An SSID that was not seen at all is not a channel conflict, and touch priority must not report a conflict for it (4.1: auth/not-found failures are not proof of conflict).
 * Defect caught: Reporting conflict for a missing network: HA shows a false channel problem, and a link drop would be treated as a conflict. */
static void test_select_not_found_is_not_conflict(void)
{
    pd_netpol_ap_t aps[2] = {ap("other", 1, 6, -30, true), ap("", 2, 6, -30, true)};
    pd_netpol_decision_t d;
    pd_netpol_select(aps, 2, SSID, 6, false, &d);
    CHECK(d.action == PD_NETPOL_JOIN_ANY && d.not_found && !d.conflict);
    pd_netpol_select(aps, 2, SSID, 6, true, &d);
    CHECK(d.action == PD_NETPOL_JOIN_HOLD && d.not_found && !d.conflict);
    pd_netpol_select(NULL, 0, SSID, 6, true, &d);
    CHECK(d.action == PD_NETPOL_JOIN_HOLD && d.not_found);
}

/* Invariant: Exact SSID match, compatible authentication only, valid channel only, no preference without a Touch channel, over-long names ignored.
 * Defect caught: Prefix matching, accepting an incompatible mode, accepting channel 0 or 15, or a buffer over-read on a 32-byte name. */
static void test_select_rules(void)
{
    pd_netpol_decision_t d;
    pd_netpol_ap_t incompat[1] = {ap(SSID, 1, 6, -30, false)};
    pd_netpol_ap_t prefix[2] = {ap("home-net2", 1, 6, -30, true), ap("home-ne", 2, 6, -30, true)};
    pd_netpol_ap_t badch[2] = {ap(SSID, 1, 0, -30, true), ap(SSID, 2, 15, -30, true)};
    pd_netpol_ap_t good[1] = {ap(SSID, 1, 6, -30, true)};
    pd_netpol_select(incompat, 1, SSID, 6, false, &d); /* Existing authentication policy: incompatible mode never matches. */
    CHECK(d.not_found && d.action == PD_NETPOL_JOIN_ANY);
    pd_netpol_select(prefix, 2, SSID, 6, true, &d); /* Exact name only. */
    CHECK(d.not_found);
    pd_netpol_select(badch, 2, SSID, 6, true, &d);
    CHECK(d.not_found);
    pd_netpol_select(good, 1, SSID, 0, true, &d); /* No Touch channel: no preference, normal join. */
    CHECK(d.action == PD_NETPOL_JOIN_ANY && !d.conflict && !d.not_found);
    pd_netpol_select(good, 1, "", 6, true, &d);
    CHECK(d.action == PD_NETPOL_JOIN_ANY && !d.conflict);
    {
        char longname[40];
        memset(longname, 'x', sizeof(longname) - 1);
        longname[sizeof(longname) - 1] = '\0';
        pd_netpol_select(good, 1, longname, 6, true, &d);
        CHECK(d.action == PD_NETPOL_JOIN_ANY && !d.conflict);
    }
    {
        pd_netpol_ap_t full = ap("", 1, 6, -30, true); /* 32-byte name. */
        memset(full.ssid, 'a', 32);
        full.ssid[32] = '\0';
        pd_netpol_select(&full, 1, full.ssid, 6, true, &d);
        CHECK(d.action == PD_NETPOL_JOIN_PIN);
    }
}

/* Generated sweep: for every Touch channel, signal order, and priority, the pin is always the strongest matching AP
 * on the Touch channel when one exists, and a conflict exists exactly when matching APs exist only elsewhere. */
/* Invariant: Selection invariant over all Touch channels, AP presence masks, signal orders, and priorities: pin iff a matching AP exists on the channel, conflict iff only elsewhere, not-found otherwise.
 * Defect caught: Any rule regression in a combination the hand-written cases miss. */
static void test_select_generated(void)
{
    int touch, mask, strong, prefer;
    for (touch = 1; touch <= 14; touch++) {
        for (mask = 0; mask < 16; mask++) { /* Which of four APs (channels 1, 6, 11, touch) are present. */
            for (strong = 0; strong < 4; strong++) {
                for (prefer = 0; prefer < 2; prefer++) {
                    uint8_t chs[4] = {1, 6, 11, (uint8_t)touch};
                    pd_netpol_ap_t aps[4];
                    size_t n = 0;
                    bool on = false, other = false;
                    pd_netpol_decision_t d;
                    int i;
                    for (i = 0; i < 4; i++) {
                        if (!(mask & (1 << i))) {
                            continue;
                        }
                        aps[n] = ap(SSID, (uint8_t)(i + 1), chs[i], (int8_t)(i == strong ? -30 : -60 - i), true);
                        if (chs[i] == touch) {
                            on = true;
                        } else {
                            other = true;
                        }
                        n++;
                    }
                    pd_netpol_select(aps, n, SSID, (uint8_t)touch, prefer, &d);
                    if (on) {
                        CHECK(d.action == PD_NETPOL_JOIN_PIN && d.channel == touch && !d.conflict && !d.not_found);
                    } else if (other) {
                        CHECK(d.conflict && !d.not_found && d.target_channel == touch);
                        CHECK(d.action == (prefer ? PD_NETPOL_JOIN_HOLD : PD_NETPOL_JOIN_ANY));
                    } else {
                        CHECK(d.not_found && !d.conflict);
                    }
                }
            }
        }
    }
}

/* Invariant: A lost-link reconciliation reconnects only when the station is off the Touch channel and a matching AP exists there; drops only for a real conflict under touch priority; never drops on a scan that saw nothing (4.1).
 * Under Wi-Fi priority (prefer_touch false) every decision is stay, so a connected station is never repinned or dropped (contract, channel policy).
 * Defect caught: Reconnecting an already correct link, or dropping a working link after a scan miss. Also a reconcile that ignores the priority and repins or drops a working station, which breaks the HTTP channel.
 * Why no stronger test: pd_net.c needs the ESP-IDF driver, and the manager timeline tests below drive pd_netpol_mgr_step, not this decision. */
static void test_reconcile(void)
{
    pd_netpol_decision_t pin, hold, any, none;
    pd_netpol_ap_t on[1] = {ap(SSID, 1, 6, -60, true)};
    pd_netpol_ap_t off[1] = {ap(SSID, 1, 1, -40, true)};
    pd_netpol_select(on, 1, SSID, 6, false, &pin);
    pd_netpol_select(off, 1, SSID, 6, true, &hold);
    pd_netpol_select(off, 1, SSID, 6, false, &any);
    pd_netpol_select(NULL, 0, SSID, 6, true, &none);
    /* Touch priority: station off the Touch channel and a matching AP on it, go there. */
    CHECK(pd_netpol_reconcile(&pin, true, 1, 6) == PD_NETPOL_REC_REPIN);
    /* Station already on the Touch channel: keep it. */
    CHECK(pd_netpol_reconcile(&pin, true, 6, 6) == PD_NETPOL_REC_STAY);
    CHECK(pd_netpol_reconcile(&hold, true, 6, 6) == PD_NETPOL_REC_STAY);
    /* No matching AP on the channel: a join-any decision stays, a conflict drops and holds. */
    CHECK(pd_netpol_reconcile(&any, true, 1, 6) == PD_NETPOL_REC_STAY);
    CHECK(pd_netpol_reconcile(&hold, true, 1, 6) == PD_NETPOL_REC_DROP);
    /* A scan that saw nothing is no reason to drop a link. */
    CHECK(pd_netpol_reconcile(&none, true, 1, 6) == PD_NETPOL_REC_STAY);
    /* Wi-Fi priority: a pin decision and a hold-with-conflict decision both keep the working association. */
    CHECK(pd_netpol_reconcile(&pin, false, 1, 6) == PD_NETPOL_REC_STAY);
    CHECK(pd_netpol_reconcile(&hold, false, 1, 6) == PD_NETPOL_REC_STAY);
    CHECK(pd_netpol_reconcile(&any, false, 1, 6) == PD_NETPOL_REC_STAY);
    /* Not associated, no preference, no decision. */
    CHECK(pd_netpol_reconcile(&pin, true, 0, 6) == PD_NETPOL_REC_STAY);
    CHECK(pd_netpol_reconcile(&pin, true, 1, 0) == PD_NETPOL_REC_STAY);
    CHECK(pd_netpol_reconcile(NULL, true, 1, 6) == PD_NETPOL_REC_STAY);
    CHECK(pd_netpol_reconcile(NULL, false, 1, 6) == PD_NETPOL_REC_STAY);
}

/* Invariant: Unforced reconciliation is paced by the network backoff, forced (priority change) is immediate (4.1: not one scan per poll).
 * Defect caught: A scan per received poll, or a priority change delayed by the limiter. */
static void test_reconcile_rate_limit(void)
{
    CHECK(!pd_netpol_reconcile_due(false, true, 100, 0));
    CHECK(pd_netpol_reconcile_due(true, false, 2000000, 2000000));
    CHECK(!pd_netpol_reconcile_due(true, false, 1999999, 2000000));
    CHECK(pd_netpol_reconcile_due(true, true, 0, 2000000));
}

/* ---------------------------------------------------------------- manager timelines */

/* Small model of the driver that the network module owns. */
typedef struct {
    pd_netpol_mgr_t m;
    pd_netpol_request_t req;
    pd_netpol_in_t in;
    uint8_t legal[PD_NETPOL_CH_MAX];
    size_t legal_n;
    int set_calls, disc_calls, cancel_calls;
    bool set_fails;
    uint8_t set_log[64];
} sim_t;

static void sim_init(sim_t *s)
{
    memset(s, 0, sizeof(*s));
    pd_netpol_mgr_init(&s->m);
    s->legal_n = pd_netpol_legal_channels(1, 13, s->legal);
    s->in.radio_channel = 1;
}

/* One manager pass with the driver model: disconnect takes effect on the next pass. */
static pd_netpol_out_t sim_step(sim_t *s)
{
    pd_netpol_out_t o;
    pd_netpol_mgr_step(&s->m, &s->req, &s->in, s->legal, s->legal_n, &o);
    if (o.cancel_scan) {
        s->cancel_calls++;
        s->in.scan_running = false;
        s->in.policy_scanning = false;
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

/* Invariant: Binding never sets the channel while the station is joined or a scan runs, blocks joins throughout, acknowledges the generation and channel only after the set, and repairs a moved radio (4.1).
 * Defect caught: Calling channel-set while associated (driver error or no change), acknowledging before the set, or releasing joins during bind. */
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
    /* The channel is never set while the station is joined or a scan runs. */
    o = sim_step(&s);
    CHECK(o.disconnect && o.cancel_scan && !o.set_channel);
    CHECK(s.m.phase == PD_NETPOL_PHASE_QUIESCE && !s.m.ready && s.set_calls == 0);
    /* The station is idle now: set the channel, acknowledge. Block joins throughout. */
    o = sim_step(&s);
    CHECK(o.set_channel && o.channel == 3);
    CHECK(s.m.phase == PD_NETPOL_PHASE_HELD && s.m.ready && s.m.ack_generation == 5 && s.m.ack_channel == 3);
    CHECK(s.m.error == PD_NETPOL_ERR_NONE);
    /* Held: repeated passes make no driver call and keep blocking joins. */
    o = sim_step(&s);
    CHECK(!o.set_channel && !o.disconnect && !o.cancel_scan && s.set_calls == 1);
    /* A hotspot mode change moved the radio: the manager puts it back and re-acknowledges. */
    s.in.radio_channel = 1;
    o = sim_step(&s);
    CHECK(o.set_channel && o.channel == 3 && s.m.ready);
}

/* Invariant: Every new dwell channel needs its own set and acknowledgement under the same generation (owner counts dwell only after ack).
 * Defect caught: Missing re-acknowledgement: the owner would advertise on a channel the radio never reached. */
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
        o = sim_step(&s); /* One set per new dwell channel, acknowledged with the same generation. */
        CHECK(s.m.ready && s.m.ack_channel == ch && s.m.ack_generation == 9);
        CHECK(o.set_channel); /* Every new dwell channel needs its own set, even channel 1 for the first ack. */
        (void)o;
    }
    CHECK(s.set_calls == 13);
    CHECK(s.set_log[s.set_calls - 1] == 13);
}

/* Invariant: A refused or illegal channel is reported as an error, is not retried for the same generation and channel, never claims ready, and recovers on the next dwell or generation.
 * Defect caught: Silent failure that reports ready, a retry storm each pass, or an error that never clears. */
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
    o = sim_step(&s); /* No retry storm for the same generation and channel. */
    CHECK(!o.set_channel && s.set_calls == 1 && s.m.error == PD_NETPOL_ERR_SET);
    s.req.channel = 5; /* The owner picks the next dwell: it works again. */
    s.set_fails = false;
    o = sim_step(&s);
    CHECK(o.set_channel && s.m.ready && s.m.phase == PD_NETPOL_PHASE_HELD && s.m.error == PD_NETPOL_ERR_NONE);
    s.req.channel = 14; /* Not in the 1..13 country list. */
    o = sim_step(&s);
    CHECK(!o.set_channel && s.m.phase == PD_NETPOL_PHASE_FAILED && s.m.error == PD_NETPOL_ERR_CHANNEL && !s.m.ready);
    s.req.channel = 0;
    o = sim_step(&s);
    CHECK(s.m.error == PD_NETPOL_ERR_CHANNEL && !o.set_channel);
    s.req.generation = 3; /* New bind generation, same failing channel retried once. */
    s.req.channel = 5;
    s.set_fails = true;
    o = sim_step(&s);
    CHECK(o.set_channel && s.m.error == PD_NETPOL_ERR_SET);
}

/* Invariant: Release removes only the Touch constraint, makes no driver call, and is idempotent.
 * Defect caught: Release that disconnects or re-sets the channel, or leaves joins blocked after bind. */
static void test_release(void)
{
    sim_t s;
    pd_netpol_out_t o;
    sim_init(&s);
    s.req.generation = 1;
    s.req.mode = PD_NETPOL_MODE_BIND;
    s.req.channel = 7;
    sim_step(&s);
    CHECK(s.m.phase == PD_NETPOL_PHASE_HELD);
    s.req.generation = 2;
    s.req.mode = PD_NETPOL_MODE_RELEASE;
    s.req.channel = 0;
    o = sim_step(&s); /* Release removes only the Touch constraint and makes no driver call. */
    CHECK(!o.set_channel && !o.disconnect && !o.cancel_scan);
    CHECK(s.m.phase == PD_NETPOL_PHASE_NONE && s.m.ready && s.m.ack_generation == 2);
    /* Idempotent. */
    o = sim_step(&s);
    CHECK(s.m.phase == PD_NETPOL_PHASE_NONE && s.set_calls == 1);
}

/* Invariant: the bind window that keeps the station on its channel is a release request: with the station up (or joining,
 * or scanning), from a bound state or from none, the manager makes no disconnect, no scan cancel, and no channel set, and
 * the station facts stay as they were, however often the request is repeated or the station changes.
 * Defect caught: a keep window that quiesces the station like the stepping bind (the bench failure: the radio left the Wi-Fi
 * channel and the Touch reply was lost), or one that re-sets the channel after the station moved. Why no stronger test
 * exists: the keep mode is new after the bench failure and reuses the release request. */
static void test_keep_window_is_a_release_that_touches_nothing(void)
{
    sim_t s;
    pd_netpol_out_t o;
    int i;
    sim_init(&s);
    /* From bound and pinned on channel 6. */
    s.in.sta_up = true;
    s.in.sta_channel = 6;
    s.in.radio_channel = 6;
    s.req.generation = 1;
    s.req.mode = PD_NETPOL_MODE_BOUND;
    s.req.channel = 6;
    sim_step(&s);
    CHECK(s.m.phase == PD_NETPOL_PHASE_PINNED);
    for (i = 0; i < 3; i++) {
        s.req.generation = (uint32_t)(10 + i);
        s.req.mode = PD_NETPOL_MODE_RELEASE;
        s.req.channel = 0;
        s.in.sta_up = i != 1;                       /* The station drops in the middle of the window. */
        s.in.sta_connecting = i == 1;
        s.in.scan_running = i == 2;
        s.in.radio_channel = i == 2 ? 11 : 6;       /* The station moved: the radio is not touched. */
        o = sim_step(&s);
        CHECK(!o.set_channel && !o.disconnect && !o.cancel_scan);
        CHECK(s.m.phase == PD_NETPOL_PHASE_NONE && s.m.ready && s.m.ack_generation == s.req.generation);
        CHECK(s.set_calls == 0 && s.disc_calls == 0 && s.cancel_calls == 0);
        CHECK(s.in.sta_up == (i != 1) && s.in.sta_connecting == (i == 1) && s.in.scan_running == (i == 2));
    }
}

/* Invariant: after a restart with a saved network, a stored Touch peer (bound request on channel 1), and an always-on
 * hotspot that never had a client, the background join gate opens (setup_done plays no part in the power family) and the
 * bound-mode selection ends in a join for every scan outcome of the wifi priority: pin, normal, conflict, not found.
 * It stays closed while a client is on the hotspot or the hotspot was busy within the quiet delay.
 * Defect caught: the bench failure, where setup_done stayed false after a Touch credential save, the always-on hotspot
 * held the background join off for good, and the station never rejoined after a restart (no join attempt in the log).
 * Why no stronger test exists: the gate was inline in pd_net.c and no test covered a restart. */
static void test_restart_with_saved_network_and_peer_joins(void)
{
    const int64_t quiet_delay = 30LL * 1000000LL;   /* AP_OFF_DELAY_US of pd_net.c. */
    sim_t s;
    pd_netpol_ap_t aps[2];
    pd_netpol_decision_t d;
    /* Gate: hotspot on, no clients, never busy (quiet time 0), 40 s after boot. */
    CHECK(pd_netpol_background_join_ok(true, 0, 40LL * 1000000LL, 0, quiet_delay));
    CHECK(pd_netpol_background_join_ok(false, 3, 40LL * 1000000LL, 0, quiet_delay));        /* Hotspot off: never held. */
    CHECK(!pd_netpol_background_join_ok(true, 1, 40LL * 1000000LL, 0, quiet_delay));        /* A phone is on the hotspot. */
    CHECK(!pd_netpol_background_join_ok(true, 0, 40LL * 1000000LL, 20LL * 1000000LL, quiet_delay)); /* Busy 20 s ago. */
    CHECK(pd_netpol_background_join_ok(true, 0, 51LL * 1000000LL, 20LL * 1000000LL, quiet_delay));
    /* The boot request of the stored peer is a bound request: it never blocks and sets no channel while the station is idle. */
    sim_init(&s);
    s.in.radio_channel = 1;
    s.req.generation = 1;
    s.req.mode = PD_NETPOL_MODE_BOUND;
    s.req.channel = 1;
    sim_step(&s);
    CHECK(s.m.ready && s.set_calls == 0 && s.disc_calls == 0 && s.m.phase == PD_NETPOL_PHASE_WAIT);
    /* Selection outcomes with the saved name "net", priority wifi. */
    memset(aps, 0, sizeof(aps));
    strcpy(aps[0].ssid, "net"); aps[0].channel = 1; aps[0].rssi = -60; aps[0].compatible = true; aps[0].bssid[5] = 1;
    pd_netpol_select(aps, 1, "net", 1, false, &d);
    CHECK(d.action == PD_NETPOL_JOIN_PIN && d.channel == 1 && !d.conflict);                    /* AP on the Touch channel. */
    aps[0].channel = 6;
    pd_netpol_select(aps, 1, "net", 1, false, &d);
    CHECK(d.action == PD_NETPOL_JOIN_ANY && d.conflict);                                         /* Conflict: Wi-Fi wins. */
    pd_netpol_select(aps, 0, "net", 1, false, &d);
    CHECK(d.action == PD_NETPOL_JOIN_ANY && d.not_found && !d.conflict);                         /* Not found: normal join. */
}

/* Invariant: Bound phases follow facts (scan, pinned, conflict, hold, wait), never block joins, restore an idle radio to the Touch channel, and an illegal bound channel does not block normal Wi-Fi.
 * Defect caught: Blocking Wi-Fi on a bad stored channel, wrong phase shown for conflict versus hold, or leaving the radio off the Touch channel. */
static void test_bound_phases(void)
{
    sim_t s;
    pd_netpol_out_t o;
    sim_init(&s);
    s.req.generation = 4;
    s.req.mode = PD_NETPOL_MODE_BOUND;
    s.req.channel = 6;
    s.in.sta_up = true;
    s.in.sta_channel = 6;
    o = sim_step(&s);
    CHECK(!o.set_channel && !o.disconnect && s.m.phase == PD_NETPOL_PHASE_PINNED && s.m.ready);
    s.in.sta_up = false;
    s.in.sta_channel = 0;
    s.in.radio_channel = 11;
    o = sim_step(&s); /* Station idle on another channel: bring the radio back to the Touch channel. */
    CHECK(o.set_channel && o.channel == 6 && s.m.phase == PD_NETPOL_PHASE_WAIT);
    s.in.radio_channel = 6;
    s.in.policy_scanning = true;
    o = sim_step(&s);
    CHECK(s.m.phase == PD_NETPOL_PHASE_SCAN && !o.set_channel);
    s.in.policy_scanning = false;
    s.in.conflict = true;
    s.in.sta_up = true;
    s.in.sta_channel = 1;
    o = sim_step(&s);
    CHECK(s.m.phase == PD_NETPOL_PHASE_CONFLICT && !o.disconnect && !o.set_channel); /* Wifi priority keeps the link. */
    s.in.hold = true;
    s.in.sta_up = false;
    s.in.sta_channel = 0;
    o = sim_step(&s);
    CHECK(s.m.phase == PD_NETPOL_PHASE_HOLD);
    /* Bound request for an illegal channel fails but never blocks the normal join policy. */
    s.req.channel = 14;
    o = sim_step(&s);
    CHECK(s.m.phase == PD_NETPOL_PHASE_FAILED && !o.disconnect);
}

/* Invariant: A failed channel set while bound is reported, not repeated every pass, and clears once the radio sits on the channel.
 * Defect caught: Retry storm or a stale error flag. */
static void test_bound_set_failure_not_repeated(void)
{
    sim_t s;
    pd_netpol_out_t o;
    sim_init(&s);
    s.req.generation = 1;
    s.req.mode = PD_NETPOL_MODE_BOUND;
    s.req.channel = 6;
    s.set_fails = true;
    o = sim_step(&s);
    CHECK(o.set_channel && s.m.error == PD_NETPOL_ERR_SET);
    o = sim_step(&s);
    CHECK(!o.set_channel && s.set_calls == 1 && s.m.error == PD_NETPOL_ERR_SET);
    s.in.radio_channel = 6; /* Something else moved the radio there: the failure clears. */
    o = sim_step(&s);
    CHECK(s.m.error == PD_NETPOL_ERR_NONE && !o.set_channel);
}

/* Invariant: End-to-end replacement-bind timeline: quiesce a joined station, hold, accept as bound, release.
 * Defect caught: Wrong ordering of disconnect and set, or joins unblocked early. */
static void test_bind_then_bound_then_release_timeline(void)
{
    sim_t s;
    pd_netpol_out_t o;
    int pass;
    sim_init(&s);
    /* Station joined on channel 6 when the owner starts a replacement bind: quiesce, hold, then bound, then release. */
    s.in.sta_up = true;
    s.in.sta_channel = 6;
    s.in.radio_channel = 6;
    s.req.generation = 1;
    s.req.mode = PD_NETPOL_MODE_BIND;
    s.req.channel = 2;
    for (pass = 0; pass < 3; pass++) {
        o = sim_step(&s);
    }
    CHECK(s.m.ready && s.m.phase == PD_NETPOL_PHASE_HELD && s.in.radio_channel == 2 && s.disc_calls == 1);
    s.req.generation = 2;
    s.req.mode = PD_NETPOL_MODE_BOUND; /* Candidate accepted on channel 2. */
    o = sim_step(&s);
    CHECK(!o.set_channel && s.m.phase == PD_NETPOL_PHASE_WAIT && s.m.ack_generation == 2);
    s.req.generation = 3;
    s.req.mode = PD_NETPOL_MODE_RELEASE;
    o = sim_step(&s);
    CHECK(s.m.phase == PD_NETPOL_PHASE_NONE);
}

/* Justification. Invariant: a reconciliation request is kept while a station join is in flight (connecting, no IP yet) and
 * runs after the association; it is consumed only when the station is idle off the network or already on the Touch channel.
 * Defect it catches: treating "no IP yet" as "not joined" and clearing a forced request (for example a priority change
 * during an off-channel join), which left the station off the Touch channel with no second request. Why no earlier test
 * covers it: the pass decision was inline in pd_net.c. */
static void test_reconcile_pass_keeps_request_during_join(void)
{
    /* No request: nothing to do, whatever the station does. */
    CHECK(pd_netpol_reconcile_pass(false, false, false, 0, 6) == PD_NETPOL_PASS_KEEP);
    CHECK(pd_netpol_reconcile_pass(false, true, false, 11, 6) == PD_NETPOL_PASS_KEEP);
    /* A join in flight keeps the request, on any channel. */
    CHECK(pd_netpol_reconcile_pass(true, false, true, 0, 6) == PD_NETPOL_PASS_KEEP);
    CHECK(pd_netpol_reconcile_pass(true, false, true, 6, 6) == PD_NETPOL_PASS_KEEP);
    /* Idle and not joined: the join logic decides, the request is consumed. */
    CHECK(pd_netpol_reconcile_pass(true, false, false, 0, 6) == PD_NETPOL_PASS_CLEAR);
    /* After the association: already on the Touch channel is done, another channel scans. */
    CHECK(pd_netpol_reconcile_pass(true, true, false, 6, 6) == PD_NETPOL_PASS_CLEAR);
    CHECK(pd_netpol_reconcile_pass(true, true, false, 11, 6) == PD_NETPOL_PASS_SCAN);
    /* The sequence of the review: join runs off-channel, priority changes, IP arrives. The request survives. */
    {
        bool pending = true;
        pd_netpol_pass_t p1 = pd_netpol_reconcile_pass(pending, false, true, 0, 6);   /* Join in flight. */
        pd_netpol_pass_t p2 = pd_netpol_reconcile_pass(pending, true, false, 11, 6);  /* GOT_IP off the Touch channel. */
        CHECK(p1 == PD_NETPOL_PASS_KEEP && p2 == PD_NETPOL_PASS_SCAN);
    }
    /* A join that fails (idle again) ends the request; the join logic retries with the new priority. */
    CHECK(pd_netpol_reconcile_pass(true, false, false, 0, 6) == PD_NETPOL_PASS_CLEAR);
}

/* Justification. Invariant: the status publishes the failed request generation while a channel change failed, and the
 * accepted generation otherwise, so the Touch logic can consume a terminal failure. Defect it catches: publishing only the
 * last accepted generation, which no request ever matched after a failure. */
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
}

int main(void)
{
    RUN(test_legal_channels);
    RUN(test_select_prefers_touch_channel);
    RUN(test_select_strongest_on_channel_and_ties);
    RUN(test_select_conflict_by_priority);
    RUN(test_select_not_found_is_not_conflict);
    RUN(test_select_rules);
    RUN(test_select_generated);
    RUN(test_reconcile);
    RUN(test_reconcile_rate_limit);
    RUN(test_bind_quiesce_then_ack);
    RUN(test_bind_dwell_steps);
    RUN(test_bind_set_failure_and_illegal_channel);
    RUN(test_release);
    RUN(test_restart_with_saved_network_and_peer_joins);
    RUN(test_keep_window_is_a_release_that_touches_nothing);
    RUN(test_bound_phases);
    RUN(test_bound_set_failure_not_repeated);
    RUN(test_reconcile_pass_keeps_request_during_join);
    RUN(test_status_generation_publishes_failure);
    RUN(test_bind_then_bound_then_release_timeline);
    REPORT();
}
