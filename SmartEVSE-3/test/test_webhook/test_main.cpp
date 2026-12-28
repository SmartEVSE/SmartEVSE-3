/*
;    Project: Smart EVSE v3
;
;    test/webhook/test_main.cpp - PlatformIO native unit tests for the
;    post-session webhook push API (run with: pio test -d SmartEVSE-3 -e native)
;
;    Covers:
;      1. Regular plug-to-plug session incl. intermediate pauses (1 session)
;      2. 0 kWh session on plug/unplug without charging (ignored)
;      3. Queue persistence across a simulated restart + full ring buffer
;      4. HTTP 200/201/409 (dequeue) vs 5xx/timeout (backoff retry, same session_id)
;      5. Safe defaults (disabled) and the configurable template render contract
;
;    Permission is hereby granted, free of charge, to any person obtaining a copy
;    of this software and associated documentation files (the "Software"), to deal
;    in the Software without restriction, including without limitation the rights
;    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
;    copies of the Software, and to permit persons to whom the Software is
;    furnished to do so, subject to the following conditions:
;
;    The above copyright notice and this permission notice shall be included in
;    all copies or substantial portions of the Software.
;
;    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
;    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
;    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
;    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
;    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
;    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
;    THE SOFTWARE.
 */

#include <unity.h>
#include <cstring>
#include <cstdio>
#include <string>

#include "webhook_core.h"
#include "webhook.h"            // WEBHOOK_ENABLED_DEFAULT
#include "mock_http_server.h"

void setUp(void) {}
void tearDown(void) {}

// ---------------------------------------------------------------------------
// 1. Regular plug-to-plug session incl. intermediate pauses -> 1 session
// ---------------------------------------------------------------------------
void test_regular_session_with_pauses_yields_one_session(void) {
    WebhookCore c;
    c.set_id_prefix("SE-1");
    uint32_t t = 1700000000u;

    // Plug in: registers meterStart + start_time
    TEST_ASSERT_FALSE(c.feed(true, 1000, t));
    // Charging (500 Wh delivered)
    TEST_ASSERT_FALSE(c.feed(true, 1500, t + 600));
    // Pause 1: solar charging stops / charging is deferred, EV stays connected
    TEST_ASSERT_FALSE(c.feed(true, 1500, t + 3600));
    // Charging resumes
    TEST_ASSERT_FALSE(c.feed(true, 2200, t + 7200));
    // Pause 2: delayed start window, EV stays connected
    TEST_ASSERT_FALSE(c.feed(true, 2200, t + 8000));
    // Unplug: registers meterStop + end_time, session is completed
    TEST_ASSERT_TRUE(c.feed(false, 2200, t + 9000));

    TEST_ASSERT_EQUAL_UINT32(1, c.queued());
    TEST_ASSERT_FALSE(c.sessionActive());

    WebhookSession s;
    TEST_ASSERT_TRUE(c.peekDue(t + 10000, &s));
    TEST_ASSERT_EQUAL_INT32(1000, s.meter_start_wh);
    TEST_ASSERT_EQUAL_INT32(2200, s.meter_stop_wh);
    TEST_ASSERT_EQUAL_UINT32(t, s.start_time);
    TEST_ASSERT_EQUAL_UINT32(t + 9000, s.end_time);
    TEST_ASSERT_EQUAL_UINT8(0, s.attempts);
}

// ---------------------------------------------------------------------------
// 2. 0 kWh session on plug/unplug without charging -> ignored
// ---------------------------------------------------------------------------
void test_zero_kwh_session_is_ignored(void) {
    WebhookCore c;
    uint32_t t = 1700000000u;

    // Plug in, no charging, unplug: nothing delivered
    TEST_ASSERT_FALSE(c.feed(true, 1000, t));
    TEST_ASSERT_FALSE(c.feed(false, 1000, t + 60));
    TEST_ASSERT_EQUAL_UINT32(0, c.queued());

    // meterStop <= meterStart (no energy delivered) is filtered as well
    TEST_ASSERT_FALSE(c.feed(true, 1000, t + 120));
    TEST_ASSERT_FALSE(c.feed(false, 900, t + 180));
    TEST_ASSERT_EQUAL_UINT32(0, c.queued());
}

