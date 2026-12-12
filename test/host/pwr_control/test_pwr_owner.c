/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests of the shipped PWR owner task (products/pwr/main/pwr_control.c). The owner task, its FreeRTOS
 * primitives, the GPIO bus, NVS, the clock, and the settings store are host stubs, so these cases run the real
 * admission, dispatch, effect, persistence, and result code instead of a simulator that restates it.
 *
 * Contract: one bounded drain pass applies the oldest PWR_EVENT_DRAIN_BUDGET events and leaves the rest queued; an OTA
 * request applies after an earlier command; the owner copies the one settings store before each event and the
 * payload-free duration event reloads the stored duration; a producer waits at most PWR_TRANSPORT_WAIT_MS and the
 * queued command then still applies; an off change writes relay_last before the result is formed and after the GPIO
 * write; P7 invalidates earlier native and Touch ON commands; an output read-back mismatch latches the alert without
 * forcing the output off; a failed OTA checkpoint does not block the gate; a decoded Touch energy reset zeroes and
 * publishes the live total before the next poll; invalid energy reads zero on the Touch. The status and snapshot
 * builders read the published meter cycle and send the current station IP on both transports, zero while disconnected.
 * The reply fallback with no owner status is the stock zero frame. Every refusal reason has its own text.
 * Unbind retires network work and reports the scheduler's erase result. OTA refuses Touch credentials without
 * network or settings calls and without learning a client. An unconditional adapter call bypasses that refusal.
 * Both Touch paths publish first and changed limits without flooding state updates on repeated frames.
 *
 * Defects these tests catch: a drain loop that is unbounded or stops early (protection and publication starve), an OTA
 * gate applied before the commands queued before it, a second settings copy in the owner, an event that expires in the
 * ring, a record write after the reply, a stale USB1 ON after a repeated P7, a mismatch that forces the output off,
 * an OTA gate that fails when the checkpoint writes fail, a Touch reset that publishes the old total, a projection
 * wired to the working meter buffers or a disabled accumulator, a status reply that keeps an address after a disconnect,
 * a parsed error page where the stock frame belongs, two refusal reasons that answer the same text, an emergency
 * signalled before its lockout and relay-off records land, a duration
 * event during OTA that resets the running countdown and writes the runtime record to flash, and a settings write that
 * flips usb1_follow on without syncing USB1 to the relay. Late network results and premature unbind replies can
 * restore a peer after the caller was told that the erase succeeded.
 *
 * Why no stronger test covers it: the device-only modules (meter, indicator, button, Touch radio) are the only stubs
 * here; every line under test is shipped owner code. This is the deepest host oracle for the owner path. */
#include <string.h>

#include "pwr_test.h"
#include "stub_api.h"

/* The owner under test: its static state and static phases are part of the contract these cases assert. */
#include "pwr_control.c"

/* Electrical levels of the PWR board outputs (docs/hardware-pwr.md): the relay driver is active low, USB1 active high.
 * They are written here as literals so a wrong level in pwr_board.h cannot move the expected value with it. */
#define RELAY_ON 0
#define RELAY_OFF 1
#define USB1_OFF 0
#define USB1_ON 1 /* USB1 is active high: the relay driver is active low, USB1 is not. */

/* Event group bits that are not ticket completions: the shared wake bits of the owner (bits 16 to 18). */
#define NON_TICKET_BITS ((1 << 16) | (1 << 17) | (1 << 18))

/* Returns the index of the first ticket-completion signal (a set of ticket bits only) at or after from, or -1. */
static int ticket_signal(int from)
{
    int i; /* Event index. */

    for (i = from; i < stub_event_count; i++) {
        if (stub_events[i].kind == STUB_EV_SIGNAL && (stub_events[i].level & NON_TICKET_BITS) == 0) {
            return i;
        }
    }
    return -1;
}

/* Returns the relay levels written from event index from onward, as a string of '0' and '1'. */
static void relay_writes(int from, char *out, size_t len)
{
    size_t n = 0; /* Characters written. */

    for (int i = from; i < stub_event_count && n + 1 < len; i++) {
        if (stub_events[i].kind == STUB_EV_GPIO && stub_events[i].pin == PWR_PIN_RELAY) {
            out[n++] = (char)('0' + stub_events[i].level);
        }
    }
    out[n] = '\0';
}

/* Reads the little-endian float32 at one status-frame offset. */
static float frame_float(const uint8_t *frame, size_t at)
{
    uint32_t bits = (uint32_t)frame[at] | ((uint32_t)frame[at + 1] << 8) | ((uint32_t)frame[at + 2] << 16) |
                    ((uint32_t)frame[at + 3] << 24); /* Encoded bit pattern. */
    float value;                                     /* Decoded value. */

    memcpy(&value, &bits, sizeof(value));
    return value;
}

/* Boots the real owner again in the current stub world: the start path reads the records, initialises the logic, and
 * applies the boot policy. */
static void owner_reboot(void)
{
    s_task = NULL;          /* A new boot creates the resources again. */
    s_ready = false;
    s_ota_hold = false;
    s_emerg_pending = 0;
    s_publish = false;
    memset(&s_sr, 0, sizeof(s_sr));   /* A fresh boot: no retry, record, or energy-reset attempt is in flight. */
    memset(&s_er, 0, sizeof(s_er));
    memset(&s_rec, 0, sizeof(s_rec));
    s_er_ram_cleared = false;
    s_energy_reset_ok = true;
    s_settings_save_ok = true;
    s_logged_relay_fail = false;
    s_logged_trip_fail = false;
    s_touch_ignored_last = -1;
    s_rx_dropped_logged = 0;
    stub_owner_boot = owner_boot;
    CHECK(pwr_control_start() == ESP_OK);
    CHECK(s_l.ready);
}

/* Boots the real owner from a clean stub world. */
static void owner_fresh(void)
{
    stub_reset();
    stub_now_us = US(1);
    owner_reboot();
}

/* Runs one owner drain pass as the owner task. */
static void owner_drain(void)
{
    stub_enter_owner(true);
    drain_events();
    stub_enter_owner(false);
}

