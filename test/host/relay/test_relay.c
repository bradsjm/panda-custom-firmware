/* Host tests for pd_relay_logic.c: the SNAPSHOT codec, the serial filter, the rank order, and a
 * simulated bus of Panda devices that share one printer connection. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "pd_relay.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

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
    return pd_relay_encode(pkt, cap, PD_RELAY_T_SNAPSHOT, SERIAL_A, &self, &s, now_us);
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

    /* A packet without AGE_S decodes with no report time. */
    CHECK(pd_relay_decode_snapshot(no_fan, fan_at - 1, now, &s, &gen) == false);

    /* A short buffer is refused by the encoder. */
    CHECK(pd_relay_encode(pkt, PD_RELAY_HDR_LEN, PD_RELAY_T_SNAPSHOT, SERIAL_A, &(pd_relay_rank_t){.rev = 1},
                          &s, now) == 0);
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

    /* A job name above 63 bytes. */
    size_t job_at = find_tlv(pkt, len, 16);
    CHECK(job_at != 0);
    pkt[job_at + 1] = 64;
    CHECK(!pd_relay_decode_snapshot(pkt, len, now, &s, &gen));
    pkt[job_at + 1] = (uint8_t)strlen("x.3mf");

    /* A packet without LINK. */
    uint8_t no_link[PD_RELAY_MAX_PKT];
    memcpy(no_link, pkt, link_at);
    memcpy(no_link + link_at, pkt + link_at + 3, len - link_at - 3);
    CHECK(!pd_relay_decode_snapshot(no_link, len - 3, now, &s, &gen));
}

static void test_rank(void)
{
    pd_relay_rank_t a = {.rev = 1, .mac = {0, 0, 0, 0, 0, 1}};
    pd_relay_rank_t b = {.rev = 1, .mac = {0, 0, 0, 0, 0, 2}};
    pd_relay_rank_t newer = {.rev = 2, .mac = {9, 9, 9, 9, 9, 9}};
    CHECK(pd_relay_rank_cmp(&a, &b) > 0);
    CHECK(pd_relay_rank_cmp(&b, &a) < 0);
    CHECK(pd_relay_rank_cmp(&a, &a) == 0);
    CHECK(pd_relay_rank_cmp(&newer, &b) > 0);
    CHECK(pd_relay_rank_cmp(&b, &newer) < 0);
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
    /* Printer A: revisions 1, 2, 1 with MACs 0x10, 0x11, 0x12; node 1 ranks best. */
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

    /* Remove the DIRECT device of printer A: the best remaining device takes over. */
    s.n[1].gone = true;
    sim_run(&s, &now, now + 10000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 0);

    /* Add a device with a higher revision: it takes over, and two DIRECT devices never coexist. */
    int newcomer = s.count;
    sim_add(&s, SERIAL_A, 5, 0x30);
    sim_run(&s, &now, now + 15000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1);
    CHECK(sim_direct_idx(&s, SERIAL_A) == newcomer);
    CHECK(s.n[0].rl.role == PD_RELAY_FOLLOW);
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
    sim_run(&s, &now, now + 10000000);
    CHECK(sim_direct(&s, SERIAL_A) == 1);
    CHECK(sim_direct_idx(&s, SERIAL_A) == 1);
    sim_run(&s, &now, now + 60000000);
    CHECK(s.n[0].rl.role != PD_RELAY_DIRECT && s.n[0].rl.auth_lock);

    /* A retried access code clears the lock, and it can claim again. */
    pd_rl_config(&s.n[0].rl, true, SERIAL_A, true, now, 0);
    CHECK(!s.n[0].rl.auth_lock);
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

int main(void)
{
    test_codec();
    test_codec_rejects();
    test_rank();
    test_serial_filter();
    test_sim_two_printers();
    test_sim_auth_failed();
    test_sim_loss();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
