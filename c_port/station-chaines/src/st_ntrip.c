/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Client et source NTRIP, connexions TCP de la Station (lot A, tranche 2). Voir st_ntrip.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_version.h"
#include "station/st_ntrip.h"
#include "station/st_backoff.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

#include <event2/buffer.h>
#include <event2/bufferevent_ssl.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include "station/st_resolve.h"
#include "station/st_rinex_run.h"
#include "../../station/src/st_util.h"

#define CONNECT_TIMEOUT_S 10
#define HEADER_TIMEOUT_S 15
#define MAX_LINE 8192

static void ds_clear(ge_ds *d)
{
    d->len = 0;
    if (d->s) d->s[0] = 0;
}

void st_io_text(ge_ds *d, int e) { st_ds_printf(d, "%s (os error %d)", strerror(e), e); }

/* ---- TCP --------------------------------------------------------------------------------- */

struct st_tcp_try {
    struct event_base *base;
    struct bufferevent *bev;
    struct event *defer, *delai; /* delai : une adresse qui ne répond pas laisse la place à la suivante */
    st_resolve *res;
    st_addrs ad;
    size_t i;
    bool muet; /* dernier échec : délai dépassé */
    ge_ds err;
    st_tcp_cb cb;
    void *arg;
};

static void tcp_free(st_tcp_try *t)
{
    st_resolve_cancel(t->res);
    if (t->bev) bufferevent_free(t->bev);
    if (t->defer) event_free(t->defer);
    if (t->delai) event_free(t->delai);
    ge_ds_free(&t->err);
    free(t);
}

static void tcp_fail(st_tcp_try *t)
{
    st_tcp_cb cb = t->cb;
    void *arg = t->arg;
    bool muet = t->muet;
    char *e = st_ds_take(&t->err);
    tcp_free(t);
    cb(arg, nullptr, muet ? nullptr : e ? e : "");
    free(e);
}

static void tcp_next(st_tcp_try *t) { event_active(t->defer, EV_TIMEOUT, 0); }

/* Adresse courante abandonnée : e (errno), ou 0 si elle n'a pas répondu à temps. */
static void tcp_suivante(st_tcp_try *t, int e)
{
    event_del(t->delai);
    ds_clear(&t->err);
    t->muet = e == 0;
    if (e) st_io_text(&t->err, e);
    bufferevent_free(t->bev);
    t->bev = nullptr;
    t->i++;
    tcp_next(t);
}

static void tcp_delai(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    tcp_suivante(arg, 0);
}

static void tcp_event(struct bufferevent *bev, short what, void *arg)
{
    st_tcp_try *t = arg;
    if (what & BEV_EVENT_CONNECTED) {
        int one = 1;
        (void)setsockopt(bufferevent_getfd(bev), IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        bufferevent_setcb(bev, nullptr, nullptr, nullptr, nullptr);
        t->bev = nullptr;
        st_tcp_cb cb = t->cb;
        void *a = t->arg;
        tcp_free(t);
        cb(a, bev, nullptr);
        return;
    }
    int e = EVUTIL_SOCKET_ERROR();
    tcp_suivante(t, e ? e : ECONNREFUSED);
}

static void tcp_defer(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_tcp_try *t = arg;
    if (t->i >= t->ad.n) {
        tcp_fail(t);
        return;
    }
    t->bev = bufferevent_socket_new(t->base, -1, BEV_OPT_CLOSE_ON_FREE);
    if (!t->bev) {
        t->muet = false;
        ds_clear(&t->err);
        st_io_text(&t->err, ENOMEM);
        tcp_fail(t);
        return;
    }
    bufferevent_setcb(t->bev, nullptr, nullptr, tcp_event, t);
    struct timeval tv = st_addrs_delai(&t->ad, t->i, CONNECT_TIMEOUT_S, -1);
    event_add(t->delai, &tv);
    if (bufferevent_socket_connect(t->bev, (struct sockaddr *)&t->ad.a[t->i], (int)t->ad.l[t->i]) != 0) {
        int e = EVUTIL_SOCKET_ERROR();
        tcp_suivante(t, e ? e : ECONNREFUSED);
    }
}

static void tcp_resolu(void *arg, const st_addrs *a, const char *err)
{
    st_tcp_try *t = arg;
    t->res = nullptr;
    if (a) {
        t->ad = *a;
        if (!a->n) ge_ds_cat(&t->err, "could not resolve to any addresses");
    } else {
        /* Même début que les échecs du système : la cause (nom, pas caster) reste toujours dite. */
        if (err) ge_ds_cat(&t->err, err);
        else
            st_ds_printf(&t->err, "failed to lookup address information: pas de réponse du serveur de noms en %d s",
                         CONNECT_TIMEOUT_S);
    }
    tcp_next(t);
}

/* `ToSocketAddrs` d'une chaîne : adresse littérale, sinon « hôte:port » résolu hors de la boucle.
 * 0 : adresses ou recherche en cours ; -1 : texte dans t->err. */
static int resolve(const char *addr, st_tcp_try *t)
{
    const char *colon = strrchr(addr, ':');
    if (!colon) {
        ge_ds_cat(&t->err, "invalid socket address");
        return -1;
    }
    char *host = st_strndup(addr, (size_t)(colon - addr));
    if (!host) return -1;
    const char *ps = colon + 1;
    char *end = nullptr;
    errno = 0;
    unsigned long port = *ps >= '0' && *ps <= '9' ? strtoul(ps, &end, 10) : 0;
    if (!end || *end || errno || port > 65535 || (*ps == '+')) {
        ge_ds_cat(&t->err, "invalid port value");
        free(host);
        return -1;
    }
    /* Adresse littérale : « a.b.c.d » ou « [v6] ». */
    size_t hl = strlen(host);
    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)port)};
    if (inet_pton(AF_INET, host, &v4.sin_addr) == 1) {
        memcpy(&t->ad.a[0], &v4, sizeof v4);
        t->ad.l[0] = sizeof v4;
        t->ad.n = 1;
        free(host);
        return 0;
    }
    if (hl > 2 && host[0] == '[' && host[hl - 1] == ']') {
        host[hl - 1] = 0;
        if (inet_pton(AF_INET6, host + 1, &v6.sin6_addr) == 1) {
            memcpy(&t->ad.a[0], &v6, sizeof v6);
            t->ad.l[0] = sizeof v6;
            t->ad.n = 1;
            free(host);
            return 0;
        }
        host[hl - 1] = ']';
    }
    t->res = st_resolve_start(t->base, host, (uint16_t)port, CONNECT_TIMEOUT_S, tcp_resolu, t);
    free(host);
    if (!t->res) st_io_text(&t->err, ENOMEM);
    return t->res ? 0 : -1;
}