/* Runs one owner iteration as the owner task. */
static void owner_iteration(void)
{
    stub_enter_owner(true);
    iteration();
    stub_enter_owner(false);
}

/* Contract: one drain pass applies at most four events, so the meter, protection, and publication run between bursts;
 * the remaining events keep their arrival order. Defect it catches: an unbounded drain, which under sustained traffic
 * starves every time-based check, and a drain that drops or reorders the events it leaves. */
static void test_owner_drain_budget(void)
{
    static const bool seq[6] = {true, false, true, false, true, false}; /* Alternating, so each command writes. */
    char writes[16];                                                   /* Relay levels written by one pass. */

    owner_fresh();
    for (int i = 0; i < 6; i++) {
        CHECK(pwr_control_command_async(PWR_CMD_RELAY_SET, PWR_SRC_WEB, seq[i], 0, false).status == 202);
    }
    CHECK(pwr_event_ring_count(&s_events) == 6);
    stub_event_count = 0;
    owner_drain();
    CHECK(pwr_event_ring_count(&s_events) == 2);                       /* Four applied, two left for the next pass. */
    relay_writes(0, writes, sizeof(writes));
    CHECK(strcmp(writes, "0101") == 0);                                /* On, off, on, off: each event, in order. */
    stub_event_count = 0;
    owner_drain();
    CHECK(pwr_event_ring_count(&s_events) == 0);
    relay_writes(0, writes, sizeof(writes));
    CHECK(strcmp(writes, "01") == 0);                                  /* On, then off: the two that waited. */
}

/* Hold flag at the last settings flush, recorded by flush_probe(). */
static bool s_hold_at_flush;

/* Records the settings hold at the moment of a settings flush. */
static void flush_probe(void)
{
    s_hold_at_flush = s_ota_hold;
}

/* Contract: an OTA request admitted after a relay command is applied after it, so the earlier command is executed
 * (200) rather than refused by a gate applied first; the OTA start closes the settings hold and then flushes the
 * settings store once, so writes admitted before the hold commit before the upload. Defects it catches: an OTA hold
 * applied before the ring, which answers 409 to a command that arrived earlier, and an OTA start that skips the
 * settings flush or flushes before the hold closes. */
static void test_owner_applies_ota_after_earlier_command(void)
{
    owner_fresh();
    stub_owner_pump = owner_drain;                                     /* The owner runs while the OTA caller waits. */
    stub_flush_probe = flush_probe;
    s_hold_at_flush = false;
    CHECK(pwr_control_command_async(PWR_CMD_RELAY_SET, PWR_SRC_HA, true, 0, false).status == 202);
    pwr_control_ota(true);                                             /* Its ticket completes on the owner pump. */
    CHECK(stub_flush_calls == 1);                                      /* One settings flush at the OTA start. */
    CHECK(s_hold_at_flush);                                            /* The hold closed before that flush. */
    CHECK(s_l.ota);                                                    /* The gate closed. */
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_ON);           /* The earlier command applied first. */
    CHECK(pwr_event_ring_count(&s_events) == 0);
    /* While the gate holds, the shipped dispatch refuses an output command. */
    CHECK(pwr_control_command(PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0, false).status == 409);
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_ON);
    /* The release reopens the gate, so the same command applies. */
    pwr_control_ota(false);
    CHECK(!s_l.ota);
    CHECK(pwr_control_command(PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0, false).status == 200);
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_OFF);
}

/* Contract: the owner refreshes its settings copy from the store before it applies an event and saves a command through a
 * sparse mutation of the store record, so an external write made after admission is seen and kept; the payload-free
 * duration event reloads the duration the store holds at application time. Defect it catches: an owner that skips the
 * refresh or saves its whole cached record, and a duration event that carries the value captured at write time.
 * Not covered here: the store's own candidate construction, which the stub supplies; the settings suite covers it. */
static void test_owner_settings_store_is_the_only_copy(void)
{
    owner_fresh();
    CHECK(pwr_control_command_async(PWR_CMD_AUTO_OFF_SET, PWR_SRC_WEB, true, 0, false).status == 202);
    stub_store.pwr.usb1_follow = true;                                 /* An external writer commits a sibling field. */
    owner_drain();
    CHECK(s_l.settings.auto_off && stub_store.pwr.auto_off);           /* The command's sparse save survives. */
    CHECK(s_l.settings.usb1_follow && stub_store.pwr.usb1_follow);     /* The external write applied. */
    CHECK(stub_pin_level[PWR_PIN_USB1] == USB1_OFF);            /* A settings copy never moves an output. */

    /* The explicit duration event carries no value: the owner reloads the stored duration when it applies. */
    owner_fresh();
    pwr_control_countdown_duration_written();                          /* Admitted first. */
    stub_store.pwr.countdown_s = 30;                                   /* Another writer changes the store meanwhile. */
    owner_drain();
    CHECK(s_l.settings.countdown_s == 30 && s_l.countdown.left_s == 30);
}

/* Contract: a producer waits at most the transport budget, reports PWR_REASON_TIMEOUT, and the queued command still
 * applies later, because the ring holds no expiry. Defect it catches: a command deadline in the queue (which drops or
 * refuses a command the owner applies late) and an unbounded producer wait. */
static void test_owner_command_wait_budget_and_no_expiry(void)
{
    int64_t start;                                                     /* Start of the producer wait. */
    pwr_result_t res;                                                  /* Applied result. */

    owner_fresh();
    start = stub_now_us;
    res = pwr_control_command(PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, false); /* No owner pump: the wait times out. */
    CHECK(res.status == 503 && res.reason == PWR_REASON_TIMEOUT);
    CHECK(stub_now_us - start == 5000000);                             /* Exactly the five-second transport budget. */
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_OFF);          /* Still queued, not applied. */
    CHECK(pwr_event_ring_count(&s_events) == 1);
    stub_now_us += US(3600);                                           /* An hour later the owner finally runs. */
    owner_drain();
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_ON);           /* No expiry: the queued command applied. */
}

