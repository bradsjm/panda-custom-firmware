/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_persist.c and the pure post-command decisions of pwr_control_logic.c.
 *
 * Contract: the trip record is the documented 18-byte little-endian blob with its CRC and a fixed version; relay_last
 * is written off at once and on after five seconds, retries every five seconds, and a stale generation never lands;
 * safe mode and a failed start write nothing; the lockout record is written before relay_last and its generation
 * outranks a stale retry; the energy checkpoint writes at 60 s with a 10 Wh delta or at 30 min with any delta, attempts
 * at most once per minute even after a failure, writes both records once per OTA gate, keeps an unreadable record
 * unreadable, resets atomically through the scheduler, and never decreases across a reboot; one deferred-write
 * scheduler serializes the named keys; and a command whose off write, energy reset, or settings save fails reports 503
 * PERSIST_FAILED. Time is generated, never slept.
 *
 * Defects these tests catch: a coupled codec change that makes stored lockouts unreadable, an off write delayed by the
 * on interval or answered before flash, a retry storm or a dropped retry, a lockout written after relay_last, a stale
 * completion that erases or resurrects a newer generation, a checkpoint that skips its threshold, reports unwritten
 * energy as committed, or resets without a successful write, a second energy writer outside the scheduler, a reset that
 * loses the energy counted while its write waited, a reboot that lowers the reported total, and a failed command
 * reported as success.
 *
 * Why no stronger test covers it: the NVS adapter, the owner task, and the meter UART need ESP-IDF; these pure
 * schedulers and decisions are the whole layer they share. The shipped owner path (settings store, command result,
 * relay write order, OTA gate, Touch reset) runs against host stubs in test/host/pwr_control/test_pwr_owner.c. */
#include <string.h>

#include "pwr_persist.h"
#include "pwr_sim.h"

/* ---------------------------------------------------------------- codecs */

static pwr_trip_record_t sample_rec(void)
{
    pwr_trip_record_t r = {.generation = 7, .check = PWR_CHECK_P2, .unit = PWR_UNIT_A, .value_milli = 8123, .uptime_s = 5678};
    return r;
}

/* Contract: the owner flushes a successful relay change before it reports, and a failed off write, energy
 * reset, or settings save turns a successful command into 503 PERSIST_FAILED. A failed on write is not an
 * error. Defect it catches: dropping the post-apply result rule, or flushing after the result (the off write
 * then reports 200 while the record still says on). Why no stronger test covers it: the two decisions are the whole
 * rule, and the shipped owner that acts on them runs against host stubs in test/host/pwr_control/test_pwr_owner.c. */
static void test_command_result_rules(void)
{
    pwr_result_t ok = {200, PWR_REASON_OK};      /* Literal inputs, not built by the code under test. */
    pwr_result_t busy = {503, PWR_REASON_BUSY};
    pwr_effects_t fx;

    memset(&fx, 0, sizeof(fx));
    fx.persist_relay = true;
    CHECK(pwr_command_commit_first(ok, &fx));
    CHECK(!pwr_command_commit_first(busy, &fx));             /* A refused command writes nothing. */
    CHECK(pwr_command_final_result(ok, &fx, false, true, true).status == 503);
    CHECK(pwr_command_final_result(ok, &fx, false, true, true).reason == PWR_REASON_PERSIST_FAILED);
    CHECK(pwr_command_final_result(ok, &fx, true, true, true).status == 200);
    fx.relay_on = true;                                     /* A failed on write is the safe direction. */
    CHECK(pwr_command_final_result(ok, &fx, false, true, true).status == 200);
    CHECK(pwr_command_final_result(busy, &fx, false, false, false).status == 503);
    CHECK(pwr_command_final_result(busy, &fx, false, false, false).reason == PWR_REASON_BUSY);

    memset(&fx, 0, sizeof(fx));
    CHECK(!pwr_command_commit_first(ok, &fx));
    fx.energy_reset = true;
    CHECK(pwr_command_final_result(ok, &fx, true, false, true).status == 503);
    CHECK(pwr_command_final_result(ok, &fx, true, true, true).status == 200);
    memset(&fx, 0, sizeof(fx));
    fx.settings_apply = true;
    CHECK(pwr_command_final_result(ok, &fx, true, true, false).status == 503);
    CHECK(pwr_command_final_result(ok, &fx, true, true, true).status == 200);
}

/* Contract: the lockout record is exactly the documented 18-byte little-endian layout with its CRC, so a record
 * written by an older build still decodes. The expected bytes are literal, including the CRC, so a changed layout,
 * magic, version, field order, or CRC polynomial fails even when the encoder and decoder change together.
 * Defect it catches: a coupled codec change, which would pass a round trip while every stored lockout became unreadable
 * (fail closed: the relay would stay off until an explicit on). Why no stronger test covers it: the blob is the whole
 * durable format. */
static void test_trip_blob_roundtrip_and_golden(void)
{
    /* generation 7, P2, A, 8123 milli, 5678 s; CRC-16/CCITT-FALSE over the first 16 bytes = 0x581F. */
    static const uint8_t golden[PWR_TRIP_BLOB_LEN] = {
        0x54, 0x01, 0x07, 0x00, 0x00, 0x00, 0x03, 0x02, 0xBB, 0x1F, 0x00, 0x00, 0x2E, 0x16, 0x00, 0x00,
        0x1F, 0x58,
    };
    /* generation 0xFFFFFFFF, P2, A, -1500 milli, 0xFFFFFFFF s; CRC over the same fields = 0x8E31. */
    static const uint8_t golden_wide[PWR_TRIP_BLOB_LEN] = {
        0x54, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0x03, 0x02, 0x24, 0xFA, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0x31, 0x8E,
    };
    pwr_trip_record_t r = sample_rec(), d;
    uint8_t b[PWR_TRIP_BLOB_LEN];

    pwr_trip_encode(&r, b);
    CHECK(memcmp(b, golden, sizeof(golden)) == 0);
    memset(&d, 0, sizeof(d));
    CHECK(pwr_trip_decode(golden, sizeof(golden), &d) == PWR_REC_OK);
    CHECK(d.generation == 7 && d.check == PWR_CHECK_P2 && d.unit == PWR_UNIT_A && d.value_milli == 8123 &&
          d.uptime_s == 5678);
    r.value_milli = -1500;
    r.generation = 0xFFFFFFFFu;
    r.uptime_s = 0xFFFFFFFFu;
    pwr_trip_encode(&r, b);
    CHECK(memcmp(b, golden_wide, sizeof(golden_wide)) == 0);
    memset(&d, 0, sizeof(d));
    CHECK(pwr_trip_decode(golden_wide, sizeof(golden_wide), &d) == PWR_REC_OK);
    CHECK(d.value_milli == -1500 && d.generation == 0xFFFFFFFFu && d.uptime_s == 0xFFFFFFFFu);
}

