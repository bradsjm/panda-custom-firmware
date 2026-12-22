/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for pd_relay_logic.c, the shared printer-data relay described in docs/API.md, section
 * "Panda device data sharing (UDP)".
 *
 * Contract:
 * - The SNAPSHOT codec writes the documented TLV fields (link, phase, progress, fan, remaining time,
 *   layers, temperatures, job name, generation, report age, RSSI, and material), decodes them back, skips
 *   an unknown field from a newer relay, treats a missing optional field as unknown, and refuses a short
 *   buffer, a bad magic, another major version, an unknown type, a bad TLV length, an unterminated
 *   serial, and an out-of-range enum value. A retained bed needs an observation age, report and valid reading.
 * - A device hears only packets for its own printer serial, ranks peers by revision then MAC, and
 *   follows the documented role rules: one DIRECT device per serial, takeover after the peer timeout, a
 *   working relay keeps the connection against a higher revision, RSSI thresholds and hysteresis, yield,
 *   auth-failed stand-down, and the health flags.
 *
 * Defect that makes it fail: a codec that confirms an unknown bed, accepts a malformed packet or loses a field,
 * a serial filter that admits another printer or drops its own, an election that leaves two DIRECT relays or none, a
 * lower-MAC device that steals a working connection, a relay that claims again after an auth failure, or
 * a takeover that fires before the timeout. The simulated multi-device bus catches defects that need
 * several nodes and many ticks, such as two relays that never converge or a flapping takeover.
 *
 * Why no stronger test covers it: the printer suite sends only intact packets, and the firmware radio
 * cannot run on the host. The simulation runs the real role logic and the real codec between nodes; only
 * the radio delivery, the clock, and the RSSI values are simulated.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "pd_relay.h"

#include "test.h"

#define SERIAL_A "01P00A000000001"
#define SERIAL_B "01P00A000000002"

static const uint8_t MAC_A[6] = {0x18, 0x8B, 0x0E, 0x00, 0x00, 0x01};
static const uint8_t MAC_SELF[6] = {0x18, 0x8B, 0x0E, 0x00, 0x00, 0xAA};

/* Index of the TLV with the given id in a packet body, or 0 when absent. */
static size_t find_tlv(const uint8_t *buf, size_t len, uint8_t id)
{
    size_t o = PD_RELAY_HDR_LEN;
    while (o + 2 <= len) {
        size_t size = 2u + buf[o + 1];
        if (buf[o] == id) {
            return o;
        }
        o += size;
    }
    return 0;
}

/* Encodes one sample SNAPSHOT packet with the values that the codec tests compare. */
static size_t sample_packet(uint8_t *pkt, size_t cap, int64_t now_us)
{
    pd_relay_rank_t self = {.rev = 1};
    pd_printer_snapshot_t s;
    memcpy(self.mac, MAC_A, sizeof(self.mac));
    memset(&s, 0, sizeof(s));
    s.link = PD_LINK_LIVE;
    s.phase = PD_PHASE_PRINTING;
    s.progress = 47;
    s.fan = 30;
    s.remaining_min = 83;
    s.layer = 112;
    s.total_layers = 240;
    s.nozzle = NAN;
    s.nozzle_target = 220.0f;
    s.bed = 60.0f;
    s.bed_target = 60.0f;
    s.stage = 2;
    s.error = false;
    s.warning = true;
    s.print_error = 0;
    snprintf(s.job, sizeof(s.job), "x.3mf");
    s.job_gen = 9;
    s.last_report_us = now_us - 5000000;
    return pd_relay_encode(pkt, cap, PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, NULL, now_us);
}

/* Checks that a decoded packet still holds the values of sample_packet(). */
static void check_sample(const pd_printer_snapshot_t *s, uint32_t peer_job_gen, int64_t now_us)
{
    CHECK(s->link == PD_LINK_LIVE);
    CHECK(s->phase == PD_PHASE_PRINTING);
    CHECK(s->progress == 47);
    CHECK(s->fan == 30);
    CHECK(s->remaining_min == 83);
    CHECK(s->layer == 112);
    CHECK(s->total_layers == 240);
    CHECK(isnan(s->nozzle));
    CHECK(s->nozzle_target == 220.0f);
    CHECK(s->bed == 60.0f);
    CHECK(s->bed_target == 60.0f);
    CHECK(s->stage == 2);
    CHECK(!s->error && s->warning);
    CHECK(s->print_error == 0);
    CHECK(strcmp(s->job, "x.3mf") == 0);
    CHECK(peer_job_gen == 9);
    CHECK(s->last_report_us == now_us - 5000000);
}

static void test_codec(void)
{
    /* Realistic time so the age stays above the one-microsecond floor. */
    const int64_t now = 100000000LL;
    uint8_t pkt[PD_RELAY_MAX_PKT];
    pd_printer_snapshot_t s;
    uint32_t gen = 0;
    size_t len = sample_packet(pkt, sizeof(pkt), now);
    CHECK(len > PD_RELAY_HDR_LEN && len <= 179);
    CHECK(pd_relay_decode_snapshot(pkt, len, now, &s, &gen));
    check_sample(&s, gen, now);

    /* Header fields of the same packet. */
    pd_relay_hdr_t h;
    CHECK(pd_relay_decode_hdr(pkt, len, &h));
    CHECK(h.type == PD_RELAY_T_SNAPSHOT && h.from.rev == 1);
    CHECK(memcmp(h.from.mac, MAC_A, 6) == 0);
    CHECK(strcmp(h.serial, SERIAL_A) == 0);

    /* An unknown field from a newer relay is skipped, and the rest stays intact. */
    uint8_t with_unknown[PD_RELAY_MAX_PKT + 8];
    size_t age_at = find_tlv(pkt, len, 17);
    CHECK(age_at != 0 && age_at + 4 == len);
    memcpy(with_unknown, pkt, age_at);
    with_unknown[age_at] = 200;
    with_unknown[age_at + 1] = 3;
    with_unknown[age_at + 2] = 0xDE;
    with_unknown[age_at + 3] = 0xAD;
    with_unknown[age_at + 4] = 0xBE;
    memcpy(with_unknown + age_at + 5, pkt + age_at, 4);
    CHECK(pd_relay_decode_snapshot(with_unknown, len + 5, now, &s, &gen));
    check_sample(&s, gen, now);

    /* A missing FAN field means unknown. */
    uint8_t no_fan[PD_RELAY_MAX_PKT];
    size_t fan_at = find_tlv(pkt, len, 4);
    CHECK(fan_at != 0);
    memcpy(no_fan, pkt, fan_at);
    memcpy(no_fan + fan_at, pkt + fan_at + 3, len - fan_at - 3);
    CHECK(pd_relay_decode_snapshot(no_fan, len - 3, now, &s, &gen));
    CHECK(s.fan == -1);
    CHECK(s.phase == PD_PHASE_PRINTING && s.progress == 47 && s.layer == 112);
    CHECK(s.last_report_us == now - 5000000);

    /* A packet without AGE_S (docs/API.md: field 17, always the last one) decodes with no report time. */
    uint8_t no_age[PD_RELAY_MAX_PKT];
    memcpy(no_age, pkt, age_at);
    CHECK(pd_relay_decode_snapshot(no_age, age_at, now, &s, &gen));
    CHECK(s.last_report_us == 0);
    CHECK(s.phase == PD_PHASE_PRINTING && s.progress == 47 && s.layer == 112);

    /* A short buffer is refused by the encoder. */
    CHECK(pd_relay_encode(pkt, PD_RELAY_HDR_LEN, PD_RELAY_T_SNAPSHOT, SERIAL_A, &(pd_relay_rank_t){.rev = 1},
                          &s, NULL, now) == 0);
}

static void test_codec_rejects(void)
{
    const int64_t now = 100000000LL;
    uint8_t pkt[PD_RELAY_MAX_PKT];
    pd_printer_snapshot_t s;
    uint32_t gen = 0;
    size_t len = sample_packet(pkt, sizeof(pkt), now);
    pd_relay_hdr_t h;

    /* Wrong magic. */
    pkt[0] = 'X';
    CHECK(!pd_relay_decode_hdr(pkt, len, &h));
    pkt[0] = 'P';
    CHECK(pd_relay_decode_hdr(pkt, len, &h));

    /* Another major version. */
    pkt[4] = 2;
    CHECK(!pd_relay_decode_hdr(pkt, len, &h));
    pkt[4] = PD_RELAY_PROTO_MAJOR;

    /* Unknown type. */
    pkt[6] = 9;
    CHECK(!pd_relay_decode_hdr(pkt, len, &h));
    pkt[6] = PD_RELAY_T_SNAPSHOT;

    /* A serial field with no terminator, then an empty one. */
    memset(pkt + 7, 'A', PD_LEN_SERIAL);
    CHECK(!pd_relay_decode_hdr(pkt, len, &h));
    pkt[7] = 0;
    CHECK(!pd_relay_decode_hdr(pkt, len, &h));
    memcpy(pkt + 7, SERIAL_A, strlen(SERIAL_A) + 1);

    /* A TLV that runs past the end. */
    size_t age_at = find_tlv(pkt, len, 17);
    pkt[age_at + 1] = 200;
    CHECK(!pd_relay_decode_snapshot(pkt, len, now, &s, &gen));
    pkt[age_at + 1] = 2;

    /* A one-byte TLV header at the very end. */
    pkt[len] = 17;
    CHECK(!pd_relay_decode_snapshot(pkt, len + 1, now, &s, &gen));

    /* LINK above the enum range. */
    size_t link_at = find_tlv(pkt, len, 1);
    CHECK(link_at != 0);
    pkt[link_at + 2] = 9;
    CHECK(!pd_relay_decode_snapshot(pkt, len, now, &s, &gen));
    pkt[link_at + 2] = PD_LINK_LIVE;

    /* A known field with the wrong length. */
    size_t prog_at = find_tlv(pkt, len, 3);
    CHECK(prog_at != 0);
    pkt[prog_at + 1] = 2;
    CHECK(!pd_relay_decode_snapshot(pkt, len, now, &s, &gen));
    pkt[prog_at + 1] = 1;

    /*
     * A job name of 63 bytes fits and one of 64 does not. Both fields are complete and framed, so the job length guard
     * decides, not the packet bounds check that a longer field on the same packet would trip first.
     */
    uint8_t long_job[PD_RELAY_MAX_PKT];
    memcpy(long_job, pkt, PD_RELAY_HDR_LEN);
    long_job[PD_RELAY_HDR_LEN] = 1;
    long_job[PD_RELAY_HDR_LEN + 1] = 1;
    long_job[PD_RELAY_HDR_LEN + 2] = PD_LINK_LIVE;
    size_t job_at = PD_RELAY_HDR_LEN + 3;
    long_job[job_at] = 16;
    long_job[job_at + 1] = 63;
    memset(long_job + job_at + 2, 'j', 63);
    CHECK(pd_relay_decode_snapshot(long_job, job_at + 2 + 63, now, &s, &gen));
    CHECK(strlen(s.job) == 63);
    long_job[job_at + 1] = 64;
    long_job[job_at + 2 + 63] = 'j';
    CHECK(!pd_relay_decode_snapshot(long_job, job_at + 2 + 64, now, &s, &gen));

    /* A packet without LINK. */
    uint8_t no_link[PD_RELAY_MAX_PKT];
    memcpy(no_link, pkt, link_at);
    memcpy(no_link + link_at, pkt + link_at + 3, len - link_at - 3);
    CHECK(!pd_relay_decode_snapshot(no_link, len - 3, now, &s, &gen));
}