/* Contract: an off command writes relay_last after the GPIO write and before the result is formed, so a 200 never
 * leaves the record saying on and a failed write reports 503 PERSIST_FAILED. Defect it catches: a reply formed before
 * the flush, and a record write that precedes the output change. */
static void test_owner_off_write_before_result(void)
{
    pwr_result_t res;                                                  /* Applied result. */
    int gpio_i, nvs_i, sig_i;                                          /* Event positions. */

    owner_fresh();
    stub_store.pwr.protect.meter_fail_off = false;                     /* Keep the P8 check out of this trace. */
    stub_nvs_relay_present = true;
    stub_nvs_relay_value = true;
    stub_store.pwr.relay_boot = PWR_BOOT_LAST;
    owner_reboot();                                                    /* Reads the record: the relay boots on. */
    stub_owner_pump = owner_drain;
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_ON);
    stub_event_count = 0;
    res = pwr_control_command(PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0, false);
    CHECK(res.status == 200);
    CHECK(stub_nvs_relay_present && !stub_nvs_relay_value);            /* Off is committed when the 200 returns. */
    gpio_i = stub_event_find(STUB_EV_GPIO, 0);
    nvs_i = stub_event_find(STUB_EV_NVS_COMMIT, 0);
    sig_i = ticket_signal(0);
    CHECK(gpio_i >= 0 && nvs_i > gpio_i);                              /* The output changed before the record commit. */
    CHECK(sig_i > nvs_i);                                              /* The first ticket completion follows the commit. */
    CHECK(nvs_i >= 0 && stub_events[nvs_i].level == RELAY_OFF);        /* The commit saw the output already off. */

    /* A failed off write is not reported as success. */
    owner_fresh();
    stub_store.pwr.protect.meter_fail_off = false;
    stub_nvs_relay_present = true;
    stub_nvs_relay_value = true;
    stub_store.pwr.relay_boot = PWR_BOOT_LAST;
    owner_reboot();
    stub_owner_pump = owner_drain;
    stub_nvs_fail_relay = true;
    res = pwr_control_command(PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0, false);
    CHECK(res.status == 503 && res.reason == PWR_REASON_PERSIST_FAILED);
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_OFF);           /* The output changed; the record did not. */
    CHECK(stub_nvs_relay_value);
}

/* Contract: a command carries the admission epoch captured when it entered the ring, so a trip applied in between
 * refuses a queued relay ON. Defect it catches: an epoch read when the owner dequeues the event, which lets the queued
 * ON clear a trip that happened after its arrival. */
static void test_owner_command_keeps_admission_epoch(void)
{
    pwr_trip_request_t req;                                            /* Trip that arrives after the command. */
    pwr_effects_t fx;                                                  /* Trip effects. */
    uint32_t epoch;                                                    /* Admission epoch of the queued command. */

    owner_fresh();
    epoch = s_l.admission_epoch;
    CHECK(pwr_control_command_async(PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, false).status == 202);
    memset(&req, 0, sizeof(req));
    req.trip = true;
    req.check = PWR_CHECK_P1;
    req.unit = PWR_UNIT_W;
    req.value = 900;
    req.uptime_us = stub_now_us;
    memset(&fx, 0, sizeof(fx));
    stub_enter_owner(true);
    pwr_logic_trip(&s_l, &req, stub_now_us, &fx);
    apply_fx(&fx, stub_now_us);
    stub_enter_owner(false);
    CHECK(s_l.lockout && s_l.admission_epoch != epoch);
    owner_drain();
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_OFF);            /* The queued ON did not pass the trip. */
    CHECK(s_l.lockout);
}

/* Contract: a command whose output write does not read back latches PWR_ALERT_OUTPUT_MISMATCH and never forces the
 * output off. Defect it catches: a mismatch that is only logged, or one that is answered by driving the output off
 * (which turns a harmless read error into an unintended output change). */
static void test_owner_output_mismatch_latches_alert(void)
{
    owner_fresh();
    stub_owner_pump = owner_iteration;
    stub_pin_bad_readback[PWR_PIN_RELAY] = true;                       /* The pin reads the opposite level. */
    CHECK(pwr_control_command(PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, false).status == 200);
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_ON);           /* The commanded level was written. */
    CHECK((pwr_protect_alerts(&s_p, stub_now_us) & PWR_ALERT_OUTPUT_MISMATCH) != 0);
    CHECK((s_snap.alerts & PWR_ALERT_OUTPUT_MISMATCH) != 0);           /* Published as the alert bit. */
}

/* Contract: an OTA request whose relay and energy checkpoints fail still closes the gate, so the upload proceeds and
 * only durability is lost. Defect it catches: a gate that depends on the checkpoint writes. */
static void test_owner_ota_gate_survives_checkpoint_failure(void)
{
    owner_fresh();
    stub_store.pwr.protect.meter_fail_off = false;
    stub_nvs_energy_present = true;
    stub_nvs_energy_mwh = 100;
    owner_reboot();                                                    /* Relay off, energy record present. */
    pwr_persist_energy_update(&s_ps, 150);                             /* The meter counted 50 mWh since the record. */
    stub_nvs_fail_relay = true;
    stub_nvs_fail_energy = true;
    stub_owner_pump = owner_drain;
    pwr_control_ota(true);
    CHECK(stub_nvs_relay_attempts == 1 && stub_nvs_energy_attempts == 1); /* Both checkpoints were attempted. */
    CHECK(!stub_nvs_relay_present);                                    /* The off record did not land. */
    CHECK(s_l.ota);                                                    /* The gate holds despite the failed writes. */
}

/* Copy of one ESP-NOW receive for the stubbed adapter: the bytes only need to reach the owner, because the radio decode
 * lives in pwr_touch_logic.c and is covered by test/host/pwr_touch. */
