/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * HLW8110 meter driver. See pwr_meter.h.
 * Owner: PWR integration.
 */
#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include "pwr_board.h"
#include "pwr_meter.h"

/** Log tag of the meter driver. */
static const char *TAG = "pwr_meter";

/** Timeout of one transaction in milliseconds. */
#define METER_TIMEOUT_MS 100
/** Pause after the chip reset command in microseconds. */
#define METER_RESET_GAP_US 50000
/** Period of one poll cycle in microseconds. */
#define METER_CYCLE_US 1000000
/** Poll cycles without any successful read after which the driver initializes the chip again. */
#define METER_DEAD_CYCLES 5
/** Command register of the chip. The special command bytes are its data. */
#define METER_REG_COMMAND 0xEA
/** UART receive buffer size in bytes. The driver needs more than the hardware FIFO. */
#define METER_RX_BUF 256

/** Number of poll steps in one cycle. */
#define POLL_STEPS 6

/** One poll step: the register, its data length, and the field it feeds. */
typedef struct {
    uint8_t reg;      /**< Register address. */
    uint8_t len;      /**< Data bytes of the reply. */
} poll_step_t;

/** Poll order from the contract: frequency, current, voltage, energy, power, and the stock 0x42 status word. */
static const poll_step_t s_poll[POLL_STEPS] = {
    {0x23, 2}, {0x24, 3}, {0x26, 3}, {0x28, 3}, {0x2C, 4}, {0x42, 2},
};

/** Number of init steps before the register writes: reset, write enable, channel A. */
#define INIT_PRE 3
/** Factory coefficient registers, read once after the init: RmsIAC, RmsUC, PowerPAC, EnergyAC. */
static const uint8_t s_coef_reg[4] = {0x70, 0x72, 0x73, 0x76};