/* Runs the role logic of one device with no peers until it reports DIRECT, or returns false. */
static bool run_to_direct(pd_relay_logic_t *rl, int64_t *now_us)
{
    for (int i = 0; i < 100; i++) {
        pd_rl_config(rl, true, SERIAL_A, false, *now_us, 0);
        pd_rl_tick(rl, *now_us, PD_LINK_LIVE, false);
        *now_us += 100000;
        if (rl->role == PD_RELAY_DIRECT) {
            return true;
        }
    }
    return false;
}

static void test_serial_filter(void)
{
    int64_t now = 1000000;
    pd_relay_logic_t rl;
    pd_rl_init(&rl, MAC_SELF, PD_RELAY_PROTO_REV);
    CHECK(run_to_direct(&rl, &now));
    CHECK(rl.role == PD_RELAY_DIRECT);

    /* A packet from another printer is ignored, even from a much newer device. */
    pd_relay_hdr_t h = {.type = PD_RELAY_T_CLAIM, .from = {.rev = 255}, .serial = SERIAL_B};
    memcpy(h.from.mac, MAC_A, sizeof(h.from.mac));
    bool new_job = true;
    CHECK(pd_rl_heard(&rl, &h, 0, 0, now, &new_job) == PD_RELAY_HEARD_IGNORED);
    CHECK(rl.role == PD_RELAY_DIRECT && !new_job);

    h.type = PD_RELAY_T_SNAPSHOT;
    CHECK(pd_rl_heard(&rl, &h, 0, 0, now, &new_job) == PD_RELAY_HEARD_IGNORED);
    CHECK(rl.role == PD_RELAY_DIRECT);

    /* A lowercase copy of the bound serial is accepted. */
    snprintf(h.serial, sizeof(h.serial), "01p00a000000001");
    CHECK(pd_rl_heard(&rl, &h, 0x0A000001, 3, now, &new_job) == PD_RELAY_HEARD_RECORDED);
    CHECK(rl.role == PD_RELAY_DIRECT);

    /* The same serial from a follower role applies. */
    pd_relay_logic_t f;
    pd_rl_init(&f, MAC_SELF, PD_RELAY_PROTO_REV);
    pd_rl_config(&f, true, SERIAL_A, false, now, 0);
    f.role = PD_RELAY_FOLLOW;
    CHECK(pd_rl_heard(&f, &h, 0x0A000001, 3, now, &new_job) == PD_RELAY_HEARD_APPLY);
    CHECK(!new_job && f.snap_valid && f.snap_job_gen == 3);

    /* A second snapshot from the same sender reports the new job. */
    CHECK(pd_rl_heard(&f, &h, 0x0A000001, 4, now + 100000, &new_job) == PD_RELAY_HEARD_APPLY);
    CHECK(new_job);

    /* A packet from this device itself is ignored. */
    h.from.rev = PD_RELAY_PROTO_REV;
    memcpy(h.from.mac, MAC_SELF, sizeof(h.from.mac));
    CHECK(pd_rl_heard(&f, &h, 0x0A000001, 5, now + 200000, &new_job) == PD_RELAY_HEARD_IGNORED);

    /* A packet while unbound is ignored. */
    pd_rl_config(&f, false, SERIAL_A, false, now + 300000, 0);
    CHECK(pd_rl_heard(&f, &h, 0, 0, now + 300000, &new_job) == PD_RELAY_HEARD_IGNORED);
}

/* ---- Simulation bus ---- */

#define STEP_US 100000
#define MAX_NODES 8

/* One simulated Panda device. */
typedef struct {
    uint8_t mac[6];
    char serial[PD_LEN_SERIAL];
    pd_relay_logic_t rl;
    bool gone;            /* Removed from the network. */
    int64_t direct_since; /* Time it became DIRECT, 0 when not direct. */
    pd_link_t link;       /* Link of its own Bambu connection. */
    pd_link_t forced;     /* Link forced by the test, OFF when none. */
    uint32_t job_gen;     /* Its job counter, constant in these runs. */
    int8_t rssi;          /* Its smoothed RSSI as the task would pass it, -128 when unknown. */
} node_t;

/* One packet waiting for the next step. */
typedef struct {
    int from;
    pd_relay_hdr_t hdr;
    uint32_t job_gen;
} pkt_t;

/* The simulated network. */
typedef struct {
    node_t n[MAX_NODES];
    int count;
    char serials[2][PD_LEN_SERIAL];
    int nser;                  /* Distinct serials in use. */
    pkt_t cur[MAX_NODES];      /* Packets sent in the current step. */
    int ncur;
    pkt_t prev[MAX_NODES];     /* Packets sent in the previous step. */
    int nprev;
    int overlap[2];            /* Consecutive steps with two DIRECT devices per serial. */
    int max_overlap;           /* Allowed overlap in steps. */
    uint32_t rnd;              /* Loss generator state, 0 disables loss. */
} sim_t;

/* Returns true when the packet is dropped by the simulated loss. */
static bool loss(sim_t *s)
{
    if (s->rnd == 0) {
        return false;
    }
    s->rnd ^= s->rnd << 13;
    s->rnd ^= s->rnd >> 17;
    s->rnd ^= s->rnd << 5;
    return (s->rnd % 100) < 20;
}

/* Adds one device with the given serial, revision, MAC last byte, and job counter. */
static void sim_add(sim_t *s, const char *serial, uint8_t rev, uint8_t mac_last)
{
    node_t *n = &s->n[s->count];
    memset(n, 0, sizeof(*n));
    memset(n->mac, 0, sizeof(n->mac));
    n->mac[0] = 0x18;
    n->mac[5] = mac_last;
    snprintf(n->serial, sizeof(n->serial), "%s", serial);
    pd_rl_init(&n->rl, n->mac, rev);
    n->link = PD_LINK_OFF;
    n->job_gen = 1;
    n->rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
    /* Remember a serial that the simulation has not seen yet. */
    bool known = false;
    for (int k = 0; k < s->nser; k++) {
        if (strcmp(s->serials[k], serial) == 0) {
            known = true;
        }
    }
    if (!known) {
        snprintf(s->serials[s->nser], sizeof(s->serials[0]), "%s", serial);
        s->nser++;
    }
    s->count++;
}

/* Delivers the previous step's packets and collects the sends of this step. */
static void sim_step(sim_t *s, int64_t now)
{
    /* Deliver the previous step. */
    for (int p = 0; p < s->nprev; p++) {
        for (int i = 0; i < s->count; i++) {
            node_t *n = &s->n[i];
            bool new_job = false;
            pd_relay_heard_t r;
            if (n->gone || i == s->prev[p].from) {
                continue;
            }
            r = pd_rl_heard(&n->rl, &s->prev[p].hdr, 0x0A000000u | (uint32_t)i, s->prev[p].job_gen, now, &new_job);
            if (strcasecmp(s->prev[p].hdr.serial, n->serial) != 0) {
                CHECK(r == PD_RELAY_HEARD_IGNORED);
            }
        }
    }
    s->nprev = 0;

    /* Overlap rule: at most max_overlap steps with two DIRECT devices for one serial. */
    for (int k = 0; k < s->nser; k++) {
        int direct = 0;
        for (int i = 0; i < s->count; i++) {
            if (!s->n[i].gone && strcmp(s->n[i].serial, s->serials[k]) == 0 && s->n[i].rl.role == PD_RELAY_DIRECT) {
                direct++;
            }
        }
        s->overlap[k] = direct > 1 ? s->overlap[k] + 1 : 0;
        CHECK(s->overlap[k] <= s->max_overlap);
    }

    /* Run the role rules and collect what each device sends. */
    for (int i = 0; i < s->count; i++) {
        node_t *n = &s->n[i];
        if (n->gone) {
            continue;
        }
        pd_rl_config(&n->rl, true, n->serial, false, now, 0);
        pd_rl_set_rssi(&n->rl, n->rssi, now);
        if (n->rl.role != PD_RELAY_DIRECT) {
            n->direct_since = 0;
            n->link = PD_LINK_OFF;
        } else if (n->direct_since == 0) {
            n->direct_since = now;
            n->link = PD_LINK_CONNECTING;
        } else if (now - n->direct_since >= 1000000) {
            n->link = PD_LINK_LIVE;
        }
        if (n->forced != PD_LINK_OFF && n->rl.role == PD_RELAY_DIRECT) {
            n->link = n->forced;
        }
        pd_relay_send_t send = pd_rl_tick(&n->rl, now, n->link, false);
        if (send == PD_RELAY_SEND_NONE || loss(s)) {
            continue;
        }
        pkt_t *p = &s->cur[s->ncur++];
        memset(p, 0, sizeof(*p));
        p->from = i;
        p->hdr.type = send == PD_RELAY_SEND_CLAIM ? PD_RELAY_T_CLAIM : PD_RELAY_T_SNAPSHOT;
        p->hdr.from = n->rl.self;
        if (send == PD_RELAY_SEND_CLAIM) {
            /* The marker and the frozen score that the glue would put into field 19. */
            pd_rl_claim_elect(&n->rl, &p->hdr.elect);
        } else {
            p->hdr.elect.incumbent = true;
            p->hdr.elect.rssi = n->rl.self.rssi;
        }
        memcpy(p->hdr.serial, n->serial, sizeof(p->hdr.serial));
        p->job_gen = n->job_gen;
    }
    memcpy(s->prev, s->cur, sizeof(s->cur[0]) * (size_t)s->ncur);
    s->nprev = s->ncur;
    s->ncur = 0;
}

/* Runs the simulation from now to until, one 100 ms step at a time. */
static void sim_run(sim_t *s, int64_t *now, int64_t until)
{
    while (*now < until) {
        sim_step(s, *now);
        *now += STEP_US;
    }
}

/* Returns the number of DIRECT devices for one serial. */
static int sim_direct(const sim_t *s, const char *serial)
{
    int n = 0;
    for (int i = 0; i < s->count; i++) {
        if (!s->n[i].gone && strcmp(s->n[i].serial, serial) == 0 && s->n[i].rl.role == PD_RELAY_DIRECT) {
            n++;
        }
    }
    return n;
}

/* Returns the index of the single DIRECT device for one serial, or -1. */
static int sim_direct_idx(const sim_t *s, const char *serial)
{
    for (int i = 0; i < s->count; i++) {
        if (!s->n[i].gone && strcmp(s->n[i].serial, serial) == 0 && s->n[i].rl.role == PD_RELAY_DIRECT) {
            return i;
        }
    }
    return -1;
}

static void sim_init(sim_t *s, int max_overlap)
{
    memset(s, 0, sizeof(*s));
    s->max_overlap = max_overlap;
}

