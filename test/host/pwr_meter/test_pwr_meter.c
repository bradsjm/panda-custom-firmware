/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_meter_logic.c and the real pwr_meter.c step machine.
 *
 * Contract: the HLW8110 frame layout, the stock conversion formulas, the energy arithmetic, and the shipped
 * pwr_meter.c six-step poll machine. The framing is confirmed by docs/hardware-pwr.md#power-metering and by the
 * vendor datasheet (see pwr_meter_logic.h): a write frame is 0xA5, the register with bit 7 set, the data, and an
 * inverted byte-sum checksum that includes 0xA5; the reply is the data bytes and the checksum; the special command
 * frames; the five init writes. The datasheet vectors are in test_datasheet_vectors. No bench run has confirmed the
 * layout on the real part. Conversion vectors come from the formulas in docs/hardware-pwr.md, computed independently
 * with exact fractions (Python fractions module) at authoring time. The driver group runs the shipped
 * one-transaction-per-step machine against a scripted UART device and checks the 0x42 word, the six-poll cycle, and
 * the stock-facing telemetry cache. Counting needs successful initialization and a new baseline after recovery.
 *
 * Defects these tests catch: a wrong frame header, checksum scope, address bit, byte order, or accepted short reply;
 * a wrong conversion scale or sign; a fabricated value for a stale, failed, or nonfinite reading; a lost energy scale
 * or remainder; a driver that blocks on a reply, accepts a late one, or publishes a half-finished or half-reset
 * cycle; or a stored energy total reported as live while initialization fails.
 *
 * Why no stronger test covers it: the real HLW8110 and the owner task need a device, so the pure codec, conversion,
 * and energy arithmetic plus the shipped pwr_meter.c step machine against a scripted UART are the whole host-reachable
 * layer, with literal datasheet, conversion, and energy vectors as the oracle. The owner-side callers are covered by
 * test/host/pwr_control/test_pwr_owner.c. */
#include <string.h>

#include "pwr_meter.h"
#include "pwr_meter_logic.h"
#include "pwr_test.h"
#include "uart_stub.h"

static const pwr_coefficients_t COEF = {.rms_iac = 0x4D2A, .rms_uc = 0x9C40, .power_pac = 0x6A0B, .energy_ac = 0x5E31};

/* ---------------------------------------------------------------- frame codec */
/* Group contract: the confirmed HLW8110 request and reply frames, the special commands, the five init writes, the
 * datasheet vectors, and rejection of malformed replies.
 * Defect this group catches: a wrong header, checksum, address bit, data order, command byte, or accepted short frame.
 * Why no stronger test: the codec has no device on the host; the datasheet and decoded stock frames are the oracle. */

static void test_write_frame_layout_confirmed(void)
{
    uint8_t f[PWR_HLW_WRITE_MAX];
    const uint8_t syscon[2] = {0x0A, 0x04};
    size_t n = pwr_hlw_encode_write(0x00, syscon, 2, f);
    CHECK(n == 5);
    CHECK(f[0] == 0xA5);
    CHECK(f[1] == 0x80); /* Register 0x00 with bit 7 set. */
    CHECK(f[2] == 0x0A && f[3] == 0x04);
    CHECK(f[4] == 0xCC); /* ~(A5 + 80 + 0A + 04) = ~0x133 low byte = 0xCC. */
    /* Inverted byte sum: the sum of all frame bytes including the checksum is 0xFF modulo 256. */
    {
        unsigned sum = 0;
        for (size_t i = 0; i < n; i++) sum += f[i];
        CHECK((sum & 0xFF) == 0xFF);
    }
}

static void test_write_frames_of_every_init_register(void)
{
    size_t count = 0;
    const pwr_hlw_init_reg_t *t = pwr_hlw_init_table(&count);
    CHECK(count == 5);
    CHECK(t[0].reg == 0x00 && t[0].value == 0x0A04);
    CHECK(t[1].reg == 0x01 && t[1].value == 0x0181);
    CHECK(t[2].reg == 0x13 && t[2].value == 0x046D);
    CHECK(t[3].reg == 0x1D && t[3].value == 0x3219);
    CHECK(t[4].reg == 0x40 && t[4].value == 0x4680);
    for (size_t k = 0; k < count; k++) {
        uint8_t f[PWR_HLW_WRITE_MAX], d[2] = {(uint8_t)(t[k].value >> 8), (uint8_t)t[k].value};
        unsigned sum = 0;
        size_t n = pwr_hlw_encode_write(t[k].reg, d, 2, f);
        CHECK(n == 5 && f[0] == 0xA5 && (f[1] & 0x80) != 0 && (f[1] & 0x7F) == t[k].reg);
        for (size_t i = 0; i < n; i++) sum += f[i];
        CHECK((sum & 0xFF) == 0xFF);
    }
}

static void test_write_frame_bad_length(void)
{
    uint8_t f[PWR_HLW_WRITE_MAX] = {0}, d[5] = {1, 2, 3, 4, 5};
    CHECK(pwr_hlw_encode_write(0x00, d, 0, f) == 0);
    CHECK(pwr_hlw_encode_write(0x00, d, 5, f) == 0);
    CHECK(pwr_hlw_encode_write(0x00, NULL, 2, f) == 0);
    CHECK(pwr_hlw_encode_write(0x00, d, 4, f) == 7);
    CHECK(pwr_hlw_encode_write(0x00, d, 1, f) == 4);
}

static void test_reply_rejects_malformed(void)
{
    /* Rejection holds under any checksum rule: the value stays untouched. */
    uint8_t good[4], flipped[4];
    uint32_t v = 0xDEADBEEF;
    uint8_t body[3] = {0x12, 0x34, 0x56};
    uint8_t chk;
    /* Literal valid base: checksum = ~(0xA5 + 0x24 + 0x12 + 0x34 + 0x56) & 0xFF = 0x9A, so the fixture does not
     * come from the codec's checksum function. */
    chk = 0x9A;
    memcpy(good, body, 3);
    good[3] = chk;
    CHECK(pwr_hlw_decode_reply(0x24, good, 4, 3, &v) && v == 0x123456);
    v = 0xDEADBEEF;
    CHECK(!pwr_hlw_decode_reply(0x24, good, 3, 3, &v) && v == 0xDEADBEEF);   /* Too short. */
    CHECK(!pwr_hlw_decode_reply(0x24, good, 5, 3, &v) && v == 0xDEADBEEF);   /* Too long. */
    CHECK(!pwr_hlw_decode_reply(0x24, good, 4, 0, &v));                      /* Bad data length. */
    CHECK(!pwr_hlw_decode_reply(0x24, good, 4, 5, &v));
    CHECK(!pwr_hlw_decode_reply(0x24, NULL, 4, 3, &v));
    CHECK(!pwr_hlw_decode_reply(0x24, good, 4, 3, NULL));
    for (int i = 0; i < 4; i++) {
        memcpy(flipped, good, 4);
        flipped[i] ^= 0x01;
        CHECK(!pwr_hlw_decode_reply(0x24, flipped, 4, 3, &v) && v == 0xDEADBEEF); /* Any single-bit damage. */
    }
    CHECK(!pwr_hlw_decode_reply(0x26, good, 4, 3, &v)); /* Reply of another register does not verify. */
    /* Swapped data bytes keep the same byte sum, so a sum checksum cannot see the swap: the decoder accepts it and
     * reports the swapped value. */
    {
        uint8_t swapped[4] = {0x12, 0x56, 0x34, chk};
        CHECK(pwr_hlw_decode_reply(0x24, swapped, 4, 3, &v) && v == 0x125634);
    }
}

/* ---------------------------------------------------------------- conversion */
/* Group contract: the stock conversion formulas for frequency, current, voltage, signed power, the RMS flag, and
 * zero coefficients.
 * Defect this group catches: a wrong scale, sign, divisor, or coefficient term, or a fabricated value for a bad input.
 * Why no stronger test: the formulas are fixed arithmetic; exact fractions and edge values test every branch. */

static void test_golden_vectors(void)
{
    double v;
    CHECK(pwr_conv_voltage(0x123456, COEF.rms_uc, &v)); CHECK_NEAR(v, 223.09359382180605, 1e-9);
    CHECK(pwr_conv_current(0x123456, COEF.rms_iac, &v)); CHECK_NEAR(v, 2.8094566683769227, 1e-12);
    CHECK(pwr_conv_voltage(0x7FFFFF, COEF.rms_uc, &v)); CHECK_NEAR(v, 1568.627263985428, 1e-8);
    CHECK(pwr_conv_current(0x7FFFFF, COEF.rms_iac, &v)); CHECK_NEAR(v, 19.753997645139695, 1e-10);
    CHECK(pwr_conv_voltage(0x000001, COEF.rms_uc, &v)); CHECK_NEAR(v, 0.0001869949640012255, 1e-15);
    CHECK(pwr_conv_current(0x000001, COEF.rms_iac, &v)); CHECK_NEAR(v, 2.354860305786133e-06, 1e-18);
    CHECK(pwr_conv_power(1000000, COEF.power_pac, &v)); CHECK_NEAR(v, 24.78687640498666, 1e-10);
    CHECK(pwr_conv_power(-1000000, COEF.power_pac, &v)); CHECK_NEAR(v, 24.78687640498666, 1e-10);
    CHECK(pwr_conv_frequency(8949, &v)); CHECK_NEAR(v, 49.99923175773829, 1e-10);
    CHECK(pwr_conv_frequency(7144, &v)); CHECK_NEAR(v, 62.63201637737962, 1e-10);
    CHECK(pwr_conv_frequency(1, &v)); CHECK_NEAR(v, 447443.125, 1e-9);
    CHECK(pwr_conv_frequency(0xFFFF, &v)); CHECK_NEAR(v, 6.827544441901274, 1e-12);
}