// ---------------------------------------------------------------------------
// 3a. Queue persistence across a simulated restart (serialize/deserialize)
// ---------------------------------------------------------------------------
void test_queue_persists_over_simulated_restart(void) {
    WebhookCore a;
    a.set_id_prefix("SE-7");
    uint32_t t = 1700000000u;
    for (uint32_t i = 0; i < 3; i++) {
        TEST_ASSERT_FALSE(a.feed(true, (int32_t)(i * 10000), t + i * 10000));
        TEST_ASSERT_TRUE(a.feed(false, (int32_t)(i * 10000 + 5000), t + i * 10000 + 5000));
    }
    TEST_ASSERT_EQUAL_UINT32(3, a.queued());

    // "Write to storage"
    size_t need = a.serialize(NULL, 0);
    TEST_ASSERT_TRUE(need > 0);
    std::string blob(need, '\0');
    TEST_ASSERT_TRUE(a.serialize(&blob[0], need) > 0);

    // "Reboot": a fresh instance restores the identical queue
    WebhookCore b;
    b.set_id_prefix("SE-7");
    TEST_ASSERT_EQUAL_UINT32(3, b.deserialize(blob.c_str()));

    WebhookSession sa, sb;
    TEST_ASSERT_TRUE(a.peekDue(t + 100000, &sa));
    TEST_ASSERT_TRUE(b.peekDue(t + 100000, &sb));
    TEST_ASSERT_EQUAL_STRING(sa.session_id, sb.session_id);
    TEST_ASSERT_EQUAL_INT32(sa.meter_start_wh, sb.meter_start_wh);
    TEST_ASSERT_EQUAL_INT32(sa.meter_stop_wh, sb.meter_stop_wh);
    TEST_ASSERT_EQUAL_UINT32(a.id_counter(), b.id_counter());
}

// ---------------------------------------------------------------------------
// 3b. Full ring buffer: oldest record is dropped, newest survive
// ---------------------------------------------------------------------------
void test_full_ring_buffer_drops_oldest(void) {
    WebhookCore c;
    c.set_id_prefix("SE-1");
    uint32_t t = 1700000000u;

    for (uint32_t i = 0; i < WEBHOOK_QUEUE_MAX + 2; i++) {
        TEST_ASSERT_FALSE(c.feed(true, (int32_t)(i * 1000), t + i * 100));
        TEST_ASSERT_TRUE(c.feed(false, (int32_t)(i * 1000 + 100), t + i * 100 + 50));
    }
    TEST_ASSERT_EQUAL_UINT32(WEBHOOK_QUEUE_MAX, c.queued());

    WebhookSession s;
    TEST_ASSERT_TRUE(c.peekDue(t + 100000, &s));
    // The two oldest sessions (meter_start 0 and 1000) were dropped
    TEST_ASSERT_EQUAL_INT32(2000, s.meter_start_wh);

    // The newest record is still there
    c.ack(t + 100000);
    for (uint32_t i = 0; i < WEBHOOK_QUEUE_MAX - 2; i++) c.ack(t + 100000);
    TEST_ASSERT_EQUAL_UINT32(1, c.queued());
    TEST_ASSERT_TRUE(c.peekDue(t + 100000, &s));
    TEST_ASSERT_EQUAL_INT32((int32_t)((WEBHOOK_QUEUE_MAX + 1) * 1000), s.meter_start_wh);
}

