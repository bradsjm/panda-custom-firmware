/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure network policy: Touch channels, joins, and Wi-Fi driver restarts. Owner: core (pd_net.c calls it).
 *
 * This unit includes only standard C headers. It performs no driver call, allocation, logging, or locking.
 * It decides what the network manager must do for a bind request, when a saved network may join in the background,
 * and when a stuck station needs a Wi-Fi driver restart. Every family builds this file and calls
 * pd_netpol_background_join_ok(), pd_netpol_join_due(), and pd_netpol_driver_restart_due(); only the power family calls
 * the Touch functions.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Largest number of legal Wi-Fi channels that the policy keeps. */
#define PD_NETPOL_CH_MAX 14

/** Channel ownership requested by the Touch link. The values match pd_net_touch_mode_t. */
typedef enum {
    PD_NETPOL_MODE_RELEASE = 0, /**< No Touch constraint: the normal network policy runs. */
    PD_NETPOL_MODE_BIND,        /**< Exclusive binding: no joins or scans, the radio sits on the requested channel. */
} pd_netpol_mode_t;

/** Phase of the Touch channel manager, shown in the status. */
typedef enum {
    PD_NETPOL_PHASE_NONE = 0, /**< No Touch constraint. */
    PD_NETPOL_PHASE_QUIESCE,  /**< Binding: waiting for the station and scans to stop, or for the channel change. */
    PD_NETPOL_PHASE_HELD,     /**< Binding: the radio sits on the acknowledged channel. */
    PD_NETPOL_PHASE_FAILED,   /**< The requested channel is illegal or the driver refused it. */
} pd_netpol_phase_t;

/** Failure reported with the status. */
typedef enum {
    PD_NETPOL_ERR_NONE = 0, /**< No failure. */
    PD_NETPOL_ERR_CHANNEL,  /**< The requested channel is not in the legal list. */
    PD_NETPOL_ERR_SET,      /**< The driver refused the channel change. */
} pd_netpol_err_t;

/** Latest request from the Touch link. */
typedef struct {
    uint32_t generation;    /**< Request generation, echoed in the status. */
    pd_netpol_mode_t mode;  /**< Requested channel ownership. */
    uint8_t channel;        /**< Bind channel, or a one-time restoration on release (zero skips it). */
} pd_netpol_request_t;

/** Facts that the manager step reads. */
typedef struct {
    bool sta_up;            /**< The station has an IP address. */
    bool sta_connecting;    /**< A join attempt runs. */
    bool scan_running;      /**< A user scan runs. */
    uint8_t sta_channel;    /**< Associated channel, zero when not associated. */
    uint8_t radio_channel;  /**< Primary channel of the radio now, zero when unknown. */
    bool ap_on;             /**< The setup hotspot runs and shares the radio. */
} pd_netpol_in_t;

/** Actions that the manager step asks the network module to run now. */
typedef struct {
    bool disconnect;        /**< Ask the driver to drop the station link or join. */
    bool cancel_scan;       /**< Stop every scan. */
    bool set_channel;       /**< Set the radio channel to channel now. */
    uint8_t channel;        /**< Channel for set_channel. */
} pd_netpol_out_t;

/** State of the manager. */
typedef struct {
    pd_netpol_phase_t phase;  /**< Phase for the status. */
    uint32_t ack_generation;  /**< Generation that the manager has acted on. */
    uint8_t ack_channel;      /**< Channel that the driver acknowledged, zero when none. */
    bool ready;               /**< The requested state is in place. */
    pd_netpol_err_t error;    /**< Failure for the status. */
    bool fail_valid;          /**< A channel change failed for fail_generation and fail_channel. */
    uint32_t fail_generation; /**< Generation of the failed channel change. */
    uint8_t fail_channel;     /**< Channel of the failed channel change. */
} pd_netpol_mgr_t;