static void test_rms_flag_is_measured_zero(void)
{
    double v = 99;
    /* Bit 23 set returns a measured 0, not an invalid sample. */
    CHECK(pwr_conv_voltage(0x800000, COEF.rms_uc, &v) && v == 0.0);
    v = 99;
    CHECK(pwr_conv_current(0xFFFFFF, COEF.rms_iac, &v) && v == 0.0);
    v = 99;
    CHECK(pwr_conv_voltage(0, COEF.rms_uc, &v) && v == 0.0);
    v = 99;
    CHECK(pwr_conv_current(0xFF800000u, COEF.rms_iac, &v) && v == 0.0); /* Bits above 24 are masked first. */
}

static void test_signed_power_extremes(void)
{
    double v;
    CHECK(pwr_conv_power(INT32_MAX, COEF.power_pac, &v)); CHECK_NEAR(v, 53229.41173991901, 1e-6);
    CHECK(pwr_conv_power(INT32_MIN, COEF.power_pac, &v)); CHECK_NEAR(v, 53229.41176470588, 1e-6); /* No abs(INT32_MIN) overflow. */
    CHECK(pwr_conv_power(0, COEF.power_pac, &v) && v == 0.0);
    CHECK(pwr_conv_power(-1, COEF.power_pac, &v)); CHECK_NEAR(v, 2.478687640498666e-05, 1e-16);
    CHECK(v > 0);
    CHECK(pwr_conv_power(INT32_MIN, 0xFFFF, &v) && v > 0 && isfinite(v));
}

static void test_zero_coefficients_and_divisor(void)
{
    double v = 7;
    pwr_raw_sample_t raw = {.rms_u = 0x100000, .rms_i = 0x100000, .power = 100000, .freq = 8949};
    pwr_sample_t out, snap;
    pwr_coefficients_t c = COEF;
    CHECK(!pwr_conv_voltage(1, 0, &v) && v == 7);
    CHECK(!pwr_conv_current(1, 0, &v) && v == 7);
    CHECK(!pwr_conv_power(1, 0, &v) && v == 7);
    CHECK(!pwr_conv_frequency(0, &v) && v == 7);
    memset(&out, 0x5A, sizeof(out));
    snap = out;
    CHECK(pwr_meter_decode(&raw, &c, &out) && out.valid);
    out = snap;
    c = COEF; c.rms_uc = 0;
    CHECK(!pwr_meter_decode(&raw, &c, &out) && memcmp(&out, &snap, sizeof(out)) == 0);
    c = COEF; c.rms_iac = 0;
    CHECK(!pwr_meter_decode(&raw, &c, &out));
    c = COEF; c.power_pac = 0;
    CHECK(!pwr_meter_decode(&raw, &c, &out));
    raw.freq = 0;
    CHECK(!pwr_meter_decode(&raw, &COEF, &out) && memcmp(&out, &snap, sizeof(out)) == 0);
    CHECK(!pwr_coef_valid(&(pwr_coefficients_t){0x4D2A, 0x9C40, 0x6A0B, 0}));
    CHECK(!pwr_coef_valid(&(pwr_coefficients_t){0, 0x9C40, 0x6A0B, 1}));
    CHECK(pwr_coef_valid(&COEF));
}

/* ---------------------------------------------------------------- init retry, readback */
/* Group contract: the init readback check accepts the written value and retries with a bounded backoff after a
 * failure; a bad UART reply sequence stays invalid.
 * Defect this group catches: a readback compare that ignores a mismatch, an init that retries without backoff, or
 * state that claims success after a timeout.
 * Why no stronger test: the init sequence is pure state; the host scripts every reply and observes every transition. */

static void test_readback_and_init_retry(void)
{
    pwr_meter_init_t m;
    pwr_meter_init_reset(&m);
    CHECK(pwr_meter_init_due(&m, 0));
    CHECK(pwr_hlw_readback_ok(0x0A04, 0x0A04));
    CHECK(!pwr_hlw_readback_ok(0x0A04, 0x0A05));   /* Readback mismatch fails the init. */
    CHECK(!pwr_hlw_readback_ok(0x0A04, 0x10A04));  /* No truncation to 16 bits. */
    /* A UART timeout, a readback mismatch, and a zero coefficient all fail the attempt the same way. */
    pwr_meter_init_failed(&m, US(10));
    CHECK(!m.ok && m.failures == 1 && m.retry_at_us == US(11));
    CHECK(!pwr_meter_init_due(&m, US(10.5)) && pwr_meter_init_due(&m, US(11)));
    pwr_meter_init_failed(&m, US(11));
    CHECK(m.retry_at_us == US(13));
    pwr_meter_init_failed(&m, US(13));
    CHECK(m.retry_at_us == US(17));
    pwr_meter_init_failed(&m, US(17));
    CHECK(m.retry_at_us == US(22)); /* Bounded at 5 s. */
    for (int i = 0; i < 100; i++) pwr_meter_init_failed(&m, US(100));
    CHECK(m.retry_at_us == US(105));
    pwr_meter_init_succeeded(&m);
    CHECK(m.ok && m.failures == 0 && !pwr_meter_init_due(&m, US(1000)));
    pwr_meter_init_failed(&m, US(200));
    CHECK(m.failures == 1 && m.retry_at_us == US(201));
}

/* ---------------------------------------------------------------- freshness */
/* Group contract: per-field age at the exact three-second boundary, no fabricated aggregate, and the protection
 * sample only from fresh current and power.
 * Defect this group catches: an off-by-one expiry, a stale field that stays valid, or a sample invented from unrelated
 * fresh fields.
 * Why no stronger test: freshness is a pure timestamp comparison; the host controls time exactly. */

static void fill_all(pwr_meter_view_t *v, int64_t ts)
{
    pwr_meter_view_begin_cycle(v);
    pwr_meter_view_store(v, PWR_FIELD_FREQUENCY, 50.0, ts);
    pwr_meter_view_store(v, PWR_FIELD_CURRENT, 1.5, ts);
    pwr_meter_view_store(v, PWR_FIELD_VOLTAGE, 230.0, ts);
    pwr_meter_view_store(v, PWR_FIELD_POWER, 345.0, ts);
}

static void test_field_age_exactly_3s(void)
{
    pwr_meter_view_t v;
    double x;
    pwr_meter_view_init(&v);
    fill_all(&v, US(100));
    CHECK(pwr_meter_view_fresh(&v, PWR_FIELD_CURRENT, US(100), &x) && x == 1.5);
    CHECK(pwr_meter_view_fresh(&v, PWR_FIELD_CURRENT, US(100) + 2999999, &x));
    CHECK(!pwr_meter_view_fresh(&v, PWR_FIELD_CURRENT, US(103), &x));     /* Age exactly 3 s: stale. */
    CHECK(!pwr_meter_view_fresh(&v, PWR_FIELD_CURRENT, US(103) + 1, &x));
    CHECK(pwr_meter_view_valid(&v, US(102.999999)));
    CHECK(!pwr_meter_view_valid(&v, US(103)));
}

static void test_per_field_ages_and_no_fabricated_aggregate(void)
{
    pwr_meter_view_t v;
    int64_t age;
    pwr_meter_view_init(&v);
    CHECK(!pwr_meter_view_valid(&v, US(1)));              /* Nothing read: not valid. */
    CHECK(!pwr_meter_view_age_us(&v, US(1), &age));
    fill_all(&v, US(100));
    /* The voltage field is refreshed later; the power field never again. */
    pwr_meter_view_begin_cycle(&v);
    pwr_meter_view_store(&v, PWR_FIELD_VOLTAGE, 231.0, US(102));
    pwr_meter_view_store(&v, PWR_FIELD_CURRENT, 1.6, US(102));
    pwr_meter_view_store(&v, PWR_FIELD_FREQUENCY, 50.1, US(102));
    CHECK(pwr_meter_view_valid(&v, US(102.5)));
    CHECK(!pwr_meter_view_valid(&v, US(103)));            /* Power is exactly 3 s old: aggregate invalid. */
    CHECK(!pwr_meter_view_fresh(&v, PWR_FIELD_POWER, US(103), NULL));
    CHECK(pwr_meter_view_fresh(&v, PWR_FIELD_VOLTAGE, US(103), NULL));
    CHECK(pwr_meter_view_age_us(&v, US(103), &age) && age == US(3));
    /* A failed read stores nothing and never writes zero. */
    {
        double x = -1;
        CHECK(pwr_meter_view_fresh(&v, PWR_FIELD_CURRENT, US(103), &x) && x == 1.6);
    }
    /* Each field alone can be the stale one. */
    for (int f = 0; f < PWR_FIELD_COUNT; f++) {
        pwr_meter_view_init(&v);
        fill_all(&v, US(200));
        pwr_meter_view_begin_cycle(&v);
        for (int g = 0; g < PWR_FIELD_COUNT; g++) {
            if (g != f) pwr_meter_view_store(&v, (pwr_field_t)g, 1.0, US(202));
        }
        CHECK(pwr_meter_view_valid(&v, US(202.9)));
        CHECK(!pwr_meter_view_valid(&v, US(203)));
    }
}