// ---------------------------------------------------------------------------
// 4a. Response classification and backoff behaviour
// ---------------------------------------------------------------------------
void test_classify_response(void) {
    // Delivered: remove from queue
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_ACK, webhook_classify_response(200));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_ACK, webhook_classify_response(201));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_ACK, webhook_classify_response(202));   // batch push: accepted
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_ACK, webhook_classify_response(409));
    // Temporary failure: retry with backoff
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_RETRY, webhook_classify_response(500));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_RETRY, webhook_classify_response(502));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_RETRY, webhook_classify_response(503));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_RETRY, webhook_classify_response(0));    // timeout
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_RETRY, webhook_classify_response(-1));  // connection error
    // Permanent client error: drop
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_RETRY, webhook_classify_response(401)); // token expired: refresh and retry
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_RETRY, webhook_classify_response(403));  // token revoked: refresh and retry
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_DROP, webhook_classify_response(400));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_DROP, webhook_classify_response(404));
}

void test_backoff_is_exponential_and_capped(void) {
    TEST_ASSERT_EQUAL_UINT32(30, webhook_backoff_seconds(1));
    TEST_ASSERT_EQUAL_UINT32(60, webhook_backoff_seconds(2));
    TEST_ASSERT_EQUAL_UINT32(120, webhook_backoff_seconds(3));
    TEST_ASSERT_EQUAL_UINT32(240, webhook_backoff_seconds(4));
    TEST_ASSERT_EQUAL_UINT32(WEBHOOK_BACKOFF_MAX_S, webhook_backoff_seconds(20));
    TEST_ASSERT_EQUAL_UINT32(WEBHOOK_BACKOFF_MAX_S, webhook_backoff_seconds(255));
}

void test_retry_keeps_same_session_id(void) {
    WebhookCore c;
    c.set_id_prefix("SE-1");
    uint32_t t = 1700000000u;

    TEST_ASSERT_FALSE(c.feed(true, 100, t));
    TEST_ASSERT_TRUE(c.feed(false, 200, t + 100));

    WebhookSession s1, s2;
    TEST_ASSERT_TRUE(c.peekDue(t + 200, &s1));
    char first_id[WEBHOOK_ID_MAX];
    strcpy(first_id, s1.session_id);

    // 5xx/timeout: stays queued with backoff and the SAME session_id
    c.nack(t + 200);
    TEST_ASSERT_EQUAL_UINT32(1, c.queued());
    TEST_ASSERT_FALSE(c.peekDue(t + 200, &s2));                          // backoff active
    TEST_ASSERT_TRUE(c.peekDue(t + 200 + webhook_backoff_seconds(1), &s2));
    TEST_ASSERT_EQUAL_STRING(first_id, s2.session_id);
    TEST_ASSERT_EQUAL_UINT8(1, s2.attempts);

    // Second failure doubles the backoff, id still unchanged
    c.nack(t + 200 + webhook_backoff_seconds(1));
    TEST_ASSERT_TRUE(c.peekDue(t + 200 + webhook_backoff_seconds(1) + webhook_backoff_seconds(2), &s2));
    TEST_ASSERT_EQUAL_STRING(first_id, s2.session_id);
    TEST_ASSERT_EQUAL_UINT8(2, s2.attempts);

    // HTTP 200: removed from the queue
    c.ack(t + 1000);
    TEST_ASSERT_EQUAL_UINT32(0, c.queued());
    TEST_ASSERT_FALSE(c.peekDue(t + 100000, &s2));
}

// ---------------------------------------------------------------------------
// 4b. End-to-end delivery against the mock HTTP server
// ---------------------------------------------------------------------------
// Template values used by the render/delivery tests (see docs/webhook.md)
static WebhookTemplateVars testVars(void) {
    WebhookTemplateVars v;
    memset(&v, 0, sizeof(v));
    strcpy(v.token, "tok-123");
    strcpy(v.customer_ref, "cust-123");
    strcpy(v.charger_id, "charger-456");
    return v;
}

