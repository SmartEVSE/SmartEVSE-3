/*
;    Project: Smart EVSE v3
;
;    webhook_core.cpp - portable core of the post-session webhook push API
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

#include <stdio.h>
#include <time.h>
#include "webhook_core.h"

void WebhookCore::reset(void) {
    count_ = 0;
    active_ = false;
    was_connected_ = false;
    session_meter_start_ = 0;
    session_start_time_ = 0;
    id_counter_ = 0;
    memset(queue_, 0, sizeof(queue_));
    memset(id_prefix_, 0, sizeof(id_prefix_));
}

bool WebhookCore::feed(bool ev_connected, int32_t meter_wh, uint32_t now_epoch) {
    bool enqueued = false;

    if (ev_connected && !was_connected_) {
        // Vehicle plugged in: start of a new plug-to-plug session.
        // Registers meterStart and start_time; the session is only completed
        // when the plug is removed again (see below).
        active_ = true;
        session_meter_start_ = meter_wh;
        session_start_time_ = now_epoch;
    } else if (!ev_connected && was_connected_) {
        // Plug removed from the vehicle (Unplug): complete the session.
        // Intermediate pauses never changed ev_connected, so they were part
        // of this same session and did NOT split it.
        // After a reboot the persisted state (active_/was_connected_) is
        // restored by deserialize(), so a session interrupted by a power
        // failure is still completed here with its ORIGINAL meter_start.
        if (active_) {
            WebhookSession s;
            memset(&s, 0, sizeof(s));
            s.meter_start_wh = session_meter_start_;
            s.meter_stop_wh  = meter_wh;
            s.start_time     = session_start_time_;
            s.end_time       = now_epoch;
            s.attempts       = 0;
            s.next_retry     = 0;
            id_counter_++;
            snprintf(s.session_id, sizeof(s.session_id), "%s-%lu-%lu",
                     id_prefix_, (unsigned long)s.start_time, (unsigned long)id_counter_);

            // 0 kWh filter: ignore sessions where no energy was delivered
            if (s.meter_stop_wh > s.meter_start_wh) {
                enqueue(s);
                enqueued = true;
            }
            active_ = false;
        }
    }

    was_connected_ = ev_connected;
    return enqueued;
}

bool WebhookCore::enqueue(const WebhookSession &session) {
    if (count_ >= WEBHOOK_QUEUE_MAX) {
        // Queue full: drop the OLDEST record to make room for the newest one.
        memmove(&queue_[0], &queue_[1], sizeof(WebhookSession) * (WEBHOOK_QUEUE_MAX - 1));
        count_ = WEBHOOK_QUEUE_MAX - 1;
    }
    queue_[count_++] = session;
    return true;
}

bool WebhookCore::peekDue(uint32_t now_epoch, WebhookSession *out) const {
    if (count_ == 0) return false;
    if (queue_[0].next_retry > now_epoch) return false;
    if (out) *out = queue_[0];
    return true;
}

void WebhookCore::ack(uint32_t /*now_epoch*/) {
    // Delivered (HTTP 200/201/202/409): remove the record from the queue.
    drop();
}

void WebhookCore::drop(void) {
    if (count_ == 0) return;
    memmove(&queue_[0], &queue_[1], sizeof(WebhookSession) * (count_ - 1));
    count_--;
}

void WebhookCore::nack(uint32_t now_epoch) {
    if (count_ == 0) return;
    // Temporary failure (401/403/5xx/timeout): retry with exponential backoff,
    // keeping the SAME session_id so the receiver can deduplicate.
    queue_[0].attempts++;
    queue_[0].next_retry = now_epoch + webhook_backoff_seconds(queue_[0].attempts);
}

void WebhookCore::clear(void) {
    count_ = 0;
    memset(queue_, 0, sizeof(queue_));
}

size_t WebhookCore::serialize(char *buf, size_t buf_len) const {
    // Line format (one record per line, pipe separated):
    //   WQ1 <id_counter>
    //   WAS2 <active> <was_connected> <session_meter_start_wh> <session_start_time>
    //   <session_id>|<meter_start_wh>|<meter_stop_wh>|<start_time>|<end_time>|<attempts>|<next_retry>
    // The WAS2 line persists the in-progress session so a power failure
    // mid-session does not break the MID meter chain (see deserialize()).
    size_t need = 0;
    need += (size_t)snprintf(NULL, 0, "WQ1 %lu\n", (unsigned long)id_counter_);
    need += (size_t)snprintf(NULL, 0, "WAS2 %u %u %ld %lu\n",
                       active_ ? 1u : 0u, was_connected_ ? 1u : 0u,
                       (long)session_meter_start_, (unsigned long)session_start_time_);
    for (size_t i = 0; i < count_; i++) {
        const WebhookSession &s = queue_[i];
        need += (size_t)snprintf(NULL, 0, "%s|%ld|%ld|%lu|%lu|%u|%lu\n",
                           s.session_id,
                           (long)s.meter_start_wh, (long)s.meter_stop_wh,
                           (unsigned long)s.start_time, (unsigned long)s.end_time,
                           (unsigned)s.attempts, (unsigned long)s.next_retry);
    }
    need += 1;   // terminating NUL

    if (!buf || buf_len < need) return need;

    char *p = buf;
    p += sprintf(p, "WQ1 %lu\n", (unsigned long)id_counter_);
    p += sprintf(p, "WAS2 %u %u %ld %lu\n",
                 active_ ? 1u : 0u, was_connected_ ? 1u : 0u,
                 (long)session_meter_start_, (unsigned long)session_start_time_);
    for (size_t i = 0; i < count_; i++) {
        const WebhookSession &s = queue_[i];
        p += sprintf(p, "%s|%ld|%ld|%lu|%lu|%u|%lu\n",
                   s.session_id,
                   (long)s.meter_start_wh, (long)s.meter_stop_wh,
                   (unsigned long)s.start_time, (unsigned long)s.end_time,
                   (unsigned)s.attempts, (unsigned long)s.next_retry);
    }
    *p = '\0';
    return (size_t)(p - buf);
}