static void test_uart_timeout_sequence(void)
{
    /* Polls at 1 Hz; from t=5 every transaction times out. The aggregate expires at the 3 s boundary and no
     * zero is ever published. */
    pwr_meter_view_t v;
    pwr_sample_t s;
    pwr_meter_view_init(&v);
    for (int t = 0; t <= 4; t++) {
        fill_all(&v, US(t));
        CHECK(pwr_meter_view_take_sample(&v, US(t), &s) && s.valid);
        CHECK(pwr_meter_view_valid(&v, US(t)));
    }
    for (int t = 5; t <= 9; t++) {
        pwr_meter_view_begin_cycle(&v); /* Every read timed out: nothing stored. */
        CHECK(!pwr_meter_view_take_sample(&v, US(t), &s));
        if (t < 7) {
            CHECK(pwr_meter_view_valid(&v, US(t)));      /* Last good values are at most 2.x s old. */
        } else {
            CHECK(!pwr_meter_view_valid(&v, US(t)));     /* Age 3 s at t=7. */
        }
    }
    {
        double x;
        CHECK(!pwr_meter_view_fresh(&v, PWR_FIELD_POWER, US(9), &x));
    }
}

static void test_take_sample_rules(void)
{
    pwr_meter_view_t v;
    pwr_sample_t s;
    pwr_meter_view_init(&v);
    CHECK(!pwr_meter_view_take_sample(&v, US(1), &s));
    /* A cycle with current but no power completes no sample (no partially refreshed old power). */
    pwr_meter_view_begin_cycle(&v);
    pwr_meter_view_store(&v, PWR_FIELD_POWER, 100.0, US(1));
    pwr_meter_view_store(&v, PWR_FIELD_CURRENT, 0.5, US(1));
    CHECK(pwr_meter_view_take_sample(&v, US(1), &s) && s.power_w == 100.0 && s.current_a == 0.5 && s.ts_us == US(1));
    CHECK(!pwr_meter_view_take_sample(&v, US(1), &s));    /* Consumed. */
    pwr_meter_view_begin_cycle(&v);
    pwr_meter_view_store(&v, PWR_FIELD_CURRENT, 0.6, US(2));
    CHECK(!pwr_meter_view_take_sample(&v, US(2), &s));    /* Old power is still fresh but not new. */
    pwr_meter_view_store(&v, PWR_FIELD_POWER, 110.0, US(2.2));
    CHECK(pwr_meter_view_take_sample(&v, US(2.2), &s) && s.ts_us == US(2.2));
    CHECK(s.voltage_v == 0 && s.frequency_hz == 0);       /* Not required, absent values stay zero-filled in the struct only. */
    /* Voltage and frequency join when fresh. */
    pwr_meter_view_begin_cycle(&v);
    pwr_meter_view_store(&v, PWR_FIELD_VOLTAGE, 229.0, US(3));
    pwr_meter_view_store(&v, PWR_FIELD_FREQUENCY, 49.9, US(3));
    pwr_meter_view_store(&v, PWR_FIELD_CURRENT, 0.7, US(3));
    pwr_meter_view_store(&v, PWR_FIELD_POWER, 120.0, US(3));
    CHECK(pwr_meter_view_take_sample(&v, US(3), &s) && s.voltage_v == 229.0 && s.frequency_hz == 49.9);
    /* A stale in-cycle field cannot make a sample. */
    pwr_meter_view_begin_cycle(&v);
    pwr_meter_view_store(&v, PWR_FIELD_CURRENT, 0.8, US(4));
    pwr_meter_view_store(&v, PWR_FIELD_POWER, 130.0, US(4));
    CHECK(!pwr_meter_view_take_sample(&v, US(7.5), &s));
}

/* ---------------------------------------------------------------- energy */
/* Group contract: 24-bit wrap delta, running and read-clear modes, the HFConst gate, the exact sub-mWh remainder,
 * reset, rebase, and the backward-step rule.
 * Defect this group catches: a missing modulo, a wrong mode, a lost fraction, counting across a reset, or adding a
 * backward delta.
 * Why no stronger test: the accumulator arithmetic is exact and the counter modes are decoded; literal vectors cover
 * each boundary without a real chip. */

static void test_delta24_wrap(void)
{
    CHECK(pwr_energy_delta24(0xFFFFFE, 0x000002) == 4);
    CHECK(pwr_energy_delta24(5, 5) == 0);
    CHECK(pwr_energy_delta24(0, 0) == 0);
    CHECK(pwr_energy_delta24(0xFFFFFF, 0) == 1);
    CHECK(pwr_energy_delta24(0, 0xFFFFFF) == 0xFFFFFF);
    CHECK(pwr_energy_delta24(100, 99) == 0xFFFFFF);          /* A step back reads as a near-full wrap. */
    CHECK(pwr_energy_delta24(0x1FFFFFE, 0x2000002) == 4);    /* Upper bits are ignored. */
}

static void test_running_mode(void)
{
    pwr_energy_t e;
    pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
    CHECK(!e.have_baseline);
    CHECK(pwr_energy_poll(&e, true, 0xFFFFFE, COEF.energy_ac) == 0);  /* First read: baseline, adds 0. */
    CHECK(e.have_baseline && e.total_mwh == 0 && e.remainder == 0);
    CHECK(pwr_energy_poll(&e, true, 0xFFFFFE, COEF.energy_ac) == 0);  /* Repeated read: 0. */
    CHECK(pwr_energy_poll(&e, true, 0x000002, COEF.energy_ac) == 4);  /* Wrap: delta 4. */
    CHECK(pwr_energy_poll(&e, true, 0x000002, COEF.energy_ac) == 0);
    {
        uint64_t t = e.total_mwh, r = e.remainder;
        CHECK(pwr_energy_poll(&e, false, 0, COEF.energy_ac) == 0);    /* Failed read changes nothing, loses nothing. */
        CHECK(e.total_mwh == t && e.remainder == r && e.have_baseline && e.last_count == 2);
    }
    CHECK(pwr_energy_poll(&e, true, 0x000007, COEF.energy_ac) == 5);  /* The next success covers the gap. */
    CHECK(pwr_energy_counting(&e) && !e.degraded);
    /* The driver never clears the counter: a running poll has no side effect on the baseline except last_count. */
    CHECK(e.mode == PWR_ENERGY_RUNNING24);
}

static void test_read_clear_mode(void)
{
    pwr_energy_t e;
    pwr_energy_init(&e, PWR_ENERGY_READ_CLEAR24);
    /* The first read is a delta, not a baseline. */
    CHECK(pwr_energy_poll(&e, true, 10, COEF.energy_ac) == 10);
    CHECK(pwr_energy_poll(&e, true, 10, COEF.energy_ac) == 10);       /* Same value twice: both count, each read cleared the chip. */
    CHECK(pwr_energy_poll(&e, true, 0, COEF.energy_ac) == 0);
    CHECK(pwr_energy_counting(&e));
    {
        /* Contract: three read-clear polls of 10, 10, and 0 pulses add 20 pulses at EnergyAC 0x5E31 (24113).
         * Defect it catches: a read-clear poll that drops a read or counts the wrong delta.
         * Why no stronger test covers it: the running-mode tests feed a different mode and coefficient.
         * Literal expected values from exact integers: 20 * 24113 * 100000000 = 48226000000000, and
         * 48226000000000 / 27380416512 = 1761 with remainder 9086522368. */
        CHECK(e.total_mwh == 1761);
        CHECK(e.remainder == 9086522368ull);
    }
    /* A failed read may have cleared the chip: degraded, counted, never retried as exactly-once. */
    {
        uint64_t t = e.total_mwh;
        CHECK(pwr_energy_poll(&e, false, 0, COEF.energy_ac) == 0);
        CHECK(e.degraded && e.lost_reads == 1 && e.total_mwh == t && !pwr_energy_counting(&e));
        CHECK(pwr_energy_poll(&e, false, 0, COEF.energy_ac) == 0 && e.lost_reads == 2);
    }
    CHECK(pwr_energy_poll(&e, true, 3, COEF.energy_ac) == 3 && e.degraded); /* Still degraded after a good read. */
    pwr_energy_reset(&e);
    CHECK(!e.degraded && e.lost_reads == 0 && e.total_mwh == 0 && pwr_energy_counting(&e));
}

static void test_unknown_mode_gate(void)
{
    pwr_energy_t e;
    pwr_energy_init(&e, PWR_ENERGY_UNKNOWN);
    CHECK(pwr_energy_poll(&e, true, 1000, COEF.energy_ac) == 0);
    CHECK(pwr_energy_poll(&e, true, 2000, COEF.energy_ac) == 0);
    CHECK(pwr_energy_poll(&e, true, 3000000, COEF.energy_ac) == 0);
    CHECK(pwr_energy_poll(&e, false, 0, COEF.energy_ac) == 0);
    CHECK(e.total_mwh == 0 && e.remainder == 0 && !e.have_baseline && !e.degraded && e.lost_reads == 0);
    CHECK(e.mode == PWR_ENERGY_UNKNOWN);           /* Never guessed from samples. */
    CHECK(!pwr_energy_counting(&e));
}