st_tcp_try *st_tcp_connect(struct event_base *base, const char *addr, st_tcp_cb cb, void *arg)
{
    st_tcp_try *t = calloc(1, sizeof *t);
    if (!t) return nullptr;
    t->base = base;
    t->cb = cb;
    t->arg = arg;
    t->defer = event_new(base, -1, 0, tcp_defer, t);
    t->delai = evtimer_new(base, tcp_delai, t);
    if (!t->defer || !t->delai) {
        tcp_free(t);
        return nullptr;
    }
    if (resolve(addr, t) != 0) t->ad.n = 0;
    if (!t->res) tcp_next(t);
    return t;
}

void st_tcp_cancel(st_tcp_try *t)
{
    if (t) tcp_free(t);
}

/* ---- NTRIP --------------------------------------------------------------------------------- */

void st_ntrip_err_free(st_ntrip_err *e)
{
    ge_ds_free(&e->text);
    ge_ds_free(&e->detail);
}

static void err_set(st_ntrip_err *e, st_ntrip_error k, const char *text)
{
    e->kind = k;
    ds_clear(&e->text);
    ge_ds_cat(&e->text, text);
}

static void err_bad(st_ntrip_err *e, const char *detail, size_t n)
{
    e->kind = ST_NTRIP_BAD_RESPONSE;
    ds_clear(&e->detail);
    ge_ds_catn(&e->detail, detail, n);
    ds_clear(&e->text);
    ge_ds_cat(&e->text, "réponse inattendue du caster : ");
    ge_ds_catn(&e->text, detail, n);
}