void test_delivery_200_removes_from_queue(void) {
    WebhookCore c;
    c.set_id_prefix("SE-42");
    uint32_t t = 1700000000u;
    TEST_ASSERT_FALSE(c.feed(true, 1000, t));
    TEST_ASSERT_TRUE(c.feed(false, 2500, t + 3600));

    MockHttpServer server;
    TEST_ASSERT_TRUE(server.start(0));   // free port on 127.0.0.1

    WebhookSession s;
    TEST_ASSERT_TRUE(c.peekDue(t + 4000, &s));
    WebhookTemplateVars v = testVars();
    char payload[512];
    TEST_ASSERT_TRUE(webhook_render_template(payload, sizeof(payload), WEBHOOK_DEFAULT_TEMPLATE, &s, &v) > 0);

    std::string response;
    TEST_ASSERT_EQUAL(200, mockHttpPost(server.port(), "/api/session", payload, "secret", response));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_ACK, webhook_classify_response(200));
    c.ack(t + 4000);
    TEST_ASSERT_EQUAL_UINT32(0, c.queued());

    // Verify what the server actually received
    auto reqs = server.requests();
    TEST_ASSERT_EQUAL_UINT32(1, reqs.size());
    TEST_ASSERT_EQUAL_STRING("POST", reqs[0].method.c_str());
    TEST_ASSERT_EQUAL_STRING("/api/session", reqs[0].path.c_str());
    TEST_ASSERT_EQUAL_STRING("Bearer secret", reqs[0].authorization.c_str());
    TEST_ASSERT_TRUE(reqs[0].body.find("\"external_session_id\"") != std::string::npos);
    TEST_ASSERT_TRUE(reqs[0].body.find("\"partner_customer_ref\":\"cust-123\"") != std::string::npos);
    TEST_ASSERT_TRUE(reqs[0].body.find("\"external_charger_id\":\"charger-456\"") != std::string::npos);
    TEST_ASSERT_TRUE(reqs[0].body.find("\"meter_start_wh\":1000") != std::string::npos);
    TEST_ASSERT_TRUE(reqs[0].body.find("\"meter_end_wh\":2500") != std::string::npos);
    TEST_ASSERT_TRUE(reqs[0].body.find("\"kwh\":1.500") != std::string::npos);
}

void test_delivery_5xx_then_201_retries_with_same_session_id(void) {
    WebhookCore c;
    c.set_id_prefix("SE-42");
    uint32_t t = 1700000000u;
    TEST_ASSERT_FALSE(c.feed(true, 100, t));
    TEST_ASSERT_TRUE(c.feed(false, 400, t + 100));

    MockHttpServer server;
    TEST_ASSERT_TRUE(server.start(0));
    server.enqueueResponse(500);   // first attempt: server error
    server.enqueueResponse(201);   // second attempt: created

    WebhookSession s;
    char payload[512];
    std::string response;

    WebhookTemplateVars v = testVars();
    // Attempt 1 -> HTTP 500: keep the record, schedule a retry
    TEST_ASSERT_TRUE(c.peekDue(t + 200, &s));
    TEST_ASSERT_TRUE(webhook_render_template(payload, sizeof(payload), WEBHOOK_DEFAULT_TEMPLATE, &s, &v) > 0);
    TEST_ASSERT_EQUAL(500, mockHttpPost(server.port(), "/", payload, "", response));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_RETRY, webhook_classify_response(500));
    c.nack(t + 200);
    TEST_ASSERT_EQUAL_UINT32(1, c.queued());

    // Not due until the backoff window has elapsed
    TEST_ASSERT_FALSE(c.peekDue(t + 200, &s));
    uint32_t later = t + 200 + webhook_backoff_seconds(1);
    TEST_ASSERT_TRUE(c.peekDue(later, &s));

    // Attempt 2 -> HTTP 201: delivered, removed from the queue
    TEST_ASSERT_TRUE(webhook_render_template(payload, sizeof(payload), WEBHOOK_DEFAULT_TEMPLATE, &s, &v) > 0);
    TEST_ASSERT_EQUAL(201, mockHttpPost(server.port(), "/", payload, "", response));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_ACK, webhook_classify_response(201));
    c.ack(later);
    TEST_ASSERT_EQUAL_UINT32(0, c.queued());

    // Both requests carried the identical payload (same session_id)
    auto reqs = server.requests();
    TEST_ASSERT_EQUAL_UINT32(2, reqs.size());
    TEST_ASSERT_EQUAL_STRING(reqs[0].body.c_str(), reqs[1].body.c_str());
}