static void test_fraction_remainder_exact(void)
{
    /* Contract: one call adds pulses * EnergyAC * 1e8 / 27380416512 mWh and keeps the exact sub-mWh
     * remainder. Defect it catches: a wrong conversion scale or a lost remainder carry, including a lost
     * carry when many calls split the pulses. Why no stronger test covers it: the running-mode and
     * read-clear-mode tests use one coefficient and a handful of pulses.
     * Every expected total and remainder below is literal, calculated independently with exact integers
     * (the denominator is the chip's 2^29 * 0.51 mA*h per pulse), never with pwr_energy_add or PWR_ENERGY_DEN. */
    static const struct {
        uint32_t pulses;  /**< Pulses added. */
        uint16_t ac;      /**< EnergyAC coefficient. */
        uint64_t total;   /**< Expected whole mWh. */
        uint64_t remainder; /**< Expected sub-mWh remainder. */
    } rows[] = {
        {1, 1, 0, 100000000ull},
        {7, 1, 0, 700000000ull},
        {1000, 1, 3, 17858750464ull},
        {123456, 1, 450, 24412569600ull},
        {0xFFFFFF, 1, 61274, 13858643712ull},
        {1, 0x5E31, 88, 1823346944ull},
        {7, 0x5E31, 616, 12763428608ull},
        {1000, 0x5E31, 88066, 16239454208ull},
        {123456, 0x5E31, 10872349, 8716173312ull},
        {0xFFFFFF, 0x5E31, 1477512166ull, 22872715008ull},
        {1, 0xFFFF, 239, 9580453632ull},
        {7, 0xFFFF, 1675, 12302342400ull},
        {1000, 0xFFFF, 239349, 24688269312ull},
        {123456, 0xFFFF, 29549181, 12631523328ull},
        {0xFFFFFF, 0xFFFF, 4015624760ull, 17799962880ull},
        {1, 12345, 45, 2381256960ull},
        {7, 12345, 315, 16668798720ull},
        {1000, 12345, 45086, 26541139968ull},
        {123456, 12345, 5566256, 24307580928ull},
        {0xFFFFFF, 12345, 756433778ull, 12114257664ull},
    };
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        pwr_energy_t e;
        pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
        CHECK(pwr_energy_add(&e, rows[i].pulses, rows[i].ac));
        CHECK(e.total_mwh == rows[i].total);
        CHECK(e.remainder == rows[i].remainder);
        CHECK(e.remainder < 27380416512ull);            /* Literal denominator: the remainder stays below it. */
    }
    /* Contract: 1,000,000 pulses at EnergyAC 1 add 3652 mWh with remainder 6718898176, whether one call or
     * 1000 calls carry the remainder. Defect it catches: a dropped carry between calls.
     * The values are literal: 1000000 * 1 * 1e8 / 27380416512 = 3652 rem 6718898176. */
    {
        pwr_energy_t one, many;
        pwr_energy_init(&one, PWR_ENERGY_RUNNING24);
        pwr_energy_init(&many, PWR_ENERGY_RUNNING24);
        pwr_energy_add(&one, 1000000, 1);
        for (int i = 0; i < 1000; i++) pwr_energy_add(&many, 1000, 1);
        CHECK(one.total_mwh == 3652 && one.remainder == 6718898176ull);
        CHECK(many.total_mwh == 3652 && many.remainder == 6718898176ull);
    }
    /* Contract: a zero EnergyAC coefficient refuses the add and leaves the total and remainder unchanged, so a bad
     * coefficient cannot count energy at a scale that no chip produced. */
    {
        pwr_energy_t e;
        pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
        CHECK(pwr_energy_add(&e, 1, 0xFFFF)); /* Nonzero state first, so a cleared or changed total is visible. */
        CHECK(e.total_mwh == 239 && e.remainder == 9580453632ull);
        CHECK(!pwr_energy_add(&e, 1000, 0));
        CHECK(e.total_mwh == 239 && e.remainder == 9580453632ull);
    }
    /* Contract: pulses above 24 bits (never produced by the reader) do not overflow the chunked arithmetic.
     * Literal: 0xFFFFFFFF * 0xFFFF * 1e8 / 27380416512 = 1027999999760 rem 17799962880. */
    {
        pwr_energy_t e;
        pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
        CHECK(pwr_energy_add(&e, 0xFFFFFFFFu, 0xFFFF));
        CHECK(e.total_mwh == 1027999999760ull && e.remainder == 17799962880ull);
    }
}

static void test_energy_reset_clears_baseline(void)
{
    pwr_energy_t e;
    pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
    pwr_energy_poll(&e, true, 100, COEF.energy_ac);
    pwr_energy_poll(&e, true, 5000, COEF.energy_ac);
    CHECK(e.total_mwh > 0);
    pwr_energy_reset(&e);
    CHECK(e.total_mwh == 0 && e.remainder == 0 && !e.have_baseline);
    /* Pulses counted before the reset cannot return: the next read is a fresh baseline. */
    CHECK(pwr_energy_poll(&e, true, 9000, COEF.energy_ac) == 0);
    CHECK(e.total_mwh == 0);
    CHECK(e.mode == PWR_ENERGY_RUNNING24);
}


/* Invariants (phase 5 meter follow-ups). Each test below protects one contract of the energy total that the UI, HA, and
 * the Touch now show: (1) the frame layout equals the vendor datasheet examples, so a wrong checksum scope or byte order
 * fails here and not on the first device; (2) a meter re-init rebases the counter, because a chip reset zeroes it and
 * the running delta would otherwise add about 2^24 pulses; (3) a backward step of the unsigned counter (Pmode 00
 * subtracts reverse or noise pulses) adds nothing, while a real forward wrap still adds; (4) energy counts only when
 * HFConst is the value behind PWR_ENERGY_DEN. No stronger existing test covers them: the running-mode tests above feed
 * only forward values and never model a reset or another HFConst. */

static void test_datasheet_vectors(void)
{
    uint8_t f[PWR_HLW_WRITE_MAX];
    uint8_t req[2];
    uint32_t v = 0;
    const uint8_t w1234[2] = {0x12, 0x34};
    const uint8_t reply02[3] = {0x10, 0x00, 0x48};
    const uint8_t reply28[4] = {0x00, 0x00, 0x01, 0x31};
    const uint8_t reply2c[5] = {0xFF, 0xFF, 0xFF, 0xFE, 0x33}; /* Four data bytes; 0x33 is the literal checksum. */
    const uint8_t bad[3] = {0x10, 0x00, 0x49};
    CHECK(pwr_hlw_encode_write(0x02, w1234, 2, f) == 5);
    CHECK(f[0] == 0xA5 && f[1] == 0x82 && f[2] == 0x12 && f[3] == 0x34 && f[4] == 0x92);   /* CN REV 2.0 section 11.2.4. */
    CHECK(pwr_hlw_encode_read(0x02, req) == 2 && req[0] == 0xA5 && req[1] == 0x02);
    CHECK(pwr_hlw_decode_reply(0x02, reply02, 3, 2, &v) && v == 0x1000);                  /* CN REV 2.0 section 11.2.5. */
    CHECK(pwr_hlw_decode_reply(0x28, reply28, 4, 3, &v) && v == 1);
    CHECK(pwr_hlw_decode_reply(0x2C, reply2c, 5, 4, &v) && v == 0xFFFFFFFEu); /* The widest reply: four data bytes. */
    v = 7;
    CHECK(!pwr_hlw_decode_reply(0x02, bad, 3, 2, &v) && v == 7);
    {
        const uint8_t cmd_reset = PWR_HLW_CMD_RESET;
        CHECK(pwr_hlw_encode_write(0xEA, &cmd_reset, 1, f) == 4);
        CHECK(f[0] == 0xA5 && f[1] == 0xEA && f[2] == 0x96 && f[3] == 0xDA);               /* Reset frame of the datasheet. */
    }
}

static void test_rebase_after_reinit(void)
{
    pwr_energy_t e;
    pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
    pwr_energy_poll(&e, true, 0x00A000, COEF.energy_ac);
    CHECK(pwr_energy_poll(&e, true, 0x00A010, COEF.energy_ac) == 16);
    {
        uint64_t total = e.total_mwh, rem = e.remainder;
        pwr_energy_rebase(&e);                                                               /* The chip was reset: the counter is 0 again. */
        CHECK(!e.have_baseline && e.total_mwh == total && e.remainder == rem);               /* The total stays. */
        CHECK(pwr_energy_poll(&e, true, 0x000003, COEF.energy_ac) == 0);                     /* No jump of about 2^24 pulses. */
        CHECK(e.total_mwh == total && e.remainder == rem);
        CHECK(pwr_energy_poll(&e, true, 0x000008, COEF.energy_ac) == 5);                     /* Counting resumes from the new baseline. */
    }
    CHECK(pwr_energy_counting(&e));
}

