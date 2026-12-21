/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : `Journal::declare` contre un faux hub sur 127.0.0.1 (voir
 * oracle-station-rinex/src/m_declare.rs). Le faux hub C tourne dans la même boucle libevent
 * que le client : il note la requête (méthode, chemin, en-têtes utiles triés, corps) et rend la
 * réponse scriptée (`{LOOKUP}`, `{NOW}`, `{LEN}` remplacés ; `CLOSE` : fermeture sans réponse). */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <netinet/in.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/event.h>
#include <event2/listener.h>

#include "srx_th.h"
#include "station/st_hub_run.h"
#include "station/st_declare.h"
#include "station/st_rinex_run.h"

/* ---- Faux hub ------------------------------------------------------------------------------ */
typedef struct {
    struct event_base *base;
    struct evconnlistener *l;
    uint16_t port;
    const char *script;
    ge_ds recus[4];
    size_t n;
} fakehub;

typedef struct {
    fakehub *h;
    ge_ds buf;
    bool answered;
} fconn;

static void fc_free(struct bufferevent *bev, fconn *c)
{
    bufferevent_free(bev);
    ge_ds_free(&c->buf);
    free(c);
}

static int hcmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void now_ms_text(char out[64])
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    gmtime_r(&ts.tv_sec, &tm);
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%S", &tm);
    snprintf(out, 64, "%s.%03dZ", b, (int)(ts.tv_nsec / 1000000) % 1000);
}

static void replace_all(ge_ds *out, const char *s, const char *a, const char *b)
{
    size_t al = strlen(a);
    for (const char *p = s; *p;) {
        const char *q = strstr(p, a);
        if (!q) {
            ge_ds_cat(out, p);
            break;
        }
        ge_ds_catn(out, p, (size_t)(q - p));
        ge_ds_cat(out, b);
        p = q + al;
    }
}

static void fc_write_cb(struct bufferevent *bev, void *p)
{
    fconn *c = p;
    if (c->answered && evbuffer_get_length(bufferevent_get_output(bev)) == 0) fc_free(bev, c);
}

static void fc_event_cb(struct bufferevent *bev, short what, void *p)
{
    (void)what;
    fc_free(bev, p);
}

/* Requête complète dans c->buf : notée, puis réponse. */
static void fc_answer(struct bufferevent *bev, fconn *c, size_t head_len, size_t body_len)
{
    fakehub *h = c->h;
    const char *s = c->buf.s;
    const char *eol = strstr(s, "\r\n");
    char method[16] = {0}, target[2048] = {0};
    sscanf(s, "%15s %2047s", method, target);
    char *heads[32];
    size_t nh = 0;
    for (const char *p = eol + 2; p < s + head_len - 2 && nh < 32;) {
        const char *e = strstr(p, "\r\n");
        if (!e || e == p) break;
        const char *colon = memchr(p, ':', (size_t)(e - p));
        if (colon) {
            ge_ds k = {0};
            for (const char *q = p; q < colon; q++) ge_ds_ch(&k, (char)(*q >= 'A' && *q <= 'Z' ? *q + 32 : *q));
            ge_sv kv = ge_sv_trim((ge_sv){k.s, k.len});
            ge_sv vv = ge_sv_trim((ge_sv){colon + 1, (size_t)(e - colon - 1)});
            static const char *keep[] = {"accept",         "authorization", "content-length", "content-type",
                                         "idempotency-key", "if-match",      "user-agent"};
            for (size_t z = 0; z < sizeof keep / sizeof *keep; z++)
                if (kv.n == strlen(keep[z]) && !memcmp(kv.p, keep[z], kv.n)) {
                    ge_ds line = {0};
                    ge_ds_sv(&line, kv);
                    ge_ds_cat(&line, ": ");
                    ge_ds_sv(&line, vv);
                    heads[nh++] = st_ds_take(&line);
                }
            ge_ds_free(&k);
        }
        p = e + 2;
    }
    qsort(heads, nh, sizeof *heads, hcmp);
    char lookup[128] = {0};
    const char *lp = strstr(target, "lookup_id=");
    if (lp) {
        lp += 10;
        size_t n = strcspn(lp, "&");
        if (n >= sizeof lookup) n = sizeof lookup - 1;
        memcpy(lookup, lp, n);
    }
    ge_ds rec = {0}, masked = {0};
    if (lookup[0])
        replace_all(&masked, target, lookup, "{LOOKUP}");
    else
        ge_ds_cat(&masked, target);
    st_ds_printf(&rec, "%s %s\n", method, masked.s ? masked.s : "");
    for (size_t k = 0; k < nh; k++) {
        if (k) ge_ds_ch(&rec, '\n');
        ge_ds_cat(&rec, heads[k]);
        free(heads[k]);
    }
    ge_ds_cat(&rec, "\n\n");
    st_utf8_lossy(&rec, s + head_len, body_len);
    if (h->n < 4)
        h->recus[h->n++] = rec;
    else
        ge_ds_free(&rec);
    ge_ds_free(&masked);
    if (!strcmp(h->script, "CLOSE")) {
        fc_free(bev, c);
        return;
    }
    char now[64];
    now_ms_text(now);
    const char *sep = strstr(h->script, "\r\n\r\n");
    ge_ds head = {0}, body = {0}, b1 = {0}, out = {0};
    size_t hl = sep ? (size_t)(sep - h->script) : strlen(h->script);
    ge_ds_catn(&head, h->script, hl);
    replace_all(&b1, sep ? sep + 4 : "", "{LOOKUP}", lookup);
    replace_all(&body, b1.s ? b1.s : "", "{NOW}", now);
    char len[32];
    snprintf(len, sizeof len, "%zu", body.len);
    replace_all(&out, head.s ? head.s : "", "{LEN}", len);
    ge_ds_cat(&out, "\r\n\r\n");
    ge_ds_catn(&out, body.s ? body.s : "", body.len);
    c->answered = true;
    bufferevent_write(bev, out.s ? out.s : "", out.len);
    ge_ds_free(&head);
    ge_ds_free(&body);
    ge_ds_free(&b1);
    ge_ds_free(&out);
}

