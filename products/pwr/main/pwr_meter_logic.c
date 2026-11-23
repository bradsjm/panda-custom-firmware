/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure meter logic. See pwr_meter_logic.h.
 * Owner: PWR logic.
 */
#include <string.h>

#include "pwr_meter_logic.h"

/* ------------------------------------------------------------------------------------------
 * Frame codec
 * ---------------------------------------------------------------------------------------- */

/** Returns the inverted low byte of the sum of n bytes. */
static uint8_t inverted_sum(const uint8_t *p, size_t n)
{
    uint32_t sum = 0; /* Byte sum. */
    size_t i;         /* Byte index. */

    for (i = 0; i < n; i++) {
        sum += p[i];
    }
    return (uint8_t)(~sum);
}

/** Encodes a read request for reg into out[2]. Returns 2. */
size_t pwr_hlw_encode_read(uint8_t reg, uint8_t out[2])
{
    out[0] = PWR_HLW_HEADER;
    out[1] = reg;
    return 2;
}

/** Encodes a write of 1..4 data bytes into out. Returns the frame length, or 0 for a bad length. */
size_t pwr_hlw_encode_write(uint8_t reg, const uint8_t *data, size_t len, uint8_t *out)
{
    if (data == NULL || out == NULL || len < 1 || len > 4) {
        return 0;
    }
    out[0] = PWR_HLW_HEADER;
    out[1] = (uint8_t)(reg | 0x80u);
    memcpy(out + 2, data, len);
    out[2 + len] = inverted_sum(out, 2 + len);
    return len + 3;
}

/** Decodes the reply to a read of reg. Returns false for a wrong length or a checksum mismatch. */
bool pwr_hlw_decode_reply(uint8_t reg, const uint8_t *frame, size_t frame_len, size_t data_len, uint32_t *value)
{
    uint8_t buf[2 + 4]; /* Header, register, and the data bytes, for the checksum. */
    uint32_t v = 0;     /* Decoded value. */
    size_t i;           /* Byte index. */

    if (frame == NULL || value == NULL || data_len < 1 || data_len > 4 || frame_len != data_len + 1) {
        return false;
    }
    buf[0] = PWR_HLW_HEADER;
    buf[1] = reg;
    memcpy(buf + 2, frame, data_len);
    if (frame[data_len] != inverted_sum(buf, 2 + data_len)) {
        return false;
    }
    for (i = 0; i < data_len; i++) {
        v = (v << 8) | frame[i];
    }
    *value = v;
    return true;
}

/** Smallest modulo delta that counts as a backward step: half of the 24-bit range. */
#define PWR_ENERGY_BACKWARD_DELTA 0x800000u

/** Stock init values, from the decoded 1.0.0.1 driver (docs/hardware-pwr.md#power-metering). */
static const pwr_hlw_init_reg_t s_init_table[] = {
    {0x00, 0x0A04}, /* SYSCON. */
    {0x01, 0x0181}, /* EMUCON. */
    {0x13, 0x046D}, /* EMUCON2. */
    {0x1D, 0x3219}, /* Register 0x1D. */
    {0x40, 0x4680}, /* IE. */
};

/** Returns the stock init register table. */
const pwr_hlw_init_reg_t *pwr_hlw_init_table(size_t *count)
{
    *count = sizeof(s_init_table) / sizeof(s_init_table[0]);
    return s_init_table;
}

/** Returns true when a readback value equals the written one. */
bool pwr_hlw_readback_ok(uint16_t written, uint32_t readback)
{
    return readback == (uint32_t)written;
}

/** Returns true when all four coefficients are nonzero. */
bool pwr_coef_valid(const pwr_coefficients_t *c)
{
    return c->rms_iac != 0 && c->rms_uc != 0 && c->power_pac != 0 && c->energy_ac != 0;
}

/** Clears the retry state. */
void pwr_meter_init_reset(pwr_meter_init_t *m)
{
    memset(m, 0, sizeof(*m));
}

/** Records a failed attempt and schedules the retry. */
void pwr_meter_init_failed(pwr_meter_init_t *m, int64_t now_us)
{
    int64_t delay = 1000000; /* Delay of the next attempt. */
    uint32_t i;              /* Doubling step. */

    m->ok = false;
    m->failures++;
    for (i = 1; i < m->failures && delay < PWR_METER_RETRY_MAX_US; i++) {
        delay *= 2;
    }
    if (delay > PWR_METER_RETRY_MAX_US) {
        delay = PWR_METER_RETRY_MAX_US;
    }
    m->retry_at_us = now_us + delay;
}