static void test_trip_blob_rejects(void)
{
    pwr_trip_record_t r = sample_rec(), d;
    uint8_t b[PWR_TRIP_BLOB_LEN + 1], m[PWR_TRIP_BLOB_LEN];
    pwr_trip_encode(&r, b);
    CHECK(pwr_trip_decode(NULL, 0, &d) == PWR_REC_MISSING);
    CHECK(pwr_trip_decode(b, 0, &d) == PWR_REC_ERROR);
    CHECK(pwr_trip_decode(b, PWR_TRIP_BLOB_LEN - 1, &d) == PWR_REC_ERROR);
    CHECK(pwr_trip_decode(b, PWR_TRIP_BLOB_LEN + 1, &d) == PWR_REC_ERROR);
    for (size_t i = 0; i < PWR_TRIP_BLOB_LEN; i++) {
        memcpy(m, b, sizeof(m));
        m[i] ^= 0x10;
        CHECK(pwr_trip_decode(m, sizeof(m), &d) == PWR_REC_ERROR); /* Any byte of damage, including the CRC. */
    }
    /* Contract: the decoder rejects a record whose version is 2 even when every other byte is valid.
     * Defect it catches: a missing version check, which would accept a record written by a newer codec.
     * Why no stronger test covers it: the byte-damage loop above only exercises the CRC check.
     * Both blobs are literal. Fields: generation 7, P2, A, 8123, 5678. CRC-16/CCITT-FALSE (poly 0x1021,
     * init 0xFFFF) over the first 16 bytes, calculated independently: version 1 = 0x581F, version 2 = 0xBB3A. */
    {
        const uint8_t v1[PWR_TRIP_BLOB_LEN] = {
            0x54, 0x01, 0x07, 0x00, 0x00, 0x00, 0x03, 0x02, 0xBB, 0x1F, 0x00, 0x00, 0x2E, 0x16, 0x00, 0x00,
            0x1F, 0x58,
        };
        const uint8_t v2[PWR_TRIP_BLOB_LEN] = {
            0x54, 0x02, 0x07, 0x00, 0x00, 0x00, 0x03, 0x02, 0xBB, 0x1F, 0x00, 0x00, 0x2E, 0x16, 0x00, 0x00,
            0x3A, 0xBB,
        };
        CHECK(pwr_trip_decode(v1, sizeof(v1), &d) == PWR_REC_OK && d.generation == 7 && d.value_milli == 8123);
        CHECK(pwr_trip_decode(v2, sizeof(v2), &d) == PWR_REC_ERROR); /* Same fields, version 2: refused. */
    }
    /* Out-of-range check, unit, or generation zero, with a recomputed CRC through the encoder. */
    r.check = (pwr_check_t)0;
    pwr_trip_encode(&r, m);
    CHECK(pwr_trip_decode(m, sizeof(m), &d) == PWR_REC_ERROR);
    r = sample_rec(); r.check = (pwr_check_t)7;
    pwr_trip_encode(&r, m);
    CHECK(pwr_trip_decode(m, sizeof(m), &d) == PWR_REC_ERROR);
    r = sample_rec(); r.unit = (pwr_unit_t)4;
    pwr_trip_encode(&r, m);
    CHECK(pwr_trip_decode(m, sizeof(m), &d) == PWR_REC_ERROR);
    r = sample_rec(); r.generation = 0;
    pwr_trip_encode(&r, m);
    CHECK(pwr_trip_decode(m, sizeof(m), &d) == PWR_REC_ERROR);
}

/* Contract: the one-byte relay_last record decodes only 0 and 1; a missing key, a blank value, or any other byte is
 * reported as such. Defect it catches: a decoder that treats an unknown byte as on (which would restore the relay on
 * after a corrupt record) or as missing (which would hide a readable but damaged key). Why no stronger test covers it:
 * the boot policy over every record state is the control suite's matrix, which supplies these decoded states; this case
 * pins the decoder's own mapping. */
static void test_relay_last_decode(void)
{
    uint8_t v;
    bool on = true;
    CHECK(pwr_relay_last_decode(NULL, &on) == PWR_REC_MISSING);
    v = 0;
    CHECK(pwr_relay_last_decode(&v, &on) == PWR_REC_OK && !on);
    v = 1;
    CHECK(pwr_relay_last_decode(&v, &on) == PWR_REC_OK && on);
    v = 2;
    CHECK(pwr_relay_last_decode(&v, &on) == PWR_REC_ERROR);
    v = 0xFF;
    CHECK(pwr_relay_last_decode(&v, &on) == PWR_REC_ERROR);
}

/* ---------------------------------------------------------------- relay_last */

static void boot_plain(sim_t *s, pwr_relay_boot_t mode)
{
    s->cfg.relay_boot = mode;
    sim_boot(s, false, false);
}

/* Contract: an off relay change is due at once and the commit-first decision reports true for it, so the owner can
 * write relay_last before it answers 200. Defect it catches: an off write scheduled with the five-second on delay, or
 * a commit-first rule that does not fire, which would let a 200 leave the record saying on.
 * Why no stronger test covers it: the owner task needs FreeRTOS and NVS, so the shipped ordering runs in
 * test/host/pwr_control/test_pwr_owner.c; this case covers the schedule and the decision the owner acts on. */