static void test_sim_two_printers(void)
{
    sim_t s;
    int64_t now = 1000000;
    sim_init(&s, 10);
    /* Printer A: revisions 1, 2, 1 with MACs 0x10, 0x11, 0x12; node 1 ranks best by the candidate order. */
    sim_add(&s, SERIAL_A, 1, 0x10);
    sim_add(&s, SERIAL_A, 2, 0x11);
    sim_add(&s, SERIAL_A, 1, 0x12);
    /* Printer B: revisions 1, 1, 3; node 5 ranks best. */
    sim_add(&s, SERIAL_B, 1, 0x20);
    sim_add(&s, SERIAL_B, 1, 0x21);
    sim_add(&s, SERIAL_B, 3, 0x22);
    sim_run(&s, &now, now + 12000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 1);
    CHECK(sim_direct(&s, SERIAL_B) == 1 && sim_direct_idx(&s, SERIAL_B) == 5);
    CHECK(s.n[0].rl.role == PD_RELAY_FOLLOW && s.n[2].rl.role == PD_RELAY_FOLLOW);

    /* Remove the DIRECT device of printer A: the best remaining device takes over after the 10 s peer timeout. */
    s.n[1].gone = true;
    sim_run(&s, &now, now + 20000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0);

    /* Add a device with a higher revision: the working relay keeps the connection, and the newcomer follows. */
    int newcomer = s.count;
    sim_add(&s, SERIAL_A, 5, 0x30);
    sim_run(&s, &now, now + 15000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0);
    CHECK(s.n[newcomer].rl.role == PD_RELAY_FOLLOW);
    CHECK(sim_direct(&s, SERIAL_B) == 1);
}

static void test_sim_auth_failed(void)
{
    sim_t s;
    int64_t now = 1000000;
    sim_init(&s, 10);
    sim_add(&s, SERIAL_A, 1, 0x10);
    sim_add(&s, SERIAL_A, 1, 0x11);
    sim_add(&s, SERIAL_A, 1, 0x12);
    sim_run(&s, &now, now + 10000000);
    /* The lowest MAC holds the connection. */
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0);

    /* The printer rejects its access code: it stands back and never claims again. */
    s.n[0].forced = PD_LINK_AUTH_FAILED;
    sim_step(&s, now);
    CHECK(s.n[0].rl.role == PD_RELAY_FOLLOW && s.n[0].rl.auth_lock);
    s.n[0].forced = PD_LINK_OFF;
    sim_run(&s, &now, now + 20000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 1);
    sim_run(&s, &now, now + 60000000);
    CHECK(s.n[0].rl.role != PD_RELAY_DIRECT && s.n[0].rl.auth_lock);

    /* A retried access code clears the lock. The working relay keeps the role: a lower MAC alone
     * never takes over a working relay. */
    pd_rl_config(&s.n[0].rl, true, SERIAL_A, true, now, 0);
    CHECK(!s.n[0].rl.auth_lock);
    sim_run(&s, &now, now + 15000000);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 1);
    CHECK(s.n[0].rl.role == PD_RELAY_FOLLOW);

    /* When the relay disappears, the unlocked device is again the best by MAC and takes over. */
    s.n[1].gone = true;
    sim_run(&s, &now, now + 15000000);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0);
}

static void test_sim_loss(void)
{
    sim_t s;
    int64_t now = 1000000;
    sim_init(&s, 20);
    s.rnd = 0x12345678u;
    sim_add(&s, SERIAL_A, 1, 0x10);
    sim_add(&s, SERIAL_A, 1, 0x11);
    sim_add(&s, SERIAL_A, 1, 0x12);
    for (int window = 1; window <= 8; window++) {
        sim_run(&s, &now, now + 15000000);
        /* At 60 s the relay is removed; the windows after it prove the takeover. */
        if (window == 4) {
            int relay = sim_direct_idx(&s, SERIAL_A);
            CHECK(relay >= 0);
            s.n[relay].gone = true;
        } else if (window != 4) {
            CHECK(sim_direct(&s, SERIAL_A) == 1);
        }
    }
    CHECK(sim_direct(&s, SERIAL_A) == 1);
}

/* ---- RSSI and ELECT codec ---- */

/* Contract: field 18 RSSI (int8 dBm) rides in every packet type: before AGE_S in a SNAPSHOT, after the
 * header in CLAIM and REQUEST_FULL. A CLAIM then has field 19 (flags, election RSSI); SNAPSHOT and
 * REQUEST_FULL never carry it. A revision 3 CLAIM without exactly one 2-byte field 19 is rejected;
 * a revision 1 or 2 CLAIM decodes as non-incumbent with its field 18 as election RSSI; a SNAPSHOT
 * decodes as incumbent; a malformed field 18 rejects a SNAPSHOT but never a CLAIM by itself. Defect
 * caught: RSSI or ELECT lost, misplaced, or accepted when malformed, AGE_S moved, or legacy
 * CLAIMs dropped. No stronger test exists: the packets are the only interface between devices, so a
 * byte-level test is the strongest one. */
static void test_codec_rssi(void)
{
    const int64_t now = 100000000LL;
    pd_relay_rank_t self = {.rev = PD_RELAY_PROTO_REV, .rssi = -67};
    uint8_t pkt[PD_RELAY_MAX_PKT];
    pd_relay_hdr_t h;
    pd_printer_snapshot_t s;
    uint32_t gen = 0;
    memcpy(self.mac, MAC_A, sizeof(self.mac));
    CHECK(PD_RELAY_PROTO_REV == 4 && PD_RELAY_MATERIAL_MIN_REV == 4 && PD_RELAY_PROTO_MAJOR == 1 &&
          PD_RELAY_TLV_ELECT == 19 && PD_RELAY_TLV_MATERIAL == 20);

    /* REQUEST_FULL: header plus exactly the RSSI field, and never field 19, whatever elect says. */
    pd_relay_elect_t inc = {.incumbent = true, .rssi = -72};
    size_t len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_REQUEST_FULL, SERIAL_A, &self, NULL, &inc, now);
    CHECK(len == PD_RELAY_HDR_LEN + 3);
    CHECK(pkt[PD_RELAY_HDR_LEN] == 18 && pkt[PD_RELAY_HDR_LEN + 1] == 1);
    CHECK((int8_t)pkt[PD_RELAY_HDR_LEN + 2] == -67);
    CHECK(find_tlv(pkt, len, 19) == 0);
    CHECK(pd_relay_decode_hdr(pkt, len, &h));
    CHECK(h.type == PD_RELAY_T_REQUEST_FULL && h.from.rssi == -67 && h.from.rev == PD_RELAY_PROTO_REV);
    CHECK(!h.elect.incumbent);
    CHECK(pd_relay_encode(pkt, PD_RELAY_HDR_LEN + 2, PD_RELAY_T_REQUEST_FULL, SERIAL_A, &self, NULL, NULL, now) == 0);

    /* CLAIM: field 18, then field 19 with the incumbent bit and the election RSSI. */
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_CLAIM, SERIAL_A, &self, NULL, &inc, now);
    CHECK(len == PD_RELAY_HDR_LEN + 3 + 4);
    CHECK(pkt[PD_RELAY_HDR_LEN] == 18 && pkt[PD_RELAY_HDR_LEN + 1] == 1);
    CHECK((int8_t)pkt[PD_RELAY_HDR_LEN + 2] == -67);
    CHECK(pkt[PD_RELAY_HDR_LEN + 3] == 19 && pkt[PD_RELAY_HDR_LEN + 4] == 2);
    CHECK(pkt[PD_RELAY_HDR_LEN + 5] == 1 && (int8_t)pkt[PD_RELAY_HDR_LEN + 6] == -72);
    CHECK(pd_relay_decode_hdr(pkt, len, &h));
    CHECK(h.type == PD_RELAY_T_CLAIM && h.from.rssi == -67 && h.from.rev == PD_RELAY_PROTO_REV);
    CHECK(h.elect.incumbent && h.elect.rssi == -72);
    CHECK(pd_relay_encode(pkt, len - 1, PD_RELAY_T_CLAIM, SERIAL_A, &self, NULL, &inc, now) == 0);

    /* Flag bit 0 only: other bits are ignored on receive. */
    pkt[PD_RELAY_HDR_LEN + 5] = 0xFE;
    CHECK(pd_relay_decode_hdr(pkt, len, &h) && !h.elect.incumbent && h.elect.rssi == -72);
    pkt[PD_RELAY_HDR_LEN + 5] = 0xFF;
    CHECK(pd_relay_decode_hdr(pkt, len, &h) && h.elect.incumbent);

    /* A non-incumbent CLAIM sends flags 0. */
    inc.incumbent = false;
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_CLAIM, SERIAL_A, &self, NULL, &inc, now);
    CHECK(pkt[PD_RELAY_HDR_LEN + 5] == 0);
    CHECK(pd_relay_decode_hdr(pkt, len, &h) && !h.elect.incumbent && h.elect.rssi == -72);

    /* Unknown (-128) survives the round trip, in field 18 and in field 19. */
    inc.rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
    pd_relay_rank_t blind = self;
    blind.rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_CLAIM, SERIAL_A, &blind, NULL, &inc, now);
    CHECK(pd_relay_decode_hdr(pkt, len, &h) && h.from.rssi == -128 && h.elect.rssi == -128);

    /* A revision 3 CLAIM needs exactly one 2-byte field 19. */
    inc.rssi = -72;
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_CLAIM, SERIAL_A, &self, NULL, &inc, now);
    CHECK(!pd_relay_decode_hdr(pkt, PD_RELAY_HDR_LEN, &h));
    CHECK(!pd_relay_decode_hdr(pkt, PD_RELAY_HDR_LEN + 3, &h));
    uint8_t bad[PD_RELAY_MAX_PKT];
    /* A duplicate field 19. */
    memcpy(bad, pkt, len);
    memcpy(bad + len, pkt + len - 4, 4);
    CHECK(!pd_relay_decode_hdr(bad, len + 4, &h));
    /* Field 19 of one byte, of three bytes, and cut short. */
    memcpy(bad, pkt, len);
    bad[PD_RELAY_HDR_LEN + 4] = 1;
    CHECK(!pd_relay_decode_hdr(bad, len - 1, &h));
    bad[PD_RELAY_HDR_LEN + 4] = 3;
    bad[len] = 0;
    CHECK(!pd_relay_decode_hdr(bad, len + 1, &h));
    CHECK(!pd_relay_decode_hdr(pkt, len - 1, &h));

    /* A revision 1 or 2 CLAIM has no field 19: non-incumbent, field 18 is its election RSSI. */
    memcpy(bad, pkt, PD_RELAY_HDR_LEN + 3);
    bad[5] = 2;
    CHECK(pd_relay_decode_hdr(bad, PD_RELAY_HDR_LEN + 3, &h));
    CHECK(h.from.rev == 2 && !h.elect.incumbent && h.elect.rssi == -67 && h.from.rssi == -67);
    bad[5] = 1;
    CHECK(pd_relay_decode_hdr(bad, PD_RELAY_HDR_LEN, &h));
    CHECK(h.from.rev == 1 && h.from.rssi == -128 && !h.elect.incumbent && h.elect.rssi == -128);

    /* SNAPSHOT: RSSI just before AGE_S, AGE_S last, no field 19, every other field intact. */
    pd_printer_snapshot_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.link = PD_LINK_LIVE;
    snap.phase = PD_PHASE_PRINTING;
    snap.progress = 47;
    snap.fan = 30;
    snap.remaining_min = 83;
    snap.layer = 112;
    snap.total_layers = 240;
    snap.nozzle = NAN;
    snap.nozzle_target = 220.0f;
    snap.bed = 60.0f;
    snap.bed_target = 60.0f;
    snap.stage = 2;
    snap.warning = true;
    snprintf(snap.job, sizeof(snap.job), "x.3mf");
    snap.job_gen = 9;
    snap.last_report_us = now - 5000000;
    inc.incumbent = true;
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &snap, &inc, now);
    size_t rssi_at = find_tlv(pkt, len, 18);
    size_t age_at = find_tlv(pkt, len, 17);
    CHECK(rssi_at != 0 && age_at != 0 && find_tlv(pkt, len, 19) == 0);
    CHECK(rssi_at + 3 == age_at && age_at + 4 == len);
    CHECK(pkt[rssi_at + 1] == 1 && (int8_t)pkt[rssi_at + 2] == -67);
    CHECK(pd_relay_decode_hdr(pkt, len, &h) && h.from.rssi == -67);
    CHECK(h.type == PD_RELAY_T_SNAPSHOT && h.elect.incumbent);
    CHECK(pd_relay_decode_snapshot(pkt, len, now, &s, &gen));
    check_sample(&s, gen, now);
    CHECK(pd_relay_encode(pkt, len - 1, PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &snap, NULL, now) == 0);

    /* A SNAPSHOT without field 18 (a revision-1 relay) decodes with unknown RSSI. */
    self.rssi = -50;
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &snap, NULL, now);
    uint8_t old[PD_RELAY_MAX_PKT];
    rssi_at = find_tlv(pkt, len, 18);
    memcpy(old, pkt, rssi_at);
    memcpy(old + rssi_at, pkt + rssi_at + 3, len - rssi_at - 3);
    CHECK(pd_relay_decode_hdr(old, len - 3, &h) && h.from.rssi == -128);
    CHECK(pd_relay_decode_snapshot(old, len - 3, now, &s, &gen));

    /* A malformed field 18 (length 2) rejects a SNAPSHOT but not a CLAIM that has a valid field 19. */
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &snap, NULL, now);
    rssi_at = find_tlv(pkt, len, 18);
    memcpy(bad, pkt, rssi_at);
    bad[rssi_at] = 18;
    bad[rssi_at + 1] = 2;
    bad[rssi_at + 2] = 0xC4;
    bad[rssi_at + 3] = 0x00;
    memcpy(bad + rssi_at + 4, pkt + rssi_at + 3, len - rssi_at - 3);
    CHECK(pd_relay_decode_hdr(bad, len + 1, &h) && h.from.rssi == -128);
    CHECK(!pd_relay_decode_snapshot(bad, len + 1, now, &s, &gen));
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_CLAIM, SERIAL_A, &self, NULL, &inc, now);
    memcpy(bad, pkt, PD_RELAY_HDR_LEN);
    {
        /* Body: field 18 with two bytes, then a valid field 19. */
        const uint8_t body[] = {18, 2, 0xC4, 0x00, 19, 2, 0x01, 0xB8};
        memcpy(bad + PD_RELAY_HDR_LEN, body, sizeof(body));
    }
    CHECK(pd_relay_decode_hdr(bad, PD_RELAY_HDR_LEN + 8, &h));
    CHECK(h.type == PD_RELAY_T_CLAIM && h.from.rssi == -128 && h.elect.incumbent && h.elect.rssi == -72);
    /* A field 18 that claims more bytes than the packet holds is also unknown, not an error, on a legacy CLAIM. */
    bad[PD_RELAY_HDR_LEN + 1] = 9;
    bad[5] = 2;
    CHECK(pd_relay_decode_hdr(bad, PD_RELAY_HDR_LEN + 8, &h) && h.from.rssi == -128 && !h.elect.incumbent);
}