static void err_status(st_ntrip_err *e, unsigned status, const char *mount)
{
    switch (status) {
    case 401: err_set(e, ST_NTRIP_UNAUTHORIZED, "authentification refusée (401)"); return;
    case 404:
        err_set(e, ST_NTRIP_MOUNTPOINT_NOT_FOUND, "mountpoint inconnu ou inactif : le caster a renvoyé sa sourcetable");
        return;
    case 409: err_set(e, ST_NTRIP_CONFLICT, "point de montage déjà alimenté (409)"); return;
    default: {
        ge_ds d = {0};
        st_ds_printf(&d, "statut HTTP %u %s", status, mount);
        err_bad(e, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
    }
    }
}

bool st_ntrip_field_ok(const char *v)
{
    for (const unsigned char *p = (const unsigned char *)(v ? v : ""); *p; p++)
        if (*p < 0x20 || *p == 0x7f) return false;
    return true;
}

typedef enum { O_TCP, O_TLS, O_HEAD, O_DONE } o_state;

struct st_ntrip_conn {
    struct bufferevent *bev;
    bool chunked; /* client : corps par blocs ; source : envoi par blocs (v2) */
    bool source;
    uint8_t icy_sep;
    bool done;    /* bloc de taille nulle reçu */
    uint64_t remaining;
    bool eof;
    int err;
    void (*fn)(void *);
    void (*wfn)(void *);
    void *arg;
};

struct st_ntrip_open {
    struct event_base *base;
    st_ntrip_mode mode;
    char *host, *mount, *agent, *auth; /* auth : base64 de « user:pw » ou nullptr */
    char *password;
    uint16_t port;
    bool tls;
    SSL_CTX *ctx;
    st_tcp_try *tcp;
    struct bufferevent *bev;
    struct event *timer, *defer;
    o_state st;
    bool first_done, sourcetable, chunked, icy_pending;
    unsigned status;
    st_ntrip_err err;
    bool failed;
    st_ntrip_cb cb;
    void *arg;
};

static void open_free(st_ntrip_open *o)
{
    st_tcp_cancel(o->tcp);
    if (o->bev) bufferevent_free(o->bev);
    if (o->timer) event_free(o->timer);
    if (o->defer) event_free(o->defer);
    if (o->ctx) SSL_CTX_free(o->ctx);
    free(o->host);
    free(o->mount);
    free(o->agent);
    if (o->auth) OPENSSL_cleanse(o->auth, strlen(o->auth));
    free(o->auth);
    if (o->password) OPENSSL_cleanse(o->password, strlen(o->password));
    free(o->password);
    st_ntrip_err_free(&o->err);
    free(o);
}

void st_ntrip_open_cancel(st_ntrip_open *o)
{
    if (o) open_free(o);
}

/* Échec : rappel différé, puis libération. */
static void open_fail(st_ntrip_open *o)
{
    o->failed = true;
    if (o->timer) event_del(o->timer);
    if (o->bev) bufferevent_disable(o->bev, EV_READ | EV_WRITE);
    event_active(o->defer, EV_TIMEOUT, 0);
}

static void open_defer(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_ntrip_open *o = arg;
    st_ntrip_cb cb = o->cb;
    void *a = o->arg;
    if (o->failed) {
        st_ntrip_err e = o->err;
        o->err = (st_ntrip_err){0};
        open_free(o);
        cb(a, nullptr, &e);
        st_ntrip_err_free(&e);
        return;
    }
    st_ntrip_conn *c = calloc(1, sizeof *c);
    if (!c) {
        err_set(&o->err, ST_NTRIP_OTHER, "Cannot allocate memory (os error 12)");
        o->failed = true;
        open_defer(fd, what, arg);
        return;
    }
    c->bev = o->bev;
    o->bev = nullptr;
    c->source = o->mode == ST_NTRIP_SOURCE_V1 || o->mode == ST_NTRIP_SOURCE_V2;
    c->chunked = c->source ? o->mode == ST_NTRIP_SOURCE_V2 : o->chunked;
    c->icy_sep = (!c->source && o->icy_pending) ? 2 : 0;
    bufferevent_setcb(c->bev, nullptr, nullptr, nullptr, nullptr);
    open_free(o);
    cb(a, c, nullptr);
}

static void open_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_ntrip_open *o = arg;
    if (o->st == O_TLS) {
        err_set(&o->err, ST_NTRIP_OTHER, "délai dépassé (négociation TLS)");
    } else {
        err_set(&o->err, ST_NTRIP_OTHER, "délai dépassé (en-têtes)");
    }
    open_fail(o);
}

static void arm(st_ntrip_open *o, int s)
{
    struct timeval tv = {s, 0};
    event_add(o->timer, &tv);
}

/* Ligne de l'en-tête : 1 (ligne dans d), 0 (attendre), -1 (erreur posée). */
static int head_line(st_ntrip_open *o, struct evbuffer *in, bool eof, ge_ds *d)
{
    size_t len = evbuffer_get_length(in);
    struct evbuffer_ptr p = evbuffer_search(in, "\n", 1, nullptr);
    size_t take;
    if (p.pos >= 0 && (size_t)p.pos < MAX_LINE) {
        take = (size_t)p.pos + 1;
    } else if (len >= MAX_LINE) {
        err_bad(&o->err, "ligne de plus de 8192 octets", strlen("ligne de plus de 8192 octets"));
        return -1;
    } else if (eof) {
        if (!len) {
            const char *m = "connexion fermée par le caster";
            err_bad(&o->err, m, strlen(m));
            return -1;
        }
        take = len;
    } else {
        return 0;
    }
    uint8_t *b = malloc(take + 1);
    if (!b) {
        err_set(&o->err, ST_NTRIP_OTHER, "Cannot allocate memory (os error 12)");
        return -1;
    }
    (void)evbuffer_remove(in, b, take);
    ds_clear(d);
    st_utf8_lossy(d, b, take);
    free(b);
    while (d->len && (d->s[d->len - 1] == '\r' || d->s[d->len - 1] == '\n')) d->s[--d->len] = 0;
    return 1;
}

static bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

static void trim(const char **s, size_t *n)
{
    while (*n && is_ws(**s)) {
        (*s)++;
        (*n)--;
    }
    while (*n && is_ws((*s)[*n - 1])) (*n)--;
}

static void head_done(st_ntrip_open *o)
{
    event_del(o->timer);
    bool client = o->mode == ST_NTRIP_CLIENT_V1 || o->mode == ST_NTRIP_CLIENT_V2;
    if (o->sourcetable && (client || o->status == 200)) {
        err_set(&o->err, ST_NTRIP_MOUNTPOINT_NOT_FOUND,
                "mountpoint inconnu ou inactif : le caster a renvoyé sa sourcetable");
        open_fail(o);
        return;
    }
    if (o->status != 200) {
        err_status(&o->err, o->status, o->mount);
        open_fail(o);
        return;
    }
    o->st = O_DONE;
    bufferevent_setcb(o->bev, nullptr, nullptr, nullptr, nullptr);
    if (!client) bufferevent_disable(o->bev, EV_READ);
    event_active(o->defer, EV_TIMEOUT, 0);
}

static void head_read(st_ntrip_open *o, bool eof)
{
    struct evbuffer *in = bufferevent_get_input(o->bev);
    ge_ds l = {0};
    while (o->st == O_HEAD && !o->failed) {
        int r = head_line(o, in, eof, &l);
        if (r < 0) {
            open_fail(o);
            break;
        }
        if (r == 0) break;
        const char *s = l.s ? l.s : "";
        if (!o->first_done) {
            o->first_done = true;
            if (strncmp(s, "ICY 200", 7) == 0) {
                o->status = 200;
                uint8_t two[2];
                if (evbuffer_copyout(in, two, 2) == 2 && two[0] == '\r' && two[1] == '\n')
                    (void)evbuffer_drain(in, 2);
                else
                    o->icy_pending = true;
                head_done(o);
                break;
            }
            if (strncmp(s, "SOURCETABLE 200", 15) == 0) {
                o->status = 200;
                o->sourcetable = true;
                /* La ligne v1 suffit, même sans fin d'en-tête HTTP. */
                head_done(o);
                break;
            } else if (strncmp(s, "HTTP/1.", 7) == 0) {
                const char *rest = s + 7;
                size_t rl = l.len - 7;
                unsigned v = 0;
                bool ok = rl >= 5;
                /* `rest.get(2..5)` : bornes de caractère, puis `u16::from_str`. */
                if (ok && ((unsigned char)rest[2] & 0xc0) == 0x80) ok = false;
                if (ok && rl > 5 && ((unsigned char)rest[5] & 0xc0) == 0x80) ok = false;
                if (ok) {
                    size_t k = 2;
                    if (rest[k] == '+') k++;
                    if (k == 5) ok = false;
                    for (; ok && k < 5; k++) {
                        if (rest[k] < '0' || rest[k] > '9')
                            ok = false;
                        else
                            v = v * 10 + (unsigned)(rest[k] - '0');
                    }
                }
                o->status = ok ? v : 0;
            } else if (strncmp(s, "ERROR - Bad Password", 20) == 0 || st_ntrip_response_code(s) == 401) {
                err_set(&o->err, ST_NTRIP_UNAUTHORIZED, "authentification refusée (401)");
                open_fail(o);
                break;
            } else if (strncmp(s, "ERROR - Mount Point Taken", 25) == 0) {
                err_set(&o->err, ST_NTRIP_CONFLICT, "point de montage déjà alimenté (409)");
                open_fail(o);
                break;
            } else {
                err_bad(&o->err, s, l.len);
                open_fail(o);
                break;
            }
            continue;
        }
        if (!l.len) {
            head_done(o);
            break;
        }
        const char *c = memchr(s, ':', l.len);
        if (!c) continue;
        const char *k = s, *v = c + 1;
        size_t kn = (size_t)(c - s), vn = l.len - kn - 1;
        trim(&k, &kn);
        trim(&v, &vn);
        if (kn == 17 && strncasecmp(k, "transfer-encoding", 17) == 0)
            o->chunked = vn == 7 && strncasecmp(v, "chunked", 7) == 0;
        else if (kn == 12 && strncasecmp(k, "content-type", 12) == 0) {
            for (size_t i = 0; i + 11 <= vn; i++)
                if (strncasecmp(v + i, "sourcetable", 11) == 0) {
                    o->sourcetable = true;
                    break;
                }
        }
    }
    ge_ds_free(&l);
}