static void test_backward_step_adds_nothing(void)
{
    pwr_energy_t e;
    pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
    pwr_energy_poll(&e, true, 1000, COEF.energy_ac);
    CHECK(pwr_energy_poll(&e, true, 1010, COEF.energy_ac) == 10);
    {
        uint64_t total = e.total_mwh, rem = e.remainder;
        CHECK(pwr_energy_poll(&e, true, 1008, COEF.energy_ac) == 0);                         /* Small backward step. */
        CHECK(e.total_mwh == total && e.remainder == rem && e.last_count == 1008);          /* Rebased on the new count. */
        CHECK(pwr_energy_poll(&e, true, 1012, COEF.energy_ac) == 4);                         /* Forward again from there. */
    }
    pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
    pwr_energy_poll(&e, true, 0xFFFFF0, COEF.energy_ac);
    CHECK(pwr_energy_poll(&e, true, 0x000005, COEF.energy_ac) == 21);                        /* A real forward wrap still counts. */
    pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
    pwr_energy_poll(&e, true, 0x000000, COEF.energy_ac);
    CHECK(pwr_energy_poll(&e, true, 0xFFFFFF, COEF.energy_ac) == 0);                         /* One step back from zero is not a wrap. */
    CHECK(pwr_energy_poll(&e, true, 0x000000, COEF.energy_ac) == 1);
    /* The boundary: a forward delta of 2^23 - 1 counts, 2^23 is a backward step. */
    pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
    pwr_energy_poll(&e, true, 0, COEF.energy_ac);
    CHECK(pwr_energy_poll(&e, true, 0x7FFFFF, COEF.energy_ac) == 0x7FFFFF);
    pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
    pwr_energy_poll(&e, true, 0, COEF.energy_ac);
    CHECK(pwr_energy_poll(&e, true, 0x800000, COEF.energy_ac) == 0 && e.total_mwh == 0);
}

static void test_hfconst_gates_energy(void)
{
    CHECK(PWR_HLW_REG_HFCONST == 0x02 && PWR_HLW_HFCONST_ASSUMED == 0x1000);
    CHECK(pwr_hfconst_energy_mode(0x1000) == PWR_ENERGY_RUNNING24);
    CHECK(pwr_hfconst_energy_mode(0x0FFF) == PWR_ENERGY_UNKNOWN);
    CHECK(pwr_hfconst_energy_mode(0x1001) == PWR_ENERGY_UNKNOWN);
    CHECK(pwr_hfconst_energy_mode(0x0000) == PWR_ENERGY_UNKNOWN);
    CHECK(pwr_hfconst_energy_mode(0xFFFF) == PWR_ENERGY_UNKNOWN);
    {
        pwr_energy_t e;
        pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
        e.mode = pwr_hfconst_energy_mode(0x2000);                                            /* A different HFConst: no energy is counted. */
        pwr_energy_poll(&e, true, 10, COEF.energy_ac);
        CHECK(pwr_energy_poll(&e, true, 5000, COEF.energy_ac) == 0 && e.total_mwh == 0 && !pwr_energy_counting(&e));
    }
}


/* ---------------------------------------------------------------- P10 stock word and touch telemetry */
/* Group contract: the low-16-bit byte swap of register 0x42, the stock telemetry gate, live RAM energy in kWh, the
 * real pwr_meter.c six-step poll cycle, and the last-good word across a failed 0x42 read.
 * Defect this group catches: a second swap, a missing 0x42 read, a gate that alters native protection data, a
 * snapshot from committed energy, or a status failure that hides a valid sample.
 * Why no stronger test: pwr_meter.c is the shipped driver against a scripted UART device; no real HLW8110 is on the
 * host, so one-transaction-per-step and literal replies are the strongest oracle. */

/* Contract: the stock status word is the low 16 bits of the decoded 0x42 register with its two bytes swapped. The
 * upper half of the decoded integer is discarded before the swap.
 * Defect it catches: a second swap, a missing low-word mask, or a big-endian shortcut.
 * Why no stronger test: the mapping is a pure two-byte transform decoded from the stock image; the vectors are the
 * decoded examples and their byte complements. */
static void test_stock_word_vectors(void)
{
    CHECK(pwr_meter_stock_word(0x8000) == 0x0080);
    CHECK(pwr_meter_stock_word(0x0002) == 0x0200);
    CHECK(pwr_meter_stock_word(0x0004) == 0x0400);
    CHECK(pwr_meter_stock_word(0x8006) == 0x0680);
    CHECK(pwr_meter_stock_word(0x0000) == 0x0000);
    CHECK(pwr_meter_stock_word(0x12345678) == 0x7856); /* Only the low 16 bits reach the swap. */
    CHECK(pwr_meter_stock_word(0xFFFF0002) == 0x0200);
}

/* Contract: the stock-facing telemetry gate zeros voltage, current, power, and energy unless the frequency is 45 to
 * 65 Hz and the voltage is at least 10 V. The frequency survives the gate. A current below 0.01 A zeros current and
 * power only. A stale field reads zero.
 * Defect it catches: a gate that also zeros the frequency, a missing current threshold, a gate that drops voltage
 * when only the current is small, a snapshot taken from committed rather than live energy, or a stale value sent to
 * the Touch as live.
 * Why no stronger test: the stock snapshot rules are decoded constants; the host can place every field at each edge. */
static void test_touch_values_gate(void)
{
    pwr_meter_view_t v;
    float out[5];

    pwr_meter_view_init(&v);
    pwr_meter_view_store(&v, PWR_FIELD_FREQUENCY, 50.0, 0);
    pwr_meter_view_store(&v, PWR_FIELD_VOLTAGE, 230.0, 0);
    pwr_meter_view_store(&v, PWR_FIELD_CURRENT, 1.25, 0);
    pwr_meter_view_store(&v, PWR_FIELD_POWER, 287.5, 0);
    pwr_meter_touch_values(&v, 0.5, 0, out);
    CHECK_NEAR(out[0], 230.0, 1e-6);
    CHECK_NEAR(out[1], 1.25, 1e-6);
    CHECK_NEAR(out[2], 287.5, 1e-6);
    CHECK_NEAR(out[3], 0.5, 1e-9);
    CHECK_NEAR(out[4], 50.0, 1e-6);

    pwr_meter_view_store(&v, PWR_FIELD_FREQUENCY, 44.9, 0);
    pwr_meter_touch_values(&v, 0.5, 0, out);
    CHECK(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f && out[3] == 0.0f);
    CHECK_NEAR(out[4], 44.9, 1e-5);

    pwr_meter_view_store(&v, PWR_FIELD_FREQUENCY, 65.1, 0);
    pwr_meter_touch_values(&v, 0.5, 0, out);
    CHECK(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f && out[3] == 0.0f);
    CHECK_NEAR(out[4], 65.1, 1e-5);

    pwr_meter_view_store(&v, PWR_FIELD_FREQUENCY, 50.0, 0);
    pwr_meter_view_store(&v, PWR_FIELD_VOLTAGE, 9.99, 0);
    pwr_meter_touch_values(&v, 0.5, 0, out);
    CHECK(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f && out[3] == 0.0f);
    CHECK(out[4] == 50.0f);

    pwr_meter_view_store(&v, PWR_FIELD_VOLTAGE, 10.0, 0);
    pwr_meter_view_store(&v, PWR_FIELD_CURRENT, 0.009, 0);
    pwr_meter_touch_values(&v, 0.5, 0, out);
    CHECK_NEAR(out[0], 10.0, 1e-6);
    CHECK(out[1] == 0.0f && out[2] == 0.0f);
    CHECK_NEAR(out[3], 0.5, 1e-9);

    pwr_meter_view_init(&v);
    pwr_meter_touch_values(&v, 0.5, 0, out);
    CHECK(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f && out[3] == 0.0f && out[4] == 0.0f);
    /* A field 3 s old is stale and reads zero, the same as a missing one; 1 us younger still reads. */
    pwr_meter_view_store(&v, PWR_FIELD_FREQUENCY, 50.0, 0);
    pwr_meter_view_store(&v, PWR_FIELD_VOLTAGE, 230.0, 0);
    pwr_meter_view_store(&v, PWR_FIELD_CURRENT, 1.25, 0);
    pwr_meter_view_store(&v, PWR_FIELD_POWER, 287.5, 0);
    pwr_meter_touch_values(&v, 0.5, 2999999, out);
    CHECK_NEAR(out[0], 230.0, 1e-6);
    CHECK_NEAR(out[4], 50.0, 1e-6);
    pwr_meter_touch_values(&v, 0.5, 3000000, out);
    CHECK(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f && out[3] == 0.0f && out[4] == 0.0f);
}

/* Contract: the live kWh value is the RAM milliwatt-hour total plus the sub-mWh remainder, never a committed value.
 * Defect it catches: a reported total that drops the remainder, or one that reads a persisted checkpoint instead of
 * the live accumulator.
 * Why no stronger test: the accumulator formula is decoded; the test computes the same documented per-pulse value
 * with a double, independently of the integer code under test. The tolerance (1e-9 kWh) is far below one mWh, so a
 * dropped remainder fails. */
static void test_live_energy_kwh(void)
{
    pwr_energy_t e;
    const double per_pulse_kwh = 24113.0 * 100000000.0 / ((double)(1u << 29) * 51.0) / 1000000.0;

    pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
    CHECK(pwr_energy_add(&e, 1000, 24113) && pwr_energy_kwh(&e) > 0.0);
    CHECK_NEAR(pwr_energy_kwh(&e), 1000.0 * per_pulse_kwh, 1e-9);
    pwr_energy_reset(&e);
    CHECK(pwr_energy_kwh(&e) == 0.0);
}