/* Contract: candidate order C is revision, then frozen election RSSI (unknown lowest), then lower
 * MAC; incumbent order I is revision, then lower MAC, and RSSI never takes part. Both comparators are
 * antisymmetric and equal only for equal keys. The inputs of C are frozen election scores. Defect
 * caught: RSSI ignored in C, unknown treated as 0 dBm (the best value), a tie that compares unequal,
 * or RSSI leaking into I. This case is the only test of the revision, unknown-RSSI, and equal-key
 * branches; test_three_device_order checks only transitivity across distinct RSSI and MAC values, and
 * the election tests reach the orders through timers and would hide a wrong tie-break. */
static void test_rank_rssi(void)
{
    pd_relay_rank_t a = {.rev = 2, .rssi = -60, .mac = {0, 0, 0, 0, 0, 9}};
    pd_relay_rank_t b = {.rev = 2, .rssi = -61, .mac = {0, 0, 0, 0, 0, 1}};
    pd_relay_rank_t unk = {.rev = 2, .rssi = -128, .mac = {0, 0, 0, 0, 0, 1}};
    pd_relay_rank_t old = {.rev = 1, .rssi = -30, .mac = {0, 0, 0, 0, 0, 1}};
    pd_relay_rank_t a2 = a;
    a2.mac[5] = 3;
    CHECK(pd_relay_rank_cmp(&a, &b) > 0 && pd_relay_rank_cmp(&b, &a) < 0);
    CHECK(pd_relay_rank_cmp(&b, &unk) > 0 && pd_relay_rank_cmp(&unk, &b) < 0);
    CHECK(pd_relay_rank_cmp(&a, &old) > 0 && pd_relay_rank_cmp(&old, &a) < 0);
    CHECK(pd_relay_rank_cmp(&a2, &a) > 0 && pd_relay_rank_cmp(&a, &a2) < 0);
    CHECK(pd_relay_rank_cmp(&a, &a) == 0);
    /* Order I ignores the RSSI: the lower MAC wins although its RSSI is worse; a revision still dominates. */
    CHECK(pd_relay_incumbent_cmp(&b, &a) > 0 && pd_relay_incumbent_cmp(&a, &b) < 0);
    CHECK(pd_relay_incumbent_cmp(&b, &unk) == 0);
    CHECK(pd_relay_incumbent_cmp(&a, &old) > 0 && pd_relay_incumbent_cmp(&old, &a) < 0);
}

/* ---- Follower harness: one device against a scripted relay ---- */

/* Sends a packet from a scripted peer into the logic and returns the heard result. A SNAPSHOT is
 * incumbent evidence; a CLAIM sent here is a non-incumbent candidate with election RSSI = rssi. */
static pd_relay_heard_t feed(pd_relay_logic_t *rl, pd_relay_type_t type, uint8_t mac_last, uint8_t rev, int8_t rssi,
                             int64_t now)
{
    pd_relay_hdr_t h;
    bool new_job;
    memset(&h, 0, sizeof(h));
    h.type = type;
    h.from.rev = rev;
    h.from.rssi = rssi;
    h.elect.incumbent = type == PD_RELAY_T_SNAPSHOT;
    h.elect.rssi = rssi;
    memcpy(h.from.mac, MAC_SELF, sizeof(h.from.mac));
    h.from.mac[5] = mac_last;
    snprintf(h.serial, sizeof(h.serial), "%s", SERIAL_A);
    return pd_rl_heard(rl, &h, 0x0A000001u, 1, now, &new_job);
}

/* Sends a CLAIM from a scripted peer with its current RSSI, its frozen election RSSI, and the incumbent marker. */
static pd_relay_heard_t feed_claim(pd_relay_logic_t *rl, uint8_t mac_last, uint8_t rev, int8_t cur, int8_t elect,
                                   bool incumbent, int64_t now)
{
    pd_relay_hdr_t h;
    bool new_job;
    memset(&h, 0, sizeof(h));
    h.type = PD_RELAY_T_CLAIM;
    h.from.rev = rev;
    h.from.rssi = cur;
    h.elect.incumbent = incumbent;
    h.elect.rssi = elect;
    memcpy(h.from.mac, MAC_SELF, sizeof(h.from.mac));
    h.from.mac[5] = mac_last;
    snprintf(h.serial, sizeof(h.serial), "%s", SERIAL_A);
    return pd_rl_heard(rl, &h, 0x0A000000u | mac_last, 1, now, &new_job);
}

/* Follower under test and its scripted relay. The hold is counted between samples, so n samples
 * one second apart hold for n-1 seconds. */
typedef struct {
    pd_relay_logic_t rl;
    int64_t now;
    int8_t relay_rssi;
    uint8_t relay_rev;
    int8_t self_rssi;
    bool claimed;      /* The device reached CLAIM at least once. */
} fol_t;

/* Starts a follower of the given revision next to a relay of revision relay_rev. */
static void fol_init(fol_t *f, uint8_t self_rev, uint8_t relay_rev, int8_t self_rssi, int8_t relay_rssi)
{
    memset(f, 0, sizeof(*f));
    f->now = 1000000;
    f->relay_rev = relay_rev;
    f->relay_rssi = relay_rssi;
    f->self_rssi = self_rssi;
    pd_rl_init(&f->rl, MAC_SELF, self_rev);
}

/* Runs the follower for the given number of whole seconds: one RSSI sample and one tick per second,
 * a relay SNAPSHOT every 2 s. Stops early when the device claims. */
static void fol_run(fol_t *f, int seconds)
{
    for (int i = 0; i < seconds && f->rl.role != PD_RELAY_CLAIM; i++) {
        pd_rl_config(&f->rl, true, SERIAL_A, false, f->now, 0);
        if (i % 2 == 0) {
            feed(&f->rl, PD_RELAY_T_SNAPSHOT, 0x01, f->relay_rev, f->relay_rssi, f->now);
        }
        pd_rl_set_rssi(&f->rl, f->self_rssi, f->now);
        pd_rl_tick(&f->rl, f->now, PD_LINK_OFF, false);
        if (f->rl.role == PD_RELAY_CLAIM) {
            f->claimed = true;
        }
        f->now += 1000000;
    }
}

/* Contract: a follower claims against a working relay only by signal: same revision, both RSSI known,
 * relay RSSI < -75, own RSSI >= relay + 6 dB held for 60 s without a break, relay led 10 min. Defect
 * caught: claim at 5 dB, claim before 60 s, hold not reset by a weak sample or a rising relay, claim
 * before the relay led 10 min, a higher revision that takes over alone, or an unknown signal that
 * qualifies. No stronger test exists: the hold and lead timers live in the pure logic and only these
 * steps reach them. */
static void test_hysteresis_follower(void)
{
    fol_t f;

    /* 5 dB better never claims, even after a long time. */
    fol_init(&f, 2, 2, -75, -80);
    fol_run(&f, 1800);
    CHECK(!f.claimed && f.rl.role == PD_RELAY_FOLLOW);

    /* 6 dB better for 59 s does not claim; the 60th second does. The relay led 11 min before. */
    fol_init(&f, 2, 2, -80, -80);
    fol_run(&f, 660);
    CHECK(!f.claimed);
    f.self_rssi = -74;
    fol_run(&f, 60);
    CHECK(!f.claimed && f.rl.role == PD_RELAY_FOLLOW);
    fol_run(&f, 1);
    CHECK(f.claimed && f.rl.role == PD_RELAY_CLAIM);

    /* One sample below the margin resets the hold: 40 s + break + 59 s does not claim, +60 s does. */
    fol_init(&f, 2, 2, -80, -80);
    fol_run(&f, 660);
    f.self_rssi = -74;
    fol_run(&f, 40);
    f.self_rssi = -75;
    fol_run(&f, 1);
    f.self_rssi = -74;
    fol_run(&f, 60);
    CHECK(!f.claimed);
    fol_run(&f, 1);
    CHECK(f.claimed);

    /* The relay's own signal rising breaks the margin the same way. */
    fol_init(&f, 2, 2, -80, -80);
    fol_run(&f, 660);
    f.self_rssi = -74;
    fol_run(&f, 40);
    f.relay_rssi = -79;
    fol_run(&f, 4);
    f.relay_rssi = -80;
    fol_run(&f, 56);
    CHECK(!f.claimed);

    /* A relay that led for less than 10 min is not taken over, however much better the follower is.
     * The relay's first SNAPSHOT is at 1 s; the claim waits until its lead reaches 600 s. */
    fol_init(&f, 2, 2, -30, -80);
    fol_run(&f, 599);
    CHECK(!f.claimed && f.rl.role == PD_RELAY_FOLLOW);
    fol_run(&f, 5);
    CHECK(f.claimed);

    /* A higher revision does not take over alone, with any signal: it follows. */
    fol_init(&f, 2, 1, -90, -40);
    fol_run(&f, 1800);
    CHECK(!f.claimed && f.rl.role == PD_RELAY_FOLLOW);
    fol_init(&f, 2, 1, -30, -90);
    fol_run(&f, 1800);
    CHECK(!f.claimed && f.rl.role == PD_RELAY_FOLLOW);

    /* A lower revision never takes over, with a much better signal. */
    fol_init(&f, 1, 2, -30, -90);
    fol_run(&f, 1800);
    CHECK(!f.claimed);

    /* An unknown own signal never qualifies, and neither does an unknown relay signal. */
    fol_init(&f, 2, 2, (int8_t)PD_RELAY_RSSI_UNKNOWN, -90);
    fol_run(&f, 1800);
    CHECK(!f.claimed);
    fol_init(&f, 2, 2, -30, (int8_t)PD_RELAY_RSSI_UNKNOWN);
    fol_run(&f, 1800);
    CHECK(!f.claimed);
}