static void o_read(struct bufferevent *bev, void *arg)
{
    (void)bev;
    head_read(arg, false);
}

static void tls_text(ge_ds *d, struct bufferevent *bev)
{
    SSL *s = bufferevent_openssl_get_ssl(bev);
    long v = s ? SSL_get_verify_result(s) : X509_V_OK;
    unsigned long e = bufferevent_get_openssl_error(bev);
    while (bufferevent_get_openssl_error(bev)) {
    }
    if (v != X509_V_OK) {
        switch (v) {
        case X509_V_ERR_HOSTNAME_MISMATCH:
        case X509_V_ERR_IP_ADDRESS_MISMATCH: ge_ds_cat(d, "invalid peer certificate: NotValidForName"); return;
        case X509_V_ERR_CERT_HAS_EXPIRED: ge_ds_cat(d, "invalid peer certificate: Expired"); return;
        case X509_V_ERR_CERT_NOT_YET_VALID: ge_ds_cat(d, "invalid peer certificate: NotValidYet"); return;
        case X509_V_ERR_CERT_REVOKED: ge_ds_cat(d, "invalid peer certificate: Revoked"); return;
        default: ge_ds_cat(d, "invalid peer certificate: UnknownIssuer"); return;
        }
    }
    if (e) {
        char b[256];
        ERR_error_string_n(e, b, sizeof b);
        ge_ds_cat(d, b);
        return;
    }
    int se = EVUTIL_SOCKET_ERROR();
    if (se)
        st_io_text(d, se);
    else
        ge_ds_cat(d, "tls handshake eof");
}

static void o_event(struct bufferevent *bev, short what, void *arg)
{
    st_ntrip_open *o = arg;
    if (o->st == O_TLS) {
        if (what & BEV_EVENT_CONNECTED) {
            o->st = O_HEAD;
            event_del(o->timer);
            arm(o, HEADER_TIMEOUT_S);
            return;
        }
        ge_ds t = {0};
        ge_ds_cat(&t, "TLS : ");
        tls_text(&t, bev);
        err_set(&o->err, ST_NTRIP_OTHER, t.s ? t.s : "");
        ge_ds_free(&t);
        open_fail(o);
        return;
    }
    if (what & BEV_EVENT_EOF) {
        head_read(o, true);
        return;
    }
    if (what & BEV_EVENT_ERROR) {
        int e = EVUTIL_SOCKET_ERROR();
        ge_ds t = {0};
        st_io_text(&t, e ? e : EIO);
        err_set(&o->err, ST_NTRIP_OTHER, t.s ? t.s : "");
        ge_ds_free(&t);
        open_fail(o);
    }
}

static void send_request(st_ntrip_open *o)
{
    ge_ds r = {0};
    switch (o->mode) {
    case ST_NTRIP_CLIENT_V1:
    case ST_NTRIP_CLIENT_V2:
        st_ds_printf(&r, "GET /%s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\n", o->mount, o->host, o->agent);
        if (o->mode == ST_NTRIP_CLIENT_V2) ge_ds_cat(&r, "Ntrip-Version: Ntrip/2.0\r\nConnection: close\r\n");
        if (o->auth) st_ds_printf(&r, "Authorization: Basic %s\r\n", o->auth);
        ge_ds_cat(&r, "\r\n");
        break;
    case ST_NTRIP_SOURCE_V2:
        st_ds_printf(&r,
                     "POST /%s HTTP/1.1\r\nHost: %s\r\nNtrip-Version: Ntrip/2.0\r\nUser-Agent: %s\r\nAuthorization: "
                     "Basic %s\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n",
                     o->mount, o->host, o->agent, o->auth);
        break;
    case ST_NTRIP_SOURCE_V1:
        st_ds_printf(&r, "SOURCE %s /%s\r\nSource-Agent: %s\r\n\r\n", o->password ? o->password : "", o->mount,
                     o->agent);
        break;
    }
    if (r.oom || bufferevent_write(o->bev, r.s, r.len) != 0) {
        err_set(&o->err, ST_NTRIP_OTHER, "Cannot allocate memory (os error 12)");
        open_fail(o);
    }
    if (r.s) OPENSSL_cleanse(r.s, r.len);
    ge_ds_free(&r);
}