/** Records a verified init. */
void pwr_meter_init_succeeded(pwr_meter_init_t *m)
{
    m->ok = true;
    m->failures = 0;
    m->retry_at_us = 0;
}

/** Returns true when the owner should attempt the init now. */
bool pwr_meter_init_due(const pwr_meter_init_t *m, int64_t now_us)
{
    return !m->ok && now_us >= m->retry_at_us;
}

/* ------------------------------------------------------------------------------------------
 * Conversion
 * ---------------------------------------------------------------------------------------- */

/** Converts a 24-bit RMS register to volts. */
bool pwr_conv_voltage(uint32_t raw24, uint16_t rms_uc, double *out)
{
    raw24 &= 0xFFFFFFu;
    if (rms_uc == 0) {
        return false;
    }
    *out = (raw24 & 0x800000u) != 0 ? 0.0 : (double)raw24 * (double)rms_uc / 4194304.0 / 0.51 / 100.0;
    return true;
}

/** Converts a 24-bit RMS register to amperes. */
bool pwr_conv_current(uint32_t raw24, uint16_t rms_iac, double *out)
{
    raw24 &= 0xFFFFFFu;
    if (rms_iac == 0) {
        return false;
    }
    *out = (raw24 & 0x800000u) != 0 ? 0.0 : (double)raw24 * (double)rms_iac / 8388608.0 / 1000.0;
    return true;
}

/** Converts the signed power register to watts using the absolute value in 64 bits. */
bool pwr_conv_power(int32_t raw, uint16_t power_pac, double *out)
{
    int64_t wide = raw;                          /* Widened before the absolute value, so INT32_MIN is safe. */
    uint64_t mag = (uint64_t)(wide < 0 ? -wide : wide); /* Absolute value. */

    if (power_pac == 0) {
        return false;
    }
    *out = (double)mag * (double)power_pac / 2147483648.0 / 0.51;
    return true;
}

/** Converts the frequency register to hertz. */
bool pwr_conv_frequency(uint32_t raw, double *out)
{
    if (raw == 0) {
        return false;
    }
    *out = 3579545.0 / (8.0 * (double)raw);
    return true;
}

/** Decodes one full raw sample. */
bool pwr_meter_decode(const pwr_raw_sample_t *raw, const pwr_coefficients_t *coef, pwr_sample_t *out)
{
    pwr_sample_t tmp; /* Candidate; *out changes only when every field converts. */

    memset(&tmp, 0, sizeof(tmp));
    if (!pwr_conv_voltage(raw->rms_u, coef->rms_uc, &tmp.voltage_v) ||
        !pwr_conv_current(raw->rms_i, coef->rms_iac, &tmp.current_a) ||
        !pwr_conv_power(raw->power, coef->power_pac, &tmp.power_w) ||
        !pwr_conv_frequency(raw->freq, &tmp.frequency_hz)) {
        return false;
    }
    tmp.valid = true;
    *out = tmp;
    return true;
}

/** Converts decoded 0x42 low-word bytes to the stock in-memory word. */
uint16_t pwr_meter_stock_word(uint32_t raw)
{
    uint16_t low = (uint16_t)(raw & 0xFFFFu); /* Only the low 16 bits reach the swap. */

    return (uint16_t)(((low & 0x00FFu) << 8) | ((low & 0xFF00u) >> 8));
}

/* ------------------------------------------------------------------------------------------
 * Freshness view
 * ---------------------------------------------------------------------------------------- */

/** Clears the view. */
void pwr_meter_view_init(pwr_meter_view_t *v)
{
    memset(v, 0, sizeof(*v));
}

/** Starts a poll cycle. */
void pwr_meter_view_begin_cycle(pwr_meter_view_t *v)
{
    int i; /* Field index. */

    for (i = 0; i < PWR_FIELD_COUNT; i++) {
        v->f[i].in_cycle = false;
    }
}

/** Stores one good field value. */
void pwr_meter_view_store(pwr_meter_view_t *v, pwr_field_t field, double value, int64_t now_us)
{
    v->f[field].have = true;
    v->f[field].value = value;
    v->f[field].ts_us = now_us;
    v->f[field].in_cycle = true;
}