size_t WebhookCore::deserialize(const char *buf) {
    reset();
    if (!buf) return 0;

    unsigned long counter = 0;
    if (sscanf(buf, "WQ1 %lu", &counter) == 1) {
        id_counter_ = (uint32_t)counter;
    } else {
        return 0;   // not a webhook queue file
    }

    const char *nl = strchr(buf, '\n');
    while (nl != NULL) {
        const char *line = nl + 1;
        nl = strchr(line, '\n');
        size_t len = (nl != NULL) ? (size_t)(nl - line) : strlen(line);
        if (len == 0) break;
        if (len > 200) break;   // corrupt line, stop

        char linebuf[224];
        if (len >= sizeof(linebuf)) len = sizeof(linebuf) - 1;
        memcpy(linebuf, line, len);
        linebuf[len] = '\0';

        // WAS2 line: restore the in-progress session (power-failure recovery).
        // Older files without a WAS2 line simply keep the session inactive.
        if (strncmp(linebuf, "WAS2 ", 5) == 0) {
            unsigned act, wc;
            long ms;
            unsigned long st;
            if (sscanf(linebuf + 5, "%u %u %ld %lu", &act, &wc, &ms, &st) == 4) {
                active_ = (act != 0);
                was_connected_ = (wc != 0);
                session_meter_start_ = (int32_t)ms;
                session_start_time_ = (uint32_t)st;
            }
            continue;
        }

        char id[WEBHOOK_ID_MAX];
        long ms, me;
        unsigned long t0, t1, nr;
        unsigned att;
        if (sscanf(linebuf, "%47[^|]|%ld|%ld|%lu|%lu|%u|%lu",
                   id, &ms, &me, &t0, &t1, &att, &nr) == 7) {
            WebhookSession s;
            memset(&s, 0, sizeof(s));
            strncpy(s.session_id, id, sizeof(s.session_id) - 1);
            s.meter_start_wh = (int32_t)ms;
            s.meter_stop_wh  = (int32_t)me;
            s.start_time     = (uint32_t)t0;
            s.end_time       = (uint32_t)t1;
            s.attempts       = (uint8_t)att;
            s.next_retry     = (uint32_t)nr;
            enqueue(s);
        }
    }
    return count_;
}

WebhookResult webhook_classify_response(int http_code) {
    // 200/201/202: delivered. 409: the receiver already has this
    // session_id, which also counts as delivered.
    if (http_code == 200 || http_code == 201 || http_code == 202 || http_code == 409) return WEBHOOK_RESULT_ACK;
    // 0 or negative: HTTPClient reports -1 for timeout/connection errors
    if (http_code <= 0 || http_code >= 500) return WEBHOOK_RESULT_RETRY;
    // 401/403: bad/expired bearer token: retry later with backoff (the token
    // itself is static config, so re-authenticating here does not help)
    if (http_code == 401 || http_code == 403) return WEBHOOK_RESULT_RETRY;
    // Other client errors (400, 404, ...) are permanent: retrying will not help
    return WEBHOOK_RESULT_DROP;
}

uint32_t webhook_backoff_seconds(uint8_t attempts) {
    uint32_t delay = WEBHOOK_BACKOFF_BASE_S;
    for (uint8_t i = 1; i < attempts; i++) {
        if (delay > WEBHOOK_BACKOFF_MAX_S / 2) {
            delay = WEBHOOK_BACKOFF_MAX_S;
            break;
        }
        delay *= 2;
    }
    if (delay > WEBHOOK_BACKOFF_MAX_S) delay = WEBHOOK_BACKOFF_MAX_S;
    return delay;
}

size_t webhook_format_iso8601(char *buf, size_t buf_len, uint32_t epoch) {
    if (!buf || buf_len < 21) return 21;
    time_t t = (time_t)epoch;
    struct tm tmv;
    if (gmtime_r(&t, &tmv) == NULL) {
        buf[0] = '\0';
        return 0;
    }
    size_t n = strftime(buf, buf_len, "%Y-%m-%dT%H:%M:%SZ", &tmv);
    return n ? n : 0;
}