static void fc_read_cb(struct bufferevent *bev, void *p)
{
    fconn *c = p;
    struct evbuffer *in = bufferevent_get_input(bev);
    size_t n = evbuffer_get_length(in);
    char tmp[4096];
    while (n) {
        size_t m = n < sizeof tmp ? n : sizeof tmp;
        evbuffer_remove(in, tmp, m);
        ge_ds_catn(&c->buf, tmp, m);
        n -= m;
    }
    if (c->answered || !c->buf.s) return;
    const char *end = strstr(c->buf.s, "\r\n\r\n");
    if (!end) return;
    size_t head_len = (size_t)(end - c->buf.s) + 4;
    size_t body_len = 0;
    for (const char *q = c->buf.s; q < end; q++)
        if ((q == c->buf.s || q[-1] == '\n') && !strncasecmp(q, "content-length:", 15)) body_len = strtoul(q + 15, nullptr, 10);
    if (c->buf.len < head_len + body_len) return;
    fc_answer(bev, c, head_len, body_len);
}

static void accept_cb(struct evconnlistener *l, evutil_socket_t fd, struct sockaddr *a, int alen, void *p)
{
    (void)l;
    (void)a;
    (void)alen;
    fakehub *h = p;
    struct bufferevent *bev = bufferevent_socket_new(h->base, fd, BEV_OPT_CLOSE_ON_FREE);
    fconn *c = calloc(1, sizeof *c);
    if (!bev || !c) {
        if (bev) bufferevent_free(bev);
        free(c);
        return;
    }
    c->h = h;
    bufferevent_setcb(bev, fc_read_cb, fc_write_cb, fc_event_cb, c);
    bufferevent_enable(bev, EV_READ | EV_WRITE);
}

static bool fakehub_start(fakehub *h, struct event_base *b, const char *script)
{
    *h = (fakehub){.base = b, .script = script};
    struct sockaddr_in sin = {.sin_family = AF_INET, .sin_port = 0};
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    h->l = evconnlistener_new_bind(b, accept_cb, h, LEV_OPT_CLOSE_ON_FREE | LEV_OPT_REUSEABLE, 16,
                                   (struct sockaddr *)&sin, sizeof sin);
    if (!h->l) return false;
    struct sockaddr_in got;
    socklen_t gl = sizeof got;
    if (getsockname(evconnlistener_get_fd(h->l), (struct sockaddr *)&got, &gl) != 0) return false;
    h->port = ntohs(got.sin_port);
    return true;
}

/* ---- Cas ----------------------------------------------------------------------------------- */
static bool read_intent(tr_t *in, st_intent *a)
{
    *a = (st_intent){0};
    char **f[] = {&a->key, &a->pipeline, &a->hub, &a->instance, &a->mountpoint};
    for (size_t k = 0; k < 5; k++) *f[k] = st_strdup(th_str(in));
    a->source_generation = tr_i(in);
    a->reference_generation = tr_i(in);
    a->created_ms = tr_i(in);
    a->config_sha256 = st_strdup(th_str(in));
    for (int k = 0; k < 3; k++) a->delta[k] = tr_f(in);
    size_t n;
    const char *b = th_bytes(in, &n);
    a->body = sj_parse(b, n);
    return a->body != nullptr;
}

static sj *ack_of(const st_intent *a)
{
    sj *v = sj_obj();
    if (!v) return nullptr;
    bool ok = sj_set(v, "accepted", sj_bool(true)) && sj_set(v, "applied", sj_bool(false)) &&
              sj_set(v, "kind", sj_str("reference_change")) && sj_set(v, "mountpoint", sj_str(a->mountpoint)) &&
              sj_set(v, "declaration_id", sj_i64(7)) && sj_set(v, "reference_generation", sj_i64(a->reference_generation));
    if (!ok) {
        sj_free(v);
        return nullptr;
    }
    return v;
}

