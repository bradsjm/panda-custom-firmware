/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for products/pwr/main/pwr_web.c: the two Panda Touch HTTP routes, the /api/command mapping, and the one
 * state projection that /api/state, Home Assistant, and the Touch status frame share.
 *
 * Contract. parity-plan.md P9 and section 8 Slice C: POST /cmd reads the whole body into one zeroed 4096-byte static
 * area, passes (uint8_t)content_len as the parser's handler length, and replies with the exact stock bytes only after
 * the owner applied the action; GET /get_power replies with the owner's ordered 67-byte frame and no extra header.
 * The defect these tests catch: a reply before application, an extra Cache-Control or Connection header, a 110-byte
 * or 500 ms body cap, a body-length rejection that skips the modulo-256 parse, a receive error that still writes a
 * response, and a GET that builds the frame from a modern snapshot instead of the owner barrier.
 * Why no stronger test covers it: the wire form and the owner ordering live in this handler and the IDF boundary. The
 * suite compiles the shipped pwr_web.c against an HTTP stub that renders the IDF v5.1.1/v5.5.5 header format and an
 * owner fake that records calls; a real socket would only re-test the stub and a real owner needs the ESP32-C2.
 * The handler length modulo and the AA codec are tested in test/host/pwr_touch, so this suite only proves the handler
 * forwards the complete body length.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_http_server.h"

#include "pd.h"
#include "pd_ext.h"
#include "pwr_control.h"
#include "pwr_control_logic.h"
#include "pwr_test.h"
#include "pwr_touch_logic.h"

/* Fakes of stubs/stubs.c. */
extern int fake_http_result;
extern bool fake_http_modulo;
extern unsigned fake_frame_calls;
extern size_t fake_frame_len;
extern bool fake_applied_before_reply;
extern bool fake_tail_zero;
extern uint8_t fake_frame_copy[HTTPD_TEST_FRAME];
extern uint8_t stub_status[PWR_TOUCH_STATUS_FRAME];
extern unsigned fake_status_calls;
extern pwr_result_t fake_cmd_results[8];
extern unsigned fake_cmd_result_count;
extern pwr_cmd_kind_t fake_cmd_kind[8];
extern pwr_cmd_source_t fake_cmd_source[8];
extern bool fake_cmd_on[8];
extern uint32_t fake_cmd_seconds[8];
extern bool fake_cmd_seconds_set[8];
extern unsigned fake_cmd_count;
extern pwr_result_t fake_emergency_result;
extern unsigned fake_emergency_calls;

/** Exact stock success reply, 43 header bytes plus "pwr_ok". */
static const char EXPECT_OK[] = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 6\r\n\r\npwr_ok";
/** Exact stock failure reply: the same head with the 10-byte body. */
static const char EXPECT_FAILED[] =
    "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 10\r\n\r\npwr_failed";
/** Exact stock receive-timeout reply. */
static const char EXPECT_TIMEOUT[] =
    "HTTP/1.1 408 Request Timeout\r\nContent-Type: text/plain\r\nContent-Length: 29\r\n\r\n"
    "Server closed this connection";
/** Exact stock wrong-method reply. */
static const char EXPECT_METHOD[] =
    "HTTP/1.1 405 Method Not Allowed\r\nContent-Type: text/plain\r\nContent-Length: 45\r\n\r\n"
    "Specified method is invalid for this resource";

/** A valid stock-format AA frame used as the /cmd body: relay off, cmd 2 selector 0 value 0. */
static const uint8_t CMD_FRAME[] = {0xAA, 0x02, 0x02, 0x00, 0x00, 0xFC, 0x60, 0x5A, 0xA5};
/** Size of CMD_FRAME. */
#define CMD_FRAME_LEN sizeof(CMD_FRAME)
/** One byte above the stock 4096-byte receive area. */
#define PWR_WEB_CMD_TEST_OVERSIZE 4097u

/** Clears the fake call record and the scripted request. */
static void reset(httpd_req_t *req)
{
    memset(req, 0, sizeof(*req));
    req->timeout_at = -1; /* No scripted timeout. */
    req->error_at = -1;   /* No scripted receive error. */
    fake_http_result = -1;
    fake_http_modulo = false;
    fake_frame_calls = 0;
    fake_frame_len = 0;
    fake_applied_before_reply = false;
    fake_tail_zero = true;
    memset(fake_frame_copy, 0, sizeof(fake_frame_copy));
    fake_status_calls = 0;
    fake_cmd_result_count = 0;
    memset(fake_cmd_results, 0, sizeof(fake_cmd_results));
    fake_cmd_count = 0;
    fake_emergency_calls = 0;
    fake_emergency_result = (pwr_result_t){200, PWR_REASON_OK};
    httpd_test_sends = 0;
}

/** Clears the fakes for a test that calls only pd_ext_command and needs no request. */
static void reset_unused(void)
{
    httpd_req_t unused; /* Discarded request. */

    reset(&unused);
}