/** Resets the scripted device, then installs the coefficient and HFConst replies that the init readback needs. Every
 * driver case starts here, so no case inherits a reply, a read counter, or a held reply from an earlier one. */
static void meter_defaults(void)
{
    static const uint8_t hfconst[2] = {0x10, 0x00};
    static const uint8_t rms_iac[2] = {0x4D, 0x2A};
    static const uint8_t rms_uc[2] = {0x9C, 0x40};
    static const uint8_t power_pac[2] = {0x6A, 0x0B};
    static const uint8_t energy_ac[2] = {0x5E, 0x31};

    fake_uart_reset();
    fake_uart_reply(0x02, hfconst, 2, 0);
    fake_uart_reply(0x70, rms_iac, 2, 0);
    fake_uart_reply(0x72, rms_uc, 2, 0);
    fake_uart_reply(0x73, power_pac, 2, 0);
    fake_uart_reply(0x76, energy_ac, 2, 0);
}

/** Runs the init sequence to the poll phase. */
static void meter_boot(pwr_meter_t *m)
{
    pwr_sample_t sample;
    int i;

    fake_meter_now_us = 1000;
    CHECK(pwr_meter_open(m) == ESP_OK);
    for (i = 0; i < 400 && m->phase != PWR_METER_PHASE_POLL; i++) {
        fake_meter_now_us += 5000; /* Below the 100 ms read deadline, so every polled reply is accepted. */
        (void)pwr_meter_step(m, fake_meter_now_us, &sample);
    }
    CHECK(m->phase == PWR_METER_PHASE_POLL);
}

/** Runs one complete six-transaction poll cycle. Each read takes a start step and a poll step; a failed read waits
 * out its 100 ms deadline. Returns true when a protection sample was ready. */
static bool meter_cycle(pwr_meter_t *m, pwr_sample_t *sample)
{
    int i;

    for (i = 0; i < 500; i++) {
        fake_meter_now_us += 1000;
        if (pwr_meter_step(m, fake_meter_now_us, sample)) {
            return true;
        }
    }
    return false;
}

/* The pure counter tests do not cover driver failure, publication at initialization, or a silent UART. */
static void test_energy_availability_during_recovery(void)
{
    pwr_meter_t m;
    pwr_sample_t sample;

    meter_defaults();
    fake_uart_install_fail = true;
    CHECK(pwr_meter_open(&m) == ESP_FAIL);
    m.energy.total_mwh = 12345;
    pwr_meter_publish_energy(&m);
    CHECK(!pwr_energy_counting(&m.published_energy));

    meter_defaults();
    CHECK(pwr_meter_open(&m) == ESP_OK);
    m.energy.total_mwh = 12345;
    pwr_meter_publish_energy(&m);
    CHECK(!pwr_energy_counting(&m.published_energy));
    fake_uart_reply(0x76, (const uint8_t[]){0, 0}, 2, 0);
    for (int i = 0; i < 400 && !m.init.failures; i++) {
        fake_meter_now_us += 5000;
        (void)pwr_meter_step(&m, fake_meter_now_us, &sample);
    }
    CHECK(m.init.failures == 1);
    pwr_meter_publish_energy(&m); /* The owner can publish between retries. */
    CHECK(!pwr_energy_counting(&m.published_energy));
    fake_uart_reply(0x76, (const uint8_t[]){0x5E, 0x31}, 2, 0);
    fake_uart_reply(0x24, (const uint8_t[]){0, 0x40, 0}, 3, 0);
    fake_uart_reply(0x2C, (const uint8_t[]){0, 0x10, 0, 0}, 4, 0);
    for (int attempt = 0; attempt < 2; attempt++) {
        for (int i = 0; i < 400 && !m.init.ok; i++) {
            fake_meter_now_us += 5000;
            (void)pwr_meter_step(&m, fake_meter_now_us, &sample);
        }
        CHECK(m.init.ok && pwr_energy_counting(&m.published_energy));
        /* The first reading of each new counter is a baseline, even if larger than the old counter. */
        fake_uart_reply(0x28, (const uint8_t[]){0, 0, 1 + attempt * 10}, 3, 0);
        CHECK(meter_cycle(&m, &sample));
        CHECK(m.published_energy.total_mwh == 12345);
        if (attempt == 0) {
            fake_uart_hold(true);
            for (int i = 0; i < 1500 && m.init.ok; i++) {
                fake_meter_now_us += 5000;
                (void)pwr_meter_step(&m, fake_meter_now_us, &sample);
            }
            fake_uart_hold(false);
            CHECK(!m.init.ok && !pwr_energy_counting(&m.published_energy));
            CHECK(m.published_energy.total_mwh == 12345);
        }
    }
    fake_meter_now_us = m.next_us;
    fake_uart_reply(0x28, (const uint8_t[]){0, 0, 12}, 3, 0);
    CHECK(meter_cycle(&m, &sample));
    CHECK(m.published_energy.total_mwh == 12433); /* One pulse at EnergyAC 0x5E31 contributes 88 whole mWh. */
}

/* Contract: the driver's init sequence sends the literal stock frames in order: reset, write enable, channel A, the
 * five register writes, and write protect.
 * Defect it catches: a skipped, reordered, or wrong command byte or init register value in the shipped init sequence,
 * which a comparison of the header macros with literals cannot see.
 * Why no stronger test: the real driver runs against the scripted UART, and the recorded frames are the only host
 * evidence of the sequence. */
static void test_init_sequence_frames_confirmed(void)
{
    /* Literal frames: header, register, data, and the inverted byte sum. */
    static const uint8_t frames[9][5] = {
        {0xA5, 0xEA, 0x96, 0xDA},       /* Reset. */
        {0xA5, 0xEA, 0xE5, 0x8B},       /* Write enable. */
        {0xA5, 0xEA, 0x5A, 0x16},       /* Channel A. */
        {0xA5, 0x80, 0x0A, 0x04, 0xCC}, /* SYSCON 0x0A04. */
        {0xA5, 0x81, 0x01, 0x81, 0x57}, /* EMUCON 0x0181. */
        {0xA5, 0x93, 0x04, 0x6D, 0x56}, /* EMUCON2 0x046D. */
        {0xA5, 0x9D, 0x32, 0x19, 0x72}, /* HFConst 0x3219. */
        {0xA5, 0xC0, 0x46, 0x80, 0xD4}, /* Startup current 0x4680. */
        {0xA5, 0xEA, 0xDC, 0x94},       /* Write protect. */
    };
    static const size_t lens[9] = {4, 4, 4, 5, 5, 5, 5, 5, 4};
    pwr_meter_t m;
    uint8_t f[8];
    size_t i;

    meter_defaults();
    meter_boot(&m);
    CHECK(fake_uart_write_frames() >= 9); /* The nine init writes come before the readback requests. */
    for (i = 0; i < 9; i++) {
        CHECK(fake_uart_write_frame((unsigned)i, f) == lens[i]);
        CHECK(memcmp(f, frames[i], lens[i]) == 0);
    }
}

/* Contract: one complete cycle reads registers 0x23, 0x24, 0x26, 0x28, 0x2C, and 0x42 exactly once each, one UART
 * transaction per step; the last good 0x42 word is kept; the one stock projection reads the live energy and the newest
 * field values; a failed 0x42 read leaves the word unchanged and does not invalidate current or power.
 * Defect it catches: a second swap in the driver (the byte fixture), a missing 0x42 read, a 0x42 read in every poll
 * step, a touch snapshot from a committed total, or a status failure that hides a valid sample.
 * Why no stronger test: pwr_meter.c is the real product driver against a scripted HLW8110; a real part is not
 * available to the host. */