void test_delivery_timeout_is_kept_for_retry(void) {
    WebhookCore c;
    c.set_id_prefix("SE-42");
    uint32_t t = 1700000000u;
    TEST_ASSERT_FALSE(c.feed(true, 100, t));
    TEST_ASSERT_TRUE(c.feed(false, 400, t + 100));

    // Nothing is listening on this port: connection refused (same class as timeout)
    std::string response;
    TEST_ASSERT_EQUAL(-1, mockHttpPost(1, "/", "{}", "", response));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_RETRY, webhook_classify_response(-1));
    c.nack(t + 200);
    TEST_ASSERT_EQUAL_UINT32(1, c.queued());   // kept for retry
    WebhookSession s;
    TEST_ASSERT_TRUE(c.peekDue(t + 200 + webhook_backoff_seconds(1), &s));
}

void test_delivery_409_removes_from_queue(void) {
    WebhookCore c;
    c.set_id_prefix("SE-42");
    uint32_t t = 1700000000u;
    TEST_ASSERT_FALSE(c.feed(true, 100, t));
    TEST_ASSERT_TRUE(c.feed(false, 400, t + 100));

    MockHttpServer server;
    TEST_ASSERT_TRUE(server.start(0));
    server.enqueueResponse(409);   // receiver already has this session: treat as delivered

    WebhookSession s;
    WebhookTemplateVars v = testVars();
    char payload[512];
    TEST_ASSERT_TRUE(c.peekDue(t + 200, &s));
    TEST_ASSERT_TRUE(webhook_render_template(payload, sizeof(payload), WEBHOOK_DEFAULT_TEMPLATE, &s, &v) > 0);
    std::string response;
    TEST_ASSERT_EQUAL(409, mockHttpPost(server.port(), "/", payload, "", response));
    TEST_ASSERT_EQUAL(WEBHOOK_RESULT_ACK, webhook_classify_response(409));
    c.ack(t + 200);
    TEST_ASSERT_EQUAL_UINT32(0, c.queued());
}

// ---------------------------------------------------------------------------
// 5. Safe defaults and the isolated payload contract
// ---------------------------------------------------------------------------
void test_safe_defaults_disabled(void) {
    // The webhook must be opt-in: disabled unless explicitly configured
    TEST_ASSERT_EQUAL_UINT8(0, WEBHOOK_ENABLED_DEFAULT);
}

void test_iso8601_format(void) {
    // Payload timestamps are ISO 8601 UTC strings (see the partner API spec)
    char buf[32];
    TEST_ASSERT_EQUAL_UINT32(20, webhook_format_iso8601(buf, sizeof(buf), 1700000000));
    TEST_ASSERT_EQUAL_STRING("2023-11-14T22:13:20Z", buf);
    TEST_ASSERT_EQUAL_UINT32(20, webhook_format_iso8601(buf, sizeof(buf), 1700003600));
    TEST_ASSERT_EQUAL_STRING("2023-11-14T23:13:20Z", buf);
    // Buffer too small or missing: returns the required size (21 incl. NUL)
    TEST_ASSERT_EQUAL_UINT32(21, webhook_format_iso8601(NULL, 0, 1700000000));
    TEST_ASSERT_EQUAL_UINT32(21, webhook_format_iso8601(buf, 10, 1700000000));
}