/** Compares the whole wire reply against one exact expected text. */
static void check_wire(const httpd_req_t *req, const char *expected)
{
    size_t len = strlen(expected); /* Expected bytes. */

    CHECK(req->wire_len == len);
    CHECK(memcmp(req->wire, expected, len) == 0);
}

/* ------------------------------------------------------------------------------------------------ POST /cmd */

/* Contract: POST /cmd reads the entire declared body into the one zeroed staging area, forwards the full byte count,
 * replies with the exact six- or ten-byte stock body only after the owner applied the frame, answers the exact 408
 * bytes on a receive timeout, closes without a response on another receive failure, drains an oversized body, and
 * answers the exact 405 bytes for a wrong method.
 * Defect: a reply before application, an added header, a body cap that rejects a legal frame, a dispatch of an
 * oversized body, or a second response after a socket error.
 * Why no stronger test: the wire bytes and the ordering live in this handler plus the IDF boundary. The stub renders
 * the real header format and the owner fake records whether a send happened first; a socket loop would only retest
 * the stub, and the AA codec itself is covered in test/host/pwr_touch. */

/** A successful command replies with the stock six-byte body, no extra header, and only after the owner applied it. */
static void test_cmd_success_wire(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */

    reset(&req);
    fake_http_result = 0;
    req.method = HTTP_POST;
    req.content_len = CMD_FRAME_LEN;
    req.in = CMD_FRAME;
    req.in_len = CMD_FRAME_LEN;
    CHECK(pd_ext_touch_cmd(&req) == ESP_OK);
    check_wire(&req, EXPECT_OK);
    CHECK(req.hdr_count == 0);
    CHECK(req.sends == 1);
    CHECK(fake_frame_calls == 1);
    CHECK(fake_frame_len == CMD_FRAME_LEN);
    CHECK(memcmp(fake_frame_copy, CMD_FRAME, CMD_FRAME_LEN) == 0);
    CHECK(fake_tail_zero);
    CHECK(fake_applied_before_reply);
}

/** An AA-valid frame whose handler result is -1, an ignored no-op, and a refused mutation all reply pwr_failed. */
static void test_cmd_failed_wire(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */

    reset(&req);
    fake_http_result = -1;
    req.method = HTTP_POST;
    req.content_len = CMD_FRAME_LEN;
    req.in = CMD_FRAME;
    req.in_len = CMD_FRAME_LEN;
    CHECK(pd_ext_touch_cmd(&req) == ESP_OK);
    check_wire(&req, EXPECT_FAILED);
    CHECK(req.hdr_count == 0);
}

/** A valid command whose stock result is 0 but whose save is scheduled still replies pwr_ok; the handler sees one body copy. */
static void test_cmd_noop_success_wire(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */

    reset(&req);
    fake_http_result = 0;
    memset(stub_status, 0, sizeof(stub_status));
    stub_status[43] = 1; /* The owner applied USB1 before the reply. */
    req.method = HTTP_POST;
    req.content_len = CMD_FRAME_LEN;
    req.in = CMD_FRAME;
    req.in_len = CMD_FRAME_LEN;
    CHECK(pd_ext_touch_cmd(&req) == ESP_OK);
    check_wire(&req, EXPECT_OK);
    CHECK(fake_applied_before_reply);
    /* A following GET shows the applied GPIO byte through the owner barrier, not a cached web snapshot. */
    reset(&req);
    req.method = HTTP_GET;
    CHECK(pd_ext_touch_get_power(&req) == ESP_OK);
    CHECK(fake_status_calls == 1);
    CHECK(req.wire[req.wire_len - PWR_TOUCH_STATUS_FRAME + 43] == 1);
}

/** The body is read in scripted chunks and every byte reaches the owner seam. */
static void test_cmd_chunked_body(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */

    reset(&req);
    fake_http_result = 0;
    req.method = HTTP_POST;
    req.content_len = CMD_FRAME_LEN;
    req.in = CMD_FRAME;
    req.in_len = CMD_FRAME_LEN;
    req.chunk = 2;
    CHECK(pd_ext_touch_cmd(&req) == ESP_OK);
    check_wire(&req, EXPECT_OK);
    CHECK(req.in_pos == CMD_FRAME_LEN);
    CHECK(fake_frame_len == CMD_FRAME_LEN);
    CHECK(memcmp(fake_frame_copy, CMD_FRAME, CMD_FRAME_LEN) == 0);
}

/** Command numbers without an HTTP handler (0, 6, 7) and a refused handler result all reply the same failure bytes. */
static void test_cmd_unsupported_numbers(void)
{
    static const uint8_t numbers[] = {0, 6, 7}; /* Commands without an HTTP node. */
    httpd_req_t req;                             /* Scripted request and captured reply. */
    size_t i;                                    /* Command index. */

    for (i = 0; i < sizeof(numbers) / sizeof(numbers[0]); i++) {
        uint8_t frame[9]; /* Frame under test. */

        memcpy(frame, CMD_FRAME, sizeof(frame));
        frame[1] = numbers[i];
        reset(&req);
        fake_http_result = -1;
        req.method = HTTP_POST;
        req.content_len = sizeof(frame);
        req.in = frame;
        req.in_len = sizeof(frame);
        CHECK(pd_ext_touch_cmd(&req) == ESP_OK);
        check_wire(&req, EXPECT_FAILED);
        CHECK(fake_frame_calls == 1);
    }
}