static void test_off_write_is_due_before_the_result(void)
{
    sim_t s;
    pwr_result_t r;
    pwr_write_plan_t plan;
    pwr_command_t c;
    pwr_effects_t fx;
    sim_new(&s);
    s.nvs.relay_present = true; s.nvs.relay_val = true;
    s.cfg.protect.meter_fail_off = false;   /* The 30 s tick loop is below the P8 delay only when P8 is off. */
    boot_plain(&s, PWR_BOOT_LAST);
    CHECK(s.gpio_relay);
    /* One logic call and its schedule, before any flush: this is the state the owner's result decision reads. */
    memset(&c, 0, sizeof(c));
    memset(&fx, 0, sizeof(fx));
    c.kind = PWR_CMD_RELAY_SET;
    c.source = PWR_SRC_WEB;
    c.observed_trip_generation = s.l.admission_epoch;
    r = pwr_logic_command(&s.l, &c, s.now, &fx);
    CHECK(r.status == 200 && fx.persist_relay && !fx.relay_on);
    sim_apply(&s, &fx);
    CHECK(!s.gpio_relay && s.relay_off_events == 1);
    CHECK(pwr_command_commit_first(r, &fx));                            /* The owner flushes before it reports. */
    plan = pwr_persist_due(&s.ps, s.now, false);                        /* Due at the command instant, not after 5 s. */
    CHECK(plan.kind == PWR_WRITE_RELAY_LAST && !plan.relay_on);
    sim_flush(&s, s.l.ota);
    CHECK(s.nvs.relay_present && !s.nvs.relay_val && s.writes_relay == 1);
    CHECK(pwr_persist_relay_ok(&s.ps));
    CHECK(pwr_persist_due(&s.ps, s.now + US(100), false).kind == PWR_WRITE_NONE);
}

static void test_off_write_failure_retries_every_5s(void)
{
    sim_t s;
    pwr_result_t r;
    sim_new(&s);
    s.nvs.relay_present = true; s.nvs.relay_val = true;
    boot_plain(&s, PWR_BOOT_LAST);
    s.fail_relay = true;
    r = sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);
    CHECK(r.status == 503 && r.reason == PWR_REASON_PERSIST_FAILED);  /* Not "nothing changed": the relay is off. */
    CHECK(!s.gpio_relay && !s.l.relay);
    CHECK(!pwr_persist_relay_ok(&s.ps) && s.nvs.relay_val);            /* The record still says on. */
    CHECK(s.relay_attempts == 1);
    for (int t = 1; t <= 14; t++) {
        s.now += US(1);
        sim_iter(&s, NULL);
        if (t < 5) CHECK(s.relay_attempts == 1);
        if (t >= 5 && t < 10) CHECK(s.relay_attempts == 2);
        if (t >= 10) CHECK(s.relay_attempts == 3);
    }
    s.fail_relay = false;                            /* The flash recovers; the next due attempt (t=15) lands. */
    s.now += US(1);
    sim_iter(&s, NULL);
    CHECK(s.relay_attempts == 4 && !s.nvs.relay_val && pwr_persist_relay_ok(&s.ps));
    for (int i = 0; i < 10; i++) { s.now += US(1); sim_iter(&s, NULL); }
    CHECK(s.relay_attempts == 4);                    /* Done: no further writes. */
}

static void test_g18_failed_off_write_then_reboot_restores_on(void)
{
    /* Known and documented limitation: until a retry succeeds, a power cut restores "on" with relay_boot=last. */
    sim_t s;
    sim_new(&s);
    s.nvs.relay_present = true; s.nvs.relay_val = true;
    boot_plain(&s, PWR_BOOT_LAST);
    s.fail_relay = true;
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);
    CHECK(!s.gpio_relay);
    sim_boot(&s, false, false);                   /* Power cut and boot with the record unchanged. */
    CHECK(s.gpio_relay);                          /* G18: restored on. */
    s.cfg.relay_boot = PWR_BOOT_OFF;
    sim_boot(&s, false, false);
    CHECK(!s.gpio_relay);                         /* relay_boot=off is not affected. */
    CHECK(pwr_persist_due(&s.ps, s.now + US(100), false).kind == PWR_WRITE_NONE); /* Boot manufactures no write. */
}

static void test_on_written_after_5s(void)
{
    sim_t s;
    pwr_write_plan_t p;
    sim_new(&s);
    boot_plain(&s, PWR_BOOT_LAST);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    CHECK(s.gpio_relay && s.writes_relay == 0);
    s.now += US(4.999);
    CHECK(pwr_persist_due(&s.ps, s.now, false).kind == PWR_WRITE_NONE);
    s.now += 1000 - 1 + 1;                        /* Exactly 5 s after the change. */
    CHECK(s.now == US(1000) + US(5));
    p = pwr_persist_due(&s.ps, s.now, false);
    CHECK(p.kind == PWR_WRITE_RELAY_LAST && p.relay_on);
    sim_iter(&s, NULL);
    CHECK(s.writes_relay == 1 && s.nvs.relay_val);
}

static void test_on_delay_restarts_and_stale_on_cancelled(void)
{
    sim_t s;
    sim_new(&s);
    boot_plain(&s, PWR_BOOT_LAST);
    /* on, off after 3 s: the delayed on write is cancelled by the off write. */
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    s.now += US(3);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);
    CHECK(s.writes_relay == 1 && !s.nvs.relay_val);
    for (int i = 0; i < 20; i++) { s.now += US(1); sim_iter(&s, NULL); }
    CHECK(s.writes_relay == 1 && !s.nvs.relay_val);   /* The stale "on" never lands. */
    /* Rapid on, off, on: the on write waits 5 s after the last change. */
    sim_new(&s);
    boot_plain(&s, PWR_BOOT_LAST);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    s.now += US(1);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);
    s.now += US(1);
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    CHECK(s.writes_relay == 1 && !s.nvs.relay_val);   /* Only the off write so far. */
    {
        int64_t t_on = s.now;
        s.now = t_on + US(4.9);
        sim_iter(&s, NULL);
        CHECK(s.writes_relay == 1);
        s.now = t_on + US(5);
        sim_iter(&s, NULL);
        CHECK(s.writes_relay == 2 && s.nvs.relay_val);
    }
}

static void test_failed_on_write_retries_while_on_and_stops_when_off(void)
{
    sim_t s;
    sim_new(&s);
    boot_plain(&s, PWR_BOOT_LAST);
    s.fail_relay = true;
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    for (int i = 0; i < 16; i++) { s.now += US(1); sim_iter(&s, NULL); }
    CHECK(s.relay_attempts == 3);                     /* t=5, 10, 15 */
    CHECK(pwr_persist_relay_ok(&s.ps));               /* A failing on write is the safe direction: no warning. */
    s.fail_relay = false;
    sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0);   /* Off replaces the pending on. */
    CHECK(s.writes_relay == 1 && !s.nvs.relay_val);
    for (int i = 0; i < 20; i++) { s.now += US(1); sim_iter(&s, NULL); }
    CHECK(s.writes_relay == 1);
}