/* Starts a relay that is DIRECT with a working link since the returned time and has own RSSI rssi. */
static void relay_init(fol_t *f, uint8_t rev, int8_t rssi)
{
    fol_init(f, rev, rev, rssi, (int8_t)PD_RELAY_RSSI_UNKNOWN);
    pd_rl_set_rssi(&f->rl, rssi, f->now);
    CHECK(run_to_direct(&f->rl, &f->now));
}

/* Contract: a DIRECT device yields to an incumbent that beats it by order I (revision, then lower
 * MAC), whatever its own link or RSSI is, and for a SNAPSHOT or an incumbent CLAIM alike. It never
 * yields for order C: a non-incumbent CLAIM that is a better signal, a better MAC, a higher
 * revision, or 1 dB better while it still connects does not displace it. Defect caught: a connecting
 * leader displaced by a candidate, a lower-ranked incumbent that makes the device yield, or a
 * better incumbent that is ignored. No stronger test exists: the simulation tests cover the end
 * result, not each branch of the yield rules. */
static void test_relay_yield(void)
{
    fol_t f;

    /* Candidates never displace a working leader: not by signal, MAC, or revision. */
    relay_init(&f, 2, -60);
    CHECK(f.rl.role == PD_RELAY_DIRECT);
    int64_t direct_at = f.rl.role_since_us;
    f.now = direct_at + 3600000000LL;
    feed_claim(&f.rl, 0x02, 2, -20, -20, false, f.now);
    feed_claim(&f.rl, 0x01, 3, -90, -90, false, f.now);
    pd_rl_tick(&f.rl, f.now, PD_LINK_LIVE, false);
    CHECK(f.rl.role == PD_RELAY_DIRECT);

    /* A leader that still connects is not displaced by a candidate either, not even 1 dB better. */
    relay_init(&f, 2, -60);
    f.now = f.rl.role_since_us + 2000000;
    feed_claim(&f.rl, 0x02, 2, -59, -59, false, f.now);
    pd_rl_tick(&f.rl, f.now, PD_LINK_CONNECTING, false);
    CHECK(f.rl.role == PD_RELAY_DIRECT);
    f.now += 1000000;
    feed_claim(&f.rl, 0x02, 3, -40, -40, false, f.now);
    pd_rl_tick(&f.rl, f.now, PD_LINK_WAITING, false);
    CHECK(f.rl.role == PD_RELAY_DIRECT);

    /* An incumbent CLAIM with a lower MAC wins by order I, with any link of the own device. */
    pd_link_t links[] = {PD_LINK_CONNECTING, PD_LINK_WAITING, PD_LINK_LIVE, PD_LINK_STALE, PD_LINK_OFFLINE};
    for (size_t i = 0; i < sizeof(links) / sizeof(links[0]); i++) {
        relay_init(&f, 2, -60);
        f.now = f.rl.role_since_us + 2000000;
        feed_claim(&f.rl, 0x02, 2, -100, -100, true, f.now);
        pd_rl_tick(&f.rl, f.now, links[i], false);
        CHECK(f.rl.role == PD_RELAY_FOLLOW);
        /* No score refresh and no hold-off for an order I yield. */
        CHECK(f.rl.elect_rssi == -60 && f.rl.holdoff_until_us == 0 && f.rl.fail_count == 0);
    }

    /* A higher-revision incumbent wins although its MAC is higher; a SNAPSHOT counts like an incumbent CLAIM. */
    relay_init(&f, 2, -60);
    f.now = f.rl.role_since_us + 2000000;
    feed_claim(&f.rl, 0xBB, 3, -100, -100, true, f.now);
    pd_rl_tick(&f.rl, f.now, PD_LINK_LIVE, false);
    CHECK(f.rl.role == PD_RELAY_FOLLOW);
    relay_init(&f, 2, -60);
    f.now = f.rl.role_since_us + 2000000;
    feed(&f.rl, PD_RELAY_T_SNAPSHOT, 0x02, 2, -100, f.now);
    pd_rl_tick(&f.rl, f.now, PD_LINK_LIVE, false);
    CHECK(f.rl.role == PD_RELAY_FOLLOW);

    /* An incumbent with a higher MAC or a lower revision does not displace it, with a much better signal. */
    relay_init(&f, 2, -60);
    f.now = f.rl.role_since_us + 2000000;
    feed_claim(&f.rl, 0xBB, 2, -20, -20, true, f.now);
    feed_claim(&f.rl, 0x01, 1, -20, -20, true, f.now);
    feed(&f.rl, PD_RELAY_T_SNAPSHOT, 0xBB, 2, -20, f.now);
    pd_rl_tick(&f.rl, f.now, PD_LINK_CONNECTING, false);
    CHECK(f.rl.role == PD_RELAY_DIRECT);

    /* A claimant that the relay did not displace stands back when it hears the SNAPSHOTs. */
    fol_t c;
    fol_init(&c, 2, 2, -55, -60);
    pd_rl_set_rssi(&c.rl, -55, c.now);
    pd_rl_config(&c.rl, true, SERIAL_A, false, c.now, 0);
    for (int i = 0; i < 40 && c.rl.role != PD_RELAY_CLAIM; i++) {
        pd_rl_tick(&c.rl, c.now, PD_LINK_OFF, false);
        c.now += 100000;
    }
    CHECK(c.rl.role == PD_RELAY_CLAIM);
    feed(&c.rl, PD_RELAY_T_SNAPSHOT, 0x01, 2, -60, c.now);
    pd_rl_tick(&c.rl, c.now, PD_LINK_OFF, false);
    CHECK(c.rl.role == PD_RELAY_FOLLOW);

    /* The same for a connecting incumbent: its CLAIM keeps a claimant from opening the connection. */
    fol_init(&c, 2, 2, -55, -60);
    pd_rl_set_rssi(&c.rl, -55, c.now);
    pd_rl_config(&c.rl, true, SERIAL_A, false, c.now, 0);
    for (int i = 0; i < 40 && c.rl.role != PD_RELAY_CLAIM; i++) {
        pd_rl_tick(&c.rl, c.now, PD_LINK_OFF, false);
        c.now += 100000;
    }
    CHECK(c.rl.role == PD_RELAY_CLAIM);
    feed_claim(&c.rl, 0x05, 2, -90, -90, true, c.now);
    pd_rl_tick(&c.rl, c.now, PD_LINK_OFF, false);
    CHECK(c.rl.role == PD_RELAY_FOLLOW);
    /* A follower never claims against a connecting incumbent, however good its signal is. */
    for (int i = 0; i < 1800; i++) {
        c.now += 1000000;
        pd_rl_set_rssi(&c.rl, -30, c.now);
        feed_claim(&c.rl, 0x05, 2, -90, -90, true, c.now);
        pd_rl_tick(&c.rl, c.now, PD_LINK_OFF, false);
    }
    CHECK(c.rl.role == PD_RELAY_FOLLOW);
}

/* Contract: a signal handover needs every condition at its boundary. Follower side: relay RSSI < -75
 * (-75 never, -76 yes), the 60 s hold met before the 600 s relay lead boundary (599 no, 600 yes),
 * and the score refreshes to the current RSSI when the takeover starts. Leader side: own RSSI < -75,
 * candidate >= own + 6 dB, same revision, working link, own tenure 600 s; the score refreshes when
 * it yields. A healthy leader at -60 is never replaced by a -40 device. Defect caught: an off-by-one
 * boundary, a missing condition, or a stale score. No stronger test exists: each boundary is a timer
 * or threshold in the pure logic that only a one-device harness reaches exactly. */
static bool leader_yields_to(int8_t own, int8_t cand, uint8_t cand_rev, int64_t tenure_us, pd_link_t link)
{
    fol_t f;
    relay_init(&f, 2, own);
    f.now = f.rl.role_since_us + tenure_us;
    feed_claim(&f.rl, 0x02, cand_rev, cand, cand, false, f.now);
    pd_rl_tick(&f.rl, f.now, link, false);
    return f.rl.role == PD_RELAY_FOLLOW;
}

static void test_signal_boundaries(void)
{
    fol_t f;
    const int64_t lead = 600000000LL;

    /* Follower: relay -75 is not weak enough for any follower; -76 is. */
    fol_init(&f, 2, 2, -30, -75);
    fol_run(&f, 1800);
    CHECK(!f.claimed);
    /* Follower: the 600 s lead boundary, with the hold met long before. Score is frozen until the claim starts. */
    fol_init(&f, 2, 2, -90, -76);
    fol_run(&f, 300);
    CHECK(f.rl.elect_valid && f.rl.elect_rssi == -90);
    f.self_rssi = -30;
    fol_run(&f, 300);
    CHECK(!f.claimed && f.rl.elect_rssi == -90);
    fol_run(&f, 1);
    CHECK(f.claimed && f.rl.role == PD_RELAY_CLAIM && f.rl.elect_rssi == -30);
    /* Leader: weak boundary -75 vs -76 with a candidate 6 dB better. */
    CHECK(leader_yields_to(-76, -70, 2, lead, PD_LINK_LIVE));
    CHECK(!leader_yields_to(-75, -69, 2, lead, PD_LINK_LIVE));
    /* Leader: margin 5 vs 6 dB. */
    CHECK(!leader_yields_to(-76, -71, 2, lead, PD_LINK_LIVE));
    CHECK(leader_yields_to(-90, -84, 2, lead, PD_LINK_LIVE));
    /* Leader: tenure 599 s vs 600 s. */
    CHECK(!leader_yields_to(-76, -70, 2, lead - 1000000, PD_LINK_LIVE));
    /* Leader: only a working link yields for signal. */
    CHECK(leader_yields_to(-76, -70, 2, lead, PD_LINK_STALE));
    CHECK(leader_yields_to(-76, -70, 2, lead, PD_LINK_OFFLINE));
    CHECK(!leader_yields_to(-76, -70, 2, lead, PD_LINK_CONNECTING));
    CHECK(!leader_yields_to(-76, -70, 2, lead, PD_LINK_WAITING));
    /* Leader: another revision, an unknown own signal, or an unknown candidate signal never qualifies. */
    CHECK(!leader_yields_to(-76, -70, 3, lead, PD_LINK_LIVE));
    CHECK(!leader_yields_to((int8_t)PD_RELAY_RSSI_UNKNOWN, -40, 2, lead, PD_LINK_LIVE));
    CHECK(!leader_yields_to(-90, (int8_t)PD_RELAY_RSSI_UNKNOWN, 2, lead, PD_LINK_LIVE));
    /* A healthy leader at -60 keeps the connection against a -40 device, however long it leads. */
    CHECK(!leader_yields_to(-60, -40, 2, 3600000000LL, PD_LINK_LIVE));

    /* The yielding leader refreshes its score to the current RSSI, and does not wait for a hold-off. */
    relay_init(&f, 2, -80);
    CHECK(f.rl.elect_valid && f.rl.elect_rssi == -80);
    pd_rl_set_rssi(&f.rl, -76, f.now);
    f.now = f.rl.role_since_us + lead;
    feed_claim(&f.rl, 0x02, 2, -70, -70, false, f.now);
    pd_rl_tick(&f.rl, f.now, PD_LINK_LIVE, false);
    CHECK(f.rl.role == PD_RELAY_FOLLOW && f.rl.elect_rssi == -76 && f.rl.holdoff_until_us == 0);
}