/** A cmd 1 poll carries any declared payload length; the route never caps it below the stock 4096-byte area. */
static void test_cmd_poll_long_payload(void)
{
    static uint8_t frame[3 + 200 + 4]; /* Head, 200 payload bytes, CRC, tail. */
    httpd_req_t req;                   /* Scripted request and captured reply. */
    uint16_t crc;                      /* Frame CRC. */
    size_t i;                          /* CRC loop index. */

    memset(frame, 0, sizeof(frame));
    frame[0] = 0xAA;
    frame[1] = 1;
    frame[2] = 200;
    crc = 0xFFFF;
    for (i = 1; i <= 2 + 200; i++) {
        crc ^= frame[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0xA001u) : (uint16_t)(crc >> 1);
        }
    }
    frame[3 + 200] = (uint8_t)(crc & 0xFFu);
    frame[3 + 200 + 1] = (uint8_t)(crc >> 8);
    frame[3 + 200 + 2] = 0x5A;
    frame[3 + 200 + 3] = 0xA5;
    reset(&req);
    fake_http_result = 0;
    req.method = HTTP_POST;
    req.content_len = sizeof(frame);
    req.in = frame;
    req.in_len = sizeof(frame);
    CHECK(pd_ext_touch_cmd(&req) == ESP_OK);
    check_wire(&req, EXPECT_OK);
    CHECK(fake_frame_len == sizeof(frame));
    CHECK(fake_tail_zero);
}

/** An empty body is read without a receive call and fails normally as pwr_failed. */
static void test_cmd_empty_body(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */

    reset(&req);
    fake_http_result = -1;
    req.method = HTTP_POST;
    req.content_len = 0;
    CHECK(pd_ext_touch_cmd(&req) == ESP_OK);
    check_wire(&req, EXPECT_FAILED);
    CHECK(fake_frame_calls == 1);
    CHECK(fake_frame_len == 0);
}

/** A truncated body of five bytes reaches the parser with length five and fails. */
static void test_cmd_truncated_parser_length(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */

    reset(&req);
    fake_http_result = -1;
    req.method = HTTP_POST;
    req.content_len = 5;
    req.in = CMD_FRAME;
    req.in_len = 5;
    CHECK(pd_ext_touch_cmd(&req) == ESP_OK);
    check_wire(&req, EXPECT_FAILED);
    CHECK(fake_frame_len == 5);
}

/** Every body length that is 9 modulo 256 keeps all bytes and parses as the same nine-byte frame. */
static void test_cmd_modulo256_length(void)
{
    static uint8_t body[521]; /* Padded frames. */
    httpd_req_t req;          /* Scripted request and captured reply. */
    size_t len;               /* Body length under test. */

    for (len = 9; len <= sizeof(body); len += 256) {
        memset(body, 0, sizeof(body));
        memcpy(body, CMD_FRAME, CMD_FRAME_LEN);
        reset(&req);
        fake_http_modulo = true;
        req.method = HTTP_POST;
        req.content_len = len;
        req.in = body;
        req.in_len = len;
        CHECK(pd_ext_touch_cmd(&req) == ESP_OK);
        check_wire(&req, EXPECT_OK);
        CHECK(fake_frame_len == len);
        CHECK(fake_applied_before_reply);
    }
    /* A length whose low byte is not a parsable frame still fails, so the test is not a tautology. */
    {
        static uint8_t odd[257]; /* Zero frame with handler length 1. */

        memset(odd, 0, sizeof(odd));
        reset(&req);
        fake_http_modulo = true;
        req.method = HTTP_POST;
        req.content_len = sizeof(odd);
        req.in = odd;
        req.in_len = sizeof(odd);
        CHECK(pd_ext_touch_cmd(&req) == ESP_OK);
        check_wire(&req, EXPECT_FAILED);
    }
}

/** A body above the stock 4096-byte area is drained, never dispatched, answered pwr_failed, and the session closes. */
static void test_cmd_oversize(void)
{
    static uint8_t body[PWR_WEB_CMD_TEST_OVERSIZE]; /* One byte above the stock buffer. */
    httpd_req_t req;                                /* Scripted request and captured reply. */

    memset(body, 0xAA, sizeof(body));
    reset(&req);
    req.method = HTTP_POST;
    req.content_len = sizeof(body);
    req.in = body;
    req.in_len = sizeof(body);
    req.chunk = 1000;
    CHECK(pd_ext_touch_cmd(&req) == ESP_FAIL);
    check_wire(&req, EXPECT_FAILED);
    CHECK(req.in_pos == sizeof(body));
    CHECK(fake_frame_calls == 0);
}