esp_err_t pwr_meter_open(pwr_meter_t *m)
{
    /* UART frame format of the stock driver: 9600 baud, 8 data bits, even parity, 1 stop bit. */
    const uart_config_t cfg = {
        .baud_rate = PWR_METER_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_EVEN,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    /* Result of the driver calls. */
    esp_err_t err;

    memset(m, 0, sizeof(*m));
    pwr_meter_view_init(&m->view);
    pwr_meter_view_init(&m->published);
    pwr_energy_init(&m->energy, PWR_ENERGY_RUNNING24); /* Stock EMUCON2 0x046D sets EPA_CA: free-running (datasheet EMUCON2 bit 10). */
    pwr_meter_init_reset(&m->init);
    m->phase = PWR_METER_PHASE_IDLE;
    err = uart_driver_install(PWR_METER_UART, METER_RX_BUF, 0, 0, NULL, 0);
    if (err == ESP_OK) {
        err = uart_param_config(PWR_METER_UART, &cfg);
    }
    if (err == ESP_OK) {
        err = uart_set_pin(PWR_METER_UART, PWR_PIN_METER_TX, PWR_PIN_METER_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    m->open = err == ESP_OK; /* Without the driver the meter stays invalid and the step machine does nothing. */
    return err;
}

bool pwr_meter_busy(const pwr_meter_t *m)
{
    return m->rx_wait || m->phase == PWR_METER_PHASE_INIT || (m->phase == PWR_METER_PHASE_POLL && m->step != 0);
}

/** Sends one read request. Returns false when the request could not be written. */
static bool hlw_read_start(uint8_t reg)
{
    uint8_t req[2];                                 /* Read request. */
    size_t req_len = pwr_hlw_encode_read(reg, req); /* Request length. */

    (void)uart_flush_input(PWR_METER_UART);
    return uart_write_bytes(PWR_METER_UART, req, req_len) == (int)req_len;
}

/** Result of one polled read. */
typedef enum {
    READ_PENDING = 0, /**< The reply is not complete yet. */
    READ_OK,          /**< The reply decoded. */
    READ_FAIL         /**< The deadline passed, the read was short, or the reply failed the checksum. */
} read_result_t;

/** Polls the outstanding read without waiting. The caller clears rx_wait on any result other than pending. */
static read_result_t hlw_read_poll(pwr_meter_t *m, uint8_t reg, size_t len, uint32_t *value, int64_t now_us)
{
    uint8_t reply[PWR_HLW_REPLY_MAX]; /* Reply: data bytes and checksum. */
    size_t have = 0;                  /* Bytes buffered by the driver. */
    int got;                          /* Bytes read. */

    if (now_us >= m->rx_deadline_us) {
        return READ_FAIL; /* A reply that arrives after the deadline is not accepted late. */
    }
    if (uart_get_buffered_data_len(PWR_METER_UART, &have) != ESP_OK || have < len + 1) {
        return READ_PENDING;
    }
    got = uart_read_bytes(PWR_METER_UART, reply, len + 1, 0);
    if (got != (int)(len + 1)) {
        return READ_FAIL;
    }
    return pwr_hlw_decode_reply(reg, reply, len + 1, len, value) ? READ_OK : READ_FAIL;
}

/**
 * Runs one read step without waiting. The first call sends the request and returns PENDING; later calls poll the
 * driver buffer. READ_OK or READ_FAIL clears rx_wait, so the caller can continue with the existing result handling.
 */
static read_result_t read_step(pwr_meter_t *m, uint8_t reg, uint8_t len, uint32_t *value, int64_t now_us)
{
    read_result_t r; /* Result of this step. */

    if (!m->rx_wait) {
        if (!hlw_read_start(reg)) {
            return READ_FAIL;
        }
        m->rx_wait = true;
        m->rx_len = len;
        m->rx_deadline_us = now_us + (int64_t)METER_TIMEOUT_MS * 1000;
        return READ_PENDING;
    }
    if (m->rx_len != len) {
        m->rx_wait = false;
        return READ_FAIL; /* Not reachable: the step machine never changes the reply length while a read waits. */
    }
    r = hlw_read_poll(m, reg, len, value, now_us);
    if (r != READ_PENDING) {
        m->rx_wait = false;
    }
    return r;
}

/** Writes 1..4 data bytes to a register. Returns false when the frame could not be sent. */
static bool hlw_write(uint8_t reg, const uint8_t *data, size_t len)
{
    uint8_t frame[PWR_HLW_WRITE_MAX]; /* Write frame. */
    size_t n = pwr_hlw_encode_write(reg, data, len, frame); /* Frame length. */

    if (n == 0 || uart_write_bytes(PWR_METER_UART, frame, n) != (int)n) {
        return false;
    }
    return uart_wait_tx_done(PWR_METER_UART, pdMS_TO_TICKS(METER_TIMEOUT_MS)) == ESP_OK;
}

/** Sends one special command byte through the command register. */
static bool hlw_command(uint8_t cmd)
{
    return hlw_write(METER_REG_COMMAND, &cmd, 1);
}

/** Writes the 16-bit value of an init register, most significant byte first. */
static bool hlw_write16(uint8_t reg, uint16_t value)
{
    uint8_t data[2]; /* Value bytes. */

    data[0] = (uint8_t)(value >> 8);
    data[1] = (uint8_t)value;
    return hlw_write(reg, data, 2);
}

/** Logs a meter failure. The first one and then one in twelve are logged, so a missing chip does not flood the log. */
static void log_failure(pwr_meter_t *m, const char *what)
{
    (void)what; /* The host log stub discards the format arguments. */
    if (m->fail_log++ % 12u == 0) {
        ESP_LOGW(TAG, "meter %s failed (count %u), the meter stays invalid", what, (unsigned)m->fail_log);
    }
}

/** Ends a failed init attempt: the meter stays invalid and the retry gets its backoff. */
static void init_fail(pwr_meter_t *m, const char *what)
{
    int64_t now = esp_timer_get_time(); /* Time of the failure. */

    log_failure(m, what);
    pwr_meter_init_failed(&m->init, now);
    m->phase = PWR_METER_PHASE_IDLE;
    m->step = 0;
    m->rx_wait = false;
}

/** Runs one init step. Returns after one transaction. */
static void init_step(pwr_meter_t *m)
{
    int64_t now = esp_timer_get_time(); /* Time of this step. */
    read_result_t r;                    /* Result of a polled read. */
    size_t count = 0; /* Entries of the init table. */
    const pwr_hlw_init_reg_t *table = pwr_hlw_init_table(&count); /* Stock init registers. */
    uint32_t value = 0; /* Readback or coefficient value. */
    size_t i;           /* Table or coefficient index. */
    uint8_t s = m->step; /* Step of the sequence. */
    size_t write_end = INIT_PRE + count;      /* First step after the register writes. */
    size_t protect = write_end;               /* Step of the write protect command. */
    size_t read_first = protect + 1;          /* First readback step. */
    size_t coef_first = read_first + count;   /* First coefficient step. */
    size_t hf_step = coef_first + 4;          /* Step of the HFConst read. */
    size_t total = hf_step + 1;               /* Number of steps. */

    if (s == 0) {
        if (!hlw_command(PWR_HLW_CMD_RESET)) {
            init_fail(m, "reset");
            return;
        }
        m->next_us = esp_timer_get_time() + METER_RESET_GAP_US;
    } else if (s == 1) {
        if (!hlw_command(PWR_HLW_CMD_WRITE_ENABLE)) {
            init_fail(m, "write enable");
            return;
        }
    } else if (s == 2) {
        if (!hlw_command(PWR_HLW_CMD_CHANNEL_A)) {
            init_fail(m, "channel select");
            return;
        }
    } else if (s < write_end) {
        i = s - INIT_PRE;
        if (!hlw_write16(table[i].reg, table[i].value)) {
            init_fail(m, "register write");
            return;
        }
    } else if (s == protect) {
        if (!hlw_command(PWR_HLW_CMD_WRITE_PROTECT)) {
            init_fail(m, "write protect");
            return;
        }
    } else if (s < coef_first) {
        i = s - read_first;
        r = read_step(m, table[i].reg, 2, &value, now);
        if (r == READ_PENDING) {
            return; /* Complete on a later step, without blocking. */
        }
        if (r == READ_FAIL || !pwr_hlw_readback_ok(table[i].value, value)) {
            init_fail(m, "register readback");
            return;
        }
    } else if (s == hf_step) {
        r = read_step(m, PWR_HLW_REG_HFCONST, 2, &value, now);
        if (r == READ_PENDING) {
            return;
        }
        if (r == READ_FAIL) {
            init_fail(m, "HFConst read");
            return;
        }
        m->energy.mode = pwr_hfconst_energy_mode(value); /* The energy formula assumes the reset default. */
        if (m->energy.mode != PWR_ENERGY_RUNNING24) {
            ESP_LOGE(TAG, "HFConst is 0x%04x, not 0x%04x: energy counting is off, the meter stays in service", (unsigned)value,
                     (unsigned)PWR_HLW_HFCONST_ASSUMED);
        }
    } else {
        uint16_t *dst[4] = {&m->coef.rms_iac, &m->coef.rms_uc, &m->coef.power_pac, &m->coef.energy_ac}; /* Targets. */

        i = s - coef_first;
        r = read_step(m, s_coef_reg[i], 2, &value, now);
        if (r == READ_PENDING) {
            return;
        }
        if (r == READ_FAIL) {
            init_fail(m, "coefficient read");
            return;
        }
        *dst[i] = (uint16_t)value;
    }
    m->step = (uint8_t)(s + 1);
    if (m->step >= total) {
        if (!pwr_coef_valid(&m->coef)) {
            init_fail(m, "coefficient check (zero value)");
            return;
        }
        pwr_meter_init_succeeded(&m->init);
        pwr_energy_rebase(&m->energy); /* The chip reset zeroed the counter: the first read after init is a new baseline. */
        m->fail_log = 0;
        m->phase = PWR_METER_PHASE_POLL;
        m->step = 0;
        m->rx_wait = false;
        m->dead_cycles = 0;
        m->next_us = 0;
        ESP_LOGI(TAG, "meter initialized");
    }
}

/** Ends a poll cycle: dead-cycle accounting and the protection sample. Returns true when a sample is ready. */
static bool finish_cycle(pwr_meter_t *m, int64_t now_us, pwr_sample_t *sample)
{
    m->published = m->view; /* One completed cycle for every client, as the stock 1 s snapshot. */
    m->published_energy = m->energy; /* The energy total of the same cycle. */
    if (m->cycle_reads == 0) {
        if (++m->dead_cycles >= METER_DEAD_CYCLES) {
            log_failure(m, "polling (no reply)");
            pwr_meter_init_failed(&m->init, now_us);
            m->phase = PWR_METER_PHASE_IDLE;
            m->step = 0;
            m->dead_cycles = 0;
            return false;
        }
    } else {
        m->dead_cycles = 0;
        m->fail_log = 0;
    }
    return pwr_meter_view_take_sample(&m->view, now_us, sample);
}

/** Runs one poll step. Returns true when a sample is ready. */
static bool poll_step(pwr_meter_t *m, pwr_sample_t *sample)
{
    const poll_step_t *p = &s_poll[m->step]; /* Register of this step. */
    read_result_t r;                         /* Result of the polled read. */
    uint32_t raw = 0;                        /* Raw register value. */
    double value = 0;                        /* Converted value. */
    bool ok;                                 /* True while the read and conversion worked. */
    int64_t now;                             /* Completion time of the transaction. */
    pwr_field_t field = PWR_FIELD_COUNT;     /* Field fed by the step. */

    now = esp_timer_get_time();
    if (m->step == 0 && !m->rx_wait) {
        m->cycle_start_us = now;
        m->cycle_reads = 0;
        pwr_meter_view_begin_cycle(&m->view);
    }
    r = read_step(m, p->reg, p->len, &raw, now);
    if (r == READ_PENDING) {
        return false; /* The owner keeps running; the reply is collected on a later step. */
    }
    ok = r == READ_OK;
    now = esp_timer_get_time();
    if (ok) {
        switch (p->reg) {
        case 0x23:
            field = PWR_FIELD_FREQUENCY;
            ok = pwr_conv_frequency(raw, &value);
            break;
        case 0x24:
            field = PWR_FIELD_CURRENT;
            ok = pwr_conv_current(raw, m->coef.rms_iac, &value);
            break;
        case 0x26:
            field = PWR_FIELD_VOLTAGE;
            ok = pwr_conv_voltage(raw, m->coef.rms_uc, &value);
            break;
        case 0x2C:
            field = PWR_FIELD_POWER;
            ok = pwr_conv_power((int32_t)raw, m->coef.power_pac, &value);
            break;
        case 0x42:
            m->touch_word = pwr_meter_stock_word(raw);
            m->touch_word_have = true;
            break;
        default:
            break;
        }
    }
    if (p->reg == 0x28) {
        (void)pwr_energy_poll(&m->energy, ok, raw, m->coef.energy_ac);
    } else if (ok && field != PWR_FIELD_COUNT) {
        pwr_meter_view_store(&m->view, field, value, now);
    }
    if (ok) {
        m->cycle_reads++;
    }
    m->step++;
    if (m->step >= POLL_STEPS) {
        m->step = 0;
        m->next_us = m->cycle_start_us + METER_CYCLE_US;
        return finish_cycle(m, now, sample);
    }
    return false;
}

void pwr_meter_publish_energy(pwr_meter_t *m)
{
    m->published_energy = m->energy;
}

bool pwr_meter_step(pwr_meter_t *m, int64_t now_us, pwr_sample_t *sample)
{
    if (!m->open || now_us < m->next_us) {
        return false;
    }
    switch (m->phase) {
    case PWR_METER_PHASE_IDLE:
        if (!pwr_meter_init_due(&m->init, now_us)) {
            return false;
        }
        m->phase = PWR_METER_PHASE_INIT;
        m->step = 0;
        init_step(m);
        return false;
    case PWR_METER_PHASE_INIT:
        init_step(m);
        return false;
    case PWR_METER_PHASE_POLL:
        return poll_step(m, sample);
    default:
        return false;
    }
}