static void test_stale_plan_generation_ignored(void)
{
    pwr_persist_state_t ps;
    pwr_boot_records_t r;
    pwr_write_plan_t on_plan, off_plan;
    memset(&r, 0, sizeof(r));
    pwr_persist_init(&ps, &r, US(0));
    pwr_persist_relay_changed(&ps, true, US(0));
    on_plan = pwr_persist_due(&ps, US(5), false);
    CHECK(on_plan.kind == PWR_WRITE_RELAY_LAST && on_plan.relay_on);
    pwr_persist_relay_changed(&ps, false, US(5.5));             /* Off arrives while the on write is in flight. */
    pwr_persist_complete(&ps, &on_plan, true, US(6));           /* Late success of the stale on plan. */
    CHECK(ps.relay_dirty && !ps.relay_value);                   /* The off write is still owed. */
    off_plan = pwr_persist_due(&ps, US(6), false);
    CHECK(off_plan.kind == PWR_WRITE_RELAY_LAST && !off_plan.relay_on && off_plan.generation != on_plan.generation);
    pwr_persist_complete(&ps, &on_plan, false, US(6));          /* Late failure of the stale plan changes nothing. */
    CHECK(!ps.relay_fail);
    pwr_persist_complete(&ps, &off_plan, true, US(6.1));
    CHECK(!ps.relay_dirty);
    pwr_persist_complete(&ps, &on_plan, true, US(7));           /* Cannot resurrect the on value either. */
    CHECK(!ps.relay_dirty && !ps.relay_value);
}

static void test_safe_mode_and_init_failure_write_nothing(void)
{
    for (int mode = 0; mode < 2; mode++) {
        sim_t s;
        pwr_result_t r;
        sim_new(&s);
        s.nvs.relay_present = true; s.nvs.relay_val = true;
        s.cfg.relay_boot = PWR_BOOT_ON;
        sim_boot(&s, mode == 0, mode == 1);
        CHECK(!s.gpio_relay);                              /* Outputs stay as early init left them. */
        CHECK(!s.l.ready);
        r = sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
        CHECK(r.status == 503 && r.reason == PWR_REASON_NOT_READY);
        for (int i = 0; i < 30; i++) { s.now += US(1); sim_iter(&s, NULL); }
        CHECK(s.writes_relay == 0 && s.relay_attempts == 0 && s.writes_trip == 0 && s.writes_energy == 0);
        CHECK(s.nvs.relay_val);                            /* The old record is untouched. */
        CHECK(!s.gpio_relay);
    }
}

static void test_boot_restoration_manufactures_no_state(void)
{
    sim_t s;
    sim_new(&s);
    s.nvs.relay_present = true; s.nvs.relay_val = true;
    s.cfg.protect.meter_fail_off = false;   /* The 30 s tick loop is below the P8 delay only when P8 is off. */
    boot_plain(&s, PWR_BOOT_LAST);
    CHECK(s.gpio_relay);
    for (int i = 0; i < 30; i++) { s.now += US(1); sim_iter(&s, NULL); }
    CHECK(s.relay_attempts == 0 && s.writes_relay == 0);
    sim_new(&s);
    s.cfg.protect.meter_fail_off = false;                /* Keep the 30 s tick loop below the P8 delay. */
    boot_plain(&s, PWR_BOOT_ON);                         /* relay_boot=on over a missing record. */
    CHECK(s.gpio_relay);
    for (int i = 0; i < 30; i++) { s.now += US(1); sim_iter(&s, NULL); }
    CHECK(s.relay_attempts == 0 && !s.nvs.relay_present);
}

/* ---------------------------------------------------------------- lockout write order and generations */

static void test_trip_writes_lockout_first_then_relay(void)
{
    pwr_persist_state_t ps;
    pwr_boot_records_t br;
    pwr_trip_record_t rec = sample_rec();
    pwr_write_plan_t p1, p2;
    memset(&br, 0, sizeof(br));
    pwr_persist_init(&ps, &br, US(0));
    rec.generation = 1;
    pwr_persist_relay_changed(&ps, false, US(10));
    pwr_persist_trip_set(&ps, &rec, US(10));
    p1 = pwr_persist_due(&ps, US(10), false);
    CHECK(p1.kind == PWR_WRITE_TRIP_SET && p1.trip.generation == 1);
    pwr_persist_complete(&ps, &p1, true, US(10));
    p2 = pwr_persist_due(&ps, US(10), false);
    CHECK(p2.kind == PWR_WRITE_RELAY_LAST && !p2.relay_on);
    pwr_persist_complete(&ps, &p2, true, US(10));
    CHECK(pwr_persist_due(&ps, US(11), false).kind == PWR_WRITE_NONE);
    CHECK(pwr_persist_trip_ok(&ps) && pwr_persist_relay_ok(&ps));
}

static void test_trip_write_failure_sets_persist_ok_false_and_retries(void)
{
    pwr_persist_state_t ps;
    pwr_boot_records_t br;
    pwr_trip_record_t rec = sample_rec();
    pwr_write_plan_t p;
    memset(&br, 0, sizeof(br));
    pwr_persist_init(&ps, &br, US(0));
    rec.generation = 1;
    pwr_persist_trip_set(&ps, &rec, US(10));
    p = pwr_persist_due(&ps, US(10), false);
    pwr_persist_complete(&ps, &p, false, US(10));
    CHECK(!pwr_persist_trip_ok(&ps));
    CHECK(pwr_persist_due(&ps, US(14.9), false).kind == PWR_WRITE_NONE);
    p = pwr_persist_due(&ps, US(15), false);
    CHECK(p.kind == PWR_WRITE_TRIP_SET && p.trip_generation == 1);
    pwr_persist_complete(&ps, &p, true, US(15));
    CHECK(pwr_persist_trip_ok(&ps));
}