/** Returns true and the value when the field is fresh. */
bool pwr_meter_view_fresh(const pwr_meter_view_t *v, pwr_field_t field, int64_t now_us, double *value)
{
    const pwr_field_val_t *f = &v->f[field]; /* Field. */

    if (!f->have || now_us - f->ts_us >= PWR_METER_FRESH_US || now_us < f->ts_us) {
        return false;
    }
    if (value != NULL) {
        *value = f->value;
    }
    return true;
}

/** Returns true when all four fields are fresh. */
bool pwr_meter_view_valid(const pwr_meter_view_t *v, int64_t now_us)
{
    int i; /* Field index. */

    for (i = 0; i < PWR_FIELD_COUNT; i++) {
        if (!pwr_meter_view_fresh(v, (pwr_field_t)i, now_us, NULL)) {
            return false;
        }
    }
    return true;
}

/** Returns true and the age of the oldest field when all four were ever read. */
bool pwr_meter_view_age_us(const pwr_meter_view_t *v, int64_t now_us, int64_t *age_us)
{
    int64_t oldest = 0; /* Largest age. */
    int i;              /* Field index. */

    for (i = 0; i < PWR_FIELD_COUNT; i++) {
        if (!v->f[i].have) {
            return false;
        }
        if (now_us - v->f[i].ts_us > oldest) {
            oldest = now_us - v->f[i].ts_us;
        }
    }
    *age_us = oldest;
    return true;
}

/** Returns true once per cycle in which current and power were both read and are fresh. */
bool pwr_meter_view_take_sample(pwr_meter_view_t *v, int64_t now_us, pwr_sample_t *out)
{
    const pwr_field_val_t *c = &v->f[PWR_FIELD_CURRENT]; /* Current field. */
    const pwr_field_val_t *p = &v->f[PWR_FIELD_POWER];   /* Power field. */
    pwr_sample_t s;                                      /* Result. */
    double tmp;                                          /* Optional field value. */

    if (!c->in_cycle || !p->in_cycle || !pwr_meter_view_fresh(v, PWR_FIELD_CURRENT, now_us, NULL) ||
        !pwr_meter_view_fresh(v, PWR_FIELD_POWER, now_us, NULL)) {
        return false;
    }
    memset(&s, 0, sizeof(s));
    s.valid = true;
    s.current_a = c->value;
    s.power_w = p->value;
    s.ts_us = c->ts_us > p->ts_us ? c->ts_us : p->ts_us;
    if (pwr_meter_view_fresh(v, PWR_FIELD_VOLTAGE, now_us, &tmp)) {
        s.voltage_v = tmp;
    }
    if (pwr_meter_view_fresh(v, PWR_FIELD_FREQUENCY, now_us, &tmp)) {
        s.frequency_hz = tmp;
    }
    v->f[PWR_FIELD_CURRENT].in_cycle = false;
    v->f[PWR_FIELD_POWER].in_cycle = false;
    *out = s;
    return true;
}

/** Returns the fresh value of a field at now_us, or zero when it is stale or was never read. */
static double field_value(const pwr_meter_view_t *v, pwr_field_t field, int64_t now_us)
{
    double value = 0.0; /* Fresh value; stays zero when the field is not fresh. */

    (void)pwr_meter_view_fresh(v, field, now_us, &value);
    return value;
}

/** Builds the stock-facing telemetry sample. */
void pwr_meter_touch_values(const pwr_meter_view_t *v, double energy_kwh, int64_t now_us, float out[5])
{
    double voltage = field_value(v, PWR_FIELD_VOLTAGE, now_us);     /* Voltage in volts. */
    double current = field_value(v, PWR_FIELD_CURRENT, now_us);     /* Current in amperes. */
    double power = field_value(v, PWR_FIELD_POWER, now_us);         /* Active power in watts. */
    double frequency = field_value(v, PWR_FIELD_FREQUENCY, now_us); /* Mains frequency in hertz. */
    bool mains_ok = frequency >= 45.0 && frequency <= 65.0 && voltage >= 10.0; /* Stock mains gate. */

    if (!mains_ok) {
        voltage = 0.0;
        current = 0.0;
        power = 0.0;
        energy_kwh = 0.0;
    } else if (current < 0.01) {
        current = 0.0;
        power = 0.0;
    }
    out[0] = (float)voltage;
    out[1] = (float)current;
    out[2] = (float)power;
    out[3] = (float)(mains_ok ? energy_kwh : 0.0);
    out[4] = (float)frequency;
}

/* ------------------------------------------------------------------------------------------
 * Energy
 * ---------------------------------------------------------------------------------------- */

