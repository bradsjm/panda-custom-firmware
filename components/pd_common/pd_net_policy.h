/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure Touch channel and access-point policy. Owner: core (pd_net.c calls it).
 *
 * This unit includes only standard C headers. It performs no driver call, allocation, logging, or locking.
 * It decides three things: which access point to join when a Touch channel is set, what the network manager
 * must do for a bind or bound request, and when a lost link may ask for one reconciliation.
 * The power family builds this file for the whole policy. The heater family builds it for the quiet background-join
 * rule only: its network code calls pd_netpol_background_join_ok() and no Touch function.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Largest number of legal Wi-Fi channels that the policy keeps. */
#define PD_NETPOL_CH_MAX 14
/** Longest SSID in bytes, without the terminating zero. */
#define PD_NETPOL_SSID_MAX 32

/** Channel ownership requested by the Touch link. The values match pd_net_touch_mode_t. */
typedef enum {
    PD_NETPOL_MODE_RELEASE = 0, /**< No Touch constraint: the normal network policy runs. */
    PD_NETPOL_MODE_BIND,        /**< Exclusive binding: no joins or scans, the radio sits on the requested channel. */
    PD_NETPOL_MODE_BOUND,       /**< A peer is bound: the station prefers the stored Touch channel. */
} pd_netpol_mode_t;

/** Phase of the Touch channel manager, shown in the status. */
typedef enum {
    PD_NETPOL_PHASE_NONE = 0, /**< No Touch constraint. */
    PD_NETPOL_PHASE_QUIESCE,  /**< Binding: waiting for the station and scans to stop, or for the channel change. */
    PD_NETPOL_PHASE_HELD,     /**< Binding: the radio sits on the acknowledged channel. */
    PD_NETPOL_PHASE_FAILED,   /**< The requested channel is illegal or the driver refused it. */
    PD_NETPOL_PHASE_SCAN,     /**< Bound: a directed scan for the saved network runs. */
    PD_NETPOL_PHASE_PINNED,   /**< Bound: the station is associated on the Touch channel. */
    PD_NETPOL_PHASE_CONFLICT, /**< Bound: no matching access point on the Touch channel, the station joined another one. */
    PD_NETPOL_PHASE_HOLD,     /**< Bound: no matching access point on the Touch channel, the station stays off. */
    PD_NETPOL_PHASE_WAIT,     /**< Bound: no join in progress, the radio waits on the Touch channel. */
} pd_netpol_phase_t;

/** Failure reported with the status. */
typedef enum {
    PD_NETPOL_ERR_NONE = 0, /**< No failure. */
    PD_NETPOL_ERR_CHANNEL,  /**< The requested channel is not in the legal list. */
    PD_NETPOL_ERR_SET,      /**< The driver refused the channel change. */
} pd_netpol_err_t;

/** One scanned access point as the policy needs it. */
typedef struct {
    char ssid[PD_NETPOL_SSID_MAX + 1]; /**< Network name, zero terminated. */
    uint8_t bssid[6];                  /**< Access point address. Never leaves the network module. */
    uint8_t channel;                   /**< Primary channel. */
    int8_t rssi;                       /**< Signal in dBm. */
    bool compatible;                   /**< The authentication mode meets the saved-network policy. */
} pd_netpol_ap_t;

/** What to do about the station join. */
typedef enum {
    PD_NETPOL_JOIN_PIN = 0, /**< Join the pinned BSSID on the Touch channel. */
    PD_NETPOL_JOIN_ANY,     /**< Join by the normal strongest-access-point rule. */
    PD_NETPOL_JOIN_HOLD,    /**< Stay disassociated and hold the Touch channel. */
} pd_netpol_join_t;

/** Result of the access-point selection. */
typedef struct {
    pd_netpol_join_t action; /**< Join action. */
    uint8_t bssid[6];        /**< Pinned access point for PD_NETPOL_JOIN_PIN, else zero. */
    uint8_t channel;         /**< Pinned channel for PD_NETPOL_JOIN_PIN, else zero. */
    bool conflict;           /**< A matching access point exists, but none on the Touch channel. */
    bool not_found;          /**< No access point with the saved network name was seen. Not a channel conflict. */
    uint8_t target_channel;  /**< Touch channel when conflict is set, else zero. */
    uint8_t actual_channel;  /**< Channel of the strongest matching access point when conflict is set, else zero. */
} pd_netpol_decision_t;