static void test_meter_driver_cycle(void)
{
    pwr_meter_t m;
    pwr_sample_t sample;
    uint16_t word = 0;
    float vals[5];
    uint8_t d[4];
    uint8_t freq[2] = {0x22, 0xF5};          /* 8949: 50.0 Hz. */
    uint8_t cur[3] = {0x00, 0x40, 0x00};     /* 0x004000: 0.0386 A. */
    uint8_t volt[3] = {0x10, 0x00, 0x00};    /* 0x100000: 196.08 V. */
    uint8_t power[4] = {0x00, 0x10, 0x00, 0x00}; /* 0x00100000: 25.98 W. */
    uint8_t energy1[3] = {0x00, 0x10, 0x00}; /* First read: the baseline. */
    uint8_t energy2[3] = {0x00, 0x20, 0x00}; /* Delta 0x1000 pulses. */
    uint8_t status1[2] = {0x80, 0x00};
    uint8_t status2[2] = {0x00, 0x02};

    meter_defaults();
    meter_boot(&m);
    fake_uart_reply(0x23, freq, 2, 0);
    fake_uart_reply(0x24, cur, 3, 0);
    fake_uart_reply(0x26, volt, 3, 0);
    fake_uart_reply(0x2C, power, 4, 0);
    fake_uart_reply(0x28, energy1, 3, 0);
    fake_uart_reply(0x42, status1, 2, 0);
    CHECK(meter_cycle(&m, &sample));
    CHECK(sample.valid);
    CHECK_NEAR(sample.voltage_v, (double)0x100000 * 0x9C40 / 4194304.0 / 0.51 / 100.0, 1e-6);
    CHECK_NEAR(sample.current_a, (double)0x4000 * 0x4D2A / 8388608.0 / 1000.0, 1e-9);
    CHECK_NEAR(sample.power_w, (double)0x100000 * 0x6A0B / 2147483648.0 / 0.51, 1e-6);
    CHECK_NEAR(sample.frequency_hz, 3579545.0 / (8.0 * 8949.0), 1e-6);
    CHECK(fake_uart_reads(0x23) == 1 && fake_uart_reads(0x24) == 1 && fake_uart_reads(0x26) == 1);
    CHECK(fake_uart_reads(0x28) == 1 && fake_uart_reads(0x2C) == 1 && fake_uart_reads(0x42) == 1);
    word = m.touch_word;
    pwr_meter_touch_values(&m.view, pwr_energy_kwh(&m.energy), fake_meter_now_us, vals);
    CHECK(word == 0x0080); /* The literal reply 80 00 decodes to 0x8000 and swaps to 0x0080. */
    CHECK(fake_uart_last_data(0x42, d) == 2 && d[0] == 0x80 && d[1] == 0x00);
    CHECK_NEAR(vals[0], sample.voltage_v, 1e-3);
    CHECK_NEAR(vals[1], sample.current_a, 1e-6);
    CHECK_NEAR(vals[2], sample.power_w, 1e-3);
    CHECK_NEAR(vals[4], sample.frequency_hz, 1e-3);
    CHECK(vals[3] == 0.0f); /* The first energy read only sets the baseline. */
    /* A second cycle publishes a new word and the live energy delta. */
    fake_meter_now_us = m.next_us;
    fake_uart_reply(0x28, energy2, 3, 0);
    fake_uart_reply(0x42, status2, 2, 0);
    CHECK(meter_cycle(&m, &sample));
    word = m.touch_word;
    pwr_meter_touch_values(&m.view, pwr_energy_kwh(&m.energy), fake_meter_now_us, vals);
    CHECK(word == 0x0200);
    {
        const double per_pulse_kwh = 24113.0 * 100000000.0 / ((double)(1u << 29) * 51.0) / 1000000.0;
        CHECK_NEAR(vals[3], 0x1000 * per_pulse_kwh, 1e-7); /* Float resolution; a dropped remainder moves it by up to 1e-6. */
    }
    CHECK(fake_uart_reads(0x42) == 2);
    /* A failed status read leaves the last word and the sample valid. */
    fake_meter_now_us = m.next_us;
    fake_uart_reply(0x42, status2, 2, 1);
    CHECK(meter_cycle(&m, &sample));
    CHECK(sample.valid);
    word = m.touch_word;
    pwr_meter_touch_values(&m.view, pwr_energy_kwh(&m.energy), fake_meter_now_us, vals);
    CHECK(word == 0x0200);
    /* One transaction per owner step, so the owner keeps its command opportunities between transactions. */
    {
        unsigned before = fake_uart_transactions();
        pwr_sample_t s2;

        fake_meter_now_us = m.next_us;
        (void)pwr_meter_step(&m, fake_meter_now_us, &s2);
        CHECK(fake_uart_transactions() == before + 1);
    }
}

/* Contract: a meter read never blocks the owner. A reply that is already buffered is read with a zero timeout, and a
 * read whose reply does not arrive stays pending without a wait and fails at the 100 ms deadline.
 * Defect it catches: a blocking uart_read_bytes that turns one slow reply into a 100 ms owner stall, or a deadline
 * that never expires.
 * Why no stronger test: the owner task is not host-compiled; the driver and the scripted UART are the shipped parts
 * that can be driven. */
static void test_meter_read_never_blocks(void)
{
    pwr_meter_t m;
    pwr_sample_t sample;
    uint8_t freq[2] = {0x22, 0xF5};
    uint8_t cur[3] = {0x00, 0x40, 0x00};
    uint8_t volt[3] = {0x10, 0x00, 0x00};
    uint8_t power[4] = {0x00, 0x10, 0x00, 0x00};
    uint8_t energy[3] = {0x00, 0x10, 0x00};
    uint8_t status[2] = {0x80, 0x00};
    unsigned reads_before;
    int64_t start;
    int i;

    meter_defaults();
    meter_boot(&m);
    fake_uart_reply(0x23, freq, 2, 0);
    fake_uart_reply(0x24, cur, 3, 0);
    fake_uart_reply(0x26, volt, 3, 0);
    fake_uart_reply(0x2C, power, 4, 0);
    fake_uart_reply(0x28, energy, 3, 0);
    fake_uart_reply(0x42, status, 2, 0);
    /* A buffered reply is consumed with a zero timeout. */
    fake_meter_now_us = m.next_us;
    fake_uart_max_timeout = 0;
    reads_before = fake_uart_reads(0x23);
    CHECK(!pwr_meter_step(&m, fake_meter_now_us, &sample)); /* Sends the 0x23 request. */
    fake_meter_now_us += 1000;
    CHECK(!pwr_meter_step(&m, fake_meter_now_us, &sample)); /* Consumes the buffered reply. */
    CHECK(fake_uart_reads(0x23) == reads_before + 1);       /* uart_read_bytes ran ... */
    CHECK(fake_uart_max_timeout == 0);                      /* ... with a zero tick timeout. */
    CHECK(!m.rx_wait && m.step == 1);
    /* A reply that never arrives stays pending without a wait and fails at the 100 ms deadline. */
    fake_uart_hold(true);
    start = fake_meter_now_us + 1000;
    fake_meter_now_us = start; /* The driver reads the stub clock, so it moves with the step time. */
    CHECK(!pwr_meter_step(&m, start, &sample)); /* Sends the 0x24 request. */
    CHECK(m.rx_wait && m.step == 1);
    for (i = 1; i <= 19; i++) {
        fake_meter_now_us = start + (int64_t)i * 5000;
        CHECK(!pwr_meter_step(&m, fake_meter_now_us, &sample)); /* 5 to 95 ms. */
    }
    fake_meter_now_us = start + 99999;
    CHECK(!pwr_meter_step(&m, fake_meter_now_us, &sample)); /* One microsecond before the deadline: still pending. */
    CHECK(m.rx_wait && m.step == 1);
    CHECK(fake_uart_max_timeout == 0); /* No read call used a nonzero timeout. */
    fake_meter_now_us = start + 100000;   /* Exactly at the deadline. */
    CHECK(!pwr_meter_step(&m, fake_meter_now_us, &sample));
    CHECK(!m.rx_wait && m.step == 2); /* The failed read advanced the cycle. */
    fake_uart_hold(false);
}

/* Contract: a reply that arrives after the 100 ms deadline is refused, never accepted late. Defect it catches: a
 * deadline checked only while the reply is missing, so a late reply succeeds and its field is timestamped late.
 * Why no stronger test: the driver and scripted UART are the shipped parts; the owner task is not host-compiled. */
static void test_meter_late_reply_fails(void)
{
    pwr_meter_t m;
    pwr_sample_t sample;
    uint8_t freq[2] = {0x22, 0xF5};
    uint8_t cur[3] = {0x00, 0x40, 0x00};
    uint8_t volt[3] = {0x10, 0x00, 0x00};
    uint8_t power[4] = {0x00, 0x10, 0x00, 0x00};
    uint8_t energy[3] = {0x00, 0x10, 0x00};
    uint8_t status[2] = {0x80, 0x00};

    meter_defaults();
    meter_boot(&m);
    fake_uart_reply(0x23, freq, 2, 0);
    fake_uart_reply(0x24, cur, 3, 0);
    fake_uart_reply(0x26, volt, 3, 0);
    fake_uart_reply(0x2C, power, 4, 0);
    fake_uart_reply(0x28, energy, 3, 0);
    fake_uart_reply(0x42, status, 2, 0);
    fake_meter_now_us = m.next_us;
    fake_uart_hold(true);
    CHECK(!pwr_meter_step(&m, fake_meter_now_us, &sample)); /* Starts the read. */
    fake_meter_now_us += 95000;
    CHECK(!pwr_meter_step(&m, fake_meter_now_us, &sample)); /* Still inside the deadline. */
    CHECK(m.rx_wait);
    fake_uart_hold(false);                                   /* The reply arrives late. */
    fake_meter_now_us += 15000;                              /* 110 ms: past the deadline. */
    CHECK(!pwr_meter_step(&m, fake_meter_now_us, &sample));
    CHECK(!m.rx_wait && m.step == 1);                        /* Refused, not accepted. */
    CHECK(m.cycle_reads == 0);                               /* A late reply is not counted as a good read. */
}

/* Contract: the decoded 0x42 word reaches the stock status word, the voltage and frequency gate zeros only the
 * projected Touch telemetry, and the native per-field view keeps the measured voltage, current, and power, so the
 * stock projection never changes protection data.
 * Defect it catches: a gate applied to the native view, a current threshold that also zeros voltage, or a native
 * value replaced by a freshness flag instead of the measurement.
 * Why the last-good word across a failed status read is not repeated here: test_meter_driver_cycle drives that with
 * the same scripted device; this case pins the word decode together with the gate. */
