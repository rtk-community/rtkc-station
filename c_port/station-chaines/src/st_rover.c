/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "st_rover.h"
#include <string.h>
#include <stdckdint.h>
#include <event2/event.h>
#include "gnss_codec/gc_msm.h"
#include "gnss_codec/gc_time.h"

void st_sample_sent(st_sample *s, const uint8_t *f, size_t n)
{
    gc_msm_header h;
    if (n < 28 || n > GC_MAX_FRAME || gc_decode_msm_header(f + 3, n - 6, &h) != GC_OK ||
        !h.cells || h.multiple_message) return;
    gc_frame *slot = &s->recent[s->cursor++ % 16];
    memcpy(slot->raw, f, n);
    slot->len = n;
}

static bool sent(const st_sample *s, const gc_frame *f)
{
    for (size_t j = 0; j < 16; j++)
        if (s->recent[j].len == f->len && !memcmp(s->recent[j].raw, f->raw, f->len)) return true;
    return false;
}

/* Deux fins d'époque distinctes et récentes, CRC vérifié par le framer,
 * retrouvées octet pour octet sur cette sortie. Aucun retour vers le récepteur. */
bool st_rover_observe(st_rover *r, const uint8_t *p, size_t n, int64_t now)
{
    if (gc_framer_push(&r->framer, p, n) != GC_OK) return false;
    gc_frame f;
    while (gc_framer_next_frame(&r->framer, &f) == GC_OK) {
        gc_msm_header h;
        int64_t age;
        if (f.len < 28 || gc_decode_msm_header(f.raw + 3, f.len - 6, &h) != GC_OK ||
            h.multiple_message || !h.cells || gc_latency_ms(&h.epoch, now, &age) != GC_OK) continue;
        if (age < -1000 || age > 5000) {
            r->failure = "stale";
            continue;
        }
        if (!sent(r->active, &f)) {
            r->failure = "different";
            continue;
        }
        r->active->age_ms = age;
        int64_t epoch;
        if (ckd_sub(&epoch, now, age)) continue;
        if (r->matched) {
            if (epoch > r->epoch) return true;
            continue;
        }
        r->matched = true;
        r->epoch = epoch;
        r->failure = "one_epoch";
    }
    return false;
}

void st_rover_stop(st_rover *r)
{
    st_ntrip_open_cancel(r->opening);
    st_ntrip_conn_free(r->conn);
    if (r->timeout) event_free(r->timeout);
    gc_framer_free(&r->framer);
    *r = (st_rover){0};
}

static void finish(st_rover *r, const char *state)
{
    r->active->state = state;
    r->active->checked_ms = gc_now_unix_ms();
    st_rover_stop(r);
}

static void expired(evutil_socket_t fd, short events, void *arg)
{
    (void)fd;
    (void)events;
    st_rover *r = arg;
    finish(r, r->failure);
}

static void read_stream(void *arg)
{
    st_rover *r = arg;
    uint8_t buf[4096];
    for (;;) {
        size_t got;
        st_ntrip_err err = {0};
        int k = st_ntrip_conn_read(r->conn, buf, sizeof buf, &got, &err);
        st_ntrip_err_free(&err);
        if (k < 0) {
            finish(r, "closed");
            return;
        }
        if (k != 1 || !got) return;
        if (st_rover_observe(r, buf, got, gc_now_unix_ms())) {
            finish(r, "ok");
            return;
        }
    }
}

static void connected(void *arg, st_ntrip_conn *conn, st_ntrip_err *err)
{
    st_rover *r = arg;
    r->opening = nullptr;
    if (!conn) {
        finish(r, err->kind == ST_NTRIP_UNAUTHORIZED ? "auth_required" : "unavailable");
        return;
    }
    r->conn = conn;
    r->failure = "no_observations";
    st_ntrip_conn_watch(conn, read_stream, nullptr, r);
    read_stream(r);
}

void st_rover_start(st_rover *r, st_sample *s, struct event_base *base, const st_ntrip_ep *ep,
                    const char *mount, bool v1, uint64_t now)
{
    if (r->active || now < s->next) return;
    r->active = s;
    s->state = "checking";
    s->next = now + 60000;
    r->failure = "timeout";
    gc_framer_init(&r->framer);
    r->timeout = evtimer_new(base, expired, r);
    if (r->timeout && evtimer_add(r->timeout, (&(struct timeval){.tv_sec = 15})) == 0) {
        /* Seuls les paramètres de transport sont communs avec la source. */
        st_ntrip_ep guest = {.host = ep->host, .port = ep->port, .tls = ep->tls, .agent = ep->agent,
                             .ca_pem = ep->ca_pem, .ca_len = ep->ca_len};
        r->opening = st_ntrip_connect(base, &guest, mount, v1 ? ST_NTRIP_CLIENT_V1 : ST_NTRIP_CLIENT_V2, connected, r);
    }
    if (!r->opening) finish(r, "unavailable");
}

sj *st_sample_json(const st_sample *s)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "state", sj_str(s->state ? s->state : "waiting")) &&
        sj_set(o, "checked_ms", s->checked_ms ? sj_i64(s->checked_ms) : sj_null()) &&
        sj_set(o, "age_ms", s->state && !strcmp(s->state, "ok") ? sj_i64(s->age_ms) : sj_null())) return o;
    sj_free(o);
    return nullptr;
}
