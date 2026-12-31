/*
;    Project: Smart EVSE v3
;
;    webhook.h - ESP32 interface of the post-session webhook push API
;
;    See docs/webhook.md for the full design.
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

#ifndef __EVSE_WEBHOOK
#define __EVSE_WEBHOOK

#include <stdint.h>
#include <stddef.h>
#include "webhook_core.h"

// Safe default: webhook disabled
#define WEBHOOK_ENABLED_DEFAULT 0

// Configuration (persisted in NVS namespace "settings", see read_settings()/write_settings()).
// WebhookUrl is the FULL endpoint URL of the partner API (e.g.
// https://api.example.com/api/partner/v1/sessions:batchPush); the JSON payload
// is rendered from WebhookTemplate (placeholders, see webhook_core.h) and sent
// with "Authorization: Bearer <WebhookToken>".
extern uint8_t WebhookEnabled;                                // 0 = disabled (default), 1 = enabled
extern char WebhookUrl[WEBHOOK_URL_MAX + 1];                  // full push endpoint (https:// only, TLS vs Amazon Root CA 1)
extern char WebhookToken[WEBHOOK_TOKEN_MAX + 1];               // bearer token: auth header + {{token}} in the template
extern char WebhookCustomerRef[WEBHOOK_REF_MAX + 1];          // {{customer_ref}} in the template
extern char WebhookChargerId[WEBHOOK_REF_MAX + 1];            // {{charger_id}} in the template (empty = SE-<EVSE serial>)
extern char WebhookTemplate[WEBHOOK_TEMPLATE_MAX + 1];        // JSON template with {{placeholders}} (empty = default)
extern char WebhookCA[WEBHOOK_CA_MAX + 1];                    // custom root CA (PEM) for TLS; empty = embedded Amazon Root CA 1

// Call once from setup(), after LittleFS.begin()
extern void webhookInit(void);

// Call from loop() (the non time-critical 1 s section).
// Tracks the plug-to-plug session, queues completed sessions and wakes the
// sender task. Never blocks the load balancing loops (Timer10ms/Timer1S).
extern void webhookService(void);

// Number of queued (undelivered) sessions, for the web UI
extern size_t webhookQueued(void);

// Drop all queued sessions and remove the queue file (used by /erasesettings)
extern void webhookResetQueue(void);

// One-shot TEST push (from the web UI, "Test push" button): sends a single
// fictitious session (id "SE-<serial>-TEST-<epoch>", 1.000 kWh) to the
// configured endpoint, WITHOUT using the durable queue and WITHOUT retries,
// so a communication/contract check never interferes with real sessions.
// The actual send runs in the webhook sender task (never blocks the web
// server). Returns 0 when the request was accepted, -2 when the webhook is
// disabled or URL/token are not configured.
extern int webhookTestPushRequest(void);
// Result of the last test push: 0 = no test run yet, >0 = HTTP status code,
// -1 = timeout/connection error, -2 = not configured, -3 = NTP not synced,
// -4/-5 = payload render/memory error.
extern int webhookTestPushResult(void);

#endif