static const uint8_t k_rx_source[6] = {1, 2, 3, 4, 5, 6};
static const uint8_t k_rx_destination[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static const uint8_t k_rx_message[1] = {0xAA};

/* Queues one ESP-NOW receive and lets the owner apply it. */
static void owner_touch_rx(void)
{
    CHECK(pwr_control_touch_rx(k_rx_source, k_rx_destination, 1, -40, k_rx_message, sizeof(k_rx_message), 0) == ESP_OK);
    owner_drain();
}

/* The pure OTA gate cannot detect a settings call after rejection or an HTTP client learned on failure. */
static void test_owner_touch_credentials_ota(void)
{
    uint8_t record[103] = {'x', [33] = 'y', [102] = 6};
    uint8_t frame[110];
    size_t n = pwr_touch_encode_frame(8, record, sizeof(record), frame, sizeof(frame));

    owner_fresh();
    stub_owner_pump = owner_drain;
    pwr_control_ota(true);
    CHECK(pwr_control_touch_http_frame(frame, n, 23) == -1);
    owner_iteration();
    CHECK(!stub_link.http_ip_known && !s_snap.touch.have_http);
    CHECK(stub_wifi_attempts == 0);
    memcpy(stub_touch_rx_action.record, record, sizeof(record));
    stub_touch_rx_action.kind = PWR_TOUCH_ACT_CREDENTIALS;
    owner_touch_rx();
    stub_touch_rx_action.kind = PWR_TOUCH_ACT_RECORD;
    owner_touch_rx();
    CHECK(stub_wifi_attempts == 0 && stub_record_net.record_generation == 0);

    pwr_control_ota(false);
    CHECK(pwr_control_touch_http_frame(frame, n, 23) == 0);
    CHECK(stub_link.http_ip_known && stub_link.http_ip == 23 && stub_wifi_attempts == 1);
    owner_touch_rx();
    CHECK(stub_wifi_attempts == 2 && stub_record_net.record_generation != 0);
    stub_record_net.record_done = true;
    stub_record_net.record_ok = true;
    owner_iteration();
    CHECK(stub_record_results == 1);
}

/* Admit P7 ahead of the command that just entered the ring, even with an existing latch. */
static void trip_then_drain(void)
{
    pwr_event_t ev;

    event_init(&ev, PWR_EVENT_EMERGENCY);
    CHECK(event_push_emergency(&ev) != 0);
    owner_drain();
}

/* Only the owner exercises the priority ring and the USB1 GPIO together. A relay-only epoch gate leaves USB1 on. */
static void test_owner_usb1_trip_epoch(void)
{
    uint8_t frame[16];
    size_t len = pwr_touch_encode_frame(2, (const uint8_t[]){3, 1}, 2, frame, sizeof(frame));

    for (int touch = 0; touch <= 1; touch++) {
        owner_fresh();
        stub_owner_pump = trip_then_drain;
        for (int trip = 0; trip < 2; trip++) {
            if (touch) {
                CHECK(pwr_control_touch_http_frame(frame, len, 1) == -1);
            } else {
                pwr_result_t r = pwr_control_command(PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, false);
                CHECK(r.status == 503 && r.reason == PWR_REASON_PRETRIP);
            }
            CHECK(s_l.lockout && stub_pin_level[PWR_PIN_USB1] == USB1_OFF);
        }
        stub_owner_pump = owner_drain;
        if (touch) {
            CHECK(pwr_control_touch_http_frame(frame, len, 1) == 0);
        } else {
            CHECK(pwr_control_command(PWR_CMD_USB1_SET, PWR_SRC_WEB, true, 0, false).status == 200);
        }
        CHECK(s_l.lockout && stub_pin_level[PWR_PIN_USB1] == USB1_ON);
        stub_owner_pump = trip_then_drain;
        if (touch) {
            len = pwr_touch_encode_frame(2, (const uint8_t[]){3, 0}, 2, frame, sizeof(frame));
            CHECK(pwr_control_touch_http_frame(frame, len, 1) == 0);
        } else {
            CHECK(pwr_control_command(PWR_CMD_USB1_SET, PWR_SRC_WEB, false, 0, false).status == 200);
        }
        CHECK(stub_pin_level[PWR_PIN_USB1] == USB1_OFF);
    }
}

/* Only the owner handles both transport effects and the state notification. A zero first value is not a repeat. */
static void test_owner_limit_publication(void)
{
    static const uint8_t values[] = {0, 0, 0x81, 0x81};
    static const int changes[] = {1, 0, 1, 0};
    uint8_t frame[16];

    for (int http = 0; http <= 1; http++) {
        owner_fresh();
        stub_owner_pump = owner_drain;
        if (http) {
            /* A no-op selector learns the address independently of either limit. */
            size_t len = pwr_touch_encode_frame(2, (const uint8_t[]){5, 1}, 2, frame, sizeof(frame));
            int before = stub_state_touches;
            CHECK(pwr_control_touch_http_frame(frame, len, 1) == 0);
            owner_iteration();
            CHECK(s_snap.touch.have_http && s_snap.touch.reachable && stub_state_touches == before + 1);
        }
        for (int index = 0; index < 2; index++) {
            for (size_t i = 0; i < sizeof(values); i++) {
                int before = stub_state_touches;
                if (http) {
                    size_t len = pwr_touch_encode_frame(3, (const uint8_t[]){index, values[i]}, 2, frame, sizeof(frame));
                    CHECK(pwr_control_touch_http_frame(frame, len, 1) == 0);
                } else {
                    stub_touch_rx_action.kind = PWR_TOUCH_ACT_LIMIT;
                    stub_touch_rx_action.selector = index;
                    stub_touch_rx_action.value = values[i];
                    owner_touch_rx();
                }
                owner_iteration();
                CHECK(stub_state_touches == before + changes[i]);
                CHECK(index ? s_snap.nozzle_seen && s_snap.nozzle_raw == values[i]
                            : s_snap.bed_seen && s_snap.bed_raw == values[i]);
            }
        }
    }
}

/* Only the owner connects the network completion to the adapter and the peer erase to the command ticket. */
static void test_owner_unbind(void)
{
    size_t len;
    pwr_result_t res;

    for (int success = 0; success <= 1; success++) {
        owner_fresh();
        stub_owner_pump = owner_drain;
        stub_touch_rx_action.kind = PWR_TOUCH_ACT_RECORD;
        stub_touch_rx_action.record[0] = 'x';
        stub_touch_rx_action.record[102] = 1;
        owner_touch_rx();
        uint32_t old = stub_record_net.record_generation;
        CHECK(old != 0);
        stub_link.have_saved = true;
        if (success) {
            CHECK(nvs_set_blob(0, "touch_peer", "old", 3) == ESP_OK);
        }
        /* A missing key and a successful erase both retire before the reply. */
        res = pwr_control_command(PWR_CMD_TOUCH_UNBIND, PWR_SRC_WEB, false, 0, false);
        CHECK(res.status == 200 && res.reason == PWR_REASON_OK);
        CHECK(nvs_get_blob(0, "touch_peer", NULL, &len) == ESP_ERR_NVS_NOT_FOUND);
        stub_record_net.record_done = true;
        stub_record_net.record_ok = success;
        owner_iteration();
        CHECK(stub_record_results == 0);
        owner_touch_rx();
        CHECK(stub_record_net.record_generation != old);
        stub_record_net.record_done = true;
        owner_iteration();
        CHECK(stub_record_results == 1);
    }

    owner_fresh();
    stub_owner_pump = owner_drain;
    stub_link.have_saved = true;
    CHECK(nvs_set_blob(0, "touch_peer", "old", 3) == ESP_OK);
    stub_fail_peer_erase = true;
    res = pwr_control_command(PWR_CMD_TOUCH_UNBIND, PWR_SRC_WEB, false, 0, false);
    CHECK(res.status == 503 && res.reason == PWR_REASON_TOUCH_ERASE_PENDING);
    owner_iteration();
    CHECK(!s_snap.touch.persist_ok);
    stub_fail_peer_erase = false;
    stub_now_us += US(5) - 1;
    res = pwr_control_command(PWR_CMD_TOUCH_UNBIND, PWR_SRC_WEB, false, 0, false);
    CHECK(res.status == 503 && res.reason == PWR_REASON_TOUCH_ERASE_PENDING);
    CHECK(nvs_get_blob(0, "touch_peer", NULL, &len) == ESP_OK && len == 3);
    stub_now_us++;
    owner_iteration();
    CHECK(s_snap.touch.persist_ok && nvs_get_blob(0, "touch_peer", NULL, &len) == ESP_ERR_NVS_NOT_FOUND);
    CHECK(pwr_control_command(PWR_CMD_TOUCH_UNBIND, PWR_SRC_WEB, false, 0, false).status == 200);
}

/* Contract: a decoded Touch energy-reset action zeroes the one live total, publishes it at once, and arms the zero
 * record in the scheduler, so the next cmd-1 status frame reads zero with no poll cycle in between. Defect it catches:
 * a reset that clears only the accumulator (the status keeps the old published total), a publication deferred to a poll
 * end, and a second direct NVS writer. Why no stronger test covers it: test/host/pwr_meter proves the driver projection
 * and the accumulator arithmetic; this case proves the owner's apply path and the status frame the Touch reads. */
static void test_owner_touch_energy_reset_publishes_zero(void)
{
    uint8_t frame[PWR_TOUCH_STATUS_FRAME]; /* cmd-1 status frame of the HTTP builder. */

    owner_fresh();
    stub_owner_pump = owner_drain;
    /* A live total of 2.5 kWh and mains readings inside the stock gate, whose last successful poll ended before now. */
    s_m.energy.mode = PWR_ENERGY_RUNNING24;
    s_m.energy.total_mwh = 2500000;
    s_m.published_energy = s_m.energy;
    pwr_meter_view_store(&s_m.published, PWR_FIELD_VOLTAGE, 230.0, stub_now_us);
    pwr_meter_view_store(&s_m.published, PWR_FIELD_CURRENT, 1.0, stub_now_us);
    pwr_meter_view_store(&s_m.published, PWR_FIELD_POWER, 230.0, stub_now_us);
    pwr_meter_view_store(&s_m.published, PWR_FIELD_FREQUENCY, 50.0, stub_now_us);
    pwr_control_touch_status(frame, 0x0A000001);
    CHECK(frame_float(frame, 35) == 2.5f); /* The pre-reset frame carries the live total, so the next check is not vacuous. */
    /* The adapter reports stock command 5; the owner applies it through its action path. */
    stub_touch_rx_action.kind = PWR_TOUCH_ACT_ENERGY_RESET;
    owner_touch_rx();
    CHECK(s_m.energy.total_mwh == 0);              /* RAM cleared when the action applied. */
    CHECK(s_m.published_energy.total_mwh == 0);    /* Published in the same call, before any poll. */
    CHECK(pwr_persist_energy_reset_pending(&s_ps)); /* The zero record waits for the one scheduler. */
    CHECK(!stub_nvs_energy_present);               /* No second writer touched the record. */
    pwr_control_touch_status(frame, 0x0A000001);
    CHECK(frame_float(frame, 35) == 0.0f); /* The Touch reads zero before another poll cycle. */
    owner_iteration();                     /* The scheduler runs the armed zero plan. */
    CHECK(stub_nvs_energy_present && stub_nvs_energy_mwh == 0 && !pwr_persist_energy_reset_pending(&s_ps));
}

/* Contract: the Touch status builder and the published snapshot both read the published meter cycle (view and total),
 * never the working buffers of a poll that has not completed. Defect it catches: a projection wired to s_m.view or
 * s_m.energy, which mixes the next cycle's readings into the stock reply and into /api/state. Why no stronger test
 * covers it: test_pwr_meter proves the driver's own cycle-end copy; this case proves the owner's callers read it. */
static void test_owner_projection_reads_the_published_meter_cycle(void)
{
    uint8_t frame[PWR_TOUCH_STATUS_FRAME]; /* cmd-1 status frame of the HTTP builder. */

    owner_fresh();
    stub_nvs_energy_present = true;
    stub_nvs_energy_mwh = 1500000;
    owner_reboot(); /* A readable record reports 1.5 kWh. */
    stub_owner_pump = owner_drain;
    /* The published cycle: 230 V, 2 A, 460 W, 50 Hz, 1.5 kWh. */
    pwr_meter_view_store(&s_m.published, PWR_FIELD_VOLTAGE, 230.0, stub_now_us);
    pwr_meter_view_store(&s_m.published, PWR_FIELD_CURRENT, 2.0, stub_now_us);
    pwr_meter_view_store(&s_m.published, PWR_FIELD_POWER, 460.0, stub_now_us);
    pwr_meter_view_store(&s_m.published, PWR_FIELD_FREQUENCY, 50.0, stub_now_us);
    /* With valid mains the stored 1.5 kWh still needs a working meter and a readable record. */
    s_m.energy.mode = pwr_hfconst_energy_mode(0x1001);
    pwr_meter_publish_energy(&s_m);
    pwr_control_touch_status(frame, 0x0A000001);
    CHECK(frame_float(frame, 35) == 0.0f);
    owner_iteration();
    int before = stub_state_touches;
    s_m.energy.mode = pwr_hfconst_energy_mode(0x1000);
    pwr_meter_publish_energy(&s_m);
    owner_iteration();
    CHECK(stub_state_touches == before + 1); /* Counting starts without a new sample. */
    /* The next poll already stored other readings and counted its own energy in the working buffers. */
    pwr_meter_view_store(&s_m.view, PWR_FIELD_VOLTAGE, 100.0, stub_now_us);
    pwr_meter_view_store(&s_m.view, PWR_FIELD_CURRENT, 5.0, stub_now_us);
    pwr_meter_view_store(&s_m.view, PWR_FIELD_POWER, 500.0, stub_now_us);
    pwr_meter_view_store(&s_m.view, PWR_FIELD_FREQUENCY, 50.0, stub_now_us);
    s_m.energy.total_mwh = 9999999;
    pwr_control_touch_status(frame, 0x0A000001);
    CHECK(frame_float(frame, 23) == 230.0f && frame_float(frame, 27) == 2.0f && frame_float(frame, 31) == 460.0f);
    CHECK(frame_float(frame, 35) == 1.5f && frame_float(frame, 39) == 50.0f);
    owner_iteration(); /* Builds and publishes the snapshot. */
    CHECK(s_snap.voltage_v == 230.0 && s_snap.current_a == 2.0 && s_snap.power_w == 460.0 &&
          s_snap.frequency_hz == 50.0);
    CHECK(s_snap.energy_kwh == 1.5);

    /* An unreadable boot record hides even new pulses until a durable reset. */
    pwr_boot_records_t records = {.energy_state = PWR_REC_ERROR};
    pwr_persist_init(&s_ps, &records, stub_now_us);
    pwr_meter_publish_energy(&s_m);
    pwr_control_touch_status(frame, 0x0A000001);
    CHECK(frame_float(frame, 35) == 0.0f);
    CHECK(pwr_control_command(PWR_CMD_ENERGY_RESET, PWR_SRC_WEB, false, 0, false).status == 200);
    s_m.energy.total_mwh = 500000;
    pwr_meter_publish_energy(&s_m);
    pwr_control_touch_status(frame, 0x0A000001);
    CHECK(frame_float(frame, 35) == 0.5f);
}

/* Contract: both Touch status replies (ESP-NOW and HTTP) carry the current station IP: the address while connected,
 * all zero after a disconnect, and the new address after a reconnect. Defect it catches: a reply that keeps the last
 * address after a disconnect, so the Touch shows an IP the PWR no longer holds (observed 2026-11 on the owner's unit),
 * or a reply that misses a new address. Why no stronger test covers it: only the owner feeds the network state into
 * both reply paths, and this case drives both owner callers. */
static void test_owner_status_replies_carry_only_the_current_station_ip(void)
{
    uint8_t frame[PWR_TOUCH_STATUS_FRAME]; /* cmd-1 status frame of the HTTP builder. */
    static const uint8_t zero[16] = {0};   /* Station IP field while disconnected. */

    owner_fresh();
    stub_owner_pump = owner_drain;
    stub_touch_rx_poll_status = true; /* The adapter asks for one ESP-NOW status reply per receive. */
    stub_net_sta_connected = true;
    memcpy(stub_net_sta_ip, "10.0.0.5", 9);
    owner_iteration(); /* The owner record takes the current station IP. */
    owner_touch_rx();
    CHECK(stub_touch_status_count == 1 && memcmp(stub_touch_status.station_ip, "10.0.0.5", 9) == 0);
    pwr_control_touch_status(frame, 0x0A000001);
    CHECK(memcmp(frame + 4, "10.0.0.5", 9) == 0);
    /* Disconnect: neither reply keeps the old address. */
    stub_net_sta_connected = false;
    owner_iteration();
    pwr_control_touch_status(frame, 0x0A000001);
    CHECK(memcmp(frame + 4, zero, 16) == 0);
    owner_touch_rx();
    CHECK(stub_touch_status_count == 2 && memcmp(stub_touch_status.station_ip, zero, 16) == 0);
    /* Reconnect with another address: both replies carry it. */
    stub_net_sta_connected = true;
    memcpy(stub_net_sta_ip, "10.0.0.9", 9);
    owner_iteration();
    pwr_control_touch_status(frame, 0x0A000001);
    CHECK(memcmp(frame + 4, "10.0.0.9", 9) == 0);
    owner_touch_rx();
    CHECK(stub_touch_status_count == 3 && memcmp(stub_touch_status.station_ip, "10.0.0.9", 9) == 0);
}

/* Contract: with no owner status available the stock reply is the zero frame: 0xAA 0x01 0x3C, 60 zero payload bytes,
 * the CRC-16/ARC of command, length, and payload, then 0x5A 0xA5. Defect it catches: an error page or a stale status in the binary
 * reply, which the stock Touch cannot parse. The expected bytes are literal; the CRC was computed independently from
 * the documented polynomial 0xA001 and init 0xFFFF. Why no stronger test covers it: the fallback runs before any owner
 * task exists, which only this harness can stage. */
static void test_owner_touch_status_zero_frame_before_the_owner_runs(void)
{
    static const uint8_t zero_frame[PWR_TOUCH_STATUS_FRAME] = {
        [0] = 0xAA, [1] = 0x01, [2] = 0x3C, [63] = 0x50, [64] = 0x3E, [65] = 0x5A, [66] = 0xA5,
    };
    uint8_t out[PWR_TOUCH_STATUS_FRAME]; /* Reply under test. */

    /* No owner status yet: no start path ran, so no status event could be admitted. */
    stub_reset();
    stub_now_us = US(1);
    s_ready = false;
    s_ingress_lock = NULL;
    memset(out, 0xA5, sizeof(out)); /* Sentinel: a reply that is never written stays at it and fails the compare. */
    pwr_control_touch_status(out, 0x0A000001);
    CHECK(memcmp(out, zero_frame, sizeof(zero_frame)) == 0);
}

/* Contract: every refusal reason maps to its own non-empty text, and the mapping depends only on the reason. Defect it
 * catches: two reasons that share one text, so a client cannot tell a trip refusal from a timeout, or an empty text for
 * a refusal. This case never asserts the text itself, because it is user copy; distinctness and stability are the
 * contract. Why no stronger test covers it: the HTTP and Home Assistant callers pass this text straight to the client. */
static void test_owner_result_text_is_distinct_per_refusal_reason(void)
{
    static const pwr_reason_t reasons[] = {
        PWR_REASON_PENDING,          PWR_REASON_BAD_INPUT,         PWR_REASON_UNKNOWN,
        PWR_REASON_FOLLOW,           PWR_REASON_OTA,              PWR_REASON_BUSY,
        PWR_REASON_TIMEOUT,          PWR_REASON_PRETRIP,          PWR_REASON_NOT_READY,
        PWR_REASON_PERSIST_FAILED,   PWR_REASON_TOUCH_UNAVAILABLE, PWR_REASON_TOUCH_ERASE_PENDING,
    };
    static const uint16_t statuses[] = {202, 400, 404, 409, 409, 503, 503, 503, 503, 503, 503, 503};
    const size_t n = sizeof(reasons) / sizeof(reasons[0]); /* Number of refusal reasons. */
    const char *text[sizeof(reasons) / sizeof(reasons[0])]; /* Text of each reason. */

    for (size_t i = 0; i < n; i++) {
        text[i] = pwr_result_text(pwr_result_make(statuses[i], reasons[i]));
        CHECK(text[i] != NULL && text[i][0] != '\0');
    }
    for (size_t i = 0; i < n; i++) {
        for (size_t j = i + 1; j < n; j++) {
            CHECK(strcmp(text[i], text[j]) != 0); /* Each reason keeps its own answer. */
        }
        /* The reason alone selects the text: the status does not change it, and a repeated call is stable. */
        CHECK(strcmp(pwr_result_text(pwr_result_make(200, reasons[i])), text[i]) == 0);
        CHECK(strcmp(pwr_result_text(pwr_result_make(statuses[i], reasons[i])), text[i]) == 0);
    }
}

/* Contract: the owner persists the emergency lockout and relay-off records before it signals the waiter, so a power
 * loss after the answer cannot lose them and relay_boot=last cannot restore the relay. Defect it catches: a flush
 * that runs only in the loop after the signal, which a drain pump never reaches. Why no stronger test covers it: only
 * the owner task orders the signal against the record writes; the pure logic has no signal. */
static void test_owner_emergency_persists_before_signal(void)
{
    pwr_result_t res;     /* Applied result. */
    int trip_i;           /* Position of the lockout record write. */
    int commit_i;         /* Position of the relay record commit. */
    int sig_i = -1;       /* Position of the emergency waiter signal. */
    int i;                /* Event index. */

    owner_fresh();
    stub_owner_pump = owner_drain;
    stub_event_count = 0;
    res = pwr_control_emergency(PWR_SRC_WEB);
    CHECK(res.status == 200);
    CHECK(s_l.lockout);
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_OFF);
    trip_i = stub_event_find(STUB_EV_NVS_TRIP, 0);
    commit_i = stub_event_find(STUB_EV_NVS_COMMIT, 0);
    for (i = 0; i < stub_event_count; i++) {
        if (stub_events[i].kind == STUB_EV_SIGNAL && (stub_events[i].level & (int)WAIT_BIT_EMERGENCY) != 0) {
            sig_i = i;
            break;
        }
    }
    CHECK(trip_i >= 0 && commit_i >= 0 && sig_i >= 0); /* The records landed and the waiter was signalled. */
    CHECK(trip_i < sig_i && commit_i < sig_i);        /* Persistence ran before the signal. */
}