static void test_trip_generation_races(void)
{
    pwr_persist_state_t ps;
    pwr_boot_records_t br;
    pwr_trip_record_t g1 = sample_rec(), g2 = sample_rec();
    pwr_write_plan_t set1, clr1, set2;
    memset(&br, 0, sizeof(br));
    pwr_persist_init(&ps, &br, US(0));
    g1.generation = 1; g2.generation = 2;
    pwr_persist_trip_set(&ps, &g1, US(10));
    set1 = pwr_persist_due(&ps, US(10), false);
    /* Explicit ON clears generation 1 while its write is in flight. */
    pwr_persist_trip_clear(&ps, 1, US(10.1));
    clr1 = pwr_persist_due(&ps, US(10.1), false);
    CHECK(clr1.kind == PWR_WRITE_TRIP_CLEAR && clr1.trip_generation == 1);
    /* A new trip (generation 2) arrives before the clear lands. */
    pwr_persist_trip_set(&ps, &g2, US(10.2));
    pwr_persist_complete(&ps, &set1, true, US(10.3));      /* Stale set of generation 1: ignored. */
    pwr_persist_complete(&ps, &clr1, true, US(10.3));      /* Stale clear of generation 1: must not erase generation 2. */
    set2 = pwr_persist_due(&ps, US(10.3), false);
    CHECK(set2.kind == PWR_WRITE_TRIP_SET && set2.trip_generation == 2);
    /* A late clear request for generation 1 never replaces the newer write. */
    pwr_persist_trip_clear(&ps, 1, US(10.4));
    set2 = pwr_persist_due(&ps, US(10.4), false);
    CHECK(set2.kind == PWR_WRITE_TRIP_SET && set2.trip_generation == 2);
    pwr_persist_complete(&ps, &set2, true, US(10.5));
    CHECK(pwr_persist_due(&ps, US(11), false).kind == PWR_WRITE_NONE);
    /* A stale set of generation 1 cannot be re-planned either. */
    pwr_persist_trip_set(&ps, &g1, US(12));
    CHECK(pwr_persist_due(&ps, US(12), false).kind == PWR_WRITE_NONE);
}

/* ---------------------------------------------------------------- energy */

static void energy_boot(sim_t *s, uint64_t reported)
{
    sim_new(s);
    s->nvs.energy_present = true;
    s->nvs.energy_mwh = reported;
    sim_boot(s, false, false);
}

static void test_energy_checkpoint_boundaries(void)
{
    sim_t s;
    int64_t t0;
    energy_boot(&s, 5000);
    t0 = s.now;
    CHECK(s.ps.energy_reported_mwh == 5000 && s.ps.energy_ram_mwh == 5000);
    /* 10 Wh delta before 60 s: not due. */
    pwr_persist_energy_update(&s.ps, 5000 + 10000);
    CHECK(pwr_persist_due(&s.ps, t0 + US(59.999999), false).kind == PWR_WRITE_NONE);
    CHECK(pwr_persist_due(&s.ps, t0 + US(60), false).kind == PWR_WRITE_ENERGY);     /* Exactly 60 s and 10 Wh. */
    /* 9.999 Wh at 60 s is below the delta. */
    pwr_persist_energy_update(&s.ps, 5000 + 9999);
    CHECK(pwr_persist_due(&s.ps, t0 + US(60), false).kind == PWR_WRITE_NONE);
    CHECK(pwr_persist_due(&s.ps, t0 + US(1799.999999), false).kind == PWR_WRITE_NONE);
    CHECK(pwr_persist_due(&s.ps, t0 + US(1800), false).kind == PWR_WRITE_ENERGY);   /* 30 min with any delta. */
    /* 1 mWh at 30 min. */
    pwr_persist_energy_update(&s.ps, 5001);
    CHECK(pwr_persist_due(&s.ps, t0 + US(1799), false).kind == PWR_WRITE_NONE);
    CHECK(pwr_persist_due(&s.ps, t0 + US(1800), false).kind == PWR_WRITE_ENERGY);
    /* No delta: never due. */
    pwr_persist_energy_update(&s.ps, 5000);
    CHECK(pwr_persist_due(&s.ps, t0 + US(100000), false).kind == PWR_WRITE_NONE);
    /* A huge delta before 60 s is not due. */
    pwr_persist_energy_update(&s.ps, 5000 + 1000000);
    CHECK(pwr_persist_due(&s.ps, t0 + US(30), false).kind == PWR_WRITE_NONE);
}

/* Contract: a successful checkpoint advances the reported total and restarts the 60 s clock, so the next write needs
 * another full minute even when the delta is large. Defect it catches: a success that updates the record but not the
 * reported value (the next delta is computed from a stale base) or one that leaves the clock alone (a write every
 * check). Why no stronger test covers it: test_energy_checkpoint_boundaries covers the due rule alone; this case runs
 * the scheduler's success path through the simulator's flush. */
static void test_energy_success_updates_reported_and_clock(void)
{
    sim_t s;
    int64_t t0;
    energy_boot(&s, 0);
    t0 = s.now;
    pwr_persist_energy_update(&s.ps, 20000);
    s.now = t0 + US(60);
    sim_flush(&s, false);
    CHECK(s.writes_energy == 1 && s.nvs.energy_mwh == 20000 && s.ps.energy_reported_mwh == 20000);
    pwr_persist_energy_update(&s.ps, 40000);
    s.now = t0 + US(119);
    sim_flush(&s, false);
    CHECK(s.writes_energy == 1);                       /* 59 s since the last success. */
    s.now = t0 + US(120);
    sim_flush(&s, false);
    CHECK(s.writes_energy == 2 && s.nvs.energy_mwh == 40000);
}

/* Contract: a failed energy checkpoint retries at the 60 s minimum interval. The first attempt is at the literal 60 s,
 * no intervening 1 s check attempts again, the next attempt is at exactly 120 s, and an hour of failing checks attempts
 * once per minute (3660 / 60 = 61) while the reported total stays at the last committed value; the first attempt after
 * the flash recovers commits the pending total. Every interval and count is a literal.
 * Defect it catches: a retry storm that attempts on every check, a skipped or longer retry that loses an hour of
 * attempts, a failed write reported as committed, and a recovery that does not commit. Why no stronger test covers it:
 * this is the whole retry rule of the scheduler; the owner that polls it runs in
 * test/host/pwr_control/test_pwr_owner.c. */
static void test_energy_failed_write_throttle_and_recovery(void)
{
    sim_t s;
    int64_t t0;
    energy_boot(&s, 1000);
    t0 = s.now;
    pwr_persist_energy_update(&s.ps, 1000 + 50000);
    s.fail_energy = true;
    s.now = t0 + US(60);
    sim_flush(&s, false);
    CHECK(s.energy_attempts == 1);                      /* The first attempt at the 60 s minimum. */
    for (int i = 1; i < 60; i++) { s.now = t0 + US(60 + i); sim_flush(&s, false); }
    CHECK(s.energy_attempts == 1);                      /* Next 1 s checks: no flash attempt. */
    s.now = t0 + US(120);
    sim_flush(&s, false);
    CHECK(s.energy_attempts == 2);                      /* Exactly one minute after the failed attempt. */
    for (int t = 121; t <= 3660; t++) {
        s.now = t0 + US(t);
        sim_flush(&s, false);
    }
    CHECK(s.energy_attempts == 61);                     /* One attempt per minute over the hour. */
    CHECK(s.ps.energy_reported_mwh == 1000);            /* Failed writes keep the old reported total. */
    s.fail_energy = false;
    s.now = t0 + US(3660) + US(60);
    sim_flush(&s, false);
    CHECK(s.energy_attempts == 62 && s.ps.energy_reported_mwh == 51000 && s.nvs.energy_mwh == 51000);
}