// ---------------------------------------------------------------------------
// URL validation: the partner contract requires HTTPS (TLS verified against a
// pinned Amazon Root CA 1), so http:// and malformed URLs must be rejected.
// ---------------------------------------------------------------------------
void test_url_validation_https_only(void) {
    TEST_ASSERT_TRUE(webhook_url_valid("https://api.example.com/api/partner/v1/sessions:batchPush"));
    TEST_ASSERT_FALSE(webhook_url_valid("http://api.example.com/sessions"));
    TEST_ASSERT_FALSE(webhook_url_valid("https://"));          // no host
    TEST_ASSERT_FALSE(webhook_url_valid(""));
    TEST_ASSERT_FALSE(webhook_url_valid(NULL));
    // Too long (> WEBHOOK_URL_MAX) is rejected
    char longurl[WEBHOOK_URL_MAX + 16];
    strcpy(longurl, "https://");
    memset(longurl + 8, 'a', sizeof(longurl) - 8 - 1);
    longurl[sizeof(longurl) - 1] = '\0';
    TEST_ASSERT_FALSE(webhook_url_valid(longurl));
}

// ---------------------------------------------------------------------------
// Custom root CA validation: PEM markers required, NVS string limit respected.
// ---------------------------------------------------------------------------
void test_ca_validation(void) {
    TEST_ASSERT_TRUE(webhook_ca_valid("-----BEGIN CERTIFICATE-----\nMIIBszCCAVmgAwIBAgIT\n-----END CERTIFICATE-----\n"));
    TEST_ASSERT_FALSE(webhook_ca_valid(""));
    TEST_ASSERT_FALSE(webhook_ca_valid(NULL));
    TEST_ASSERT_FALSE(webhook_ca_valid("not a pem"));
    TEST_ASSERT_FALSE(webhook_ca_valid("-----BEGIN CERTIFICATE-----\n"));   // no END marker
}

void test_template_render_contract(void) {
    WebhookSession s;
    memset(&s, 0, sizeof(s));
    strcpy(s.session_id, "SE-42-1700000000-1");
    s.meter_start_wh = 1000;
    s.meter_stop_wh = 2500;
    s.start_time = 1700000000;
    s.end_time = 1700003600;

    WebhookTemplateVars v = testVars();
    char payload[512];
    size_t n = webhook_render_template(payload, sizeof(payload), WEBHOOK_DEFAULT_TEMPLATE, &s, &v);
    TEST_ASSERT_TRUE(n > 0 && n < sizeof(payload));

    // Default template contract: every documented field is present (docs/webhook.md)
    TEST_ASSERT_TRUE(strstr(payload, "\"idempotency_key\":\"SE-42-1700000000-1\"") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"request_id\":\"SE-42-1700000000-1\"") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"sessions\":[{") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"partner_customer_ref\":\"cust-123\"") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"external_charger_id\":\"charger-456\"") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"external_session_id\":\"SE-42-1700000000-1\"") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"session_start\":\"2023-11-14T22:13:20Z\"") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"session_end\":\"2023-11-14T23:13:20Z\"") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"kwh\":1.500") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"meter_start_wh\":1000") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"meter_end_wh\":2500") != NULL);

    // Buffer too small: returns the required size
    TEST_ASSERT_TRUE(webhook_render_template(NULL, 0, WEBHOOK_DEFAULT_TEMPLATE, &s, &v) > n);
}

void test_template_custom_field_names(void) {
    // A partner with different field names: just edit the template (docs/webhook.md)
    WebhookSession s;
    memset(&s, 0, sizeof(s));
    strcpy(s.session_id, "SE-42-1700000000-1");
    s.meter_start_wh = 1000;
    s.meter_stop_wh = 2500;
    s.start_time = 1700000000;
    s.end_time = 1700003600;
    WebhookTemplateVars v = testVars();

    const char *tmpl = "{\"energy_kwh\":{{kwh}},\"charger\":\"{{charger_id}}\",\"party\":\"{{customer_ref}}\",\"api_id\":\"{{token}}\",\"start\":\"{{session_start}}\"}";
    char payload[512];
    size_t n = webhook_render_template(payload, sizeof(payload), tmpl, &s, &v);
    TEST_ASSERT_TRUE(n > 0 && n < sizeof(payload));
    TEST_ASSERT_TRUE(strstr(payload, "\"energy_kwh\":1.500") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"charger\":\"charger-456\"") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"party\":\"cust-123\"") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"api_id\":\"tok-123\"") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"start\":\"2023-11-14T22:13:20Z\"") != NULL);
}