/* Contract: a duration event admitted during an upload leaves the running countdown and the flash alone: the gate
 * refuses the reload and the runtime checkpoint, and the end of the upload applies the deferred reload. Defects it
 * catches: a DURATION_SET case with no OTA guard, which an unchanged-value settings write still raises through the
 * intent hook, and a guard that drops the reload for good. Why no stronger test covers it: the pure
 * countdown logic has no gate; only the owner dispatch pairs the event with l->ota. */
static void test_owner_duration_set_respects_ota_gate(void)
{
    owner_fresh();
    stub_owner_pump = owner_drain;
    pwr_control_ota(true);
    CHECK(s_l.ota);
    s_l.countdown.left_s = 12; /* A running countdown with less time left than the stored duration. */
    pwr_control_countdown_duration_written();
    owner_iteration(); /* Applies the event and runs the loop flush, which would write a scheduled checkpoint. */
    CHECK(s_l.settings.countdown_s == 60); /* The store value was still adopted. */
    CHECK(s_l.countdown.left_s == 12);     /* The running countdown was not reset. */
    CHECK(!stub_nvs_runtime_present);      /* No runtime checkpoint reached flash during the upload. */
    pwr_control_ota(false);
    CHECK(!s_l.ota);
    CHECK(s_l.countdown.left_s == 60);    /* The aborted upload applied the deferred reload. */
    owner_iteration();                    /* The loop flush writes the deferred checkpoint. */
    CHECK(stub_nvs_runtime_present);
}