/* Contract: one OTA gate writes each checkpoint at most once: the relay and energy records are attempted at the gate,
 * a later due check while the gate is held writes nothing more, a new gate arms the extra write again, and when those
 * attempts fail each is made once per gate without advancing the reported energy.
 * Defect it catches: a checkpoint repeated on every due check during an upload (which holds the upload up), a new gate
 * that never writes, and a failed checkpoint reported as committed.
 * Why no stronger test covers it: the owner's gate is device-only; this case covers the persistence plans it starts,
 * and test_pwr_owner.c (test_owner_ota_gate_survives_checkpoint_failure) covers the gate decision on those failures. */
static void test_energy_ota_checkpoint_once(void)
{
    sim_t s;
    sim_t f;
    pwr_write_plan_t p;
    energy_boot(&s, 100);
    s.cfg.relay_boot = PWR_BOOT_OFF;
    pwr_persist_energy_update(&s.ps, 100 + 5);        /* Tiny delta, far from every threshold. */
    CHECK(pwr_persist_due(&s.ps, s.now + US(1), false).kind == PWR_WRITE_NONE);
    pwr_persist_ota_begin(&s.ps, s.gpio_relay, s.now);
    sim_flush(&s, true);
    CHECK(s.writes_relay == 1 && s.writes_energy == 1 && s.nvs.energy_mwh == 105); /* Both checkpoints, immediately. */
    pwr_persist_energy_update(&s.ps, 120);
    p = pwr_persist_due(&s.ps, s.now + US(1), true);
    CHECK(p.kind == PWR_WRITE_NONE);                   /* The extra write happens once per gate. */
    pwr_persist_ota_begin(&s.ps, false, s.now + US(100));   /* A new gate (after a failed upload) arms it again. */
    p = pwr_persist_due(&s.ps, s.now + US(100), true);
    CHECK(p.kind == PWR_WRITE_RELAY_LAST);
    /* A failing gate that records relay on: the on record is written at once (not after the 5 s on delay), one
     * attempt per record, no immediate repeat, and no reported energy. */
    energy_boot(&f, 0);
    pwr_persist_energy_update(&f.ps, 50);
    f.fail_energy = true;
    f.fail_relay = true;
    pwr_persist_ota_begin(&f.ps, true, f.now);
    sim_flush(&f, true);
    CHECK(f.energy_attempts == 1 && f.relay_attempts == 1);
    sim_flush(&f, true);
    CHECK(f.energy_attempts == 1 && f.relay_attempts == 1);      /* No immediate repeat. */
    CHECK(f.ps.energy_reported_mwh == 0 && f.nvs.energy_mwh == 0); /* A failed write is not reported as committed. */
}

static void test_energy_unreadable_record(void)
{
    sim_t s;
    sim_new(&s);
    s.nvs.energy_error = true;
    sim_boot(&s, false, false);
    {
        uint64_t m = 123;
        CHECK(!pwr_persist_energy_reported(&s.ps, &m));         /* Unavailable, not zero. */
    }
    pwr_persist_energy_update(&s.ps, 500000);
    s.now += US(10000);
    CHECK(pwr_persist_due(&s.ps, s.now, false).kind == PWR_WRITE_NONE);   /* No silent overwrite of a corrupt record. */
    CHECK(pwr_persist_due(&s.ps, s.now, true).kind == PWR_WRITE_NONE);
    /* A failed explicit reset leaves it unavailable. */
    s.fail_energy = true;
    {
        pwr_result_t r = sim_cmd(&s, PWR_CMD_ENERGY_RESET, PWR_SRC_WEB, false, 0);
        uint64_t m;
        CHECK(r.status == 503 && r.reason == PWR_REASON_PERSIST_FAILED);
        CHECK(!pwr_persist_energy_reported(&s.ps, &m));
    }
    s.fail_energy = false;
    {
        pwr_result_t r = sim_cmd(&s, PWR_CMD_ENERGY_RESET, PWR_SRC_WEB, false, 0);
        uint64_t m = 9;
        CHECK(r.status == 200);
        CHECK(pwr_persist_energy_reported(&s.ps, &m) && m == 0 && s.nvs.energy_mwh == 0);
    }
}

static void test_energy_reset_atomic_and_failure(void)
{
    sim_t s;
    energy_boot(&s, 7000);
    pwr_energy_init(&s.e, PWR_ENERGY_RUNNING24);
    s.e.total_mwh = 7000;
    pwr_energy_poll(&s.e, true, 100, 0x5E31);          /* Baseline. */
    pwr_energy_poll(&s.e, true, 900, 0x5E31);          /* Adds 800 pulses. */
    CHECK(s.e.total_mwh > 7000 && s.e.have_baseline);
    pwr_persist_energy_update(&s.ps, s.e.total_mwh);
    /* Failed reset: old total, old remainder, old baseline, persist_failed. */
    s.fail_energy = true;
    {
        uint64_t rem = s.e.remainder, tot = s.e.total_mwh;
        pwr_result_t r = sim_cmd(&s, PWR_CMD_ENERGY_RESET, PWR_SRC_WEB, false, 0);
        CHECK(r.status == 503 && r.reason == PWR_REASON_PERSIST_FAILED);
        CHECK(s.ps.energy_reported_mwh == 7000 && s.e.total_mwh == tot && s.e.remainder == rem && s.e.have_baseline);
        CHECK(s.nvs.energy_mwh == 7000);
    }
    /* Successful reset: zero committed first, then reported zero; baseline and remainder cleared together. */
    s.fail_energy = false;
    {
        pwr_result_t r = sim_cmd(&s, PWR_CMD_ENERGY_RESET, PWR_SRC_WEB, false, 0);
        CHECK(r.status == 200);
        CHECK(s.nvs.energy_mwh == 0 && s.ps.energy_reported_mwh == 0 && s.e.total_mwh == 0 && s.e.remainder == 0 && !s.e.have_baseline);
        CHECK(pwr_persist_energy_reported(&s.ps, &(uint64_t){0}));
    }
    /* Pre-reset pulses cannot return: the next read at the old counter value is a new baseline. */
    CHECK(pwr_energy_poll(&s.e, true, 900, 0x5E31) == 0 && s.e.total_mwh == 0);
    /* A plan made before the reset is stale afterwards. */
    {
        pwr_write_plan_t old;
        pwr_persist_energy_update(&s.ps, 40000);
        s.now += US(100);
        old = pwr_persist_due(&s.ps, s.now, false);
        CHECK(old.kind == PWR_WRITE_ENERGY);
        sim_cmd(&s, PWR_CMD_ENERGY_RESET, PWR_SRC_WEB, false, 0);
        pwr_persist_complete(&s.ps, &old, true, s.now);
        CHECK(s.ps.energy_reported_mwh == 0);
    }
}

