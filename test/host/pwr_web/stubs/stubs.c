/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Host fakes of the boundaries that pwr_web.c calls: the IDF HTTP send/receive API, the owner seams of pwr_control.h, the
 * settings copy, and the JSON state helpers of the shared core. The HTTP side renders the IDF v5.1.1/v5.5.5 header
 * format, so the tests compare the complete reply bytes. The owner side records each call and returns scripted results.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_http_server.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_web_internal.h"
#include "pwr_control.h"
#include "pwr_history.h"

/* ------------------------------------------------------------------------------------------ HTTP boundary */

unsigned httpd_test_sends;

/** Snapshot of the owner fake: the scripted HTTP result and the call record. */
int fake_http_result = -1;
bool fake_http_modulo;
unsigned fake_frame_calls;
size_t fake_frame_len;
bool fake_applied_before_reply;
bool fake_tail_zero;
uint8_t fake_frame_copy[HTTPD_TEST_FRAME];
uint8_t stub_status[PWR_TOUCH_STATUS_FRAME];
unsigned fake_status_calls;
unsigned fake_contact_calls;
bool fake_status_after_contact;

/** Scripted results and call record of pwr_control_command. */
pwr_result_t fake_cmd_results[8];
unsigned fake_cmd_result_count;
pwr_cmd_kind_t fake_cmd_kind[8];
pwr_cmd_source_t fake_cmd_source[8];
bool fake_cmd_on[8];
uint32_t fake_cmd_seconds[8];
unsigned fake_cmd_count;

/** Other owner and core fakes. */
pwr_snapshot_t fake_snapshot;
uint32_t fake_settings_duration;
uint16_t fake_history_power[PWR_HISTORY_LEN];
size_t fake_history_count;
pwr_result_t fake_emergency_result;
unsigned fake_emergency_calls;
unsigned fake_web_error_calls;
char fake_web_error_status[64];
char fake_web_error_message[96];

void host_log(const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
}

esp_err_t httpd_resp_set_status(httpd_req_t *req, const char *status)
{
    snprintf(req->status, sizeof(req->status), "%s", status != NULL ? status : "200 OK");
    return ESP_OK;
}

esp_err_t httpd_resp_set_type(httpd_req_t *req, const char *type)
{
    snprintf(req->type, sizeof(req->type), "%s", type != NULL ? type : "text/plain");
    return ESP_OK;
}

esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *field, const char *value)
{
    if (req->hdr_count >= HTTPD_TEST_HDRS) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(req->hdr[req->hdr_count].field, sizeof(req->hdr[req->hdr_count].field), "%s", field);
    snprintf(req->hdr[req->hdr_count].value, sizeof(req->hdr[req->hdr_count].value), "%s", value);
    req->hdr_count++;
    return ESP_OK;
}

/** Appends bytes to the captured reply, truncating only a reply above the test buffer. */
static void wire_append(httpd_req_t *req, const char *buf, size_t len)
{
    if (req->wire_len + len > sizeof(req->wire)) {
        len = sizeof(req->wire) - req->wire_len;
    }
    memcpy(req->wire + req->wire_len, buf, len);
    req->wire_len += len;
}

esp_err_t httpd_resp_send(httpd_req_t *req, const char *buf, ssize_t buf_len)
{
    char head[192]; /* Response head. */
    int n;          /* Head length. */
    size_t body;    /* Body bytes. */
    size_t i;       /* Header index. */

    body = buf_len == HTTPD_RESP_USE_STRLEN ? strlen(buf) : (size_t)buf_len;
    n = snprintf(head, sizeof(head), "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n",
                 req->status[0] != '\0' ? req->status : "200 OK", req->type[0] != '\0' ? req->type : "text/plain",
                 (int)body);
    wire_append(req, head, (size_t)n);
    for (i = 0; i < req->hdr_count; i++) {
        n = snprintf(head, sizeof(head), "%s: %s\r\n", req->hdr[i].field, req->hdr[i].value);
        wire_append(req, head, (size_t)n);
    }
    wire_append(req, "\r\n", 2);
    wire_append(req, buf, body);
    req->sends++;
    httpd_test_sends++;
    return ESP_OK;
}

esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *buf)
{
    return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
}