// Resolve one placeholder to its replacement text.
// Returns the replacement length; when out != NULL the text is also written
// (at most out_cap-1 chars + NUL). Unknown names return the raw placeholder.
static size_t webhook_placeholder(const char *name, size_t name_len,
                                    const WebhookSession *s, const WebhookTemplateVars *v,
                                    char *out, size_t out_cap) {
    char tmp[32];
    const char *val = NULL;
    size_t val_len = 0;

    if (name_len == 10 && strncmp(name, "session_id", 10) == 0) {
        val = s->session_id; val_len = strlen(s->session_id);
    } else if (name_len == 12 && strncmp(name, "customer_ref", 12) == 0) {
        val = v ? v->customer_ref : ""; val_len = strlen(val);
    } else if (name_len == 10 && strncmp(name, "charger_id", 10) == 0) {
        val = v ? v->charger_id : ""; val_len = strlen(val);
    } else if (name_len == 5 && strncmp(name, "token", 5) == 0) {
        val = v ? v->token : ""; val_len = strlen(val);
    } else if (name_len == 13 && strncmp(name, "session_start", 13) == 0) {
        val_len = webhook_format_iso8601(tmp, sizeof(tmp), s->start_time);
        val = tmp;
    } else if (name_len == 11 && strncmp(name, "session_end", 11) == 0) {
        val_len = webhook_format_iso8601(tmp, sizeof(tmp), s->end_time);
        val = tmp;
    } else if (name_len == 3 && strncmp(name, "kwh", 3) == 0) {
        double kwh = (double)(s->meter_stop_wh - s->meter_start_wh) / 1000.0;
        int n = snprintf(tmp, sizeof(tmp), "%.3f", kwh);
        val_len = (n > 0) ? (size_t)n : 0;
        val = tmp;
    } else if (name_len == 14 && strncmp(name, "meter_start_wh", 14) == 0) {
        int n = snprintf(tmp, sizeof(tmp), "%ld", (long)s->meter_start_wh);
        val_len = (n > 0) ? (size_t)n : 0;
        val = tmp;
    } else if (name_len == 12 && strncmp(name, "meter_end_wh", 12) == 0) {
        int n = snprintf(tmp, sizeof(tmp), "%ld", (long)s->meter_stop_wh);
        val_len = (n > 0) ? (size_t)n : 0;
        val = tmp;
    } else {
        // Unknown placeholder: copy it literally (typo stays visible)
        if (out && out_cap > 2 + name_len + 2) {
            out[0] = '{'; out[1] = '{';
            memcpy(out + 2, name, name_len);
            out[2 + name_len] = '}'; out[3 + name_len] = '}';
            out[4 + name_len] = '\0';
        }
        return 2 + name_len + 2;
    }

    if (out && out_cap) {
        size_t n = (val_len < out_cap - 1) ? val_len : out_cap - 1;
        memcpy(out, val, n);
        out[n] = '\0';
    }
    return val_len;
}

size_t webhook_render_template(char *buf, size_t buf_len, const char *tmpl,
                               const WebhookSession *session, const WebhookTemplateVars *vars) {
    if (!tmpl || !session) return 0;

    // Pass 1: compute the needed size (including NUL)
    size_t need = 1;
    for (const char *p = tmpl; *p; ) {
        if (p[0] == '{' && p[1] == '{') {
            const char *e = strstr(p + 2, "}}");
            if (e) {
                need += webhook_placeholder(p + 2, (size_t)(e - (p + 2)), session, vars, NULL, 0);
                p = e + 2;
                continue;
            }
        }
        need++;
        p++;
    }

    if (!buf || buf_len < need) return need;

    // Pass 2: write (pass 1 proved everything fits, so write straight into o)
    char *o = buf;
    for (const char *p = tmpl; *p; ) {
        if (p[0] == '{' && p[1] == '{') {
            const char *e = strstr(p + 2, "}}");
            if (e) {
                size_t cap = (size_t)((buf + buf_len) - o);   // includes room for the NUL
                size_t n = webhook_placeholder(p + 2, (size_t)(e - (p + 2)), session, vars, o, cap);
                o += n;
                p = e + 2;
                continue;
            }
        }
        *o++ = *p++;
    }
    *o = '\0';
    return (size_t)(o - buf);
}

// Only https:// endpoints are accepted: the partner contract requires TLS with
// the server certificate verified against a pinned root CA (Amazon Root CA 1,
// see webhook.cpp). "https://" plus at least one host character, max URL length.
bool webhook_url_valid(const char *url) {
    if (!url) return false;
    size_t len = strlen(url);
    if (len <= 8 || len > WEBHOOK_URL_MAX) return false;
    return strncmp(url, "https://", 8) == 0;
}

// A custom root CA must be PEM (one or a few root certificates) and fit in an
// NVS string value: WEBHOOK_CA_MAX stays below the 4000-byte NVS limit.
bool webhook_ca_valid(const char *pem) {
    if (!pem) return false;
    size_t len = strlen(pem);
    if (len == 0 || len > WEBHOOK_CA_MAX) return false;
    return strstr(pem, "-----BEGIN CERTIFICATE-----") != NULL &&
           strstr(pem, "-----END CERTIFICATE-----") != NULL;
}