/** A receive timeout sends the exact 408 bytes and asks the server to close; no owner call runs. */
static void test_cmd_timeout(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */

    reset(&req);
    req.method = HTTP_POST;
    req.content_len = CMD_FRAME_LEN;
    req.in = CMD_FRAME;
    req.in_len = CMD_FRAME_LEN;
    req.timeout_at = 4;
    req.chunk = 4;
    CHECK(pd_ext_touch_cmd(&req) == ESP_FAIL);
    check_wire(&req, EXPECT_TIMEOUT);
    CHECK(req.hdr_count == 0);
    CHECK(fake_frame_calls == 0);
    /* A timeout before the first byte gives the same reply. */
    reset(&req);
    req.method = HTTP_POST;
    req.content_len = CMD_FRAME_LEN;
    req.timeout_at = 0;
    CHECK(pd_ext_touch_cmd(&req) == ESP_FAIL);
    check_wire(&req, EXPECT_TIMEOUT);
}

/** Another receive failure closes the session without any response, including a body shorter than its declared length. */
static void test_cmd_non_timeout_close(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */

    reset(&req);
    req.method = HTTP_POST;
    req.content_len = CMD_FRAME_LEN;
    req.in = CMD_FRAME;
    req.in_len = CMD_FRAME_LEN;
    req.error_at = 0;
    CHECK(pd_ext_touch_cmd(&req) == ESP_FAIL);
    CHECK(req.wire_len == 0);
    CHECK(req.sends == 0);
    CHECK(fake_frame_calls == 0);

    reset(&req);
    req.method = HTTP_POST;
    req.content_len = 10;
    req.in = CMD_FRAME;
    req.in_len = 4;
    req.chunk = 4;
    CHECK(pd_ext_touch_cmd(&req) == ESP_FAIL);
    CHECK(req.wire_len == 0);
}

/** GET, HEAD, and PUT on /cmd answer the exact stock 405 bytes and close. */
static void test_cmd_method_405(void)
{
    static const httpd_method_t methods[] = {HTTP_GET, HTTP_HEAD, HTTP_PUT}; /* Wrong methods. */
    size_t i;                                                                /* Method index. */

    for (i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
        httpd_req_t req; /* Scripted request and captured reply. */

        reset(&req);
        req.method = methods[i];
        req.content_len = CMD_FRAME_LEN;
        req.in = CMD_FRAME;
        req.in_len = CMD_FRAME_LEN;
        CHECK(pd_ext_touch_cmd(&req) == ESP_FAIL);
        check_wire(&req, EXPECT_METHOD);
        CHECK(req.hdr_count == 0);
        CHECK(fake_frame_calls == 0);
    }
}

/* -------------------------------------------------------------------------------------------- GET /get_power */

/* Contract: GET /get_power marks the HTTP contact, builds the frame through the owner status barrier, and replies
 * with exactly three headers and 67 binary bytes; a wrong method answers the exact 405 bytes and builds no frame.
 * Defect: a Cache-Control or Connection header, a 500 path when the owner is stopped, a status frame built from a
 * modern snapshot, or a contact mark after the barrier.
 * Why no stronger test: the P7 byte meaning is tested in test/host/pwr_touch and the owner barrier in
 * test/host/pwr_control; this suite owns the route's header set and its call order. */

/** GET replies with exactly three headers and the 67 barrier bytes, and marks the HTTP contact first. */
static void test_get_wire(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */
    char expected[256]; /* Expected wire bytes. */
    size_t head;     /* Header length. */
    size_t i;        /* Status byte index. */

    reset(&req);
    for (i = 0; i < PWR_TOUCH_STATUS_FRAME; i++) {
        stub_status[i] = (uint8_t)i;
    }
    req.method = HTTP_GET;
    CHECK(pd_ext_touch_get_power(&req) == ESP_OK);
    head = (size_t)snprintf(expected, sizeof(expected),
                            "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: 67\r\n\r\n");
    CHECK(req.wire_len == head + PWR_TOUCH_STATUS_FRAME);
    CHECK(memcmp(req.wire, expected, head) == 0);
    CHECK(memcmp(req.wire + head, stub_status, PWR_TOUCH_STATUS_FRAME) == 0);
    CHECK(req.hdr_count == 0); /* No Cache-Control, Connection, Server, or Date. */
    CHECK(fake_status_calls == 1); /* The status barrier event is also the HTTP contact. */
}

/** A stopped owner still gets a 67-byte binary frame (the zero fallback), not an invented 500. */
static void test_get_initial_fallback(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */
    size_t i;        /* Status byte index. */
    bool zero = true; /* True while every frame byte is zero. */

    reset(&req);
    memset(stub_status, 0, sizeof(stub_status));
    req.method = HTTP_GET;
    CHECK(pd_ext_touch_get_power(&req) == ESP_OK);
    for (i = 0; i < PWR_TOUCH_STATUS_FRAME; i++) {
        if ((uint8_t)req.wire[req.wire_len - PWR_TOUCH_STATUS_FRAME + i] != 0) {
            zero = false;
        }
    }
    CHECK(zero);
    CHECK(req.wire_len > PWR_TOUCH_STATUS_FRAME);
    CHECK(strstr(req.wire, "Content-Length: 67\r\n") != NULL);
}