/* Contract: an explicit energy reset is one armed plan in the persistence scheduler (E5), so the flush loop is
 * the only energy writer. The armed plan outranks a due relay write; a failed attempt stays pending and is due
 * again after one interval; a second arm replaces the first. Every value below is a literal.
 * Defect it catches: a reset written by a second direct writer instead of the scheduler, a failed reset that is
 * dropped instead of retried, or an arm that queues behind a relay write and misses the command result. Why no
 * stronger test covers it: the atomic reset test proves one-shot success and failure, but only the scheduler
 * order and the retry timing prove the single-writer path; the shipped owner that runs this scheduler is covered by
 * test/host/pwr_control/test_pwr_owner.c. */
static void test_energy_reset_scheduler_single_writer(void)
{
    sim_t s;
    pwr_write_plan_t plan;
    energy_boot(&s, 7000);
    /* A due relay write waits while an armed reset is pending. */
    pwr_persist_relay_changed(&s.ps, false, s.now);
    CHECK(pwr_persist_due(&s.ps, s.now, false).kind == PWR_WRITE_RELAY_LAST);
    pwr_persist_energy_reset(&s.ps, s.now);
    CHECK(pwr_persist_energy_reset_pending(&s.ps));
    plan = pwr_persist_due(&s.ps, s.now, false);
    CHECK(plan.kind == PWR_WRITE_ENERGY_RESET && plan.energy_mwh == 0); /* The scheduler emits the zero plan. */
    pwr_persist_complete(&s.ps, &plan, true, s.now);
    CHECK(!pwr_persist_energy_reset_pending(&s.ps) && s.ps.energy_reported_mwh == 0);
    plan = pwr_persist_due(&s.ps, s.now, false);
    CHECK(plan.kind == PWR_WRITE_RELAY_LAST); /* The relay write runs after the reset retired. */
    pwr_persist_complete(&s.ps, &plan, true, s.now);
    /* A failed reset stays pending and is due again after one interval, not at once. */
    pwr_persist_energy_update(&s.ps, 9000);
    s.fail_energy = true;
    {
        pwr_result_t r = sim_cmd(&s, PWR_CMD_ENERGY_RESET, PWR_SRC_WEB, false, 0);
        CHECK(r.status == 503 && r.reason == PWR_REASON_PERSIST_FAILED);
    }
    CHECK(pwr_persist_energy_reset_pending(&s.ps));
    CHECK(pwr_persist_due(&s.ps, s.now, false).kind == PWR_WRITE_NONE);
    CHECK(pwr_persist_due(&s.ps, s.now + 4999999, false).kind == PWR_WRITE_NONE); /* One microsecond early. */
    plan = pwr_persist_due(&s.ps, s.now + 5000000, false);                         /* Literal five-second retry. */
    CHECK(plan.kind == PWR_WRITE_ENERGY_RESET);
    /* A re-arm while the original retry deadline is still ahead replaces it with that new deadline. */
    pwr_persist_energy_reset(&s.ps, s.now + 1000000);
    CHECK(pwr_persist_due(&s.ps, s.now + 999999, false).kind == PWR_WRITE_NONE);
    CHECK(pwr_persist_due(&s.ps, s.now + 1000000, false).kind == PWR_WRITE_ENERGY_RESET);
    s.fail_energy = false;
    s.now += 1000000;
    sim_flush(&s, false);
    CHECK(!pwr_persist_energy_reset_pending(&s.ps) && s.ps.energy_reported_mwh == 0 && s.nvs.energy_mwh == 0);
}

/* Contract: the completion of a stock Touch reset keeps the energy counted after the reset, because the Touch reset
 * already cleared RAM when it applied; a native reset clears RAM only at completion. Values are literals.
 * Defect it catches: a Touch zero write that succeeds after a failed attempt and clears RAM a second time, which
 * discards the energy counted during the retry interval.
 * Why no stronger test covers it: test_energy_reset_scheduler_single_writer checks only the native path, where a second
 * clear is the intended behavior. */
static void test_touch_energy_reset_keeps_later_count(void)
{
    sim_t s;
    pwr_write_plan_t plan;

    energy_boot(&s, 7000);
    pwr_energy_reset(&s.e); /* The Touch reset cleared RAM when it applied. */
    pwr_persist_energy_reset(&s.ps, s.now);
    s.e.total_mwh = 12; /* The meter counted 12 mWh while the zero write waited. */
    pwr_persist_energy_update(&s.ps, 12);
    plan = pwr_persist_due(&s.ps, s.now, false);
    CHECK(plan.kind == PWR_WRITE_ENERGY_RESET && plan.energy_mwh == 0);
    pwr_persist_complete_energy_reset(&s.ps, &s.e, true, true, s.now);
    CHECK(!pwr_persist_energy_reset_pending(&s.ps));
    CHECK(s.e.total_mwh == 12); /* Not cleared again. */
    CHECK(s.ps.energy_ram_mwh == 12 && s.ps.energy_reported_mwh == 0);
    /* The native path still clears RAM at completion. */
    pwr_persist_energy_reset(&s.ps, s.now);
    plan = pwr_persist_due(&s.ps, s.now, false);
    CHECK(plan.kind == PWR_WRITE_ENERGY_RESET);
    pwr_persist_complete_energy_reset(&s.ps, &s.e, false, true, s.now);
    CHECK(s.e.total_mwh == 0);
}

