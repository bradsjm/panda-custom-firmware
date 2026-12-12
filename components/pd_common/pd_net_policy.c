/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure network policy: Touch channels on the power family, the background-join and driver-restart rules on every
 * family. Contract: pd_net_policy.h.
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

uint32_t pd_netpol_mgr_status_generation(const pd_netpol_mgr_t *m)
{
    return m->fail_valid ? m->fail_generation : m->ack_generation;
}

bool pd_netpol_background_join_ok(bool ap_on, int clients, int64_t now_us, int64_t ap_quiet_us, int64_t quiet_delay_us)
{
    return !(ap_on && (clients > 0 || (now_us - ap_quiet_us) < quiet_delay_us));
}

bool pd_netpol_join_due(const pd_netpol_join_in_t *in)
{
    return in->has_ssid && !in->sta_up && !in->connecting && in->retry_due && (in->join_now || in->background) &&
           !in->bind_lease; /* The bind lease owns the radio: no station join during the window. */
}

bool pd_netpol_driver_restart_due(const pd_netpol_restart_in_t *in, int64_t after_us)
{
    /* Start of the current wait: the later of the address loss and the last restart. */
    int64_t since = in->down_since_us > in->last_restart_us ? in->down_since_us : in->last_restart_us;

    return in->has_ssid && !in->sta_up && !in->connecting && in->handshake_failing && !in->busy &&
           in->down_since_us != 0 && in->now_us - since >= after_us;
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
    idle = !in->sta_up && !in->sta_connecting && !in->scan_running && !in->ap_on;
    if (req->mode == PD_NETPOL_MODE_RELEASE) {
        /* Only the transition out of a sweep may restore a peer. Never wait for a busy radio or pin it later. */
        if (m->phase != PD_NETPOL_PHASE_NONE && idle && in->sta_channel == 0 && in->radio_channel != req->channel &&
            pd_netpol_channel_legal(legal, legal_n, req->channel)) {
            out->set_channel = true;
            out->channel = req->channel;
        }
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
        m->fail_valid = true; /* The status reports this generation as failed, the same as a set failure. */
        m->fail_generation = req->generation;
        m->fail_channel = req->channel;
        out->cancel_scan = in->scan_running;
        out->disconnect = in->sta_up || in->sta_connecting;
        return;
    }
    if (!idle) {
        m->phase = PD_NETPOL_PHASE_QUIESCE;
        m->ready = false;
        out->disconnect = in->sta_up || in->sta_connecting;
        out->cancel_scan = in->scan_running;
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
}

void pd_netpol_mgr_channel_result(pd_netpol_mgr_t *m, uint32_t generation, uint8_t channel, bool ok)
{
    if (m->phase == PD_NETPOL_PHASE_NONE) {
        return; /* Restoration is best effort. Neither result may reopen a released lease. */
    }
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