/** POST on /get_power answers the exact stock 405 bytes and never builds a status frame. */
static void test_get_method_405(void)
{
    httpd_req_t req; /* Scripted request and captured reply. */

    reset(&req);
    req.method = HTTP_POST;
    CHECK(pd_ext_touch_get_power(&req) == ESP_FAIL);
    check_wire(&req, EXPECT_METHOD);
    CHECK(fake_status_calls == 0);
}

/* --------------------------------------------------------------------------------------- POST /api/command */

/* Contract: /api/command maps each API name onto one owner command, writes an explicit start duration before the
 * start, rejects a malformed payload with 400 before the owner sees it, and reports the owner status.
 * Defect: a start that sends the full u32 raw duration as a signed value, a start that runs when the duration write
 * was refused, a payload accepted without "on", or a 202 treated as failure.
 * Why no stronger test: this mapping is the extension's API surface; the owner result semantics are covered in
 * test/host/pwr_control and the UI contract in ui/src/lib/power.test.ts. */

/** Parses one JSON patch and runs pd_ext_command, returning its boolean. */
static bool run_command(const char *name, const char *json, pd_ext_command_result_t *res)
{
    cJSON *root = json != NULL ? cJSON_Parse(json) : NULL; /* Payload document. */
    bool known;                                            /* Handler found. */

    memset(res, 0, sizeof(*res));
    known = pd_ext_command(name, root, res);
    cJSON_Delete(root);
    return known;
}

/** The four switch commands pass the exact value, source, and zero seconds to the owner. */
static void test_command_switches(void)
{
    static const char *const names[] = {"relay_set", "usb1_set", "follow_set", "auto_off_set"}; /* Commands. */
    static const pwr_cmd_kind_t kinds[] = {PWR_CMD_RELAY_SET, PWR_CMD_USB1_SET, PWR_CMD_FOLLOW_SET,
                                           PWR_CMD_AUTO_OFF_SET};
    size_t i; /* Command index. */

    for (i = 0; i < 4; i++) {
        pd_ext_command_result_t res; /* Result. */

        reset_unused();
        CHECK(run_command(names[i], "{\"on\":true}", &res));
        CHECK(res.ok && res.status == 200u);
        CHECK(fake_cmd_count == 1);
        CHECK(fake_cmd_kind[0] == kinds[i]);
        CHECK(fake_cmd_source[0] == PWR_SRC_WEB);
        CHECK(fake_cmd_on[0]);
        CHECK(fake_cmd_seconds[0] == 0);
    }
}

/** A missing or non-boolean "on" fails with 400 before any owner call. */
static void test_command_on_required(void)
{
    pd_ext_command_result_t res; /* Result. */

    reset_unused();
    CHECK(run_command("relay_set", "{}", &res));
    CHECK(!res.ok && res.status == 400u && res.error[0] != '\0');
    CHECK(fake_cmd_count == 0);
    CHECK(run_command("relay_set", "{\"on\":1}", &res));
    CHECK(!res.ok && res.status == 400u);
    CHECK(fake_cmd_count == 0);
}

/** Start without "seconds" is one control-1 start with no duration write. */
static void test_command_start_without_duration(void)
{
    pd_ext_command_result_t res; /* Result. */

    reset_unused();
    CHECK(run_command("countdown_start", NULL, &res));
    CHECK(res.ok);
    CHECK(fake_cmd_count == 1);
    CHECK(fake_cmd_kind[0] == PWR_CMD_COUNTDOWN_START);
    CHECK(fake_cmd_seconds[0] == 0 && !fake_cmd_seconds_set[0]);
}

/** An explicit duration, including 0 and UINT32_MAX, travels in the one start event (E3). */
static void test_command_start_with_duration(void)
{
    pd_ext_command_result_t res; /* Result. */

    reset_unused();
    CHECK(run_command("countdown_start", "{\"seconds\":4294967295}", &res));
    CHECK(res.ok);
    CHECK(fake_cmd_count == 1);
    CHECK(fake_cmd_kind[0] == PWR_CMD_COUNTDOWN_START);
    CHECK(fake_cmd_seconds[0] == 4294967295u && fake_cmd_seconds_set[0]);
    CHECK(fake_cmd_source[0] == PWR_SRC_WEB);

    reset_unused();
    CHECK(run_command("countdown_start", "{\"seconds\":0}", &res));
    CHECK(res.ok);
    CHECK(fake_cmd_count == 1);
    CHECK(fake_cmd_kind[0] == PWR_CMD_COUNTDOWN_START);
    CHECK(fake_cmd_seconds[0] == 0 && fake_cmd_seconds_set[0]);
}

