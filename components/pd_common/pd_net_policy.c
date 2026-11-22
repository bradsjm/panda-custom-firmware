/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure Touch channel and access-point policy of the power family. Contract: pd_net_policy.h.
 * Standard C headers only. No driver call, allocation, logging, or locking.
 */
#include "pd_net_policy.h"

#include <string.h>

/** Returns true for a channel number that a 2.4 GHz station can use. */
static bool channel_in_range(uint8_t channel)
{
    return channel >= 1 && channel <= PD_NETPOL_CH_MAX;
}

size_t pd_netpol_legal_channels(uint8_t first, uint8_t count, uint8_t out[PD_NETPOL_CH_MAX])
{
    size_t n = 0; /* Entries written. */
    unsigned c;   /* Channel under test. */

    memset(out, 0, PD_NETPOL_CH_MAX);
    if (first == 0) {
        return 0;
    }
    for (c = first; c < (unsigned)first + count && n < PD_NETPOL_CH_MAX; c++) {
        if (channel_in_range((uint8_t)c)) {
            out[n++] = (uint8_t)c;
        }
    }
    return n;
}

bool pd_netpol_channel_legal(const uint8_t *legal, size_t legal_n, uint8_t channel)
{
    size_t i; /* List index. */

    if (legal == NULL || !channel_in_range(channel)) {
        return false;
    }
    for (i = 0; i < legal_n; i++) {
        if (legal[i] == channel) {
            return true;
        }
    }
    return false;
}

/** Returns true when candidate is a better pick than best: stronger signal, then the lower address. */
static bool ap_better(const pd_netpol_ap_t *candidate, const pd_netpol_ap_t *best)
{
    if (best == NULL) {
        return true;
    }
    if (candidate->rssi != best->rssi) {
        return candidate->rssi > best->rssi;
    }
    return memcmp(candidate->bssid, best->bssid, sizeof(candidate->bssid)) < 0;
}

void pd_netpol_select(const pd_netpol_ap_t *aps, size_t n, const char *ssid, uint8_t touch_channel,
                      bool prefer_touch, pd_netpol_decision_t *out)
{
    const pd_netpol_ap_t *on_touch = NULL; /* Strongest matching access point on the Touch channel. */
    const pd_netpol_ap_t *elsewhere = NULL; /* Strongest matching access point on any channel. */
    size_t i;                              /* Candidate index. */
    size_t slen;                           /* Length of the saved network name. */

    memset(out, 0, sizeof(*out));
    out->action = PD_NETPOL_JOIN_ANY;
    if (touch_channel == 0 || ssid == NULL || ssid[0] == '\0') {
        return;
    }
    slen = strnlen(ssid, PD_NETPOL_SSID_MAX + 1);
    if (slen > PD_NETPOL_SSID_MAX) {
        return;
    }
    for (i = 0; aps != NULL && i < n; i++) {
        const pd_netpol_ap_t *ap = &aps[i]; /* Candidate. */

        if (!ap->compatible || !channel_in_range(ap->channel) ||
            strnlen(ap->ssid, sizeof(ap->ssid)) != slen || memcmp(ap->ssid, ssid, slen) != 0) {
            continue;
        }
        if (ap_better(ap, elsewhere)) {
            elsewhere = ap;
        }
        if (ap->channel == touch_channel && ap_better(ap, on_touch)) {
            on_touch = ap;
        }
    }
    if (on_touch != NULL) {
        out->action = PD_NETPOL_JOIN_PIN;
        memcpy(out->bssid, on_touch->bssid, sizeof(out->bssid));
        out->channel = on_touch->channel;
        return;
    }
    if (elsewhere == NULL) {
        out->not_found = true; /* Not seen at all: this is not a channel conflict. */
    } else {
        out->conflict = true;
        out->target_channel = touch_channel;
        out->actual_channel = elsewhere->channel;
    }
    out->action = prefer_touch ? PD_NETPOL_JOIN_HOLD : PD_NETPOL_JOIN_ANY;
}

pd_netpol_rec_t pd_netpol_reconcile(const pd_netpol_decision_t *decision, bool prefer_touch,
                                    uint8_t sta_channel, uint8_t touch_channel)
{
    if (!prefer_touch) {
        return PD_NETPOL_REC_STAY; /* Wi-Fi priority: a working association is never repinned or dropped. */
    }
    if (decision == NULL || sta_channel == 0 || touch_channel == 0 || sta_channel == touch_channel) {
        return PD_NETPOL_REC_STAY; /* Not associated, no preference, or already on the Touch channel. */
    }
    if (decision->action == PD_NETPOL_JOIN_PIN) {
        return PD_NETPOL_REC_REPIN;
    }
    if (decision->action == PD_NETPOL_JOIN_HOLD && decision->conflict) {
        return PD_NETPOL_REC_DROP; /* A scan that saw nothing at all is not a reason to drop a working link. */
    }
    return PD_NETPOL_REC_STAY;
}

bool pd_netpol_reconcile_due(bool pending, bool force, int64_t now_us, int64_t next_allowed_us)
{
    return pending && (force || now_us >= next_allowed_us);
}