static void test_meter_gate_and_word_decode(void)
{
    pwr_meter_t m;
    pwr_sample_t sample;
    uint16_t word = 0;
    float vals[5];
    double native = 0;
    uint8_t freq_bad[2] = {0xFF, 0xFF};       /* 27.3 Hz. */
    uint8_t freq_good[2] = {0x22, 0xF5};
    uint8_t current_small[3] = {0x00, 0x00, 0x01}; /* 2.35e-6 A. */
    uint8_t volt_zero[3] = {0x80, 0x00, 0x00};     /* Bit 23: a measured zero. */
    uint8_t volt_good[3] = {0x10, 0x00, 0x00};
    uint8_t power[4] = {0x00, 0x10, 0x00, 0x00};
    uint8_t energy[3] = {0x00, 0x10, 0x00};
    uint8_t status[2] = {0x80, 0x06};

    meter_defaults();
    meter_boot(&m);
    fake_uart_reply(0x24, current_small, 3, 0);
    fake_uart_reply(0x26, volt_good, 3, 0);
    fake_uart_reply(0x2C, power, 4, 0);
    fake_uart_reply(0x28, energy, 3, 0);
    fake_uart_reply(0x42, status, 2, 0);
    fake_uart_reply(0x23, freq_bad, 2, 0);
    CHECK(meter_cycle(&m, &sample));
    CHECK(sample.valid); /* Protection still receives current and power. */
    word = m.touch_word;
    pwr_meter_touch_values(&m.view, pwr_energy_kwh(&m.energy), fake_meter_now_us, vals);
    CHECK(word == 0x0680);
    CHECK(vals[0] == 0.0f && vals[1] == 0.0f && vals[2] == 0.0f && vals[3] == 0.0f);
    CHECK_NEAR(vals[4], 3579545.0 / (8.0 * 65535.0), 1e-5);
    CHECK(pwr_meter_view_fresh(&m.view, PWR_FIELD_VOLTAGE, fake_meter_now_us, &native));
    CHECK_NEAR(native, 196.0784, 1e-3); /* The native view keeps the measured 196.08 V. */
    CHECK(pwr_meter_view_fresh(&m.view, PWR_FIELD_POWER, fake_meter_now_us, &native));
    CHECK_NEAR(native, 25.9909, 1e-3); /* And the measured 25.99 W. */
    /* A measured-zero voltage fails the mains gate but leaves the frequency result. */
    fake_meter_now_us = m.next_us;
    fake_uart_reply(0x23, freq_good, 2, 0);
    fake_uart_reply(0x26, volt_zero, 3, 0);
    CHECK(meter_cycle(&m, &sample));
    word = m.touch_word;
    pwr_meter_touch_values(&m.view, pwr_energy_kwh(&m.energy), fake_meter_now_us, vals);
    CHECK(vals[0] == 0.0f && vals[3] == 0.0f);
    CHECK_NEAR(vals[4], 50.0, 1e-3);
    CHECK(pwr_meter_view_fresh(&m.view, PWR_FIELD_VOLTAGE, fake_meter_now_us, &native) && native == 0.0);
    /* A current below 0.01 A zeros current and power, and keeps voltage and energy. */
    fake_meter_now_us = m.next_us;
    fake_uart_reply(0x26, volt_good, 3, 0);
    CHECK(meter_cycle(&m, &sample));
    word = m.touch_word;
    pwr_meter_touch_values(&m.view, pwr_energy_kwh(&m.energy), fake_meter_now_us, vals);
    CHECK_NEAR(vals[0], 196.08, 0.01);
    CHECK(vals[1] == 0.0f && vals[2] == 0.0f);
    CHECK(pwr_meter_view_fresh(&m.view, PWR_FIELD_CURRENT, fake_meter_now_us, &native));
    CHECK_NEAR(native, 2.3548e-6, 1e-9); /* The native view keeps the small measured current. */
}

/* Contract: the driver publishes the working view and the live total only when a poll cycle ends, so the published
 * pair always belongs to one completed cycle; pwr_meter_publish_energy copies the live total at once.
 * Defect it catches: a publish that copies each field as it arrives, which mixes the voltage of the new cycle with the
 * current and power of the previous one, or a publish helper that copies the wrong accumulator.
 * Why the client callers are not covered here: the web readers live in pwr_web.c, which this suite does not link. The
 * owner's status builder and published snapshot are covered by test/host/pwr_control/test_pwr_owner.c
 * (test_owner_projection_reads_the_published_meter_cycle); this case covers the driver publication and the helper. */
static void test_published_view_is_one_cycle(void)
{
    pwr_meter_t m;
    pwr_sample_t sample;
    uint8_t freq[2] = {0x22, 0xF5};
    uint8_t cur[3] = {0x00, 0x40, 0x00};
    uint8_t volt1[3] = {0x10, 0x00, 0x00}; /* 196.08 V. */
    uint8_t volt2[3] = {0x08, 0x00, 0x00}; /* 98.04 V. */
    uint8_t power[4] = {0x00, 0x10, 0x00, 0x00};
    uint8_t energy[3] = {0x00, 0x10, 0x00};
    uint8_t energy2[3] = {0x00, 0x20, 0x00}; /* Delta 0x1000 pulses in the second cycle. */
    uint8_t status[2] = {0x80, 0x00};
    double v = 0;
    int i;

    meter_defaults();
    meter_boot(&m);
    fake_uart_reply(0x23, freq, 2, 0);
    fake_uart_reply(0x24, cur, 3, 0);
    fake_uart_reply(0x26, volt1, 3, 0);
    fake_uart_reply(0x2C, power, 4, 0);
    fake_uart_reply(0x28, energy, 3, 0);
    fake_uart_reply(0x42, status, 2, 0);
    CHECK(meter_cycle(&m, &sample));
    CHECK(pwr_meter_view_fresh(&m.published, PWR_FIELD_VOLTAGE, fake_meter_now_us, &v));
    CHECK_NEAR(v, 196.08, 0.01);
    CHECK(pwr_energy_kwh(&m.published_energy) == 0.0); /* The first energy read only sets the baseline. */
    /* Run the next cycle up to and including the energy read (0x23, 0x24, 0x26, 0x28), but not to its end. */
    fake_meter_now_us = m.next_us;
    fake_uart_reply(0x26, volt2, 3, 0);
    fake_uart_reply(0x28, energy2, 3, 0);
    for (i = 0; i < 8; i++) {
        fake_meter_now_us += 1000;
        (void)pwr_meter_step(&m, fake_meter_now_us, &sample);
    }
    CHECK(pwr_meter_view_fresh(&m.view, PWR_FIELD_VOLTAGE, fake_meter_now_us, &v));
    CHECK_NEAR(v, 98.04, 0.01); /* The working view already holds the new voltage. */
    CHECK(pwr_meter_view_fresh(&m.published, PWR_FIELD_VOLTAGE, fake_meter_now_us, &v));
    CHECK_NEAR(v, 196.08, 0.01); /* The published view still holds the completed cycle. */
    CHECK(pwr_energy_kwh(&m.energy) > 0.0);           /* The accumulator already counted the new delta. */
    CHECK(pwr_energy_kwh(&m.published_energy) == 0.0); /* The published total waits for the cycle end. */
    for (i = 0; i < 4; i++) {
        fake_meter_now_us += 1000;
        (void)pwr_meter_step(&m, fake_meter_now_us, &sample);
    }
    CHECK(pwr_meter_view_fresh(&m.published, PWR_FIELD_VOLTAGE, fake_meter_now_us, &v));
    CHECK_NEAR(v, 98.04, 0.01); /* The cycle ended: the published view moves as a whole. */
    CHECK(pwr_energy_kwh(&m.published_energy) > 0.0);
    /* An owner reset publishes the zero total at once, before the next cycle. */
    pwr_energy_reset(&m.energy);
    pwr_meter_publish_energy(&m);
    CHECK(pwr_energy_kwh(&m.published_energy) == 0.0);
}

int main(void)
{
    RUN(test_write_frame_layout_confirmed);
    RUN(test_write_frames_of_every_init_register);
    RUN(test_write_frame_bad_length);
    RUN(test_init_sequence_frames_confirmed);
    RUN(test_energy_availability_during_recovery);
    RUN(test_reply_rejects_malformed);
    RUN(test_golden_vectors);
    RUN(test_rms_flag_is_measured_zero);
    RUN(test_signed_power_extremes);
    RUN(test_zero_coefficients_and_divisor);
    RUN(test_readback_and_init_retry);
    RUN(test_field_age_exactly_3s);
    RUN(test_per_field_ages_and_no_fabricated_aggregate);
    RUN(test_uart_timeout_sequence);
    RUN(test_take_sample_rules);
    RUN(test_delta24_wrap);
    RUN(test_running_mode);
    RUN(test_read_clear_mode);
    RUN(test_unknown_mode_gate);
    RUN(test_fraction_remainder_exact);
    RUN(test_energy_reset_clears_baseline);
    RUN(test_datasheet_vectors);
    RUN(test_rebase_after_reinit);
    RUN(test_backward_step_adds_nothing);
    RUN(test_hfconst_gates_energy);
    RUN(test_stock_word_vectors);
    RUN(test_touch_values_gate);
    RUN(test_live_energy_kwh);
    RUN(test_meter_driver_cycle);
    RUN(test_meter_read_never_blocks);
    RUN(test_meter_late_reply_fails);
    RUN(test_meter_gate_and_word_decode);
    RUN(test_published_view_is_one_cycle);
    REPORT();
}