/** A refused start reports the owner result, and an invalid "seconds" fails with 400 before any owner call. */
static void test_command_start_bad_duration(void)
{
    static const char *const bad[] = {"{\"seconds\":-1}", "{\"seconds\":1.5}", "{\"seconds\":4294967296}",
                                      "{\"seconds\":\"12\"}", "{\"seconds\":true}"}; /* Invalid documents. */
    pd_ext_command_result_t res;                                                   /* Result. */
    size_t i;                                                                      /* Case index. */

    reset_unused();
    fake_cmd_result_count = 1;
    fake_cmd_results[0] = (pwr_result_t){409, PWR_REASON_BAD_INPUT};
    CHECK(run_command("countdown_start", "{\"seconds\":5}", &res));
    CHECK(!res.ok && res.status == 409u);
    CHECK(fake_cmd_count == 1);
    CHECK(fake_cmd_kind[0] == PWR_CMD_COUNTDOWN_START && fake_cmd_seconds_set[0] && fake_cmd_seconds[0] == 5);
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        reset_unused();
        CHECK(run_command("countdown_start", bad[i], &res));
        CHECK(!res.ok && res.status == 400u);
        CHECK(fake_cmd_count == 0);
    }
}

/** Pause and cancel are their own commands, and the remaining commands map one to one. */
static void test_command_remaining_mapping(void)
{
    struct {
        const char *name;   /* API name. */
        pwr_cmd_kind_t kind; /* Expected owner command. */
    } cases[] = {
        {"countdown_pause", PWR_CMD_COUNTDOWN_PAUSE},
        {"countdown_cancel", PWR_CMD_COUNTDOWN_CANCEL},
        {"energy_reset", PWR_CMD_ENERGY_RESET},
        {"protect_profile_reset", PWR_CMD_PROFILE_RESET},
        {"touch_bind_start", PWR_CMD_TOUCH_BIND_START},
        {"touch_unbind", PWR_CMD_TOUCH_UNBIND},
    };
    size_t i; /* Case index. */

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        pd_ext_command_result_t res; /* Result. */

        reset_unused();
        CHECK(run_command(cases[i].name, NULL, &res));
        CHECK(res.ok);
        CHECK(fake_cmd_count == 1);
        CHECK(fake_cmd_kind[0] == cases[i].kind);
        CHECK(fake_cmd_source[0] == PWR_SRC_WEB);
    }
    reset_unused();
    fake_emergency_result = (pwr_result_t){202, PWR_REASON_OK};
    {
        pd_ext_command_result_t res; /* Result. */

        CHECK(run_command("protect_trip", NULL, &res));
        CHECK(res.ok && res.status == 202u);
        CHECK(fake_emergency_calls == 1);
        CHECK(fake_cmd_count == 0);
    }
}

/** An unknown name returns false so the core answers 404; a failure result carries its status and text. */
static void test_command_unknown_and_failure(void)
{
    pd_ext_command_result_t res; /* Result. */

    reset_unused();
    CHECK(!run_command("no_such_command", "{}", &res));
    reset_unused();
    fake_cmd_result_count = 1;
    fake_cmd_results[0] = (pwr_result_t){503, PWR_REASON_NOT_READY};
    CHECK(run_command("relay_set", "{\"on\":false}", &res));
    CHECK(!res.ok && res.status == 503u);
    CHECK(strcmp(res.error, "scripted refusal") == 0);
}

/* Contract: /api/state reports countdown_ctl as the raw stock control, maps 1 to "running" and both 2 and 3 to
 * "paused", and keeps countdown_left_s as a decimal number.
 * Defect: the old control-2 cancel wording, a boolean or remapped control, and a second countdown state.
 * Why no stronger test: this projection is the API contract consumed by the UI; ui/src/lib/power.test.ts covers the
 * client side of the same mapping, and the raw control semantics are covered in test/host/pwr_control. */
/** The Power JSON projection uses the raw control for byte 42 and never invents a second timer state. */
static void test_state_countdown_projection(void)
{
    static const struct {
        uint8_t ctl;        /* Raw control. */
        const char *text;   /* Expected presentation word. */
    } cases[] = {{0, "idle"}, {1, "running"}, {2, "paused"}, {3, "paused"}};
    size_t i; /* Case index. */

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        cJSON *root = cJSON_CreateObject(); /* State document. */
        char *text;                         /* Serialized document. */
        pwr_snapshot_t snap;                /* Source snapshot. */

        memset(&snap, 0, sizeof(snap));
        snap.countdown_ctl = cases[i].ctl;
        snap.countdown_ticking = cases[i].ctl == 1u;
        snap.countdown_left_valid = true;
        snap.countdown_left_s = 17;
        CHECK(pwr_state_add_json(root, &snap));
        text = cJSON_PrintUnformatted(root);
        CHECK(text != NULL);
        if (text != NULL) {
            char expected[64]; /* Expected pair. */

            snprintf(expected, sizeof(expected), "\"countdown\":\"%s\",\"countdown_ctl\":%u",
                     cases[i].text, (unsigned)cases[i].ctl);
            CHECK(strstr(text, expected) != NULL);
            CHECK(strstr(text, "\"countdown_left_s\":17") != NULL);
            cJSON_free(text);
        }
        cJSON_Delete(root);
    }
}

/* Contract: one state record yields the same relay, USB1, Touch limits, live energy, and countdown values in the
 * snapshot, the 67-byte Touch status frame, and the state JSON that /api/state and the HA state topic share.
 * Defect it catches: a second copy (a GPIO re-read, the link's limit copy, the committed energy total, or a separate
 * countdown projection) that makes one client disagree with the others.
 * Why no stronger test exists: the ESP-NOW transport and publication need the C2; this test drives the one projection
 * and the two serializers it feeds, and the codec's byte layout is covered in test/host/pwr_touch. */