/* Sets the RSSI that a simulated device reports. */
static void sim_rssi(sim_t *s, int idx, int dbm)
{
    s->n[idx].rssi = (int8_t)dbm;
}

/* Contract: among devices without a working relay the candidate order is revision, frozen RSSI, MAC,
 * with unknown RSSI last. Defect caught: the lowest MAC winning over a better signal, equal RSSI not
 * falling back to MAC, unknown RSSI winning, or RSSI beating a higher revision. No stronger test
 * exists: only the full bus shows the elected device. */
static void test_sim_election_rssi(void)
{
    sim_t s;
    int64_t now = 1000000;

    /* The strongest signal at the decision wins, although it has the highest MAC. */
    sim_init(&s, 10);
    sim_add(&s, SERIAL_A, 2, 0x10);
    sim_add(&s, SERIAL_A, 2, 0x11);
    sim_add(&s, SERIAL_A, 2, 0x12);
    sim_rssi(&s, 0, -70);
    sim_rssi(&s, 1, -60);
    sim_rssi(&s, 2, -50);
    sim_run(&s, &now, now + 12000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 2);
    /* The score froze when LISTEN ended: a later change of the signal does not change it. */
    CHECK(s.n[2].rl.elect_valid && s.n[2].rl.elect_rssi == -50 && s.n[0].rl.elect_rssi == -70);
    sim_rssi(&s, 2, -90);
    sim_run(&s, &now, now + 5000000);
    CHECK(s.n[2].rl.elect_rssi == -50 && sim_direct_idx(&s, SERIAL_A) == 2);

    /* Equal signal: the lowest MAC. */
    now = 1000000;
    sim_init(&s, 10);
    sim_add(&s, SERIAL_A, 2, 0x12);
    sim_add(&s, SERIAL_A, 2, 0x10);
    sim_add(&s, SERIAL_A, 2, 0x11);
    for (int i = 0; i < 3; i++) {
        sim_rssi(&s, i, -60);
    }
    sim_run(&s, &now, now + 12000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 1);

    /* Unknown signal loses even with the lowest MAC. */
    now = 1000000;
    sim_init(&s, 10);
    sim_add(&s, SERIAL_A, 2, 0x10);
    sim_add(&s, SERIAL_A, 2, 0x11);
    sim_rssi(&s, 1, -95);
    sim_run(&s, &now, now + 12000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 1);

    /* A higher revision beats a better signal. */
    now = 1000000;
    sim_init(&s, 10);
    sim_add(&s, SERIAL_A, 1, 0x10);
    sim_add(&s, SERIAL_A, 2, 0x11);
    sim_rssi(&s, 0, -30);
    sim_rssi(&s, 1, -90);
    sim_run(&s, &now, now + 12000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 1);
}

/* Contract: the full signal takeover path. A healthy leader keeps the connection against a far
 * better device. When the leader drops below -75 dBm, a follower 6 dB better waits for the 60 s hold
 * (the leader led more than 10 min) and takes over with one yield and no overlap; a follower that is
 * not 6 dB better does not. The new leader then keeps the connection against the old one, which
 * recovers to a much better signal. Defect caught: flapping leaders, a takeover that never
 * completes, a healthy leader that is replaced, or a split brain. No stronger test exists: it needs
 * the roles, timers, and packets of several devices together. */
static void test_sim_takeover_and_flap(void)
{
    sim_t s;
    int64_t now = 1000000;
    sim_init(&s, 3);
    sim_add(&s, SERIAL_A, 2, 0x10);
    sim_add(&s, SERIAL_A, 2, 0x11);
    sim_add(&s, SERIAL_A, 2, 0x12);
    sim_rssi(&s, 0, -50);
    sim_rssi(&s, 1, -70);
    sim_rssi(&s, 2, -75);
    sim_run(&s, &now, now + 15000000);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0);

    /* After 11 min device 1 is 30 dB better than the healthy leader: nothing changes. */
    sim_run(&s, &now, now + 660000000LL);
    sim_rssi(&s, 1, -40);
    sim_run(&s, &now, now + 300000000LL);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0 && s.n[1].rl.role == PD_RELAY_FOLLOW);

    /* The leader drops to -80. Device 2 at -75 is only 5 dB better and stays a follower. Device 1 holds 60 s first. */
    sim_rssi(&s, 0, -80);
    sim_run(&s, &now, now + 55000000);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0 && s.n[1].rl.role == PD_RELAY_FOLLOW);
    sim_run(&s, &now, now + 25000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 1);
    CHECK(s.n[0].rl.role == PD_RELAY_FOLLOW && s.n[2].rl.role == PD_RELAY_FOLLOW);
    /* The yield refreshed the score of the old leader to its current signal. */
    CHECK(s.n[0].rl.elect_rssi == -80);

    /* The old leader recovers to -20 dB: the new leader is healthy and above -75, so it stays, however long it leads. */
    sim_rssi(&s, 0, -20);
    sim_run(&s, &now, now + 1500000000LL);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 1);
}

/* Contract: when the relay disappears, the best remaining device by the candidate order (frozen
 * RSSI) takes over within the existing timings (about 10 s), even when a follower's current signal
 * is better by then. Defect caught: a vanished relay that blocks the election, or a current signal
 * that replaces the frozen score. No stronger test exists: only the bus covers the timers of the
 * whole loss path. */
static void test_sim_relay_loss_rssi(void)
{
    sim_t s;
    int64_t now = 1000000;
    sim_init(&s, 10);
    sim_add(&s, SERIAL_A, 2, 0x10);
    sim_add(&s, SERIAL_A, 2, 0x11);
    sim_add(&s, SERIAL_A, 2, 0x12);
    sim_rssi(&s, 0, -50);
    sim_rssi(&s, 1, -80);
    sim_rssi(&s, 2, -60);
    sim_run(&s, &now, now + 15000000);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0);
    /* Device 1 gets a much better signal after the election. Its frozen score stays at -80. */
    sim_rssi(&s, 1, -30);
    sim_run(&s, &now, now + 5000000);
    CHECK(s.n[1].rl.elect_rssi == -80 && sim_direct_idx(&s, SERIAL_A) == 0);
    s.n[0].gone = true;
    sim_run(&s, &now, now + 12000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 2);
    CHECK(s.n[1].rl.role == PD_RELAY_FOLLOW);
}

/* Contract: two same-revision devices 1 dB apart, with opposing +-3 dB noise, keep one DIRECT identity
 * through a 30 s connect (CONNECTING) and the WAITING phase that follows: no swap, no second DIRECT,
 * no role change of the follower. Defect caught: the connecting leader replaced because the signal
 * order flipped (the long-connect churn). No stronger test exists: it needs two devices, their
 * packets, and noisy RSSI over time. */
static void test_sim_long_connect_noise(void)
{
    sim_t s;
    int64_t now = 1000000;
    sim_init(&s, 0);
    sim_add(&s, SERIAL_A, 3, 0x10);
    sim_add(&s, SERIAL_A, 3, 0x11);
    s.n[0].forced = PD_LINK_CONNECTING;
    s.n[1].forced = PD_LINK_CONNECTING;
    int leader = -1;
    int64_t connecting_until = 0;
    int64_t end = now + 120000000LL;
    for (int step = 0; now < end; step++) {
        /* Opposing noise: device 0 sits at -60 + 3 * sign and device 1 at -61 - 3 * sign, flipping every second. */
        int sign = ((step / 10) % 2 == 0) ? 1 : -1;
        sim_rssi(&s, 0, -60 + 3 * sign);
        sim_rssi(&s, 1, -61 - 3 * sign);
        sim_step(&s, now);
        now += STEP_US;
        if (leader < 0 && sim_direct_idx(&s, SERIAL_A) >= 0) {
            leader = sim_direct_idx(&s, SERIAL_A);
            connecting_until = now + 30000000LL;
        }
        if (leader >= 0) {
            CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == leader);
            CHECK(s.n[1 - leader].rl.role == PD_RELAY_FOLLOW);
            /* After 30 s the link has an established session that waits for its first full report. */
            if (now >= connecting_until) {
                s.n[leader].forced = PD_LINK_WAITING;
            }
        }
    }
    CHECK(leader >= 0);
}

/* Starts one simulated device directly as DIRECT with the given signal, as after a partition, with its score frozen. */
static void sim_seed_direct(sim_t *s, int idx, int64_t now)
{
    node_t *n = &s->n[idx];
    pd_rl_config(&n->rl, true, n->serial, false, now, 0);
    pd_rl_set_rssi(&n->rl, n->rssi, now);
    n->rl.role = PD_RELAY_DIRECT;
    n->rl.role_since_us = now;
    n->rl.elect_valid = true;
    n->rl.elect_rssi = n->rssi;
}

/* Contract: three devices at -60/MAC3, -64/MAC2, -68/MAC1. Candidate order C has one maximum (MAC3)
 * for every arrival order of their CLAIMs, whatever their current RSSI is; incumbent order I picks
 * MAC1. A cold start elects MAC3. Seeded as three DIRECT devices (a rejoined partition), they
 * converge to MAC1 alone, and no third record hides a better incumbent. Defect caught: an order that
 * depends on arrival order (not transitive), or a better incumbent masked by another record. No
 * stronger test exists: the orders, the records, and the yield rule meet only on the bus. */