/* Contract: a settings write that flips usb1_follow from false to true syncs USB1 to the relay through the owner,
 * the same output and publish the follow_set command produces; flipping it back leaves USB1 alone. Defect it
 * catches: a settings refresh that copies the flag but never drives the output. Why no stronger test covers it: the
 * pure refresh is a plain read and the command path is covered by test_follow_mode; only the owner pairs the copied
 * flag with the output. */
static void test_owner_settings_follow_syncs_usb1(void)
{
    int saves; /* Settings saves before the external write; the store already holds the flag, so none may follow. */
    int base;  /* Event log length before the external write, so only the sync's own events are scanned. */
    int i;     /* Event index. */

    owner_fresh();
    stub_owner_pump = owner_drain;
    CHECK(pwr_control_command(PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0, false).status == 200);
    CHECK(stub_pin_level[PWR_PIN_RELAY] == RELAY_ON && stub_pin_level[PWR_PIN_USB1] == USB1_OFF);
    saves = stub_store_saves;
    base = stub_event_count;
    stub_store.pwr.usb1_follow = true; /* An external settings write flips follow on. */
    owner_iteration(); /* The safety pass adopts the store. */
    CHECK(s_l.settings.usb1_follow && s_l.usb1);
    CHECK(stub_pin_level[PWR_PIN_USB1] == USB1_ON);
    CHECK(stub_store_saves == saves); /* No second save: the store already holds the flag. */
    for (i = base; i < stub_event_count; i++) {
        /* USB1 has no record: like follow_set, the sync drives only the output, never the record keys. */
        CHECK(stub_events[i].kind != STUB_EV_NVS_RELAY && stub_events[i].kind != STUB_EV_NVS_TRIP &&
              stub_events[i].kind != STUB_EV_NVS_ENERGY && stub_events[i].kind != STUB_EV_NVS_COMMIT);
    }
    stub_store.pwr.usb1_follow = false;
    owner_iteration();
    CHECK(!s_l.settings.usb1_follow && s_l.usb1); /* Clearing follow never moves USB1. */
    CHECK(stub_pin_level[PWR_PIN_USB1] == USB1_ON);
}