/** Resets the accumulator and sets the counter mode. */
void pwr_energy_init(pwr_energy_t *e, pwr_energy_mode_t mode)
{
    memset(e, 0, sizeof(*e));
    e->mode = mode;
}

/** Returns (current - previous) modulo 2^24. */
uint32_t pwr_energy_delta24(uint32_t previous, uint32_t current)
{
    return (current - previous) & 0xFFFFFFu;
}

/** Returns the energy mode for an HFConst read. */
pwr_energy_mode_t pwr_hfconst_energy_mode(uint32_t hfconst)
{
    return hfconst == PWR_HLW_HFCONST_ASSUMED ? PWR_ENERGY_RUNNING24 : PWR_ENERGY_UNKNOWN;
}

/** Discards the running-mode baseline. */
void pwr_energy_rebase(pwr_energy_t *e)
{
    e->have_baseline = false;
    e->last_count = 0;
}

/** Adds pulses to the RAM total with an exact remainder. */
bool pwr_energy_add(pwr_energy_t *e, uint32_t pulses, uint16_t energy_ac)
{
    /* One pulse is EnergyAC * 1e6 / (2^29 * 0.51) mWh = EnergyAC * 1e8 / PWR_ENERGY_DEN mWh. */
    const uint64_t per_pulse = (uint64_t)energy_ac * 100000000ull; /* Numerator of one pulse. */
    const uint64_t whole = per_pulse / PWR_ENERGY_DEN;             /* Whole mWh of one pulse. */
    const uint64_t frac = per_pulse % PWR_ENERGY_DEN;              /* Remainder of one pulse. */
    uint32_t chunk;                                                /* Pulses of one step, below 2^24. */
    uint64_t numer;                                                /* Remainder numerator of one step. */

    if (energy_ac == 0) {
        return false;
    }
    while (pulses > 0) {
        chunk = pulses > 0xFFFFFFu ? 0xFFFFFFu : pulses;
        pulses -= chunk;
        numer = (uint64_t)chunk * frac + e->remainder; /* Below 2^24 * 2^35 + 2^35: fits in 64 bits. */
        e->total_mwh += (uint64_t)chunk * whole + numer / PWR_ENERGY_DEN;
        e->remainder = numer % PWR_ENERGY_DEN;
    }
    return true;
}

/** Handles one poll of the energy counter according to the mode. */
uint32_t pwr_energy_poll(pwr_energy_t *e, bool ok, uint32_t raw24, uint16_t energy_ac)
{
    uint32_t pulses = 0; /* Pulses added. */

    raw24 &= 0xFFFFFFu;
    switch (e->mode) {
    case PWR_ENERGY_RUNNING24:
        if (!ok) {
            return 0; /* A failed read of a free-running counter loses nothing: the next delta covers it. */
        }
        if (!e->have_baseline) {
            e->have_baseline = true;
            e->last_count = raw24;
            return 0;
        }
        pulses = pwr_energy_delta24(e->last_count, raw24);
        e->last_count = raw24;
        if (pulses >= PWR_ENERGY_BACKWARD_DELTA) {
            return 0; /* The unsigned counter stepped back: a modulo delta this large is not forward energy. The baseline moved. */
        }
        break;
    case PWR_ENERGY_READ_CLEAR24:
        if (!ok) {
            e->degraded = true; /* The chip may have cleared the counter while the response was lost. */
            e->lost_reads++;
            return 0;
        }
        pulses = raw24;
        break;
    case PWR_ENERGY_UNKNOWN:
    default:
        return 0;
    }
    if (pulses > 0 && !pwr_energy_add(e, pulses, energy_ac)) {
        return 0;
    }
    return pulses;
}

/** True when pulses are being counted. */
bool pwr_energy_counting(const pwr_energy_t *e)
{
    return (e->mode == PWR_ENERGY_RUNNING24 || e->mode == PWR_ENERGY_READ_CLEAR24) && !e->degraded;
}

/** Clears the RAM total, remainder, baseline, and degraded state. */
void pwr_energy_reset(pwr_energy_t *e)
{
    e->have_baseline = false;
    e->last_count = 0;
    e->total_mwh = 0;
    e->remainder = 0;
    e->degraded = false;
    e->lost_reads = 0;
}

/** Returns the live RAM total in kWh. */
double pwr_energy_kwh(const pwr_energy_t *e)
{
    double mwh = (double)e->total_mwh + (double)e->remainder / (double)PWR_ENERGY_DEN; /* Milliwatt hours. */

    return mwh / 1000000.0;
}