void test_template_unknown_placeholder_kept(void) {
    // Typos stay visible: unknown placeholders are copied literally
    WebhookSession s;
    memset(&s, 0, sizeof(s));
    strcpy(s.session_id, "SE-42-1700000000-1");
    s.meter_start_wh = 1000;
    s.meter_stop_wh = 2500;
    s.start_time = 1700000000;
    s.end_time = 1700003600;
    WebhookTemplateVars v = testVars();

    const char *tmpl = "{\"x\":\"{{bogus}}\",\"sid\":\"{{session_id}}\"}";
    char payload[512];
    size_t n = webhook_render_template(payload, sizeof(payload), tmpl, &s, &v);
    TEST_ASSERT_TRUE(n > 0 && n < sizeof(payload));
    TEST_ASSERT_TRUE(strstr(payload, "{{bogus}}") != NULL);
    TEST_ASSERT_TRUE(strstr(payload, "\"sid\":\"SE-42-1700000000-1\"") != NULL);
}


// ---------------------------------------------------------------------------
// 6a. Power outage mid-session: the active session is persisted (WAS2 line) and
//     restored after a reboot, so the MID meter chain stays intact.
// ---------------------------------------------------------------------------
void test_active_session_survives_simulated_power_outage(void) {
    WebhookCore a;
    a.set_id_prefix("SE-9");
    uint32_t t = 1700000000u;

    // Plug in and charge 500 Wh, then "power failure" (serialize + fresh instance)
    TEST_ASSERT_FALSE(a.feed(true, 1000, t));
    TEST_ASSERT_FALSE(a.feed(true, 1500, t + 600));
    TEST_ASSERT_TRUE(a.sessionActive());

    size_t need = a.serialize(NULL, 0);
    TEST_ASSERT_TRUE(need > 0);
    std::string blob(need, '\0');
    TEST_ASSERT_TRUE(a.serialize(&blob[0], need) > 0);
    TEST_ASSERT_TRUE(blob.find("WAS2 1 1 1000 ") != std::string::npos);

    // "Reboot": a fresh instance restores the in-progress session
    WebhookCore b;
    b.set_id_prefix("SE-9");
    b.deserialize(blob.c_str());
    TEST_ASSERT_TRUE(b.sessionActive());
    TEST_ASSERT_EQUAL_INT32(1000, b.sessionMeterStart());

    // EV still connected after the outage: the SAME session continues
    TEST_ASSERT_FALSE(b.feed(true, 1800, t + 3600));
    TEST_ASSERT_TRUE(b.sessionActive());

    // Unplug: session completes with the ORIGINAL meter_start
    TEST_ASSERT_TRUE(b.feed(false, 2200, t + 7200));
    TEST_ASSERT_EQUAL_UINT32(1, b.queued());
    WebhookSession s;
    TEST_ASSERT_TRUE(b.peekDue(t + 7200, &s));
    TEST_ASSERT_EQUAL_INT32(1000, s.meter_start_wh);
    TEST_ASSERT_EQUAL_INT32(2200, s.meter_stop_wh);
    TEST_ASSERT_EQUAL_UINT32(t, s.start_time);
    TEST_ASSERT_EQUAL_UINT32(t + 7200, s.end_time);
}