int httpd_req_recv(httpd_req_t *req, char *buf, size_t buf_len)
{
    size_t left; /* Scripted bytes left. */

    if (req->timeout_at >= 0 && req->in_pos >= (size_t)req->timeout_at) {
        return HTTPD_SOCK_ERR_TIMEOUT;
    }
    if (req->error_at >= 0 && req->in_pos >= (size_t)req->error_at) {
        return HTTPD_SOCK_ERR_FAIL;
    }
    left = req->in_len > req->in_pos ? req->in_len - req->in_pos : 0;
    if (left == 0) {
        return HTTPD_SOCK_ERR_FAIL;
    }
    if (buf_len > left) {
        buf_len = left;
    }
    if (req->chunk != 0 && buf_len > req->chunk) {
        buf_len = req->chunk;
    }
    memcpy(buf, req->in + req->in_pos, buf_len);
    req->in_pos += buf_len;
    return (int)buf_len;
}

/* ------------------------------------------------------------------------------------------ owner and core fakes */

int pwr_control_touch_http_frame(const uint8_t *frame, size_t content_len)
{
    size_t copy = content_len < sizeof(fake_frame_copy) ? content_len : sizeof(fake_frame_copy); /* Bytes copied. */
    size_t i;                                                                                    /* Tail index. */

    fake_frame_calls++;
    fake_frame_len = content_len;
    memcpy(fake_frame_copy, frame, copy);
    fake_applied_before_reply = httpd_test_sends == 0;
    /* The stock staging area is zeroed before every request, so the parser's declared CRC positions stay defined. */
    fake_tail_zero = true;
    for (i = copy; i < copy + 8 && i < 4096u; i++) {
        if (frame[i] != 0) {
            fake_tail_zero = false;
        }
    }
    if (fake_http_modulo) {
        /* Test double of the frozen seam's handler length: it is content_len modulo 256. */
        uint8_t n = (uint8_t)content_len;
        return n == 9 && content_len >= 9 && frame[0] == 0xAA && frame[7] == 0x5A && frame[8] == 0xA5 ? 0 : -1;
    }
    return fake_http_result;
}

void pwr_control_touch_status(uint8_t out[PWR_TOUCH_STATUS_FRAME])
{
    fake_status_calls++;
    fake_status_after_contact = fake_contact_calls > 0;
    memcpy(out, stub_status, PWR_TOUCH_STATUS_FRAME);
}

void pwr_control_touch_http_seen(void)
{
    fake_contact_calls++;
}

pwr_result_t pwr_control_command(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds)
{
    pwr_result_t result = {200, PWR_REASON_OK}; /* Default accepted result. */
    unsigned i = fake_cmd_count;                /* Index of this call. */

    if (i < 8) {
        fake_cmd_kind[i] = kind;
        fake_cmd_source[i] = source;
        fake_cmd_on[i] = on;
        fake_cmd_seconds[i] = seconds;
    }
    fake_cmd_count++;
    if (i < fake_cmd_result_count) {
        result = fake_cmd_results[i];
    }
    return result;
}

pwr_result_t pwr_control_emergency(pwr_cmd_source_t source)
{
    (void)source;
    fake_emergency_calls++;
    return fake_emergency_result;
}

void pwr_control_snapshot(pwr_snapshot_t *out)
{
    *out = fake_snapshot;
}

size_t pwr_control_history(uint16_t *out, size_t max)
{
    size_t n = fake_history_count < max ? fake_history_count : max; /* Entries copied. */

    memcpy(out, fake_history_power, n * sizeof(*out));
    return n;
}

void pd_settings_get(pd_settings_t *out)
{
    memset(out, 0, sizeof(*out));
    out->pwr.countdown_s = fake_settings_duration;
}

const char *pwr_result_text(pwr_result_t result)
{
    return result.status == 200u || result.status == 202u ? "" : "scripted refusal";
}

const char *pwr_touch_state_name(pwr_touch_state_t state)
{
    static const char *const names[] = {"disabled", "binding", "hello", "linked", "lost"};

    return state <= PWR_TOUCH_LOST ? names[state] : "disabled";
}

const char *pwr_touch_error_text(pwr_touch_error_t error)
{
    return error == PWR_TOUCH_ERR_NONE ? "" : "scripted error";
}

esp_err_t pd_web_send_error(httpd_req_t *req, const char *status, const char *message)
{
    (void)req;
    fake_web_error_calls++;
    snprintf(fake_web_error_status, sizeof(fake_web_error_status), "%s", status);
    snprintf(fake_web_error_message, sizeof(fake_web_error_message), "%s", message);
    return ESP_OK;
}