/* Contract: an HA follow or auto_off switch commits to RAM and answers 200 while flash writes fail, because the
 * owner saves with persist=false and the debounced HA flush writes the record later; the same switch from the web
 * answers 503 PERSIST_FAILED while flash is down, and a later RAM-only HA switch keeps that failed write's retry armed.
 * Defects it catches: an HA switch path that writes flash at once, which would fail while flash is down and wear NVS
 * on every HA toggle, and a RAM-only commit that cancels the settings retry as if it had reached flash. Why no stronger test covers it: only the
 * shipped owner path observes the persist flag the store receives. */
static void test_owner_ha_switch_needs_no_flash(void)
{
    pwr_result_t res; /* Applied result. */

    owner_fresh();
    stub_owner_pump = owner_drain;
    stub_store_write_fail = true; /* Flash writes fail; RAM writes pass. */
    res = pwr_control_command(PWR_CMD_FOLLOW_SET, PWR_SRC_HA, true, 0, false);
    CHECK(res.status == 200); /* Committed to RAM; the HA flush writes it later. */
    CHECK(s_l.settings.usb1_follow);
    res = pwr_control_command(PWR_CMD_AUTO_OFF_SET, PWR_SRC_HA, true, 0, false);
    CHECK(res.status == 200);
    CHECK(s_l.settings.auto_off);
    res = pwr_control_command(PWR_CMD_DURATION_SET, PWR_SRC_HA, false, 120, true);
    CHECK(res.status == 200);
    CHECK(s_l.settings.countdown_s == 120);
    res = pwr_control_command(PWR_CMD_FOLLOW_SET, PWR_SRC_WEB, false, 0, false);
    CHECK(res.status == 503 && res.reason == PWR_REASON_PERSIST_FAILED); /* The synchronous write fails. */
    CHECK(s_sr.state != PWR_RETRY_IDLE); /* The failed write armed the settings retry. */
    res = pwr_control_command(PWR_CMD_AUTO_OFF_SET, PWR_SRC_HA, false, 0, false);
    CHECK(res.status == 200);
    CHECK(s_sr.state != PWR_RETRY_IDLE); /* The RAM-only commit reached no flash, so the retry stays armed. */
    stub_store_write_fail = false;
}