/* `ServerName::try_from(host)` : adresse IP ou nom DNS valable. */
static bool server_name_ok(const char *h)
{
    unsigned char b[16];
    if (inet_pton(AF_INET, h, b) == 1 || inet_pton(AF_INET6, h, b) == 1) return true;
    size_t n = strlen(h);
    if (!n || n > 253) return false;
    size_t lab = 0;
    for (size_t i = 0; i <= n; i++) {
        char c = h[i];
        if (i == n || c == '.') {
            if (!lab || lab > 63) return i == n && c == 0 && h[n - 1] == '.' && n > 1 && lab == 0;
            if (h[i - 1] == '-') return false;
            lab = 0;
            continue;
        }
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok || (lab == 0 && c == '-')) return false;
        lab++;
    }
    return true;
}

static void o_tcp(void *arg, struct bufferevent *bev, const char *err)
{
    st_ntrip_open *o = arg;
    o->tcp = nullptr;
    if (!bev && !err) {
        err_set(&o->err, ST_NTRIP_OTHER, "délai dépassé (connexion)");
        open_fail(o);
        return;
    }
    if (!bev) {
        ge_ds t = {0};
        st_ds_printf(&t, "connexion impossible à %s:%u : %s", o->host, (unsigned)o->port, err);
        err_set(&o->err, ST_NTRIP_OTHER, t.s ? t.s : "");
        ge_ds_free(&t);
        open_fail(o);
        return;
    }
    if (o->tls && !o->ctx) {
        bufferevent_free(bev);
        open_fail(o);
        return;
    }
    if (o->tls) {
        if (!server_name_ok(o->host)) {
            bufferevent_free(bev);
            ge_ds t = {0};
            st_ds_printf(&t, "TLS : nom de caster invalide : %s", o->host);
            err_set(&o->err, ST_NTRIP_OTHER, t.s ? t.s : "");
            ge_ds_free(&t);
            open_fail(o);
            return;
        }
        SSL *s = SSL_new(o->ctx);
        if (s) {
            X509_VERIFY_PARAM *vp = SSL_get0_param(s);
            unsigned char b[16];
            if (inet_pton(AF_INET, o->host, b) == 1 || inet_pton(AF_INET6, o->host, b) == 1) {
                (void)X509_VERIFY_PARAM_set1_ip_asc(vp, o->host);
            } else {
                (void)SSL_set_tlsext_host_name(s, o->host);
                (void)X509_VERIFY_PARAM_set1_host(vp, o->host, 0);
            }
        }
        struct bufferevent *t = s ? bufferevent_openssl_filter_new(o->base, bev, s, BUFFEREVENT_SSL_CONNECTING,
                                                                   BEV_OPT_CLOSE_ON_FREE)
                                  : nullptr;
        if (!t) {
            if (s) SSL_free(s);
            bufferevent_free(bev);
            err_set(&o->err, ST_NTRIP_OTHER, "TLS : Cannot allocate memory (os error 12)");
            open_fail(o);
            return;
        }
        o->bev = t;
        o->st = O_TLS;
        arm(o, CONNECT_TIMEOUT_S);
    } else {
        o->bev = bev;
        o->st = O_HEAD;
        arm(o, HEADER_TIMEOUT_S);
    }
    if (o->mode == ST_NTRIP_SOURCE_V2 && !o->auth) {
        err_set(&o->err, ST_NTRIP_UNAUTHORIZED, "authentification refusée (401)");
        open_fail(o);
        return;
    }
    bufferevent_setcb(o->bev, o_read, nullptr, o_event, o);
    bufferevent_enable(o->bev, EV_READ | EV_WRITE);
    send_request(o);
}

static char *b64(const char *s)
{
    size_t n = strlen(s);
    char *o = malloc(4 * ((n + 2) / 3) + 1);
    if (!o) return nullptr;
    (void)EVP_EncodeBlock((unsigned char *)o, (const unsigned char *)s, (int)n);
    return o;
}

/* Configuration TLS : autorités du système, plus l'AC privée. -1 et texte si refusée. */
static SSL_CTX *tls_ctx(const st_ntrip_ep *ep, st_ntrip_err *e)
{
    SSL_CTX *c = SSL_CTX_new(TLS_client_method());
    if (!c) {
        err_set(e, ST_NTRIP_OTHER, "TLS : Cannot allocate memory (os error 12)");
        return nullptr;
    }
    (void)SSL_CTX_set_min_proto_version(c, TLS1_2_VERSION);
    SSL_CTX_set_verify(c, SSL_VERIFY_PEER, nullptr);
    if (SSL_CTX_set_default_verify_paths(c) != 1) ERR_clear_error();
    if (ep->ca_pem) {
        X509_STORE *st = SSL_CTX_get_cert_store(c);
        BIO *b = BIO_new_mem_buf(ep->ca_pem, (int)ep->ca_len);
        size_t added = 0;
        X509 *x;
        while (b && (x = PEM_read_bio_X509(b, nullptr, nullptr, nullptr)) != nullptr) {
            if (X509_STORE_add_cert(st, x) == 1) added++;
            X509_free(x);
        }
        BIO_free(b);
        ERR_clear_error();
        if (!added) {
            err_set(e, ST_NTRIP_OTHER, "TLS : aucun certificat dans l'AC fournie");
            SSL_CTX_free(c);
            return nullptr;
        }
    }
    return c;
}