static void test_energy_reboot_monotonic(void)
{
    sim_t s;
    uint64_t last = 0;
    energy_boot(&s, 0);
    for (int cycle = 0; cycle < 5; cycle++) {
        uint64_t m = 0;
        CHECK(pwr_persist_energy_reported(&s.ps, &m) && m >= last);
        last = m;
        pwr_persist_energy_update(&s.ps, m + 25000);
        s.now += US(60);
        sim_flush(&s, false);
        CHECK(s.ps.energy_reported_mwh == m + 25000);
        /* A little more energy is counted but not yet written, then the power fails. */
        pwr_persist_energy_update(&s.ps, m + 25000 + 3000);
        sim_boot(&s, false, false);                     /* Reboot: RAM total is lost, the record stays. */
        CHECK(s.ps.energy_reported_mwh == m + 25000);   /* Reported never decreases; the unwritten part is lost. */
        CHECK(s.ps.energy_ram_mwh == s.ps.energy_reported_mwh);
    }
}

/* Contract: the one scheduler serializes the named keys after the lockout, energy reset, relay, and energy plans;
 * a failed write retries 5 s later with the same generation; a request during a write keeps the key pending after a
 * stale success. Defect it catches: a key written outside the scheduler, a lost request during a write, a stale
 * completion that clears a newer request, or a retry storm.
 * Why no stronger test: the owner NVS adapter needs ESP-IDF; the pure scheduler is the whole ordering layer. */
static void test_slot_scheduler(void)
{
    pwr_persist_state_t ps;
    pwr_boot_records_t br;
    pwr_write_plan_t plan;
    uint64_t gen;

    memset(&br, 0, sizeof(br));
    br.energy_state = PWR_REC_OK;
    pwr_persist_init(&ps, &br, US(0));
    /* Order: relay, then the runtime slot, then the Touch peer slot. */
    pwr_persist_relay_changed(&ps, false, US(0));
    pwr_persist_slot_request(&ps, PWR_SLOT_RUNTIME, false, US(0));
    pwr_persist_slot_request(&ps, PWR_SLOT_TOUCH_PEER, false, US(0));
    plan = pwr_persist_due(&ps, US(0), false);
    CHECK(plan.kind == PWR_WRITE_RELAY_LAST);
    pwr_persist_complete(&ps, &plan, true, US(0));
    plan = pwr_persist_due(&ps, US(0), false);
    CHECK(plan.kind == PWR_WRITE_SLOT && plan.slot == PWR_SLOT_RUNTIME);
    gen = plan.generation;
    pwr_persist_complete(&ps, &plan, true, US(0));
    CHECK(pwr_persist_slot_ok(&ps, PWR_SLOT_RUNTIME));
    plan = pwr_persist_due(&ps, US(0), false);
    CHECK(plan.kind == PWR_WRITE_SLOT && plan.slot == PWR_SLOT_TOUCH_PEER);
    pwr_persist_complete(&ps, &plan, true, US(0));
    CHECK(pwr_persist_due(&ps, US(0), false).kind == PWR_WRITE_NONE);

    /* A failed write retries after 5 s with the same generation. */
    pwr_persist_slot_request(&ps, PWR_SLOT_RUNTIME, false, US(10));
    gen = ps.slot[PWR_SLOT_RUNTIME].gen;
    plan = pwr_persist_due(&ps, US(10), false);
    CHECK(plan.kind == PWR_WRITE_SLOT && plan.generation == gen);
    pwr_persist_complete(&ps, &plan, false, US(10));
    CHECK(!pwr_persist_slot_ok(&ps, PWR_SLOT_RUNTIME));
    CHECK(pwr_persist_due(&ps, US(14), false).kind == PWR_WRITE_NONE);
    plan = pwr_persist_due(&ps, US(15), false);
    CHECK(plan.kind == PWR_WRITE_SLOT && plan.generation == gen);
    pwr_persist_complete(&ps, &plan, true, US(15));
    CHECK(pwr_persist_slot_ok(&ps, PWR_SLOT_RUNTIME) &&
          pwr_persist_due(&ps, US(15), false).kind == PWR_WRITE_NONE);

    /* A request during a write keeps the key pending after the stale success. */
    pwr_persist_slot_request(&ps, PWR_SLOT_TOUCH_PEER, false, US(20));
    plan = pwr_persist_due(&ps, US(20), false);
    CHECK(plan.kind == PWR_WRITE_SLOT && plan.slot == PWR_SLOT_TOUCH_PEER);
    pwr_persist_slot_request(&ps, PWR_SLOT_TOUCH_PEER, true, US(20)); /* An erase replaces the write mid-flight. */
    pwr_persist_complete(&ps, &plan, true, US(20));                   /* Stale: older generation. */
    CHECK(ps.slot[PWR_SLOT_TOUCH_PEER].pending);
    plan = pwr_persist_due(&ps, US(20), false);
    CHECK(plan.kind == PWR_WRITE_SLOT_ERASE && plan.slot == PWR_SLOT_TOUCH_PEER &&
          plan.generation == ps.slot[PWR_SLOT_TOUCH_PEER].gen);
    pwr_persist_complete(&ps, &plan, true, US(20));
    CHECK(!ps.slot[PWR_SLOT_TOUCH_PEER].pending);
}

int main(void)
{
    RUN(test_command_result_rules);
    RUN(test_trip_blob_roundtrip_and_golden);
    RUN(test_trip_blob_rejects);
    RUN(test_relay_last_decode);
    RUN(test_off_write_is_due_before_the_result);
    RUN(test_off_write_failure_retries_every_5s);
    RUN(test_g18_failed_off_write_then_reboot_restores_on);
    RUN(test_on_written_after_5s);
    RUN(test_on_delay_restarts_and_stale_on_cancelled);
    RUN(test_failed_on_write_retries_while_on_and_stops_when_off);
    RUN(test_stale_plan_generation_ignored);
    RUN(test_safe_mode_and_init_failure_write_nothing);
    RUN(test_boot_restoration_manufactures_no_state);
    RUN(test_trip_writes_lockout_first_then_relay);
    RUN(test_trip_write_failure_sets_persist_ok_false_and_retries);
    RUN(test_trip_generation_races);
    RUN(test_energy_checkpoint_boundaries);
    RUN(test_energy_success_updates_reported_and_clock);
    RUN(test_energy_failed_write_throttle_and_recovery);
    RUN(test_energy_ota_checkpoint_once);
    RUN(test_energy_unreadable_record);
    RUN(test_energy_reset_atomic_and_failure);
    RUN(test_touch_energy_reset_keeps_later_count);
    RUN(test_energy_reset_scheduler_single_writer);
    RUN(test_energy_reboot_monotonic);
    RUN(test_slot_scheduler);
    REPORT();
}