int main(void)
{
    RUN(test_owner_drain_budget);
    RUN(test_owner_applies_ota_after_earlier_command);
    RUN(test_owner_settings_store_is_the_only_copy);
    RUN(test_owner_command_wait_budget_and_no_expiry);
    RUN(test_owner_off_write_before_result);
    RUN(test_owner_command_keeps_admission_epoch);
    RUN(test_owner_usb1_trip_epoch);
    RUN(test_owner_limit_publication);
    RUN(test_owner_unbind);
    RUN(test_owner_touch_credentials_ota);
    RUN(test_owner_output_mismatch_latches_alert);
    RUN(test_owner_ota_gate_survives_checkpoint_failure);
    RUN(test_owner_touch_energy_reset_publishes_zero);
    RUN(test_owner_projection_reads_the_published_meter_cycle);
    RUN(test_owner_status_replies_carry_only_the_current_station_ip);
    RUN(test_owner_touch_status_zero_frame_before_the_owner_runs);
    RUN(test_owner_result_text_is_distinct_per_refusal_reason);
    RUN(test_owner_emergency_persists_before_signal);
    RUN(test_owner_duration_set_respects_ota_gate);
    RUN(test_owner_settings_follow_syncs_usb1);
    RUN(test_owner_ha_switch_needs_no_flash);
    REPORT();
}