static void test_three_device_order(void)
{
    pd_relay_rank_t r1 = {.rev = 3, .rssi = -68, .mac = {0x18, 0, 0, 0, 0, 1}};
    pd_relay_rank_t r2 = {.rev = 3, .rssi = -64, .mac = {0x18, 0, 0, 0, 0, 2}};
    pd_relay_rank_t r3 = {.rev = 3, .rssi = -60, .mac = {0x18, 0, 0, 0, 0, 3}};
    CHECK(pd_relay_rank_cmp(&r3, &r2) > 0 && pd_relay_rank_cmp(&r2, &r1) > 0 && pd_relay_rank_cmp(&r3, &r1) > 0);
    CHECK(pd_relay_rank_cmp(&r2, &r3) < 0 && pd_relay_rank_cmp(&r1, &r2) < 0 && pd_relay_rank_cmp(&r1, &r3) < 0);
    CHECK(pd_relay_incumbent_cmp(&r1, &r2) > 0 && pd_relay_incumbent_cmp(&r2, &r3) > 0 &&
          pd_relay_incumbent_cmp(&r1, &r3) > 0);

    /* Every arrival order of the three CLAIMs gives the same record; current RSSI is unrelated to the score. */
    static const int perm[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    const uint8_t mac_last[3] = {1, 2, 3};
    const int8_t score[3] = {-68, -64, -60};
    const int8_t current[3] = {-50, -90, -70};
    for (int p = 0; p < 6; p++) {
        pd_relay_logic_t cand;
        pd_relay_logic_t incumbent;
        int64_t t = 1000000;
        pd_rl_init(&cand, MAC_SELF, 3);
        pd_rl_init(&incumbent, MAC_SELF, 3);
        pd_rl_config(&cand, true, SERIAL_A, false, t, 0);
        pd_rl_config(&incumbent, true, SERIAL_A, false, t, 0);
        for (int k = 0; k < 3; k++) {
            int d = perm[p][k];
            feed_claim(&cand, mac_last[d], 3, current[d], score[d], false, t);
            feed_claim(&incumbent, mac_last[d], 3, current[d], score[d], true, t);
            t += 100000;
        }
        CHECK(cand.cand.valid && cand.cand.rank.mac[5] == 3 && cand.cand.rank.rssi == -60 && cand.cand.rssi == -70);
        CHECK(!cand.inc.valid);
        CHECK(incumbent.inc.valid && incumbent.inc.rank.mac[5] == 1 && !incumbent.cand.valid);
        /* The same sender refreshes its record: MAC3's new current RSSI replaces the old one. */
        feed_claim(&cand, 3, 3, -100, -60, false, t);
        CHECK(cand.cand.rank.mac[5] == 3 && cand.cand.rssi == -100);
    }

    /* Cold start: all three claim; the best frozen score, MAC3, is the only DIRECT device. */
    sim_t s;
    int64_t now = 1000000;
    sim_init(&s, 0);
    sim_add(&s, SERIAL_A, 3, 1);
    sim_add(&s, SERIAL_A, 3, 2);
    sim_add(&s, SERIAL_A, 3, 3);
    sim_rssi(&s, 0, -68);
    sim_rssi(&s, 1, -64);
    sim_rssi(&s, 2, -60);
    sim_run(&s, &now, now + 15000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 2);
    sim_run(&s, &now, now + 120000000LL);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 2);

    /* Rejoin: all three are DIRECT at once. Incumbent order I leaves MAC1 alone, with a short overlap. */
    now = 1000000;
    sim_init(&s, 3);
    sim_add(&s, SERIAL_A, 3, 1);
    sim_add(&s, SERIAL_A, 3, 2);
    sim_add(&s, SERIAL_A, 3, 3);
    sim_rssi(&s, 0, -68);
    sim_rssi(&s, 1, -64);
    sim_rssi(&s, 2, -60);
    for (int i = 0; i < 3; i++) {
        sim_seed_direct(&s, i, now);
    }
    sim_run(&s, &now, now + 10000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 0);
    sim_run(&s, &now, now + 300000000LL);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 0);
    CHECK(s.n[1].rl.role == PD_RELAY_FOLLOW && s.n[2].rl.role == PD_RELAY_FOLLOW);
}

/* One DIRECT-to-other transition seen by sim_run_log. */
typedef struct {
    int64_t t[64];        /* Time of each withdrawal. */
    int64_t dur[64];      /* How long that device was DIRECT. */
    int node[64];         /* Which device left DIRECT. */
    int n;                /* Number of withdrawals. */
    int64_t enter[MAX_NODES]; /* Time each device became DIRECT. */
    bool was[MAX_NODES];  /* Each device was DIRECT after the last step. */
} wlog_t;

/* Runs the simulation like sim_run and records every time a device leaves DIRECT. */
static void sim_run_log(sim_t *s, int64_t *now, int64_t until, wlog_t *log)
{
    while (*now < until) {
        sim_step(s, *now);
        *now += STEP_US;
        for (int i = 0; i < s->count; i++) {
            bool direct = s->n[i].rl.role == PD_RELAY_DIRECT;
            if (direct && !log->was[i]) {
                log->enter[i] = *now;
            } else if (!direct && log->was[i] && log->n < 64) {
                log->t[log->n] = *now;
                log->dur[log->n] = *now - log->enter[i];
                log->node[log->n] = i;
                log->n++;
            }
            log->was[i] = direct;
        }
    }
}

/* Contract: health withdrawal is a continuous-unhealthy deadline of 120 s doubled per failure (cap 1 h),
 * then FOLLOW, a 20 s hold-off, and a failure count that only a LIVE link, a retry, or a serial change
 * clears. (a) A preferred device that stays CONNECTING hands the connection to a device that can go
 * LIVE and never displaces it afterwards. (b) A lone CONNECTING device withdraws at 120 s, claims again
 * after the hold-off, and then waits 240 s; the count survives an OFF/active cycle and a retry clears
 * it. (c) WAITING is healthy, even for 4 min. (d) Three devices that are all CONNECTING for 1 h
 * rotate rarely and ever more slowly, with at most one DIRECT at a time. Defect caught: endless
 * rapid rotation, a leader that is displaced by the failed device, a withdrawal while waiting for
 * the first report, or a lost failure count. No stronger test exists: it needs timers over hours
 * and several devices. */
static void test_sim_health(void)
{
    sim_t s;
    wlog_t log;
    int64_t now;

    /* (a) The preferred device 0 (best signal) stays CONNECTING; device 1 can go LIVE. */
    now = 1000000;
    memset(&log, 0, sizeof(log));
    sim_init(&s, 2);
    sim_add(&s, SERIAL_A, 3, 0x10);
    sim_add(&s, SERIAL_A, 3, 0x11);
    sim_rssi(&s, 0, -50);
    sim_rssi(&s, 1, -60);
    s.n[0].forced = PD_LINK_CONNECTING;
    sim_run_log(&s, &now, now + 100000000LL, &log);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0 && log.n == 0);
    sim_run_log(&s, &now, now + 60000000LL, &log);
    /* After the deadline, device 0 withdrew once and the other device leads. */
    CHECK(log.n == 1 && log.node[0] == 0 && log.dur[0] >= 120000000LL && log.dur[0] <= 121000000LL);
    CHECK(s.n[0].rl.fail_count == 1 && s.n[0].rl.role == PD_RELAY_FOLLOW);
    CHECK(sim_direct(&s, SERIAL_A) == 1 && sim_direct_idx(&s, SERIAL_A) == 1);
    /* It stays that way: the withdrawn device never displaces a working leader. */
    sim_run_log(&s, &now, now + 3600000000LL, &log);
    CHECK(log.n == 1 && sim_direct_idx(&s, SERIAL_A) == 1 && s.n[0].rl.role == PD_RELAY_FOLLOW);
    CHECK(s.n[1].rl.fail_count == 0);

    /* (b) A lone device that stays CONNECTING. */
    now = 1000000;
    memset(&log, 0, sizeof(log));
    sim_init(&s, 2);
    sim_add(&s, SERIAL_A, 3, 0x10);
    s.n[0].forced = PD_LINK_CONNECTING;
    sim_run_log(&s, &now, now + 130000000LL, &log);
    CHECK(log.n == 1 && log.dur[0] >= 120000000LL && log.dur[0] <= 121000000LL);
    CHECK(s.n[0].rl.fail_count == 1 && s.n[0].rl.role == PD_RELAY_FOLLOW);
    /* The failure count and the hold-off survive a station loss; the score is cleared and listened again. */
    int64_t holdoff = s.n[0].rl.holdoff_until_us;
    pd_rl_config(&s.n[0].rl, false, SERIAL_A, false, now, 0);
    CHECK(s.n[0].rl.role == PD_RELAY_OFF && !s.n[0].rl.elect_valid && s.n[0].rl.fail_count == 1);
    CHECK(s.n[0].rl.holdoff_until_us == holdoff && holdoff > now);
    /* It claims again after the 20 s hold-off, and the next deadline is 240 s. */
    sim_run_log(&s, &now, now + 600000000LL, &log);
    CHECK(log.n == 2);
    CHECK(log.t[1] - log.t[0] >= 240000000LL + 20000000LL && log.dur[1] >= 240000000LL && log.dur[1] <= 241000000LL);
    CHECK(s.n[0].rl.fail_count == 2);
    /* A retry clears the count and the hold-off; a LIVE link clears the count too. */
    pd_rl_config(&s.n[0].rl, true, SERIAL_A, true, now, 0);
    CHECK(s.n[0].rl.fail_count == 0 && s.n[0].rl.holdoff_until_us == 0);
    s.n[0].forced = PD_LINK_OFF;
    sim_run_log(&s, &now, now + 40000000LL, &log);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0 && s.n[0].rl.fail_count == 0);

    /* (c) WAITING is healthy: 4 min of WAITING never withdraws. */
    now = 1000000;
    memset(&log, 0, sizeof(log));
    sim_init(&s, 2);
    sim_add(&s, SERIAL_A, 3, 0x10);
    s.n[0].forced = PD_LINK_WAITING;
    sim_run_log(&s, &now, now + 300000000LL, &log);
    CHECK(log.n == 0 && sim_direct_idx(&s, SERIAL_A) == 0 && s.n[0].rl.fail_count == 0);

    /* (d) Three devices, all CONNECTING for 1 h. */
    now = 1000000;
    memset(&log, 0, sizeof(log));
    sim_init(&s, 2);
    sim_add(&s, SERIAL_A, 3, 0x10);
    sim_add(&s, SERIAL_A, 3, 0x11);
    sim_add(&s, SERIAL_A, 3, 0x12);
    sim_rssi(&s, 0, -50);
    sim_rssi(&s, 1, -60);
    sim_rssi(&s, 2, -70);
    for (int i = 0; i < 3; i++) {
        s.n[i].forced = PD_LINK_CONNECTING;
    }
    sim_run_log(&s, &now, now + 3600000000LL, &log);
    CHECK(log.n >= 3 && log.n < 20);
    /* The gaps between withdrawals grow: the last one is much longer than the first. */
    CHECK(log.n >= 2 && log.t[log.n - 1] - log.t[log.n - 2] >= 4 * (log.t[1] - log.t[0]));
    /* Longer deadlines: no withdrawal is earlier than the first deadline. */
    for (int i = 0; i < log.n; i++) {
        CHECK(log.dur[i] >= 120000000LL);
    }
}

/* Contract: a revision-4 SNAPSHOT carries heater metadata in field 20 (contract 5.3, amendment R1): resolved
 * material, active tray, chamber temperature, and the four field ages, before the seven-byte RSSI and AGE_S
 * tail, inside the 256-byte cap. A revision-3 packet without field 20 decodes with unknown material, no tray,
 * and no chamber value, never as a heat-capable default. A malformed field 20 rejects the packet.
 * Defect caught: metadata missing, misplaced, or truncated, a legacy packet decoded as PLA, or the volatile
 * tail moved. No stronger test exists: the packet is the only interface between the two families. */