st_ntrip_open *st_ntrip_connect(struct event_base *base, const st_ntrip_ep *ep, const char *mountpoint,
                                st_ntrip_mode mode, st_ntrip_cb cb, void *arg)
{
    st_ntrip_open *o = calloc(1, sizeof *o);
    if (!o) return nullptr;
    o->base = base;
    o->mode = mode;
    o->cb = cb;
    o->arg = arg;
    o->port = ep->port;
    o->tls = ep->tls;
    o->host = st_strdup(ep->host);
    o->mount = st_strdup(mountpoint);
    o->agent = st_strdup(ep->agent ? ep->agent : "NTRIP RtkcHub/" ST_VERSION);
    o->timer = evtimer_new(base, open_timeout, o);
    o->defer = event_new(base, -1, 0, open_defer, o);
    if (!o->host || !o->mount || !o->agent || !o->timer || !o->defer) {
        open_free(o);
        return nullptr;
    }
    if (ep->password) {
        o->password = st_strdup(ep->password);
        size_t ul = ep->user ? strlen(ep->user) : 0, pl = strlen(ep->password);
        char *up = malloc(ul + pl + 2);
        if (!o->password || !up) {
            free(up);
            open_free(o);
            return nullptr;
        }
        memcpy(up, ep->user ? ep->user : "", ul);
        up[ul] = ':';
        memcpy(up + ul + 1, ep->password, pl + 1);
        o->auth = b64(up);
        OPENSSL_cleanse(up, ul + pl + 1);
        free(up);
        if (!o->auth) {
            open_free(o);
            return nullptr;
        }
    }
    /* `check_request` */
    static const char *const what[] = {"le point de montage", "le nom du caster", "l'agent", "l'identifiant",
                                       "le mot de passe"};
    const char *vals[] = {mountpoint, ep->host, o->agent, ep->user ? ep->user : "", ep->password ? ep->password : ""};
    for (size_t i = 0; i < 5; i++)
        if (!st_ntrip_field_ok(vals[i])) {
            ge_ds t = {0};
            st_ds_printf(&t, "requête refusée : %s contient un caractère interdit (fin de ligne, contrôle)", what[i]);
            err_set(&o->err, ST_NTRIP_OTHER, t.s ? t.s : "");
            ge_ds_free(&t);
            open_fail(o);
            return o;
        }
    /* L'AC est lue ici ; son refus est rendu une fois la connexion TCP faite, comme le Rust. */
    if (ep->tls) o->ctx = tls_ctx(ep, &o->err);
    char addr[600];
    snprintf(addr, sizeof addr, "%s:%u", ep->host, (unsigned)ep->port);
    o->st = O_TCP;
    o->tcp = st_tcp_connect(base, addr, o_tcp, o);
    if (!o->tcp) {
        open_free(o);
        return nullptr;
    }
    return o;
}

/* ---- connexion établie ------------------------------------------------------------------- */

struct bufferevent *st_ntrip_conn_bev(st_ntrip_conn *c) { return c->bev; }

void st_ntrip_conn_free(st_ntrip_conn *c)
{
    if (!c) return;
    if (c->bev) bufferevent_free(c->bev);
    free(c);
}

