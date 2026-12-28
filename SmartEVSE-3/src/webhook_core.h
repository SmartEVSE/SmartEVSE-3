/*
;    Project: Smart EVSE v3
;
;    webhook_core.h - portable core of the post-session webhook push API
;
;    This file has NO Arduino/ESP32 dependencies so it can be unit tested in
;    the PlatformIO `native` environment (see test/test_webhook/).
;    The ESP32 glue lives in webhook.h / webhook.cpp.
;
;    The JSON payload is rendered from a configurable template
;    (WEBHOOK_DEFAULT_TEMPLATE, placeholders like {{session_id}}), so the
;    field names and structure can be adapted per partner API.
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

#ifndef __WEBHOOK_CORE
#define __WEBHOOK_CORE

#include <stdint.h>
#include <stddef.h>
#include <string.h>

// Maximum number of completed-but-undelivered sessions kept in the persistent
// queue. When the ring buffer is full the OLDEST record is dropped, so the most
// recent sessions survive network outages.
#define WEBHOOK_QUEUE_MAX   10

#define WEBHOOK_ID_MAX      48
#define WEBHOOK_URL_MAX     192
#define WEBHOOK_TOKEN_MAX   128
#define WEBHOOK_REF_MAX     64

// The JSON payload template is configurable (per partner API). Placeholders are
// written as {{name}}; see webhook_render_template() for the supported names.
#define WEBHOOK_TEMPLATE_MAX 1024

// Optional custom root CA (PEM) for the push endpoint, stored in NVS as a string.
// Empty = use the embedded Amazon Root CA 1 (WEBHOOK_ROOT_CA in webhook.cpp).
// 3800 bytes stays below the 4000-byte NVS single-value limit and fits one or
// two root certificates (NOT a full CA bundle; use a single root per partner).
#define WEBHOOK_CA_MAX      3800

// Default template: the partner batch-push schema. Prefilled in the web UI,
// so a partner with different field names only has to edit the template.
#define WEBHOOK_DEFAULT_TEMPLATE \
    "{\"idempotency_key\":\"{{session_id}}\"," \
    "\"request_id\":\"{{session_id}}\"," \
    "\"sessions\":[{" \
    "\"partner_customer_ref\":\"{{customer_ref}}\"," \
    "\"external_charger_id\":\"{{charger_id}}\"," \
    "\"external_session_id\":\"{{session_id}}\"," \
    "\"session_start\":\"{{session_start}}\"," \
    "\"session_end\":\"{{session_end}}\"," \
    "\"kwh\":{{kwh}}," \
    "\"meter_start_wh\":{{meter_start_wh}}," \
    "\"meter_end_wh\":{{meter_end_wh}}" \
    "}]}"

// Exponential backoff: first retry after 30 s, doubling per attempt, capped at 1 hour
#define WEBHOOK_BACKOFF_BASE_S   30u
#define WEBHOOK_BACKOFF_MAX_S    3600u

// One completed charging session (plug-to-plug), queued for delivery.
struct WebhookSession {
    char     session_id[WEBHOOK_ID_MAX];   // stable id, identical across retries
    int32_t  meter_start_wh;               // EVMeter.Import_active_energy at plug-in (Wh)
    int32_t  meter_stop_wh;                // EVMeter.Import_active_energy at unplug (Wh)
    uint32_t start_time;                   // epoch seconds at plug-in
    uint32_t end_time;                     // epoch seconds at unplug
    uint8_t  attempts;                     // number of failed delivery attempts
    uint32_t next_retry;                   // epoch seconds after which a retry is allowed
};

// Values that can be referenced from the payload template.
// token is the bearer token: sent as Authorization header AND available as
// {{token}} in the template, so the partner API can use it as an ID field.
struct WebhookTemplateVars {
    char token[WEBHOOK_TOKEN_MAX];        // bearer token (auth + optional ID)
    char customer_ref[WEBHOOK_REF_MAX];   // {{customer_ref}}
    char charger_id[WEBHOOK_REF_MAX];     // {{charger_id}} (caller fills the SE-<serial> fallback)
};

// Classification of an HTTP delivery attempt.
enum WebhookResult {
    WEBHOOK_RESULT_ACK = 0,   // 200/201/202/409: delivered, remove from queue
    WEBHOOK_RESULT_RETRY,      // 401/403/5xx/timeout/connection error: keep, backoff, same session_id
    WEBHOOK_RESULT_DROP        // other 4xx (permanent client error): remove from queue
};

class WebhookCore {
  public:
    WebhookCore() { reset(); }

    void reset(void);

    // Session boundary tracking (plug-to-plug).
    // Call once per second from a non time-critical loop (NOT from Timer10ms/Timer1S).
    //   ev_connected : pilot != PILOT_12V (vehicle plugged in)
    //   meter_wh     : EVMeter.Import_active_energy (Wh)
    // Returns true when a completed session passed the 0 kWh filter and was enqueued.
    // Intermediate pauses (solar charging, delayed start, B1/PAUSE states) keep
    // ev_connected true and therefore do NOT split a session.
    bool feed(bool ev_connected, int32_t meter_wh, uint32_t now_epoch);

    bool    sessionActive(void) const { return active_; }
    int32_t sessionMeterStart(void) const { return session_meter_start_; }
    size_t  queued(void) const { return count_; }

    // Delivery side
    bool peekDue(uint32_t now_epoch, WebhookSession *out) const; // oldest record if due
    void ack(uint32_t now_epoch);      // delivered (200/201/202/409): remove from queue
    void nack(uint32_t now_epoch);    // temporary failure (401/403/5xx/timeout): backoff, keep session_id
    void drop(void);                   // permanent failure (other 4xx): remove from queue
    void clear(void);                  // empty the queue (erasesettings), keeps id counter

    // Persistence: plain-text, one record per line (LittleFS and host friendly).
    // Layout:
    //   WQ1 <id_counter>
    //   WAS2 <active> <was_connected> <session_meter_start_wh> <session_start_time>
    //   <session_id>|<meter_start_wh>|<meter_stop_wh>|<start_time>|<end_time>|<attempts>|<next_retry>
    // The WAS2 line persists the in-progress session, so a power failure
    // mid-session does not break the MID meter chain: after a reboot the
    // session continues (or is completed at unplug) with the ORIGINAL
    // meter_start_wh. Files written without a WAS2 line (older firmware)
    // still load; the session state then simply stays inactive.
    // serialize() returns the number of bytes needed (including terminating NUL)
    // when buf == NULL, or the number of bytes written (excluding NUL) on success.
    size_t serialize(char *buf, size_t buf_len) const;
    // Restores a queue written by serialize() (buf must be NUL-terminated).
    // Returns the number of restored queue records.
    size_t deserialize(const char *buf);

    // session id prefix and counter (persist both so ids stay unique over reboots)
    void     set_id_prefix(const char *prefix) { strncpy(id_prefix_, prefix ? prefix : "", sizeof(id_prefix_) - 1); id_prefix_[sizeof(id_prefix_) - 1] = '\0'; }
    void     set_id_counter(uint32_t counter) { id_counter_ = counter; }
    uint32_t id_counter(void) const { return id_counter_; }

  private:
    bool enqueue(const WebhookSession &session);

    WebhookSession queue_[WEBHOOK_QUEUE_MAX];   // ring buffer, index 0 = oldest
    size_t   count_;
    bool     active_;
    bool     was_connected_;
    int32_t  session_meter_start_;
    uint32_t session_start_time_;
    uint32_t id_counter_;
    char     id_prefix_[24];
};

// Classify an HTTP status code (0 or negative for timeout/connection error).
// 200/201/202/409 count as delivered (202 = accepted by the batch ingestion,
// 409 = session already exists at the receiver).
WebhookResult webhook_classify_response(int http_code);

// Backoff delay in seconds for the given attempt number (1 = first retry).
uint32_t webhook_backoff_seconds(uint8_t attempts);

// URL validation for the push endpoint: only https:// is accepted (the partner
// contract requires TLS, verified on the ESP32 against a pinned root CA, see
// webhook.cpp). Empty/NULL/too-long/non-https URLs are rejected.
bool webhook_url_valid(const char *url);

// A custom root CA must be PEM ("-----BEGIN/END CERTIFICATE-----") and fit in
// an NVS string value (WEBHOOK_CA_MAX).
bool webhook_ca_valid(const char *pem);

// Format an epoch value as an ISO 8601 UTC timestamp ("2026-05-01T08:00:00Z").
// Returns the number of bytes written (excluding NUL), or the number of bytes
// needed (including NUL) when buf is NULL or too small (21 bytes are enough).
size_t webhook_format_iso8601(char *buf, size_t buf_len, uint32_t epoch);

// Render the JSON payload from a template with {{placeholder}} substitution.
// Supported placeholders:
//   {{session_id}} {{customer_ref}} {{charger_id}} {{token}}
//   {{session_start}} {{session_end}}   (ISO 8601 UTC)
//   {{kwh}} {{meter_start_wh}} {{meter_end_wh}}   (numbers, unquoted)
// Unknown placeholders are copied literally (so typos stay visible).
// The session_id doubles as idempotency_key/request_id so retries with the same
// session_id are deduplicated by the receiver.
// Returns the number of bytes written (excluding NUL), or the number of bytes
// needed (including NUL) when buf is NULL or too small. Returns 0 on bad args.
size_t webhook_render_template(char *buf, size_t buf_len, const char *tmpl,
                               const WebhookSession *session, const WebhookTemplateVars *vars);

#endif