static void test_material_tlv(void)
{
    const int64_t now = 200000000LL;
    uint8_t pkt[PD_RELAY_MAX_PKT];
    pd_relay_rank_t self = {.rev = PD_RELAY_PROTO_REV, .rssi = -60};
    pd_printer_snapshot_t s, out;
    pd_relay_hdr_t h;
    uint32_t gen = 0;
    memcpy(self.mac, MAC_A, sizeof(self.mac));
    memset(&s, 0, sizeof s);
    s.link = PD_LINK_LIVE;
    s.phase = PD_PHASE_PRINTING;
    snprintf(s.job, sizeof s.job, "j.3mf");
    s.job_gen = 3;
    s.tray_kind = PD_TRAY_AMS;
    s.tray_ams = 1;
    s.tray_slot = 2;
    snprintf(s.material, sizeof s.material, "PETG");
    s.chamber_valid = true;
    s.chamber_c = 45.6f;
    s.phase_field = (pd_printer_field_t){.state = PD_FIELD_FRESH, .age_s = 2};
    s.bed = 80;
    s.bed_received_us = now - 13000000LL;
    s.bed_field = (pd_printer_field_t){.state = PD_FIELD_FRESH, .age_s = 3};
    s.tray_field = (pd_printer_field_t){.state = PD_FIELD_FRESH, .age_s = 4};
    s.material_field = (pd_printer_field_t){.state = PD_FIELD_FRESH, .age_s = 5};
    s.last_report_us = now - 10000000LL;

    size_t len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, NULL, now);
    CHECK(len > 0 && len <= PD_RELAY_MAX_PKT);
    size_t mat_at = find_tlv(pkt, len, PD_RELAY_TLV_MATERIAL);
    size_t rssi_at = find_tlv(pkt, len, 18);
    size_t age_at = find_tlv(pkt, len, 17);
    CHECK(mat_at != 0 && rssi_at == mat_at + 2 + pkt[mat_at + 1]);
    CHECK(rssi_at + 3 == age_at && age_at + 4 == len);
    CHECK(pd_relay_decode_hdr(pkt, len, &h) && h.from.rev == PD_RELAY_PROTO_REV);
    CHECK(pd_relay_decode_snapshot(pkt, len, now, &out, &gen));
    CHECK(out.tray_kind == PD_TRAY_AMS && out.tray_ams == 1 && out.tray_slot == 2);
    CHECK(strcmp(out.material, "PETG") == 0);
    CHECK(out.chamber_valid && out.chamber_c > 45.5f && out.chamber_c < 45.7f);
    /* Sender age plus the ten seconds since its last report. */
    CHECK(out.phase_field.state == PD_FIELD_FRESH && out.phase_field.age_s == 12);
    CHECK(out.bed_field.state == PD_FIELD_FRESH && out.bed_field.age_s == 13);
    CHECK(out.tray_field.state == PD_FIELD_FRESH && out.tray_field.age_s == 14);
    CHECK(out.material_field.state == PD_FIELD_FRESH && out.material_field.age_s == 15);
    CHECK(out.bed_received_us == now && out.bed_lag_s == 13);

    /* A retained bed keeps the same age slot and length but no longer appears in the latest report. */
    s.bed_field = (pd_printer_field_t){.state = PD_FIELD_MISSING};
    CHECK(pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, NULL, now) == len);
    CHECK(pkt[mat_at + 2] == 0x17 && pkt[mat_at + 10] == 3 && pkt[mat_at + 11] == 0);
    CHECK(pd_relay_decode_snapshot(pkt, len, now, &out, &gen));
    CHECK(out.bed_field.state == PD_FIELD_MISSING && out.bed_field.age_s == 0);
    CHECK(out.bed_received_us == now && out.bed_lag_s == 13);
    /* A partial packet cannot confirm the bed without AGE_S or BED. */
    CHECK(pd_relay_decode_snapshot(pkt, age_at, now, &out, &gen));
    CHECK(out.bed_received_us == 0 && out.bed_lag_s == 0);
    pkt[find_tlv(pkt, len, 10)] = 99;
    CHECK(pd_relay_decode_snapshot(pkt, len, now, &out, &gen));
    CHECK(isnan(out.bed) && out.bed_received_us == 0 && out.bed_lag_s == 0);

    /* A revision-3 sender omits field 20: metadata is unknown, not a default material. */
    self.rev = 3;
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, NULL, now);
    CHECK(len > 0 && find_tlv(pkt, len, PD_RELAY_TLV_MATERIAL) == 0);
    CHECK(pd_relay_decode_snapshot(pkt, len, now, &out, &gen));
    CHECK(out.tray_kind == PD_TRAY_NONE && !out.external_spool && out.material[0] == 0);
    CHECK(!out.chamber_valid && out.tray_ams == -1 && out.tray_slot == -1);
    CHECK(out.bed == 80 && out.bed_received_us == 0 && out.bed_lag_s == 0);
    CHECK(out.material_field.state == PD_FIELD_MISSING && out.tray_field.state == PD_FIELD_MISSING);

    /* A truncated field 20 rejects the packet. */
    self.rev = PD_RELAY_PROTO_REV;
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, NULL, now);
    mat_at = find_tlv(pkt, len, PD_RELAY_TLV_MATERIAL);
    CHECK(mat_at != 0 && pkt[mat_at + 1] >= 14);
    pkt[mat_at + 1] = 13;
    CHECK(!pd_relay_decode_snapshot(pkt, len, now, &out, &gen));
}

/* Contract: docs/API.md field 21: a SNAPSHOT with an identified live warning carries attr then code, little-endian,
 * directly before RSSI, for every sender revision, and the largest packet stays inside the cap. A packet without the
 * field, or with it but without the warning flag, decodes without a code. A wrong length or a second field rejects it.
 * Defect caught: swapped words or bytes, a field outside its place, a buffer check that ignores it, or a code without
 * a warning. No stronger test exists: test_codec sends a warning without a code. */
static void test_warning_code_tlv(void)
{
    static const uint8_t want[10] = {21, 8, 0x00, 0x01, 0x00, 0x0C, 0x01, 0x00, 0x03, 0x00}; /* 0C00-0100-0003-0001. */
    const int64_t now = 200000000LL;
    uint8_t pkt[PD_RELAY_MAX_PKT], bad[PD_RELAY_MAX_PKT + 16];
    pd_relay_rank_t self = {.rev = PD_RELAY_PROTO_REV, .rssi = -60};
    pd_printer_snapshot_t s, out;
    uint32_t gen = 0;
    memcpy(self.mac, MAC_A, sizeof(self.mac));
    memset(&s, 0, sizeof s);
    s.link = PD_LINK_LIVE;
    s.phase = PD_PHASE_PRINTING;
    memset(s.job, 'j', sizeof(s.job) - 1);
    memset(s.material, 'm', sizeof(s.material) - 1);
    s.tray_kind = PD_TRAY_EXT;
    s.external_spool = true;
    s.warning = true;
    s.warning_code_valid = true;
    s.warning_attr = 0x0C000100u;
    s.warning_code = 0x00030001u;
    s.last_report_us = now;

    /* The largest packet: 37 header, 82 fixed, 63 job, 39 material, and 10 warning bytes. */
    size_t len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, NULL, now);
    CHECK(len == 231);
    CHECK(pd_relay_encode(bad, 230, PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, NULL, now) == 0);
    size_t at = find_tlv(pkt, len, 21);
    CHECK(at != 0 && memcmp(pkt + at, want, sizeof want) == 0 && pkt[at + 10] == 18);
    CHECK(pd_relay_decode_snapshot(pkt, len, now, &out, &gen));
    CHECK(out.warning && out.warning_code_valid && out.warning_attr == 0x0C000100u && out.warning_code == 0x00030001u);
    CHECK(strlen(out.job) == 63 && strlen(out.material) == 23);

    /* The field without the warning flag. */
    memcpy(bad, pkt, len);
    bad[find_tlv(pkt, len, 13) + 2] = 0;
    CHECK(pd_relay_decode_snapshot(bad, len, now, &out, &gen));
    CHECK(!out.warning && !out.warning_code_valid && out.warning_attr == 0 && out.warning_code == 0);
    /* A second field, then a field one byte short. */
    memcpy(bad, pkt, at + 10);
    memcpy(bad + at + 10, pkt + at, len - at);
    CHECK(!pd_relay_decode_snapshot(bad, len + 10, now, &out, &gen));
    memcpy(bad, pkt, at + 9);
    bad[at + 1] = 7;
    memcpy(bad + at + 9, pkt + at + 10, len - at - 10);
    CHECK(!pd_relay_decode_snapshot(bad, len - 1, now, &out, &gen));

    /* No field without an identifier or without the warning. */
    s.warning_code_valid = false;
    len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, NULL, now);
    CHECK(len == 221 && find_tlv(pkt, len, 21) == 0);
    CHECK(pd_relay_decode_snapshot(pkt, len, now, &out, &gen));
    CHECK(out.warning && !out.warning_code_valid);
    s.warning_code_valid = true;
    s.warning = false;
    CHECK(pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, NULL, now) == 221);
}

/* Contract: a fresh field age above the 16-bit range encodes as 65534, because 0xFFFF marks a field that is not
 * fresh; after decode, only a fresh field takes the transport age, and a MISSING field keeps age 0.
 * Defect caught: a cast that wraps 70000 to 4464 or to the 0xFFFF marker, or a decode that adds the report age to a
 * MISSING field. No stronger test exists: test_material_tlv uses only small ages on fresh fields. */
static void test_field_age_range(void)
{
    const int64_t now = 200000000LL;
    uint8_t pkt[PD_RELAY_MAX_PKT];
    pd_relay_rank_t self = {.rev = PD_RELAY_PROTO_REV, .rssi = -60};
    pd_printer_snapshot_t s, out;
    uint32_t gen = 0;
    memcpy(self.mac, MAC_A, sizeof(self.mac));
    memset(&s, 0, sizeof s);
    s.link = PD_LINK_LIVE;
    s.phase = PD_PHASE_PRINTING;
    s.tray_kind = PD_TRAY_AMS;
    s.tray_ams = 0;
    s.tray_slot = 0;
    snprintf(s.material, sizeof s.material, "PLA");
    s.phase_field = (pd_printer_field_t){.state = PD_FIELD_FRESH, .age_s = 70000};
    s.bed_field = (pd_printer_field_t){.state = PD_FIELD_MISSING, .age_s = 0};
    s.tray_field = (pd_printer_field_t){.state = PD_FIELD_FRESH, .age_s = 1};
    s.material_field = (pd_printer_field_t){.state = PD_FIELD_FRESH, .age_s = 1};
    s.last_report_us = now - 10000000LL;

    size_t len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, NULL, now);
    size_t mat_at = find_tlv(pkt, len, PD_RELAY_TLV_MATERIAL);
    CHECK(len > 0 && mat_at != 0);
    /* The phase age is the first u16 after the six-byte tray and chamber header of field 20. */
    CHECK(pkt[mat_at + 2 + 6] == 0xFE && pkt[mat_at + 2 + 7] == 0xFF);
    CHECK(pd_relay_decode_snapshot(pkt, len, now, &out, &gen));
    CHECK(out.phase_field.state == PD_FIELD_FRESH && out.phase_field.age_s == 65544);
    CHECK(out.bed_field.state == PD_FIELD_MISSING && out.bed_field.age_s == 0);
}

int main(void)
{
    test_codec();
    test_material_tlv();
    test_warning_code_tlv();
    test_field_age_range();
    test_codec_rejects();
    test_codec_rssi();
    test_rank_rssi();
    test_hysteresis_follower();
    test_relay_yield();
    test_signal_boundaries();
    test_sim_election_rssi();
    test_sim_takeover_and_flap();
    test_sim_relay_loss_rssi();
    test_sim_long_connect_noise();
    test_three_device_order();
    test_sim_health();
    test_serial_filter();
    test_sim_two_printers();
    test_sim_auth_failed();
    test_sim_loss();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