static void journal_state(sb_t *out, const char *dir)
{
    char d[700];
    snprintf(d, sizeof d, "%s/correction-intents", dir);
    DIR *dd = opendir(d);
    char *names[16];
    size_t n = 0;
    if (dd) {
        struct dirent *e;
        while ((e = readdir(dd)) && n < 16)
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) names[n++] = st_strdup(e->d_name);
        closedir(dd);
    }
    qsort(names, n, sizeof *names, hcmp);
    sb_u(out, n);
    for (size_t k = 0; k < n; k++) {
        char p[1000];
        snprintf(p, sizeof p, "%s/%s", d, names[k]);
        struct stat st;
        unsigned mode = lstat(p, &st) == 0 ? (unsigned)(st.st_mode & 07777) : 0;
        size_t fl;
        char *f = srx_slurp(p, &fl);
        sb_xs(out, names[k]);
        sb_u(out, mode);
        sb_x(out, f ? f : "", fl);
        free(f);
        free(names[k]);
    }
}

typedef struct {
    bool done;
    int rc;
    ge_ds text;
} dres;

static void decl_cb(void *arg, int rc, sj *v, const char *err)
{
    dres *r = arg;
    r->done = true;
    r->rc = rc;
    if (rc == 0) {
        if (sj_get(v, "observed_at_utc")) sj_set(v, "observed_at_utc", sj_str("#"));
        sj_write(&r->text, v);
        sj_free(v);
    } else {
        ge_ds_cat(&r->text, rc == -3 ? "E-io" : err);
    }
}

static bool h_declare(tr_t *in, sb_t *out)
{
    char dir[512];
    srx_base(dir, sizeof dir, "declare");
    srx_rm_rf(dir);
    srx_mkdir_p(dir);
    uint64_t prep = tr_u(in);
    st_intent rec = {0}, prop = {0};
    bool ok = true;
    if (prep > 0) ok = read_intent(in, &rec);
    ge_ds err = {0};
    st_ijournal j;
    if (ok && st_ijournal_open(&j, dir, "base", &err) == 0) {
        if (prep > 0) ok = st_ijournal_begin(&j, &rec, &err) == 0;
        if (ok && prep >= 3) {
            sj *a = ack_of(&rec);
            ok = a && st_ijournal_acknowledge(&j, a, &err) == 0;
            sj_free(a);
        }
        if (ok && prep == 4) ok = st_ijournal_applied(&j, &err) == 0;
        st_ijournal_close(&j);
    } else {
        ok = false;
    }
    ge_ds_free(&err);
    if (ok) ok = read_intent(in, &prop);
    const char *script = ok ? th_str(in) : "";
    struct event_base *b = event_base_new();
    fakehub h;
    st_hub_client *cl = nullptr;
    dres r = {0};
    if (ok && b && fakehub_start(&h, b, script)) {
        char url[64];
        snprintf(url, sizeof url, "http://127.0.0.1:%u", (unsigned)h.port);
        ge_ds e2 = {0};
        cl = st_hub_client_new(b, url, "st1.abc.secret", nullptr, 0, &e2);
        ge_ds_free(&e2);
        if (cl && st_ijournal_open(&j, dir, "base", &err) == 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            st_ijournal_declare(&j, cl, &prop, (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, nullptr, nullptr,
                                decl_cb, &r);
            for (int k = 0; k < 30000 && !r.done; k++) {
                struct timeval tv = {0, 2000};
                event_base_loopexit(b, &tv);
                event_base_dispatch(b);
            }
            /* Fin des échanges en cours (connexion libérée au tour suivant). */
            for (int k = 0; k < 5; k++) {
                struct timeval tv = {0, 2000};
                event_base_loopexit(b, &tv);
                event_base_dispatch(b);
            }
            st_ijournal_close(&j);
        } else {
            ok = false;
        }
        ge_ds_free(&err);
        if (r.rc == 0 && r.done)
            sb_tok(out, "ok");
        else
            sb_tok(out, "E");
        sb_x(out, r.text.s ? r.text.s : "", r.text.len);
        sb_u(out, h.n);
        for (size_t k = 0; k < h.n; k++) sb_x(out, h.recus[k].s ? h.recus[k].s : "", h.recus[k].len);
        evconnlistener_free(h.l);
        for (size_t k = 0; k < h.n; k++) ge_ds_free(&h.recus[k]);
    } else {
        ok = false;
    }
    st_hub_client_free(cl);
    /* journal des échanges du client (global, hors de la sortie comparée) : rendu à chaque cas */
    st_hub_globals_free();
    ge_ds_free(&r.text);
    if (b) event_base_free(b);
    journal_state(out, dir);
    st_intent_free(&rec);
    st_intent_free(&prop);
    srx_rm_rf(dir);
    return ok && r.done;
}

const handler_t DECLARE_HANDLERS[] = {
    {"srx_declare", h_declare},
    {nullptr, nullptr},
};