/** Fills the legal channel list from a country range. Returns the count, at most PD_NETPOL_CH_MAX. */
size_t pd_netpol_legal_channels(uint8_t first, uint8_t count, uint8_t out[PD_NETPOL_CH_MAX]);
/** Returns true when channel is in the list. */
bool pd_netpol_channel_legal(const uint8_t *legal, size_t legal_n, uint8_t channel);
/**
 * Returns the generation that the status publishes: the failed request generation while a channel change failed
 * (so the owner can consume the terminal error), else the last accepted generation.
 */
uint32_t pd_netpol_mgr_status_generation(const pd_netpol_mgr_t *m);
/**
 * Decides whether a background join of a saved network may start. setup_done never gates it, because a Touch credential
 * save leaves the setup unfinished: with the hotspot on, a join waits only while a client is connected or the hotspot was
 * busy within quiet_delay_us. A restart with a saved network, a stored Touch peer, and an always-on hotspot therefore
 * joins. A completed auto setup starts with the hotspot off, so it joins with no wait.
 */
bool pd_netpol_background_join_ok(bool ap_on, int clients, int64_t now_us, int64_t ap_quiet_us, int64_t quiet_delay_us);

/** Inputs of the station join decision of one network-manager pass. */
typedef struct {
    bool has_ssid;   /**< A station network is saved. */
    bool sta_up;     /**< The station has an address. */
    bool connecting; /**< A join attempt runs. */
    bool retry_due;  /**< The backoff after the last failure has passed. */
    bool join_now;   /**< An explicit join request waits (a save, a scan pick, or a reconnect). */
    bool background; /**< pd_netpol_background_join_ok() allows a background join. */
    bool bind_lease; /**< A Touch bind lease owns the radio (power family only). */
} pd_netpol_join_in_t;

/**
 * Decides whether a station join starts in this pass: a saved network, an idle station, a passed backoff, and either an
 * explicit request or an open background gate, unless a Touch bind lease owns the radio. setup_done is not an input, so
 * a saved network rejoins after a restart before the setup is done.
 */
bool pd_netpol_join_due(const pd_netpol_join_in_t *in);

/** Inputs of the Wi-Fi driver restart decision of one network-manager pass. */
typedef struct {
    bool has_ssid;           /**< A station network is saved. */
    bool sta_up;             /**< The station has an address. */
    bool connecting;         /**< A join attempt runs. */
    bool handshake_failing;  /**< The last join failed in the key handshake after the router accepted the association. */
    bool busy;               /**< A scan, a hotspot client, or a Touch bind lease uses the radio now. */
    int64_t now_us;          /**< Time of the pass. */
    int64_t down_since_us;   /**< Time the station lost its address; zero while it has one. */
    int64_t last_restart_us; /**< Time of the last driver restart; zero when none ran. */
} pd_netpol_restart_in_t;

/**
 * Decides whether the manager restarts the Wi-Fi driver in this pass. A station whose joins fail in the key handshake
 * can stay in that state until the chip restarts, while a fresh driver joins the same router at once (observed
 * 2026-12 on a PWR). The rule asks for a restart when a saved network has had no address for after_us, the last join
 * failed in the handshake, nothing else uses the radio, and no restart ran within after_us. It never restarts while
 * the station is up or a join runs.
 */
bool pd_netpol_driver_restart_due(const pd_netpol_restart_in_t *in, int64_t after_us);
/** Resets the manager to the released state. */
void pd_netpol_mgr_init(pd_netpol_mgr_t *m);
/** Runs one manager pass. The caller applies the actions in out and reports a channel change with pd_netpol_mgr_channel_result(). */
void pd_netpol_mgr_step(pd_netpol_mgr_t *m, const pd_netpol_request_t *req, const pd_netpol_in_t *in,
                        const uint8_t *legal, size_t legal_n, pd_netpol_out_t *out);
/** Records the driver result of a requested channel change. */
void pd_netpol_mgr_channel_result(pd_netpol_mgr_t *m, uint32_t generation, uint8_t channel, bool ok);