int st_ntrip_conn_read(st_ntrip_conn *c, uint8_t *buf, size_t cap, size_t *got, st_ntrip_err *e)
{
    struct evbuffer *in = bufferevent_get_input(c->bev);
    *got = 0;
    while (c->icy_sep > 0) {
        uint8_t b;
        if (evbuffer_copyout(in, &b, 1) != 1) goto empty;
        if (b == (c->icy_sep == 2 ? '\r' : '\n')) {
            (void)evbuffer_drain(in, 1);
            c->icy_sep--;
        } else {
            c->icy_sep = 0;
        }
    }
    if (!c->chunked) {
        size_t n = evbuffer_get_length(in);
        if (!n) goto empty;
        *got = (size_t)evbuffer_remove(in, buf, n < cap ? n : cap);
        return 1;
    }
    for (;;) {
        if (c->done) return -1;
        if (c->remaining == 0) {
            size_t len = evbuffer_get_length(in);
            struct evbuffer_ptr p = evbuffer_search(in, "\n", 1, nullptr);
            size_t take;
            if (p.pos >= 0) {
                take = (size_t)p.pos + 1;
                if (take > 1024) goto long_line;
            } else if (len > 1024) {
                goto long_line;
            } else if (c->eof || c->err) {
                if (!len) goto empty;
                take = len;
            } else {
                return 0;
            }
            char raw[1025];
            (void)evbuffer_remove(in, raw, take);
            ge_ds l = {0};
            st_utf8_lossy(&l, raw, take);
            const char *s = l.s ? l.s : "";
            size_t n = l.len;
            while (n && (s[n - 1] == '\r' || s[n - 1] == '\n')) n--;
            trim(&s, &n);
            if (!n) {
                ge_ds_free(&l);
                continue;
            }
            size_t hn = 0;
            while (hn < n && s[hn] != ';') hn++;
            size_t k = 0;
            uint64_t v = 0;
            bool ok = hn > 0;
            if (ok && s[0] == '+') k = 1;
            if (k == hn) ok = false;
            for (; ok && k < hn; k++) {
                int d = s[k] >= '0' && s[k] <= '9' ? s[k] - '0'
                        : s[k] >= 'a' && s[k] <= 'f' ? s[k] - 'a' + 10
                        : s[k] >= 'A' && s[k] <= 'F' ? s[k] - 'A' + 10
                                                     : -1;
                if (d < 0 || v > (UINT64_MAX >> 4))
                    ok = false;
                else
                    v = v * 16 + (uint64_t)d;
            }
            if (!ok) {
                ge_ds t = {0};
                ge_ds_cat(&t, "taille de bloc invalide : ");
                ge_ds_catn(&t, s, n);
                err_bad(e, t.s ? t.s : "", t.len);
                ge_ds_free(&t);
                ge_ds_free(&l);
                return -2;
            }
            ge_ds_free(&l);
            c->remaining = v;
            if (!v) {
                c->done = true;
                return -1;
            }
        }
        size_t n = evbuffer_get_length(in);
        if (!n) goto empty;
        size_t want = cap < c->remaining ? cap : (size_t)c->remaining;
        if (n < want) want = n;
        *got = (size_t)evbuffer_remove(in, buf, want);
        c->remaining -= *got;
        return 1;
    }
long_line:
    err_bad(e, "ligne de plus de 1024 octets", strlen("ligne de plus de 1024 octets"));
    return -2;
empty:
    if (c->err) {
        ge_ds t = {0};
        st_io_text(&t, c->err);
        err_set(e, ST_NTRIP_OTHER, t.s ? t.s : "");
        ge_ds_free(&t);
        return -2;
    }
    return c->eof ? -1 : 0;
}

bool st_ntrip_conn_send(st_ntrip_conn *c, const uint8_t *p, size_t n)
{
    if (!c->chunked) return bufferevent_write(c->bev, p, n) == 0;
    if (!n) return true;
    char h[24];
    int hl = snprintf(h, sizeof h, "%zx\r\n", n);
    return bufferevent_write(c->bev, h, (size_t)hl) == 0 && bufferevent_write(c->bev, p, n) == 0 &&
           bufferevent_write(c->bev, "\r\n", 2) == 0;
}

static void c_read(struct bufferevent *bev, void *arg)
{
    (void)bev;
    st_ntrip_conn *c = arg;
    if (c->fn) c->fn(c->arg);
}

static void c_write(struct bufferevent *bev, void *arg)
{
    (void)bev;
    st_ntrip_conn *c = arg;
    if (c->wfn) c->wfn(c->arg);
}

static void c_event(struct bufferevent *bev, short what, void *arg)
{
    (void)bev;
    st_ntrip_conn *c = arg;
    if (what & BEV_EVENT_EOF) c->eof = true;
    if (what & BEV_EVENT_ERROR) {
        int e = EVUTIL_SOCKET_ERROR();
        c->err = e ? e : EIO;
    }
    if (c->fn) c->fn(c->arg);
}

void st_ntrip_conn_watch(st_ntrip_conn *c, void (*fn)(void *), void (*wfn)(void *), void *arg)
{
    c->fn = fn;
    c->wfn = wfn;
    c->arg = arg;
    bufferevent_setcb(c->bev, c_read, c_write, c_event, c);
    bufferevent_enable(c->bev, c->source ? EV_WRITE : EV_READ | EV_WRITE);
}

bool st_ntrip_conn_failed(const st_ntrip_conn *c, int *err)
{
    *err = c->err;
    return c->err != 0 || c->eof;
}