static void test_golden_projection(void)
{
    pwr_logic_t l;                        /* The one state record. */
    pwr_protect_t p;                      /* Protection state, no alerts. */
    pwr_persist_state_t ps;               /* Persistence state, readable energy record. */
    pwr_energy_t e;                       /* Live accumulator. */
    pwr_meter_view_t mv;                  /* Fresh meter view. */
    pwr_snapshot_t snap;                  /* Projection. */
    pwr_touch_status_t st;                /* Touch status source. */
    uint8_t cache[16] = {0};              /* ESP-NOW builder stale-IP field. */
    uint8_t frame[PWR_TOUCH_STATUS_FRAME];/* Encoded 67-byte frame. */
    const int64_t now = 1000000;          /* Capture time. */
    float f;                              /* Decoded float32. */
    cJSON *root;                          /* State document. */
    cJSON *power;                         /* power object. */
    cJSON *node;                          /* Member under test. */

    memset(&l, 0, sizeof(l));
    memset(&p, 0, sizeof(p));
    memset(&ps, 0, sizeof(ps));
    l.ready = true;
    l.relay = true;
    l.usb1 = false;
    l.settings.auto_off = true;
    l.settings.usb1_follow = false;
    l.settings.countdown_s = 300;
    l.countdown.control = 1;
    l.countdown.left_s = 42;
    l.bed_raw = 0x33;
    l.nozzle_raw = 0x65;
    l.bed_seen = true;
    l.nozzle_seen = true;
    memcpy(l.station_ip, "192.168.1.50", 13);
    ps.energy_valid = true;
    ps.energy_reported_mwh = 1000000; /* Committed 1.0 kWh: must not reach a client. */
    pwr_energy_init(&e, PWR_ENERGY_RUNNING24);
    e.total_mwh = 2500000;            /* Live 2.5 kWh. */
    pwr_meter_view_init(&mv);
    pwr_meter_view_begin_cycle(&mv);
    pwr_meter_view_store(&mv, PWR_FIELD_VOLTAGE, 230.2, now);
    pwr_meter_view_store(&mv, PWR_FIELD_CURRENT, 1.5, now);
    pwr_meter_view_store(&mv, PWR_FIELD_POWER, 345.0, now);
    pwr_meter_view_store(&mv, PWR_FIELD_FREQUENCY, 50.0, now);

    pwr_snapshot_build(&l, &p, &ps, &e, &mv, now, &snap);
    CHECK(snap.relay && !snap.usb1 && snap.ready);
    CHECK(snap.countdown == PWR_CD_RUNNING && snap.countdown_ticking && snap.countdown_ctl == 1);
    CHECK(snap.countdown_left_s == 42 && snap.countdown_s == 300);
    CHECK(snap.bed_seen && snap.bed_raw == 0x33 && snap.nozzle_seen && snap.nozzle_raw == 0x65);
    CHECK(snap.energy_kwh_valid && snap.energy_counting && snap.energy_kwh == 2.5);
    CHECK(snap.touch_meter[3] == 2.5f);

    pwr_touch_status_build(&snap, 0x0080, cache, &st);
    CHECK(pwr_touch_encode_status(&st, frame, sizeof(frame)) == PWR_TOUCH_STATUS_FRAME);
    CHECK(frame[0] == 0xAA && frame[1] == 1 && frame[2] == PWR_TOUCH_STATUS_LEN);
    CHECK(frame[3 + 40] == 1 && frame[3 + 43] == 0 && frame[3 + 41] == 1);
    CHECK(frame[3 + 42] == 1 && frame[3 + 44] == 0);
    CHECK(frame[3 + 48] == 0x33 && frame[3 + 49] == 0x65);
    CHECK(memcmp(frame + 4, "192.168.1.50", 12) == 0);
    memcpy(&f, frame + 3 + 32, sizeof(f));
    CHECK(f == 2.5f); /* Live energy, not the committed 1.0. */
    CHECK(frame[3 + 56] == 42 && frame[3 + 57] == 0); /* Stored left seconds, little-endian. */

    root = cJSON_CreateObject();
    CHECK(pwr_state_add_json(root, &snap));
    power = cJSON_GetObjectItemCaseSensitive(root, "power");
    CHECK(cJSON_IsObject(power));
    node = cJSON_GetObjectItemCaseSensitive(power, "relay");
    CHECK(cJSON_IsTrue(node));
    node = cJSON_GetObjectItemCaseSensitive(power, "usb1");
    CHECK(cJSON_IsFalse(node));
    node = cJSON_GetObjectItemCaseSensitive(power, "countdown");
    CHECK(cJSON_IsString(node) && strcmp(node->valuestring, "running") == 0);
    node = cJSON_GetObjectItemCaseSensitive(power, "countdown_ticking");
    CHECK(cJSON_IsTrue(node));
    node = cJSON_GetObjectItemCaseSensitive(power, "countdown_left_s");
    CHECK(cJSON_IsNumber(node) && node->valuedouble == 42.0);
    node = cJSON_GetObjectItemCaseSensitive(power, "touch_limits");
    CHECK(cJSON_IsObject(node));
    node = cJSON_GetObjectItemCaseSensitive(node, "bed");
    CHECK(cJSON_IsObject(node) && cJSON_GetObjectItemCaseSensitive(node, "c")->valuedouble == 25.0 &&
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(node, "on")));
    node = cJSON_GetObjectItemCaseSensitive(power, "touch_limits");
    node = cJSON_GetObjectItemCaseSensitive(node, "nozzle");
    CHECK(cJSON_IsObject(node) && cJSON_GetObjectItemCaseSensitive(node, "c")->valuedouble == 50.0 &&
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(node, "on")));
    node = cJSON_GetObjectItemCaseSensitive(power, "meter");
    node = cJSON_GetObjectItemCaseSensitive(node, "energy_kwh");
    CHECK(cJSON_IsNumber(node) && node->valuedouble == 2.5);
    cJSON_Delete(root);
}