/** Result of a reconciliation while the station is associated. */
typedef enum {
    PD_NETPOL_REC_STAY = 0, /**< Keep the current association. */
    PD_NETPOL_REC_REPIN,    /**< Reconnect to the pinned access point on the Touch channel. */
    PD_NETPOL_REC_DROP,     /**< Disassociate and hold the Touch channel. */
} pd_netpol_rec_t;

/** Latest request from the Touch link. */
typedef struct {
    uint32_t generation;    /**< Request generation, echoed in the status. */
    pd_netpol_mode_t mode;  /**< Requested channel ownership. */
    uint8_t channel;        /**< Requested dwell or bound channel. */
    bool prefer_touch;      /**< The Touch link wins a channel conflict. */
} pd_netpol_request_t;

/** Facts that the manager step reads. */
typedef struct {
    bool sta_up;            /**< The station has an IP address. */
    bool sta_connecting;    /**< A join attempt runs. */
    bool scan_running;      /**< A user scan runs. */
    bool policy_scanning;   /**< A directed policy scan runs. */
    uint8_t sta_channel;    /**< Associated channel, zero when not associated. */
    uint8_t radio_channel;  /**< Primary channel of the radio now, zero when unknown. */
    bool conflict;          /**< The last selection found a channel conflict. */
    bool hold;              /**< The last selection chose to hold the channel. */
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
 * Selects the access point to join. Takes the strongest compatible access point with the saved network name on the
 * Touch channel, even when a stronger one exists elsewhere. Without one, a matching access point elsewhere is a
 * conflict, and prefer_touch decides between holding the channel and joining normally. A zero touch_channel means
 * no preference and always gives PD_NETPOL_JOIN_ANY.
 */
void pd_netpol_select(const pd_netpol_ap_t *aps, size_t n, const char *ssid, uint8_t touch_channel,
                      bool prefer_touch, pd_netpol_decision_t *out);
/**
 * Decides what an associated station does after a selection. Only a station off the Touch channel changes.
 * With prefer_touch false (Wi-Fi priority) a connected station always keeps its association, so the Touch
 * channel never repins or drops it. With prefer_touch true a pinned access point repins, and a conflict drops.
 */
pd_netpol_rec_t pd_netpol_reconcile(const pd_netpol_decision_t *decision, bool prefer_touch,
                                    uint8_t sta_channel, uint8_t touch_channel);
/** Returns true when a reconciliation may run now. A forced request ignores the rate limit. */
bool pd_netpol_reconcile_due(bool pending, bool force, int64_t now_us, int64_t next_allowed_us);
/** What one reconciliation pass does before it starts a scan. */
typedef enum {
    PD_NETPOL_PASS_KEEP = 0, /**< Nothing to do now: no request, or a station join is in flight. The request stays pending. */
    PD_NETPOL_PASS_CLEAR,    /**< Consume the request: the station is not joined, or it already sits on the Touch channel. */
    PD_NETPOL_PASS_SCAN      /**< Scan for the matching access points. */
} pd_netpol_pass_t;

/**
 * Decides one reconciliation pass. A join in flight (connecting and no IP yet) keeps the request pending, so it runs
 * after the association instead of being lost while the old join continues off the Touch channel.
 */
pd_netpol_pass_t pd_netpol_reconcile_pass(bool pending, bool up, bool connecting, uint8_t sta_channel,
                                          uint8_t touch_channel);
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
/** Resets the manager to the released state. */
void pd_netpol_mgr_init(pd_netpol_mgr_t *m);
/** Runs one manager pass. The caller applies the actions in out and reports a channel change with pd_netpol_mgr_channel_result(). */
void pd_netpol_mgr_step(pd_netpol_mgr_t *m, const pd_netpol_request_t *req, const pd_netpol_in_t *in,
                        const uint8_t *legal, size_t legal_n, pd_netpol_out_t *out);
/** Records the driver result of a requested channel change. */
void pd_netpol_mgr_channel_result(pd_netpol_mgr_t *m, uint32_t generation, uint8_t channel, bool ok);