// ---------------------------------------------------------------------------
// 6b. Unplugged while the EVSE was off: after the reboot the restored session
//     is completed at the first feed(false), meter chaining stays intact.
// ---------------------------------------------------------------------------
void test_unplug_during_outage_completes_restored_session(void) {
    WebhookCore a;
    a.set_id_prefix("SE-9");
    uint32_t t = 1700000000u;
    TEST_ASSERT_FALSE(a.feed(true, 5000, t));
    TEST_ASSERT_FALSE(a.feed(true, 5300, t + 300));

    size_t need = a.serialize(NULL, 0);
    std::string blob(need, '\0');
    TEST_ASSERT_TRUE(a.serialize(&blob[0], need) > 0);

    WebhookCore b;
    b.set_id_prefix("SE-9");
    b.deserialize(blob.c_str());
    TEST_ASSERT_TRUE(b.sessionActive());

    // EV was unplugged during the outage: the first feed(false) completes it
    TEST_ASSERT_TRUE(b.feed(false, 5300, t + 3600));
    TEST_ASSERT_EQUAL_UINT32(1, b.queued());
    WebhookSession s;
    TEST_ASSERT_TRUE(b.peekDue(t + 3600, &s));
    TEST_ASSERT_EQUAL_INT32(5000, s.meter_start_wh);
    TEST_ASSERT_EQUAL_INT32(5300, s.meter_stop_wh);
    TEST_ASSERT_EQUAL_UINT32(t, s.start_time);
}

// ---------------------------------------------------------------------------
// 6c. Backward compatibility: queue files written before the WAS2 line (no
//     active session) still load, with the session state inactive.
// ---------------------------------------------------------------------------
void test_deserialize_legacy_format_without_session_line(void) {
    WebhookCore c;
    const char *legacy = "WQ1 7\nSE-7-1700000000-1|1000|2000|1700000000|1700003600|0|0\n";
    TEST_ASSERT_EQUAL_UINT32(1, c.deserialize(legacy));
    TEST_ASSERT_EQUAL_UINT32(7, c.id_counter());
    TEST_ASSERT_FALSE(c.sessionActive());
    WebhookSession s;
    TEST_ASSERT_TRUE(c.peekDue(1700003600, &s));
    TEST_ASSERT_EQUAL_INT32(1000, s.meter_start_wh);
    TEST_ASSERT_EQUAL_INT32(2000, s.meter_stop_wh);
}

int runUnityTests(void) {
    UNITY_BEGIN();
    RUN_TEST(test_regular_session_with_pauses_yields_one_session);
    RUN_TEST(test_zero_kwh_session_is_ignored);
    RUN_TEST(test_queue_persists_over_simulated_restart);
    RUN_TEST(test_full_ring_buffer_drops_oldest);
    RUN_TEST(test_classify_response);
    RUN_TEST(test_backoff_is_exponential_and_capped);
    RUN_TEST(test_retry_keeps_same_session_id);
    RUN_TEST(test_delivery_200_removes_from_queue);
    RUN_TEST(test_delivery_5xx_then_201_retries_with_same_session_id);
    RUN_TEST(test_delivery_timeout_is_kept_for_retry);
    RUN_TEST(test_delivery_409_removes_from_queue);
    RUN_TEST(test_safe_defaults_disabled);
    RUN_TEST(test_template_render_contract);
    RUN_TEST(test_template_custom_field_names);
    RUN_TEST(test_template_unknown_placeholder_kept);
    RUN_TEST(test_iso8601_format);
    RUN_TEST(test_url_validation_https_only);
    RUN_TEST(test_ca_validation);
    RUN_TEST(test_active_session_survives_simulated_power_outage);
    RUN_TEST(test_unplug_during_outage_completes_restored_session);
    RUN_TEST(test_deserialize_legacy_format_without_session_line);
    return UNITY_END();
}

// Entry point for the PlatformIO `native` dev-platform (see the PlatformIO
// Unity docs: each test needs its own RUN_TEST call inside main).
int main(void) {
    return runUnityTests();
}