/** Returns the power.indicator word of the web state document of a snapshot and the core network status, or "" when it is missing
 * or not the last member. */
static const char *web_indicator(const pwr_snapshot_t *snap, const pd_net_status_t *net, char *buf, size_t len)
{
    pd_ext_state_capture_t cap;  /* Capture that the web document reads. */
    cJSON *root = cJSON_CreateObject(); /* State document. */
    cJSON *power;                /* power object. */
    cJSON *last;                 /* Last member of power. */

    buf[0] = '\0';
    cap.power = *snap;
    CHECK(pd_ext_state_json(root, NULL, net, &cap, 0));
    power = cJSON_GetObjectItemCaseSensitive(root, "power");
    if (cJSON_IsObject(power) && power->child != NULL) {
        for (last = power->child; last->next != NULL; last = last->next) {
        }
        if (strcmp(last->string, "indicator") == 0 && cJSON_IsString(last)) {
            snprintf(buf, len, "%s", last->valuestring);
        }
    }
    cJSON_Delete(root);
    return buf;
}

/* Contract: GET /api/state carries power.indicator as the last member of power: the wire word of pwr_indicator_state() for the
 * owner snapshot and the hotspot flag (hotspot on and station not connected) of the network status that the core passes for the
 * same document. The shared projection that the Home Assistant state topic uses carries no indicator.
 * Defect: a hotspot flag that ignores the station or the passed status, a word from another state, or an indicator that leaks
 * into the HA document.
 * Why no stronger test: test/host/pwr_indicator pins the priority and every word; only this test drives the web hook and the
 * network input. */
static void test_state_indicator(void)
{
    pwr_snapshot_t snap; /* Source snapshot. */
    pd_net_status_t net; /* Network status that the core captured for the document. */
    char word[16];       /* Indicator word. */
    cJSON *root;         /* HA projection document. */

    memset(&snap, 0, sizeof(snap));
    memset(&net, 0, sizeof(net));
    CHECK(strcmp(web_indicator(&snap, &net, word, sizeof(word)), "off") == 0);
    snap.relay = true;
    net.ap_on = true;
    CHECK(strcmp(web_indicator(&snap, &net, word, sizeof(word)), "hotspot") == 0);
    net.sta_connected = true; /* The hotspot shows only without a station connection. */
    CHECK(strcmp(web_indicator(&snap, &net, word, sizeof(word)), "relay_on") == 0);
    net.sta_connected = false;
    snap.lockout = true;
    CHECK(strcmp(web_indicator(&snap, &net, word, sizeof(word)), "trip") == 0);
    root = cJSON_CreateObject();
    CHECK(pwr_state_add_json(root, &snap));
    CHECK(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "power"), "indicator") == NULL);
    cJSON_Delete(root);
}

int main(void)
{
    RUN(test_cmd_success_wire);
    RUN(test_cmd_failed_wire);
    RUN(test_cmd_noop_success_wire);
    RUN(test_cmd_chunked_body);
    RUN(test_cmd_unsupported_numbers);
    RUN(test_cmd_poll_long_payload);
    RUN(test_cmd_empty_body);
    RUN(test_cmd_truncated_parser_length);
    RUN(test_cmd_modulo256_length);
    RUN(test_cmd_oversize);
    RUN(test_cmd_timeout);
    RUN(test_cmd_non_timeout_close);
    RUN(test_cmd_method_405);
    RUN(test_get_wire);
    RUN(test_get_initial_fallback);
    RUN(test_get_method_405);
    RUN(test_command_switches);
    RUN(test_command_on_required);
    RUN(test_command_start_without_duration);
    RUN(test_command_start_with_duration);
    RUN(test_command_start_bad_duration);
    RUN(test_command_remaining_mapping);
    RUN(test_command_unknown_and_failure);
    RUN(test_state_countdown_projection);
    RUN(test_golden_projection);
    RUN(test_state_indicator);
    REPORT();
}