pd_netpol_pass_t pd_netpol_reconcile_pass(bool pending, bool up, bool connecting, uint8_t sta_channel,
                                          uint8_t touch_channel)
{
    if (!pending || (connecting && !up)) {
        return PD_NETPOL_PASS_KEEP;
    }
    if (!up || sta_channel == touch_channel) {
        return PD_NETPOL_PASS_CLEAR;
    }
    return PD_NETPOL_PASS_SCAN;
}

uint32_t pd_netpol_mgr_status_generation(const pd_netpol_mgr_t *m)
{
    return m->fail_valid ? m->fail_generation : m->ack_generation;
}

bool pd_netpol_background_join_ok(bool ap_on, int clients, int64_t now_us, int64_t ap_quiet_us, int64_t quiet_delay_us)
{
    return !(ap_on && (clients > 0 || (now_us - ap_quiet_us) < quiet_delay_us));
}

void pd_netpol_mgr_init(pd_netpol_mgr_t *m)
{
    memset(m, 0, sizeof(*m));
    m->phase = PD_NETPOL_PHASE_NONE;
}

/** Marks a request as accepted for the status. */
static void mgr_accept(pd_netpol_mgr_t *m, const pd_netpol_request_t *req)
{
    m->ack_generation = req->generation;
    m->error = PD_NETPOL_ERR_NONE;
}

void pd_netpol_mgr_step(pd_netpol_mgr_t *m, const pd_netpol_request_t *req, const pd_netpol_in_t *in,
                        const uint8_t *legal, size_t legal_n, pd_netpol_out_t *out)
{
    bool idle; /* Station and scans are all stopped. */

    memset(out, 0, sizeof(*out));
    if (req->mode == PD_NETPOL_MODE_RELEASE) {
        mgr_accept(m, req);
        m->phase = PD_NETPOL_PHASE_NONE;
        m->ack_channel = 0;
        m->ready = true;
        m->fail_valid = false;
        return;
    }
    if (!pd_netpol_channel_legal(legal, legal_n, req->channel)) {
        m->phase = PD_NETPOL_PHASE_FAILED;
        m->error = PD_NETPOL_ERR_CHANNEL;
        m->ready = false;
        out->cancel_scan = req->mode == PD_NETPOL_MODE_BIND && (in->scan_running || in->policy_scanning);
        out->disconnect = req->mode == PD_NETPOL_MODE_BIND && (in->sta_up || in->sta_connecting);
        return;
    }
    idle = !in->sta_up && !in->sta_connecting && !in->scan_running && !in->policy_scanning;

    if (req->mode == PD_NETPOL_MODE_BIND) {
        if (!idle) {
            m->phase = PD_NETPOL_PHASE_QUIESCE;
            m->ready = false;
            out->disconnect = in->sta_up || in->sta_connecting;
            out->cancel_scan = in->scan_running || in->policy_scanning;
            return;
        }
        if (m->fail_valid && m->fail_generation == req->generation && m->fail_channel == req->channel) {
            m->phase = PD_NETPOL_PHASE_FAILED;
            m->ready = false;
            return; /* One failure per generation and channel: the owner picks the next channel. */
        }
        if (m->ack_generation == req->generation && m->ack_channel == req->channel &&
            in->radio_channel == req->channel && m->phase == PD_NETPOL_PHASE_HELD) {
            m->ready = true;
            return;
        }
        m->phase = PD_NETPOL_PHASE_QUIESCE;
        m->ready = false;
        m->error = PD_NETPOL_ERR_NONE;
        out->set_channel = true;
        out->channel = req->channel;
        return;
    }

    /* Bound. A failed channel change stays reported, and is not repeated, until the radio sits on the channel. */
    m->ack_generation = req->generation;
    m->ack_channel = req->channel;
    m->ready = true;
    if (in->radio_channel == req->channel || in->sta_up) {
        m->fail_valid = false;
    }
    m->error = m->fail_valid ? PD_NETPOL_ERR_SET : PD_NETPOL_ERR_NONE;
    if (idle && in->radio_channel != req->channel &&
        !(m->fail_valid && m->fail_generation == req->generation && m->fail_channel == req->channel)) {
        out->set_channel = true;
        out->channel = req->channel;
    }
    if (in->hold) {
        m->phase = PD_NETPOL_PHASE_HOLD;
    } else if (in->conflict) {
        m->phase = PD_NETPOL_PHASE_CONFLICT;
    } else if (in->policy_scanning) {
        m->phase = PD_NETPOL_PHASE_SCAN;
    } else if (in->sta_up && in->sta_channel == req->channel) {
        m->phase = PD_NETPOL_PHASE_PINNED;
    } else {
        m->phase = PD_NETPOL_PHASE_WAIT;
    }
}

void pd_netpol_mgr_channel_result(pd_netpol_mgr_t *m, uint32_t generation, uint8_t channel, bool ok)
{
    if (ok) {
        m->ack_generation = generation;
        m->ack_channel = channel;
        if (m->phase == PD_NETPOL_PHASE_QUIESCE) {
            m->phase = PD_NETPOL_PHASE_HELD; /* Binding only: a bound pass derives its phase itself. */
        }
        m->ready = true;
        m->error = PD_NETPOL_ERR_NONE;
        m->fail_valid = false;
        return;
    }
    m->fail_valid = true;
    m->fail_generation = generation;
    m->fail_channel = channel;
    m->phase = PD_NETPOL_PHASE_FAILED;
    m->error = PD_NETPOL_ERR_SET;
    m->ready = false;
}
