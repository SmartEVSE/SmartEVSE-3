/*
;    Project: Smart EVSE v3
;
;    webhook.cpp - ESP32 glue of the post-session webhook push API
;    Design (see docs/webhook.md):
;      - Session tracking runs in loop() (non time-critical), NEVER in the
;        Timer10ms/Timer1S load balancing loops.
;      - Completed sessions are persisted to LittleFS (/webhook_queue.txt)
;        immediately, so they survive a reboot or network outage.
;      - HTTP delivery runs in its own FreeRTOS task (webhookTask), so the
;        blocking HTTPClient calls cannot stall the firmware.
;      - Auth is a static bearer token (Authorization: Bearer <token>); the
;        token is also available as {{token}} in the payload template.
;        The payload itself is rendered from a configurable JSON template
;        (WebhookTemplate), so field names can be adapted per partner API.
;        A record is removed from the queue after HTTP 200/201/202/409.
;        On 401/403/5xx/timeout it stays queued with exponential backoff and
;        the SAME session_id, so the receiving API can deduplicate.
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

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <LittleFS.h>
#include <time.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "debug.h"
#include "main.h"        // PILOT_12V (pilot == PILOT_12V -> vehicle not connected)
#include "meter.h"       // EVMeter
#include "webhook.h"

// Amazon Root CA 1 (https://www.amazontrust.com/repository/AmazonRootCA1.pem).
// The partner API is hosted on AWS with an ACM certificate; the contract
// requires HTTPS, so the server certificate is verified against this
// pinned root CA on every connection.
static const char WEBHOOK_ROOT_CA[] PROGMEM =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDQTCCAimgAwIBAgITBmyfz5m/jAo54vB4ikPmljZbyjANBgkqhkiG9w0BAQsF\n"
    "ADA5MQswCQYDVQQGEwJVUzEPMA0GA1UEChMGQW1hem9uMRkwFwYDVQQDExBBbWF6\n"
    "b24gUm9vdCBDQSAxMB4XDTE1MDUyNjAwMDAwMFoXDTM4MDExNzAwMDAwMFowOTEL\n"
    "MAkGA1UEBhMCVVMxDzANBgNVBAoTBkFtYXpvbjEZMBcGA1UEAxMQQW1hem9uIFJv\n"
    "b3QgQ0EgMTCCASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEBALJ4gHHKeNXj\n"
    "ca9HgFB0fW7Y14h29Jlo91ghYPl0hAEvrAIthtOgQ3pOsqTQNroBvo3bSMgHFzZM\n"
    "9O6II8c+6zf1tRn4SWiw3te5djgdYZ6k/oI2peVKVuRF4fn9tBb6dNqcmzU5L/qw\n"
    "IFAGbHrQgLKm+a/sRxmPUDgH3KKHOVj4utWp+UhnMJbulHheb4mjUcAwhmahRWa6\n"
    "VOujw5H5SNz/0egwLX0tdHA114gk957EWW67c4cX8jJGKLhD+rcdqsq08p8kDi1L\n"
    "93FcXmn/6pUCyziKrlA4b9v7LWIbxcceVOF34GfID5yHI9Y/QCB/IIDEgEw+OyQm\n"
    "jgSubJrIqg0CAwEAAaNCMEAwDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8EBAMC\n"
    "AYYwHQYDVR0OBBYEFIQYzIU07LwMlJQuCFmcx7IQTgoIMA0GCSqGSIb3DQEBCwUA\n"
    "A4IBAQCY8jdaQZChGsV2USggNiMOruYou6r4lK5IpDB/G/wkjUu0yKGX9rbxenDI\n"
    "U5PMCCjjmCXPI6T53iHTfIUJrU6adTrCC2qJeHZERxhlbI1Bjjt/msv0tadQ1wUs\n"
    "N+gDS63pYaACbvXy8MWy7Vu33PqUXHeeE6V/Uq2V8viTO96LXFvKWlJbYK8U90vv\n"
    "o/ufQJVtMVT8QtPHRh8jrdkPSHCa2XV4cdFyQzR1bldZwgJcJmApzyMZFo6IQ6XU\n"
    "5MsI+yMRQ+hDKXJioaldXgjUkK642M4UwtBV8ob2xJNDd2ZhwLnoQdeXeGADbkpy\n"
    "rqXRfboQnoZsG4q5WTP468SQvvG5\n"
    "-----END CERTIFICATE-----";

// Provided by the rest of the firmware
extern uint8_t pilot;                   // sampled CP voltage (PILOT_12V = not connected)
extern bool LocalTimeSet;              // true once NTP has synced the clock
extern uint32_t serialnr;              // ESP32 serial number

uint8_t WebhookEnabled = WEBHOOK_ENABLED_DEFAULT;
char WebhookUrl[WEBHOOK_URL_MAX + 1] = "";
char WebhookToken[WEBHOOK_TOKEN_MAX + 1] = "";
char WebhookCustomerRef[WEBHOOK_REF_MAX + 1] = "";
char WebhookChargerId[WEBHOOK_REF_MAX + 1] = "";
char WebhookTemplate[WEBHOOK_TEMPLATE_MAX + 1] = WEBHOOK_DEFAULT_TEMPLATE;
char WebhookCA[WEBHOOK_CA_MAX + 1] = "";                      // empty = embedded Amazon Root CA 1

#define WEBHOOK_QUEUE_FILE      "/webhook_queue.txt"
#define WEBHOOK_HTTP_TIMEOUT_MS 5000
#define WEBHOOK_TASK_STACK     4096

static WebhookCore webhook;
static SemaphoreHandle_t webhookMutex = NULL;   // protects the core + queue file
static SemaphoreHandle_t webhookWake = NULL;    // wakes the sender task

// ---- persistence ------------------------------------------------------------

// Must be called with webhookMutex held
static void webhookPersistLocked(void) {
    size_t need = webhook.serialize(NULL, 0);
    if (need == 0) {
        LittleFS.remove(WEBHOOK_QUEUE_FILE);
        return;
    }
    char *buf = (char *)malloc(need);
    if (!buf) return;                             // out of memory: keep the in-RAM queue, retry later
    size_t len = webhook.serialize(buf, need);
    File file = LittleFS.open(WEBHOOK_QUEUE_FILE, "w");
    if (file) {
        file.write((const uint8_t *)buf, len);
        file.close();
    }
    free(buf);
}

// Must be called with webhookMutex held
static void webhookLoadQueueLocked(void) {
    if (!LittleFS.exists(WEBHOOK_QUEUE_FILE)) return;
    File file = LittleFS.open(WEBHOOK_QUEUE_FILE, "r");
    if (!file) return;
    size_t len = file.size();
    char *buf = (char *)malloc(len + 1);
    if (buf) {
        file.read((uint8_t *)buf, len);
        buf[len] = '\0';
        size_t restored = webhook.deserialize(buf);
        if (restored) _LOG_A("Webhook: restored %u queued session(s) from storage\n", (unsigned)restored);
        if (webhook.sessionActive()) _LOG_A("Webhook: restored active session from storage (meter_start=%ld Wh)\n", (long)webhook.sessionMeterStart());
        free(buf);
    }
    file.close();
}

void webhookResetQueue(void) {
    if (!webhookMutex) {
        LittleFS.remove(WEBHOOK_QUEUE_FILE);
        return;
    }
    xSemaphoreTake(webhookMutex, portMAX_DELAY);
    webhook.clear();
    LittleFS.remove(WEBHOOK_QUEUE_FILE);
    xSemaphoreGive(webhookMutex);
}

// ---- HTTP -------------------------------------------------------------------

// POST a JSON payload to the configured endpoint. Returns the HTTP status code
// (0/negative for transport errors). authToken/idempotencyKey are optional headers.
static int webhookHttpPost(const char *url, const uint8_t *payload, size_t payload_len,
                           const char *authToken, const char *idempotencyKey) {
    static WiFiClientSecure tlsClient;   // pinned root CA: TLS-verificatie tegen Amazon Root CA 1
    tlsClient.setCACert(WebhookCA[0] ? WebhookCA : WEBHOOK_ROOT_CA);   // custom CA from config, else pinned Amazon Root CA 1
    HTTPClient http;
    if (!http.begin(tlsClient, url)) return -1;
    http.setTimeout(WEBHOOK_HTTP_TIMEOUT_MS);
    http.addHeader("Content-Type", "application/json");
    if (authToken && authToken[0]) {
        static char auth[WEBHOOK_TOKEN_MAX + 8];  // "Bearer " + token, reused across calls
        snprintf(auth, sizeof(auth), "Bearer %s", authToken);
        http.addHeader("Authorization", auth);
    }
    if (idempotencyKey && idempotencyKey[0]) {
        // Same value for both headers: a retry of the same session reuses the
        // same key so the receiver can deduplicate.
        http.addHeader("Idempotency-Key", idempotencyKey);
        http.addHeader("X-Request-ID", idempotencyKey);
    }
    int code = http.POST((uint8_t *)payload, payload_len);
    http.end();
    return code;
}

// ---- delivery (own task, never blocks the load balancing loops) -------------

// Fill the template variables from the configuration (shared by the sender
// task and the one-shot test push).
static void webhookFillVars(WebhookTemplateVars *v) {
    memset(v, 0, sizeof(*v));
    strncpy(v->token, WebhookToken, sizeof(v->token) - 1);
    strncpy(v->customer_ref, WebhookCustomerRef, sizeof(v->customer_ref) - 1);
    if (WebhookChargerId[0]) {
        strncpy(v->charger_id, WebhookChargerId, sizeof(v->charger_id) - 1);
    } else {
        snprintf(v->charger_id, sizeof(v->charger_id), "SE-%u", (unsigned)serialnr);
    }
}

// ---- one-shot test push (web UI "Test push": communication/contract check) ---
// Never uses the durable queue and never retries: a manual test must not
// interfere with real sessions. The id is recognizable (TEST) so the partner
// API can filter or deduplicate test records.

static volatile bool webhookTestPending = false;
static volatile int  webhookTestResult = 0;   // 0 = no test run yet

// Runs in the sender task; returns the HTTP code or a negative error code.
static int webhookDoTestPush(void) {
    if (!WebhookUrl[0] || !WebhookToken[0]) return -2;
    if (!LocalTimeSet) return -3;                 // timestamps must be real epoch values
    uint32_t now = (uint32_t)time(NULL);

    WebhookSession s;
    memset(&s, 0, sizeof(s));
    snprintf(s.session_id, sizeof(s.session_id), "SE-%u-TEST-%lu",
             (unsigned)serialnr, (unsigned long)now);
    s.meter_start_wh = 0;
    s.meter_stop_wh  = 1000;                      // fictitious 1.000 kWh
    s.start_time     = now;
    s.end_time       = now;

    const char *tmpl = WebhookTemplate[0] ? WebhookTemplate : WEBHOOK_DEFAULT_TEMPLATE;
    WebhookTemplateVars v;
    webhookFillVars(&v);

    size_t need = webhook_render_template(NULL, 0, tmpl, &s, &v);
    if (need == 0) return -4;
    char *payload = (char *)malloc(need);
    if (!payload) return -5;
    size_t payload_len = webhook_render_template(payload, need, tmpl, &s, &v);

    int code = webhookHttpPost(WebhookUrl, (const uint8_t *)payload, payload_len,
                              WebhookToken, s.session_id);
    free(payload);
    return code;
}

int webhookTestPushRequest(void) {
    if (!WebhookEnabled || !WebhookUrl[0] || !WebhookToken[0]) return -2;
    webhookTestPending = true;
    if (webhookWake) xSemaphoreGive(webhookWake);  // wake the sender task now
    return 0;
}

int webhookTestPushResult(void) {
    return webhookTestResult;
}

static void webhookTask(void *parameter) {
    (void)parameter;
    for (;;) {
        // Sleep until there is work, or 1 s passes so backoff deadlines are honoured
        xSemaphoreTake(webhookWake, pdMS_TO_TICKS(1000));

        // One-shot test push requested from the web UI (one-shot: no queue, no retry)
        if (webhookTestPending) {
            webhookTestPending = false;
            webhookTestResult = webhookDoTestPush();
            _LOG_A("Webhook: test push %s -> HTTP %d\n", webhookTestResult > 0 ? "sent" : "failed", webhookTestResult);
        }

        for (;;) {
            // Contract: geldige NTP-tijdsync v��verzending (ISO-8601 timestamps)
            if (!WebhookEnabled || !WebhookUrl[0] || !WebhookToken[0] || !LocalTimeSet) break;

            const char *tmpl = WebhookTemplate[0] ? WebhookTemplate : WEBHOOK_DEFAULT_TEMPLATE;

            uint32_t now = (uint32_t)time(NULL);
            WebhookSession s;
            bool due;
            if (xSemaphoreTake(webhookMutex, pdMS_TO_TICKS(100)) != pdTRUE) break;
            due = webhook.peekDue(now, &s);
            xSemaphoreGive(webhookMutex);
            if (!due) break;

            // Template values from the configuration; external charger id
            // falls back to the EVSE serial when not configured.
            WebhookTemplateVars v;
            webhookFillVars(&v);

            // Render the payload from the template (variable length: size it first)
            size_t need = webhook_render_template(NULL, 0, tmpl, &s, &v);
            if (need == 0) break;
            char *payload = (char *)malloc(need);
            if (!payload) {
                // Out of memory: treat as a temporary failure, retry with backoff
                if (xSemaphoreTake(webhookMutex, portMAX_DELAY) == pdTRUE) {
                    webhook.nack(now);
                    webhookPersistLocked();
                    xSemaphoreGive(webhookMutex);
                }
                break;
            }
            size_t payload_len = webhook_render_template(payload, need, tmpl, &s, &v);

            // One delivery attempt; classification below decides the fate.
            // (Bearer token is static config: 401/403 just means retry later.)
            int code = webhookHttpPost(WebhookUrl, (const uint8_t *)payload, payload_len,
                                       WebhookToken, s.session_id);
            free(payload);

            WebhookResult result = webhook_classify_response(code);
            if (xSemaphoreTake(webhookMutex, portMAX_DELAY) != pdTRUE) break;
            switch (result) {
                case WEBHOOK_RESULT_ACK:
                    webhook.ack(now);
                    _LOG_A("Webhook: session %s delivered (HTTP %d)\n", s.session_id, code);
                    break;
                case WEBHOOK_RESULT_RETRY:
                    webhook.nack(now);
                    _LOG_A("Webhook: session %s failed (HTTP %d), will retry with backoff\n", s.session_id, code);
                    break;
                default:
                    webhook.drop();
                    _LOG_A("Webhook: session %s rejected (HTTP %d), dropped\n", s.session_id, code);
                    break;
            }
            webhookPersistLocked();
            xSemaphoreGive(webhookMutex);

            if (result != WEBHOOK_RESULT_ACK) break;   // respect the backoff window
        }
    }
}

// ---- session tracking (called from loop(), ~1 Hz) ---------------------------

void webhookService(void) {
    if (!webhookMutex) return;                     // not initialised (yet)

    // Only track sessions once the clock is synced, so start_time/end_time are
    // real epoch values (the same requirement OCPP transactions have).
    if (!LocalTimeSet) return;

    // The contract requires MID meter readings (meter_start_wh/meter_end_wh).
    // Without an EV meter (Modbus, EVMeter.Type == 0) no energy can be measured
    // and sessions would be dropped by the 0 kWh filter: skip tracking, warn once.
    if (WebhookEnabled && EVMeter.Type == 0) {
        static bool warned_no_meter = false;
        if (!warned_no_meter) {
            warned_no_meter = true;
            _LOG_A("Webhook: enabled but no EV meter (MID/Modbus) configured; sessions are not tracked\n");
        }
        return;
    }

    uint32_t now = (uint32_t)time(NULL);

    if (xSemaphoreTake(webhookMutex, pdMS_TO_TICKS(100)) != pdTRUE) return;
    // Same definition of "connected" as the web UI uses for car_connected
    bool ev_connected = (pilot != PILOT_12V);
    bool was_active = webhook.sessionActive();
    bool changed = webhook.feed(ev_connected, EVMeter.Import_active_energy, now);
    size_t pending = webhook.queued();
    // Persist on every session-boundary change (start AND completion): the
    // WAS2 line keeps the in-progress session across a power failure, so the
    // MID meter chain (meter_start_wh/meter_end_wh) stays intact after reboot.
    if (changed || was_active != webhook.sessionActive()) webhookPersistLocked();
    xSemaphoreGive(webhookMutex);

    if (changed) _LOG_A("Webhook: charging session completed and queued (%u queued)\n", (unsigned)pending);
    // A session that ended without enqueue passed the 0 kWh filter: never drop silently
    if (was_active && !webhook.sessionActive() && !changed) _LOG_A("Webhook: session ended with 0 kWh (meterStop <= meterStart), not queued\n");

    // Wake the sender task whenever there is work to do
    if (WebhookEnabled && WebhookUrl[0] && pending) xSemaphoreGive(webhookWake);
}

// ---- init -------------------------------------------------------------------

void webhookInit(void) {
    if (!webhookMutex) webhookMutex = xSemaphoreCreateMutex();
    if (!webhookWake) webhookWake = xSemaphoreCreateBinary();

    char prefix[24];
    snprintf(prefix, sizeof(prefix), "SE-%u", (unsigned)serialnr);

    xSemaphoreTake(webhookMutex, portMAX_DELAY);
    webhook.reset();
    webhook.set_id_prefix(prefix);
    webhookLoadQueueLocked();
    xSemaphoreGive(webhookMutex);

    xTaskCreate(webhookTask, "WebhookTx", WEBHOOK_TASK_STACK, NULL, 1, NULL);
    _LOG_A("Webhook: init (enabled=%u, queued=%u)\n", (unsigned)WebhookEnabled, (unsigned)webhookQueued());
}

size_t webhookQueued(void) {
    if (!webhookMutex) return 0;
    size_t n = 0;
    if (xSemaphoreTake(webhookMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        n = webhook.queued();
        xSemaphoreGive(webhookMutex);
    }
    return n;
}
