/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Clients réseau des alertes : POST HTTP comme reqwest, envoi SMTP comme lettre (lot A,
 * tranche 2). Voir st_netc.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_version.h"
#include "station/st_provenance.h"
#include "station/st_netc.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/bufferevent_ssl.h>
#include <event2/dns.h>
#include <event2/util.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_resolve.h"
#include "station/st_uiauth.h"
#include "station/st_url.h"
#include "../../station/src/st_util.h"

#define CONNECT_TIMEOUT_S 10
#define TOTAL_TIMEOUT_S 20
#define SMTP_TIMEOUT_S 20
/* Audit ST-12 : durée totale d'un envoi de courriel (connexion, échange, fermeture), comme
 * `MAIL_TOTAL` de notify.rs. Sans elle, un serveur muet, ou qui répond au compte-gouttes sans jamais
 * finir, bloquait l'envoi et toute la file des alertes derrière lui. Réduite par les essais. */
static unsigned smtp_total_s = 60;
/* Agent HTTP : nouveau nom dans le programme unique (décision du 17/12/2026), ancien nom de l'oracle ailleurs. */
#define USER_AGENT st_prov_texte("RtkcStation/" ST_VERSION, "RTKCStation/" ST_VERSION)

/* ---- TLS --------------------------------------------------------------------------------- */

static SSL_CTX *g_ctx;

static SSL_CTX *tls_ctx(void)
{
    if (g_ctx) return g_ctx;
    SSL_CTX *c = SSL_CTX_new(TLS_client_method());
    if (!c) return nullptr;
    (void)SSL_CTX_set_min_proto_version(c, TLS1_2_VERSION);
    SSL_CTX_set_verify(c, SSL_VERIFY_PEER, nullptr);
    if (SSL_CTX_set_default_verify_paths(c) != 1) ERR_clear_error();
    g_ctx = c;
    return c;
}

void *st_netc_insecure_new(void)
{
    SSL_CTX *c = SSL_CTX_new(TLS_client_method());
    if (!c) return nullptr;
    (void)SSL_CTX_set_min_proto_version(c, TLS1_2_VERSION);
    SSL_CTX_set_verify(c, SSL_VERIFY_NONE, nullptr);
    return c;
}

void *st_netc_ca_new(const char *pem, size_t n, size_t *ncerts)
{
    *ncerts = 0;
    SSL_CTX *c = SSL_CTX_new(TLS_client_method());
    if (!c) return nullptr;
    (void)SSL_CTX_set_min_proto_version(c, TLS1_2_VERSION);
    SSL_CTX_set_verify(c, SSL_VERIFY_PEER, nullptr);
    X509_STORE *st = SSL_CTX_get_cert_store(c);
    BIO *b = BIO_new_mem_buf(pem, (int)n);
    if (b) {
        X509 *x;
        while ((x = PEM_read_bio_X509(b, nullptr, nullptr, nullptr)) != nullptr) {
            if (X509_STORE_add_cert(st, x) == 1) (*ncerts)++;
            X509_free(x);
        }
        BIO_free(b);
    }
    ERR_clear_error();
    return c;
}

void st_netc_ca_free(void *ctx)
{
    if (ctx) SSL_CTX_free(ctx);
}

void st_netc_cleanup(void)
{
    if (g_ctx) SSL_CTX_free(g_ctx);
    g_ctx = nullptr;
}

static bool is_ip(const char *h)
{
    unsigned char b[16];
    return inet_pton(AF_INET, h, b) == 1 || inet_pton(AF_INET6, h, b) == 1;
}

/* SSL pour `host` : SNI (nom seulement), vérification du nom ou de l'adresse. */
static SSL *tls_new(const char *host, bool http, SSL_CTX *own)
{
    SSL_CTX *c = own ? own : tls_ctx();
    SSL *s = c ? SSL_new(c) : nullptr;
    if (!s) return nullptr;
    X509_VERIFY_PARAM *vp = SSL_get0_param(s);
    if (is_ip(host)) {
        (void)X509_VERIFY_PARAM_set1_ip_asc(vp, host);
    } else {
        (void)SSL_set_tlsext_host_name(s, host);
        (void)X509_VERIFY_PARAM_set1_host(vp, host, 0);
    }
    if (http) {
        static const unsigned char alpn[] = {8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
        (void)SSL_set_alpn_protos(s, alpn, sizeof alpn);
    }
    return s;
}

/* Texte rustls d'un échec de la poignée de main TLS. */
/* Catégorie rustls d'un refus de certificat (st_http_result.cert). */
static int cert_category(struct bufferevent *bev)
{
    SSL *s = bufferevent_openssl_get_ssl(bev);
    long v = s ? SSL_get_verify_result(s) : X509_V_OK;
    switch (v) {
    case X509_V_OK: return 0;
    case X509_V_ERR_HOSTNAME_MISMATCH:
    case X509_V_ERR_IP_ADDRESS_MISMATCH: return 2;
    case X509_V_ERR_CERT_HAS_EXPIRED: return 3;
    case X509_V_ERR_CERT_NOT_YET_VALID: return 4;
    case X509_V_ERR_CERT_REVOKED: return 5;
    default: return 1;
    }
}

static void tls_error_text(ge_ds *d, struct bufferevent *bev)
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
        st_ds_printf(d, "tls: %s", b);
        return;
    }
    int se = EVUTIL_SOCKET_ERROR();
    if (se)
        st_ds_printf(d, "%s (os error %d)", strerror(se), se);
    else
        ge_ds_cat(d, "tls handshake eof");
}

static void io_text(ge_ds *d, int e) { st_ds_printf(d, "%s (os error %d)", strerror(e), e); }

/* ---- appels en cours (abandonnés à l'arrêt) ---------------------------------------------- */

typedef struct live {
    struct live *prev, *next;
    void (*abort)(struct live *);
} live;

static live g_live = {&g_live, &g_live, nullptr};

static void live_add(live *l, void (*ab)(live *))
{
    l->abort = ab;
    l->next = g_live.next;
    l->prev = &g_live;
    g_live.next->prev = l;
    g_live.next = l;
}

static void live_del(live *l)
{
    if (!l->next || l->next == l) return;
    l->prev->next = l->next;
    l->next->prev = l->prev;
    l->next = l->prev = l;
}

void st_netc_abort_all(void)
{
    while (g_live.next != &g_live) {
        live *l = g_live.next;
        live_del(l);
        l->abort(l);
    }
}

/* ---- HTTP ------------------------------------------------------------------------------- */

typedef enum { H_CONNECT, H_TLS, H_SENT, H_BODY, H_DONE } h_state;

typedef struct {
    live lv; /* premier membre */
    struct event_base *base;
    struct bufferevent *bev;
    struct event *total, *conn_t, *defer;
    st_url u;
    char *host; /* hôte pour la connexion (sans crochets) */
    uint16_t port;
    bool tls;
    st_resolve *res;
    st_addrs ad;
    size_t ai;
    ge_ds req;
    h_state st;
    st_http_cb cb;
    void *ctx;
    st_http_result r;
    SSL_CTX *ctx_own;   /* racines données (nullptr : magasin du système) */
    unsigned timeout_s, idle_s;
    int64_t fin_ms;     /* échéance du délai total (horloge monotone) */
    size_t limit;       /* 0 : début du corps des réponses refusées ; sinon corps entier borné */
    size_t streamed;
    bool (*sink)(void *,const uint8_t *,size_t);
    void *sink_arg;
    /* corps */
    int framing; /* 0 fin de connexion, 1 longueur, 2 morceaux, 3 aucun */
    uint64_t remain;
    int chunk_st; /* 0 taille, 1 données, 2 CRLF après données, 3 fin (en-têtes de fin) */
    int last_err;
    struct bufferevent *brut;         /* débit borné : liaison TCP, sous le TLS éventuel */
    struct ev_token_bucket_cfg *debit; /* nullptr : sans limite */
    void **appel;
} hcall;

/* Ferme la liaison. La limite de débit est retirée d'abord : son minuteur ne doit pas lui survivre. */
static void h_fermer(hcall *c)
{
    if (!c->bev) return;
    if (c->brut) (void)bufferevent_set_rate_limit(c->brut, nullptr);
    c->brut = nullptr;
    bufferevent_free(c->bev);
    c->bev = nullptr;
}

static void h_free(hcall *c)
{
    if (c->appel) *c->appel = nullptr;
    live_del(&c->lv);
    st_resolve_cancel(c->res);
    h_fermer(c);
    if (c->debit) ev_token_bucket_cfg_free(c->debit);
    if (c->total) event_free(c->total);
    if (c->conn_t) event_free(c->conn_t);
    if (c->defer) event_free(c->defer);
    st_url_free(&c->u);
    free(c->host);
    ge_ds_free(&c->req);
    st_http_result_free(&c->r);
    free(c);
}

void st_http_result_free(st_http_result *r)
{
    free(r->peer_der);
    free(r->content_range);
    free(r->location);
    free(r->last_modified);
    free(r->content_type);
    free(r->retry_after_texte);
    free(r->url);
    ge_ds_free(&r->chain);
    ge_ds_free(&r->body);
    *r = (st_http_result){0};
}

/* Fin : rappel et libération différés (jamais depuis un rappel en cours). */
static void h_finish(hcall *c)
{
    if (c->st == H_DONE) return;
    c->st = H_DONE;
    st_resolve_cancel(c->res);
    c->res = nullptr;
    h_fermer(c);
    event_del(c->total);
    event_del(c->conn_t);
    event_active(c->defer, 0, 0);
}

static void h_fail(hcall *c, const char *chain)
{
    c->r.kind = ST_HTTP_REQUEST;
    ge_ds_cat(&c->r.chain, chain);
    h_finish(c);
}

static void h_defer_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    hcall *c = arg;
    if (c->appel) *c->appel = nullptr;
    c->appel = nullptr;
    c->cb(c->ctx, &c->r);
    h_free(c);
}

static void h_total_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    hcall *c = arg;
    c->r.timed_out = true;
    if (c->st == H_BODY) {
        c->r.body_ok = false;
        h_finish(c);
        return;
    }
    h_fail(c, "operation timed out");
}

static void h_try_connect(hcall *c);
static void h_event(struct bufferevent *bev, short what, void *arg);
static void h_read(struct bufferevent *bev, void *arg);

static void h_conn_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    hcall *c = arg;
    h_fermer(c);
    c->last_err = -1;
    c->ai++;
    h_try_connect(c);
}

static void h_send(hcall *c)
{
    c->st = H_SENT;
    c->r.partie = true;
    bufferevent_setcb(c->bev, h_read, nullptr, h_event, c);
    (void)bufferevent_write(c->bev, c->req.s, c->req.len);
    (void)bufferevent_enable(c->bev, EV_READ | EV_WRITE);
}

static void h_event(struct bufferevent *bev, short what, void *arg)
{
    hcall *c = arg;
    if (c->st == H_CONNECT) {
        if (what & BEV_EVENT_CONNECTED) {
            if (c->conn_t) event_del(c->conn_t);
            if (c->tls) {
                SSL *s = tls_new(c->host, true, c->ctx_own);
                struct bufferevent *f =
                    s ? bufferevent_openssl_filter_new(c->base, bev, s, BUFFEREVENT_SSL_CONNECTING,
                                                       BEV_OPT_CLOSE_ON_FREE)
                      : nullptr;
                if (!f) {
                    if (s) SSL_free(s);
                    h_fail(c, "client error (Connect): tls: mémoire épuisée");
                    return;
                }
                c->bev = f;
                c->st = H_TLS;
                bufferevent_setcb(f, nullptr, nullptr, h_event, c);
                (void)bufferevent_enable(f, EV_READ | EV_WRITE);
                return;
            }
            h_send(c);
            return;
        }
        c->last_err = EVUTIL_SOCKET_ERROR();
        h_fermer(c);
        c->ai++;
        h_try_connect(c);
        return;
    }
    if (c->st == H_TLS) {
        if (what & BEV_EVENT_CONNECTED) {
            /* certificat du serveur (`TlsInfo::peer_certificate`) */
            SSL *ssl = bufferevent_openssl_get_ssl(bev);
            X509 *x = ssl ? SSL_get1_peer_certificate(ssl) : nullptr;
            if (x) {
                int dn = i2d_X509(x, nullptr);
                unsigned char *d = dn > 0 ? malloc((size_t)dn) : nullptr;
                unsigned char *q = d;
                if (d && i2d_X509(x, &q) == dn) {
                    free(c->r.peer_der);
                    c->r.peer_der = d;
                    c->r.peer_der_n = (size_t)dn;
                } else {
                    free(d);
                }
                X509_free(x);
            }
            h_send(c);
            return;
        }
        ge_ds t = {0};
        ge_ds_cat(&t, "client error (Connect): ");
        c->r.cert = cert_category(bev);
        tls_error_text(&t, bev);
        h_fail(c, t.s ? t.s : "");
        ge_ds_free(&t);
        return;
    }
    if (what & (BEV_EVENT_EOF | BEV_EVENT_ERROR)) {
        int e = EVUTIL_SOCKET_ERROR();
        /* données arrivées avec la fin : les lire d'abord */
        h_read(bev, c);
        if (c->st == H_DONE) return;
        if (c->st == H_BODY) {
            c->r.body_ok = c->framing == 0 && !(what & BEV_EVENT_ERROR);
            h_finish(c);
            return;
        }
        if ((what & BEV_EVENT_ERROR) && e) {
            ge_ds t = {0};
            ge_ds_cat(&t, "client error (SendRequest): connection error: ");
            io_text(&t, e);
            h_fail(c, t.s ? t.s : "");
            ge_ds_free(&t);
            return;
        }
        h_fail(c, "client error (SendRequest): connection closed before message completed");
    }
}

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void h_try_connect(hcall *c)
{
    if (c->ai >= c->ad.n) {
        ge_ds t = {0};
        ge_ds_cat(&t, "client error (Connect): tcp connect error: ");
        if (c->last_err == -1)
            ge_ds_cat(&t, "deadline has elapsed");
        else
            io_text(&t, c->last_err ? c->last_err : ECONNREFUSED);
        h_fail(c, t.s ? t.s : "");
        ge_ds_free(&t);
        return;
    }
    c->bev = bufferevent_socket_new(c->base, -1, BEV_OPT_CLOSE_ON_FREE);
    if (!c->bev) {
        h_fail(c, "client error (Connect): tcp open error: mémoire épuisée");
        return;
    }
    if (c->debit) {
        if (bufferevent_set_rate_limit(c->bev, c->debit) != 0) {
            h_fail(c, "client error (Connect): tcp open error: mémoire épuisée");
            return;
        }
        c->brut = c->bev;
    }
    bufferevent_setcb(c->bev, nullptr, nullptr, h_event, c);
    c->st = H_CONNECT;
    /* Délai partagé entre les adresses, comme hyper (`connect_timeout`), dans ce qui reste du total. */
    int64_t reste = c->fin_ms - mono_ms();
    struct timeval tv = st_addrs_delai(&c->ad, c->ai, CONNECT_TIMEOUT_S, reste > 0 ? reste : 0);
    if (c->conn_t) event_add(c->conn_t, &tv);
    if (bufferevent_socket_connect(c->bev, (struct sockaddr *)&c->ad.a[c->ai], (int)c->ad.l[c->ai]) != 0) {
        c->last_err = EVUTIL_SOCKET_ERROR();
        h_fermer(c);
        c->ai++;
        h_try_connect(c);
    }
}

static void h_resolu(void *arg, const st_addrs *a, const char *err)
{
    hcall *c = arg;
    c->res = nullptr;
    if (a) {
        c->ad = *a;
        h_try_connect(c);
        return;
    }
    ge_ds t = {0};
    ge_ds_cat(&t, "client error (Connect): ");
    /* `connect_timeout` de reqwest couvre aussi la résolution. */
    if (err) st_ds_printf(&t, "dns error: %s", err);
    else ge_ds_cat(&t, "operation timed out");
    h_fail(c, t.s ? t.s : "");
    ge_ds_free(&t);
}

/* ---- lecture de la réponse (httparse + hyper) ------------------------------------------- */

static bool tchar(uint8_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c && strchr("!#$%&'*+-.^_`|~", c));
}

static bool vchar_or_obs(uint8_t c) { return c == '\t' || c == ' ' || (c > 0x20 && c != 0x7f); }

/* Fin d'une ligne en i (CRLF ou LF) : position après, ou 0 si absente ; *e = fin du contenu. */
static size_t line_end(const uint8_t *p, size_t n, size_t i, size_t *e)
{
    for (size_t k = i; k < n; k++) {
        if (p[k] == '\n') {
            *e = k > i && p[k - 1] == '\r' ? k - 1 : k;
            return k + 1;
        }
    }
    return 0;
}

#define HEAD_MAX (8192u + 4096u * 100u)

/* Analyse de la tête : 1 complète (consommée), 0 incomplète, -1 erreur (chain). */
static int h_head(hcall *c, struct evbuffer *in)
{
    size_t n = evbuffer_get_length(in);
    if (!n) return 0;
    size_t want = n < HEAD_MAX + 1 ? n : HEAD_MAX + 1;
    const uint8_t *p = evbuffer_pullup(in, (ev_ssize_t)want);
    if (!p) return 0;
    n = want;
    /* fin de la tête : ligne vide */
    size_t i = 0, e, nx, end = 0;
    for (;;) {
        nx = line_end(p, n, i, &e);
        if (!nx) break;
        if (e == i) {
            end = nx;
            break;
        }
        i = nx;
    }
    /* contrôles possibles dès la ligne d'état (httparse lit au fil de l'eau) */
    size_t k = 0;
    static const char V[] = "HTTP/1.";
    for (; k < n && k < 7; k++)
        if (p[k] != (uint8_t)V[k]) goto version;
    if (n > 7 && p[7] != '0' && p[7] != '1') goto version;
    if (!end) {
        if (n > HEAD_MAX) {
            ge_ds_cat(&c->r.chain, "client error (SendRequest): message head is too large");
            return -1;
        }
        return 0;
    }
    if (n < 9 || p[8] != ' ') goto version;
    {
        size_t q = 9;
        int code = 0;
        for (int d = 0; d < 3; d++, q++) {
            if (q >= end || p[q] < '0' || p[q] > '9') goto status;
            code = code * 10 + (p[q] - '0');
        }
        nx = line_end(p, n, 0, &e);
        if (q < e) {
            if (p[q] != ' ') goto status;
            for (size_t r = q + 1; r < e; r++)
                if (!vchar_or_obs(p[r])) goto status;
        } else if (q != e) {
            goto status;
        }
        /* en-têtes */
        int64_t clen = -1;
        bool chunked = false, te = false, bad_len = false;
        size_t nh = 0;
        i = nx;
        for (;;) {
            size_t ln = line_end(p, n, i, &e);
            if (e == i) break;
            if (++nh > 100) {
                ge_ds_cat(&c->r.chain, "client error (SendRequest): message head is too large");
                return -1;
            }
            size_t a = i;
            while (a < e && tchar(p[a])) a++;
            if (a == i || a >= e || p[a] != ':') goto header;
            size_t vs = a + 1;
            while (vs < e && (p[vs] == ' ' || p[vs] == '\t')) vs++;
            size_t ve = e;
            while (ve > vs && (p[ve - 1] == ' ' || p[ve - 1] == '\t')) ve--;
            for (size_t r = vs; r < ve; r++)
                if (!vchar_or_obs(p[r])) goto header;
            size_t nl = a - i;
            if (nl == 11 && strncasecmp((const char *)p + i, "retry-after", 11) == 0 && !c->r.has_retry_after) {
                uint64_t ra;
                if (ge_parse_uint(ge_sv_of((const char *)p + vs, ve - vs), UINT64_MAX, &ra)) {
                    c->r.has_retry_after = true;
                    c->r.retry_after = ra;
                } else {
                    c->r.retry_after_bad = true;
                    if (!c->r.retry_after_texte) c->r.retry_after_texte = st_strndup((const char *)p + vs, ve - vs);
                }
            } else if (nl == 13 && strncasecmp((const char *)p + i, "content-range", 13) == 0 && !c->r.content_range) {
                c->r.content_range = st_strndup((const char *)p + vs, ve - vs);
            } else if (nl == 8 && strncasecmp((const char *)p + i, "location", 8) == 0 && !c->r.location) {
                c->r.location = st_strndup((const char *)p + vs, ve - vs);
            } else if (nl == 13 && strncasecmp((const char *)p + i, "last-modified", 13) == 0 && !c->r.last_modified) {
                c->r.last_modified = st_strndup((const char *)p + vs, ve - vs);
            } else if (nl == 12 && strncasecmp((const char *)p + i, "content-type", 12) == 0 && !c->r.content_type) {
                c->r.content_type = st_strndup((const char *)p + vs, ve - vs);
            }
            if (nl == 14 && strncasecmp((const char *)p + i, "content-length", 14) == 0) {
                uint64_t v = 0;
                bool ok = ve > vs;
                for (size_t r = vs; ok && r < ve; r++) {
                    if (p[r] < '0' || p[r] > '9' || v > (UINT64_MAX - 9) / 10)
                        ok = false;
                    else
                        v = v * 10 + (uint64_t)(p[r] - '0');
                }
                if (!ok || (clen >= 0 && (uint64_t)clen != v)) bad_len = true;
                clen = ok ? (int64_t)v : clen;
            } else if (nl == 17 && strncasecmp((const char *)p + i, "transfer-encoding", 17) == 0) {
                te = true;
                /* dernier codage : chunked ? */
                size_t z = ve;
                while (z > vs && p[z - 1] != ',') z--;
                while (z < ve && (p[z] == ' ' || p[z] == '\t')) z++;
                chunked = ve - z == 7 && strncasecmp((const char *)p + z, "chunked", 7) == 0;
            }
            i = ln;
        }
        if (bad_len && !te) {
            ge_ds_cat(&c->r.chain, "client error (SendRequest): invalid content-length parsed");
            return -1;
        }
        evbuffer_drain(in, end);
        c->r.status = code;
        if (code >= 100 && code < 200 && code != 101) return 2; /* réponse provisoire : suivante */
        if (code == 204 || code == 304 || (code >= 100 && code < 200))
            c->framing = 3;
        else if (te)
            c->framing = chunked ? 2 : 0;
        else if (clen >= 0) {
            c->framing = 1;
            c->remain = (uint64_t)clen;
            c->r.content_length = (uint64_t)clen;
            c->r.has_content_length = true;
        } else
            c->framing = 0;
        return 1;
    }
version:
    ge_ds_cat(&c->r.chain, "client error (SendRequest): invalid HTTP version parsed");
    return -1;
status:
    ge_ds_cat(&c->r.chain, "client error (SendRequest): invalid HTTP status-code parsed");
    return -1;
header:
    ge_ds_cat(&c->r.chain, "client error (SendRequest): invalid HTTP header parsed");
    return -1;
}

static void keep(hcall *c, const uint8_t *p, size_t n)
{
    if (n && c->idle_s) {
        int64_t left = c->fin_ms - mono_ms();
        if (left > (int64_t)c->idle_s * 1000) {
            struct timeval tv = {(time_t)c->idle_s, 0};
            event_add(c->total, &tv);
        } else {
            if (left < 0) left = 0;
            struct timeval tv = {(time_t)(left/1000), (suseconds_t)(left%1000)*1000};
            event_add(c->total, &tv);
        }
    }
    if(c->sink&&c->r.status==200){
        if(c->r.too_large||n>c->limit-c->streamed||!c->sink(c->sink_arg,p,n))c->r.too_large=true;
        else c->streamed+=n;
        return;
    }
    if (c->limit) {
        if (n > c->limit - (c->r.body.len < c->limit ? c->r.body.len : c->limit)) {
            c->r.too_large = true;
            return;
        }
        ge_ds_catn(&c->r.body, (const char *)p, n);
        return;
    }
    size_t room = c->r.body.len < 1024 ? 1024 - c->r.body.len : 0;
    ge_ds_catn(&c->r.body, (const char *)p, n < room ? n : room);
}

/* Corps : vrai quand fini (body_ok fixé). */
static bool h_body(hcall *c, struct evbuffer *in)
{
    for (;;) {
        size_t n = evbuffer_get_length(in);
        if (c->framing == 3) {
            c->r.body_ok = true;
            return true;
        }
        if (c->framing == 0) {
            while (n) {
                uint8_t b[4096];
                int r = evbuffer_remove(in, b, sizeof b);
                if (r <= 0) break;
                keep(c, b, (size_t)r);
                n = evbuffer_get_length(in);
            }
            return false;
        }
        if (c->framing == 1) {
            while (c->remain && n) {
                uint8_t b[4096];
                size_t w = c->remain < sizeof b ? (size_t)c->remain : sizeof b;
                int r = evbuffer_remove(in, b, w);
                if (r <= 0) break;
                keep(c, b, (size_t)r);
                c->remain -= (uint64_t)r;
                n = evbuffer_get_length(in);
            }
            if (!c->remain) {
                c->r.body_ok = true;
                return true;
            }
            return false;
        }
        /* morceaux */
        if (c->chunk_st == 1) {
            while (c->remain && n) {
                uint8_t b[4096];
                size_t w = c->remain < sizeof b ? (size_t)c->remain : sizeof b;
                int r = evbuffer_remove(in, b, w);
                if (r <= 0) break;
                keep(c, b, (size_t)r);
                c->remain -= (uint64_t)r;
                n = evbuffer_get_length(in);
            }
            if (c->remain) return false;
            c->chunk_st = 2;
            continue;
        }
        size_t len;
        char *line = evbuffer_readln(in, &len, EVBUFFER_EOL_CRLF);
        if (!line) {
            if (n > 4096) {
                c->r.body_ok = false;
                return true;
            }
            return false;
        }
        if (c->chunk_st == 2) {
            bool ok = len == 0;
            free(line);
            if (!ok) {
                c->r.body_ok = false;
                return true;
            }
            c->chunk_st = 0;
            continue;
        }
        if (c->chunk_st == 3) {
            free(line);
            if (len == 0) {
                c->r.body_ok = true;
                return true;
            }
            continue;
        }
        uint64_t v = 0;
        size_t q = 0;
        bool ok = len > 0;
        for (; q < len; q++) {
            int d = line[q] >= '0' && line[q] <= '9'   ? line[q] - '0'
                    : line[q] >= 'a' && line[q] <= 'f' ? line[q] - 'a' + 10
                    : line[q] >= 'A' && line[q] <= 'F' ? line[q] - 'A' + 10
                                                       : -1;
            if (d < 0) break;
            if (v >> 60) ok = false;
            v = v * 16 + (uint64_t)d;
        }
        if (q == 0 || (q < len && line[q] != ';' && line[q] != ' ' && line[q] != '\t')) ok = false;
        free(line);
        if (!ok) {
            c->r.body_ok = false;
            return true;
        }
        if (v == 0) {
            c->chunk_st = 3;
        } else {
            c->remain = v;
            c->chunk_st = 1;
        }
    }
}

static void h_read(struct bufferevent *bev, void *arg)
{
    hcall *c = arg;
    struct evbuffer *in = bufferevent_get_input(bev);
    while (c->st == H_SENT) {
        int r = h_head(c, in);
        if (r == 0) return;
        if (r < 0) {
            c->r.kind = ST_HTTP_REQUEST;
            h_finish(c);
            return;
        }
        if (r == 2) continue;
        c->r.kind = c->r.status >= 200 && c->r.status < 300 ? ST_HTTP_OK : ST_HTTP_STATUS;
        if (c->r.kind == ST_HTTP_OK && !c->limit) {
            h_finish(c);
            return;
        }
        if(c->sink&&c->r.status!=200){h_finish(c);return;}
        if (c->limit && c->r.has_content_length && c->r.content_length > c->limit) {
            c->r.too_large = true;
            h_finish(c);
            return;
        }
        ge_ds_catn(&c->r.body, "", 0);
        c->st = H_BODY;
    }
    if (c->st == H_BODY && h_body(c, in)) h_finish(c);
    else if (c->st == H_BODY && c->r.too_large) h_finish(c);
}

/* Valeur d'en-tête admise par `HeaderValue::from_str` : visible, espace, tabulation, obs-text. */
static bool header_value_ok(const char *v)
{
    for (const uint8_t *p = (const uint8_t *)v; *p; p++)
        if (!(*p == '\t' || (*p >= 0x20 && *p != 0x7f))) return false;
    return true;
}

static void h_abort(live *l)
{
    hcall *c = (hcall *)l;
    c->r.kind = ST_HTTP_REQUEST;
    ge_ds_cat(&c->r.chain, "abandon");
    if (c->appel) *c->appel = nullptr;
    c->appel = nullptr;
    c->cb(c->ctx, &c->r);
    h_free(c);
}

void st_http_annuler(void *appel)
{
    if (appel) h_free(appel);
}

/* Débit borné : quota rendu tous les dixièmes de seconde. */
static struct ev_token_bucket_cfg *debit_new(unsigned octets_s)
{
    static const struct timeval TIC = {0, 100000};
    size_t part = octets_s >= 10 ? octets_s / 10 : 1;
    return ev_token_bucket_cfg_new(part, part, EV_RATE_LIMIT_MAX, EV_RATE_LIMIT_MAX, &TIC);
}

bool st_http_request(struct event_base *base, const st_http_req *rq, st_http_cb cb, void *ctx)
{
    if (rq->appel) *rq->appel = nullptr;
    const char *url = rq->url, *body = rq->body ? rq->body : "";
    const st_kv *h = rq->h;
    size_t nh = rq->nh, n = rq->n;
    hcall *c = calloc(1, sizeof *c);
    if (!c) return false;
    live_add(&c->lv, h_abort);
    c->base = base;
    c->cb = cb;
    c->ctx = ctx;
    c->ctx_own = rq->tls_ctx;
    c->idle_s = rq->idle_s;
    c->timeout_s = rq->timeout_s ? rq->timeout_s : TOTAL_TIMEOUT_S;
    c->limit = rq->limit;
    c->sink=rq->sink;c->sink_arg=rq->sink_arg;
    c->defer = event_new(base, -1, 0, h_defer_cb, c);
    c->total = evtimer_new(base, h_total_cb, c);
    c->conn_t = evtimer_new(base, h_conn_timeout, c);
    if (rq->debit_max) c->debit = debit_new(rq->debit_max);
    if (!c->defer || !c->total || !c->conn_t || (rq->debit_max && !c->debit)) {
        h_free(c);
        return false;
    }
    c->appel = rq->appel;
    if (c->appel) *c->appel = c;
    st_url_err ue = st_url_parse(url, strlen(url), &c->u);
    if (ue != ST_URL_OK) {
        c->r.kind = ST_HTTP_BUILDER;
        ge_ds_cat(&c->r.chain, st_url_err_text(ue));
        c->st = H_DONE;
        event_active(c->defer, 0, 0);
        return true;
    }
    for (size_t i = 0; i < nh; i++)
        if (!header_value_ok(h[i].value)) {
            c->r.kind = ST_HTTP_BUILDER;
            ge_ds_cat(&c->r.chain, "failed to parse header value");
            c->st = H_DONE;
            event_active(c->defer, 0, 0);
            return true;
        }
    c->r.url = st_strndup(c->u.ser.s, c->u.ser.len);
    ge_sv sch = st_url_scheme(&c->u), hs;
    c->tls = ge_sv_eq(sch, "https");
    (void)st_url_host_str(&c->u, &hs);
    ge_sv host = hs;
    if (host.n >= 2 && host.p[0] == '[') host = (ge_sv){host.p + 1, host.n - 2};
    c->host = st_strndup(host.p, host.n);
    c->port = c->u.has_port ? c->u.port : c->tls ? 443 : 80;
    /* requête : ligne, en-têtes demandés, accept, user-agent, host, content-length */
    ge_sv path = st_url_path(&c->u), q;
    ge_ds_cat(&c->req, rq->method ? rq->method : "POST");
    ge_ds_ch(&c->req, ' ');
    ge_ds_sv(&c->req, path.n ? path : ge_sv_cstr("/"));
    if (st_url_query(&c->u, &q)) {
        ge_ds_ch(&c->req, '?');
        ge_ds_sv(&c->req, q);
    }
    ge_ds_cat(&c->req, " HTTP/1.1\r\n");
    for (size_t i = 0; i < nh; i++) st_ds_printf(&c->req, "%s: %s\r\n", h[i].name, h[i].value);
    if (rq->accept_any) ge_ds_cat(&c->req, "accept: */*\r\n");
    if (!rq->no_user_agent) st_ds_printf(&c->req, "user-agent: %s\r\n", USER_AGENT);
    ge_ds_cat(&c->req, "host: ");
    ge_ds_sv(&c->req, hs);
    if (c->u.has_port) st_ds_printf(&c->req, ":%u", (unsigned)c->u.port);
    if (rq->has_body)
        st_ds_printf(&c->req, "\r\ncontent-length: %zu\r\n\r\n", n);
    else
        ge_ds_cat(&c->req, "\r\n\r\n");
    if (rq->has_body) ge_ds_catn(&c->req, body, n);
    if (!c->r.url || !c->host || c->req.oom) {
        h_free(c);
        return false;
    }
    struct timeval tv = {(time_t)(c->idle_s && c->idle_s < c->timeout_s ? c->idle_s : c->timeout_s), 0};
    event_add(c->total, &tv);
    c->fin_ms = mono_ms() + (int64_t)c->timeout_s * 1000;
    c->res = st_resolve_start(base, c->host, c->port, CONNECT_TIMEOUT_S, h_resolu, c);
    if (!c->res) {
        h_free(c);
        return false;
    }
    return true;
}

bool st_http_post(struct event_base *base, const char *url, const st_kv *h, size_t nh, const char *body, size_t n,
                  st_http_cb cb, void *ctx)
{
    st_http_req rq = {.method = "POST", .url = url, .h = h, .nh = nh, .accept_any = true, .has_body = true,
                      .body = body, .n = n, .timeout_s = TOTAL_TIMEOUT_S};
    return st_http_request(base, &rq, cb, ctx);
}

void st_http_error_text(ge_ds *d, const st_http_result *r, bool with_chain)
{
    if (r->kind == ST_HTTP_BUILDER) {
        ge_ds_cat(d, "builder error");
    } else {
        ge_ds_cat(d, "error sending request");
        if (with_chain && r->url) st_ds_printf(d, " for url (%s)", r->url);
    }
    if (with_chain && r->chain.len) {
        ge_ds_cat(d, ": ");
        ge_ds_catn(d, r->chain.s, r->chain.len);
    }
}

void st_http_body_excerpt(ge_ds *d, const st_http_result *r)
{
    if (!r->body_ok || !r->body.len) return;
    size_t cap = r->body.len * 3 + 1, ln;
    char *t = malloc(cap);
    if (!t) return;
    if (gc_utf8_lossy((const uint8_t *)r->body.s, r->body.len, t, cap, &ln) != 0) {
        free(t);
        return;
    }
    ge_sv s = ge_sv_take_chars(ge_sv_of(t, ln), 160);
    ge_ds_sv(d, ge_sv_trim(s));
    free(t);
}

/* ---- SMTP ------------------------------------------------------------------------------- */

typedef enum {
    S_CONNECT,
    S_TLS,      /* poignée de main TLS (d'emblée ou après STARTTLS) */
    S_GREET,
    S_EHLO,
    S_STARTTLS,
    S_EHLO2,
    S_AUTH,
    S_MAIL,
    S_RCPT,
    S_DATA,
    S_MSG,
    S_QUIT,
} s_state;

typedef struct {
    live lv; /* premier membre */
    struct event_base *base;
    struct bufferevent *bev;
    struct event *conn_t, *defer, *total;
    st_smtp_mode mode;
    char *host;
    uint16_t port;
    char *user, *pass;
    st_mail_msg msg; /* recopié */
    st_smtp_cb cb;
    void *ctx;
    st_resolve *res;
    st_addrs ad;
    size_t ai;
    int last_err;
    s_state st;
    bool after_starttls;
    st_smtp_reader *rd; /* réponse en cours de lecture (`read_response`) */
    size_t scan;        /* octets reçus déjà parcourus sans LF */
    bool eof;
    st_smtp_info info;
    int auth_mech; /* 0 PLAIN, 1 LOGIN */
    int challenges;
    size_t rcpt;
    ge_ds err;   /* erreur à rendre après QUIT */
    bool failed, panic, done;
    bool parti; /* message écrit, réponse attendue */
} scall;

static void s_free(scall *s)
{
    live_del(&s->lv);
    st_resolve_cancel(s->res);
    if (s->bev) bufferevent_free(s->bev);
    if (s->conn_t) event_free(s->conn_t);
    if (s->defer) event_free(s->defer);
    if (s->total) event_free(s->total);
    free(s->host);
    free(s->user);
    if (s->pass) {
        OPENSSL_cleanse(s->pass, strlen(s->pass));
        free(s->pass);
    }
    st_mail_msg_free(&s->msg);
    st_smtp_reader_free(s->rd);
    ge_ds_free(&s->err);
    free(s);
}

/* Fin : rappel et libération différés (jamais depuis un rappel en cours). */
static void s_finish(scall *s)
{
    if (s->done) return;
    s->done = true;
    st_resolve_cancel(s->res);
    s->res = nullptr;
    if (s->bev) {
        bufferevent_free(s->bev);
        s->bev = nullptr;
    }
    event_del(s->conn_t);
    event_del(s->total);
    event_active(s->defer, 0, 0);
}

static void s_defer_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    scall *s = arg;
    s->done = true;
    s->cb(s->ctx, s->failed ? (s->err.s ? s->err.s : "") : nullptr, s->panic, s->parti);
    s_free(s);
}

/* Erreur sans QUIT (connexion abandonnée). */
static void s_drop(scall *s, const char *e)
{
    s->failed = true;
    ge_ds_cat(&s->err, e);
    s_finish(s);
}

static void s_write(scall *s, const char *p, size_t n) { (void)bufferevent_write(s->bev, p, n); }

static void s_abort(scall *s, const char *e);

/* `command` (lettre 0.11.26, RUSTSEC-2026-0669) : une commande doit être une seule ligne finie par
 * CRLF ; sinon elle n'est pas envoyée et l'envoi est abandonné (`try_smtp!` : QUIT, puis l'erreur
 * « internal client error: the command is not a single line »). Faux si refusée. */
static bool s_command(scall *s, const char *p, size_t n)
{
    bool une = n >= 2 && p[n - 2] == '\r' && p[n - 1] == '\n';
    for (size_t i = 0; une && i + 2 < n; i++)
        if (p[i] == '\r' || p[i] == '\n') une = false;
    if (!une) {
        s_abort(s, "internal client error: the command is not a single line");
        return false;
    }
    s_write(s, p, n);
    return true;
}

/* `abort()` : QUIT (réponse ignorée) puis fermeture ; l'erreur est rendue ensuite. */
static void s_abort(scall *s, const char *e)
{
    s->failed = true;
    ge_ds_cat(&s->err, e);
    if (s->panic || !s->bev || s->eof) {
        s_finish(s);
        return;
    }
    s->st = S_QUIT;
    st_smtp_reader_reset(s->rd);
    s->scan = 0;
    s_write(s, "QUIT\r\n", 6);
}

static void s_event(struct bufferevent *bev, short what, void *arg);
static void s_read(struct bufferevent *bev, void *arg);
static void s_try_connect(scall *s);

static void s_conn_timeout(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    scall *s = arg;
    if (s->bev) {
        bufferevent_free(s->bev);
        s->bev = nullptr;
    }
    s->last_err = -1;
    s->ai++;
    s_try_connect(s);
}

/* Délai total dépassé : connexion abandonnée sans QUIT, comme `tokio::time::timeout` côté Rust
 * (qui abandonne l'envoi en cours). Une erreur déjà notée (QUIT sans réponse après une erreur) est
 * remplacée : le Rust ne rend alors que le délai. */
static void s_total_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    scall *s = arg;
    ge_ds_free(&s->err);
    s->err = (ge_ds){0};
    ge_ds e = {0};
    st_ds_printf(&e, "délai dépassé (%u s)", smtp_total_s);
    s_drop(s, e.s ? e.s : "délai dépassé");
    ge_ds_free(&e);
}

void st_smtp_total_essai(unsigned secondes) { smtp_total_s = secondes ? secondes : 60; }

static void s_start_tls(scall *s)
{
    SSL *ssl = tls_new(s->host, false, nullptr);
    struct bufferevent *f =
        ssl ? bufferevent_openssl_filter_new(s->base, s->bev, ssl, BUFFEREVENT_SSL_CONNECTING, BEV_OPT_CLOSE_ON_FREE)
            : nullptr;
    if (!f) {
        if (ssl) SSL_free(ssl);
        s_drop(s, "Connection error: mémoire épuisée");
        return;
    }
    s->bev = f;
    s->st = S_TLS;
    bufferevent_setcb(f, s_read, nullptr, s_event, s);
    (void)bufferevent_enable(f, EV_READ | EV_WRITE);
}

static void s_ehlo(scall *s, s_state st)
{
    s->st = st;
    s_write(s, "EHLO [127.0.0.1]\r\n", 18);
}

static void s_event(struct bufferevent *bev, short what, void *arg)
{
    scall *s = arg;
    if (s->st == S_CONNECT) {
        if (what & BEV_EVENT_CONNECTED) {
            event_del(s->conn_t);
            /* `set_nodelay(true)` (lettre 0.11.24) : Nagle retiendrait le « \r\n.\r\n » final. */
            int one = 1;
            if (setsockopt(bufferevent_getfd(bev), IPPROTO_TCP, TCP_NODELAY, &one, sizeof one) != 0) {
                ge_ds t = {0};
                ge_ds_cat(&t, "Connection error: ");
                io_text(&t, errno);
                s_drop(s, t.s ? t.s : "");
                ge_ds_free(&t);
                return;
            }
            bufferevent_setcb(bev, s_read, nullptr, s_event, s);
            (void)bufferevent_enable(bev, EV_READ | EV_WRITE);
            if (s->mode == ST_SMTP_TLS_WRAPPER) {
                s_start_tls(s);
                return;
            }
            s->st = S_GREET;
            return;
        }
        s->last_err = EVUTIL_SOCKET_ERROR();
        bufferevent_free(s->bev);
        s->bev = nullptr;
        event_del(s->conn_t);
        s->ai++;
        s_try_connect(s);
        return;
    }
    if (s->st == S_TLS) {
        if (what & BEV_EVENT_CONNECTED) {
            if (s->after_starttls) {
                s_ehlo(s, S_EHLO2);
            } else {
                s->st = S_GREET;
                if (evbuffer_get_length(bufferevent_get_input(bev))) s_read(bev, s);
            }
            return;
        }
        ge_ds t = {0};
        ge_ds_cat(&t, "Connection error: Connection error: "); /* error::connection deux fois (upgrade_tls) */
        tls_error_text(&t, bev);
        s_drop(s, t.s ? t.s : "");
        ge_ds_free(&t);
        return;
    }
    if (what & BEV_EVENT_EOF) {
        s->eof = true;
        s_read(bev, s);
        return;
    }
    if (what & BEV_EVENT_ERROR) {
        int e = EVUTIL_SOCKET_ERROR();
        ge_ds t = {0};
        ge_ds_cat(&t, "network error: ");
        io_text(&t, e ? e : ECONNRESET);
        if (s->st == S_QUIT) {
            s_finish(s);
        } else if (s->st == S_GREET) {
            s_drop(s, t.s ? t.s : "");
        } else {
            s_abort(s, t.s ? t.s : "");
        }
        ge_ds_free(&t);
    }
}

static void s_try_connect(scall *s)
{
    if (s->ai >= s->ad.n) {
        ge_ds t = {0};
        ge_ds_cat(&t, "Connection error: ");
        if (s->last_err == -1)
            ge_ds_cat(&t, "connection timed out");
        else if (s->ad.n == 0)
            ge_ds_cat(&t, "could not resolve to any supported address");
        else
            io_text(&t, s->last_err ? s->last_err : ECONNREFUSED);
        s_drop(s, t.s ? t.s : "");
        ge_ds_free(&t);
        return;
    }
    s->bev = bufferevent_socket_new(s->base, -1, BEV_OPT_CLOSE_ON_FREE);
    if (!s->bev) {
        s_drop(s, "Connection error: mémoire épuisée");
        return;
    }
    bufferevent_setcb(s->bev, nullptr, nullptr, s_event, s);
    s->st = S_CONNECT;
    struct timeval tv = {SMTP_TIMEOUT_S, 0};
    event_add(s->conn_t, &tv);
    if (bufferevent_socket_connect(s->bev, (struct sockaddr *)&s->ad.a[s->ai], (int)s->ad.l[s->ai]) != 0) {
        s->last_err = EVUTIL_SOCKET_ERROR();
        bufferevent_free(s->bev);
        s->bev = nullptr;
        event_del(s->conn_t);
        s->ai++;
        s_try_connect(s);
    }
}

static void s_resolu(void *arg, const st_addrs *a, const char *err)
{
    scall *s = arg;
    s->res = nullptr;
    if (a) {
        s->ad = *a;
        s_try_connect(s);
        return;
    }
    ge_ds t = {0};
    st_ds_printf(&t, "Connection error: %s", err ? err : "connection timed out");
    s_drop(s, t.s ? t.s : "");
    ge_ds_free(&t);
}

static void s_auth_cmd(scall *s, int mech, const char *challenge, size_t cn)
{
    ge_ds cmd = {0}, r = {0};
    if (mech == 0) {
        ge_ds_ch(&r, '\0');
        ge_ds_cat(&r, s->user);
        ge_ds_ch(&r, '\0');
        ge_ds_cat(&r, s->pass ? s->pass : "");
    } else if (challenge) {
        int k = st_smtp_login_answer(challenge, cn);
        ge_ds_cat(&r, k == 0 ? s->user : s->pass ? s->pass : "");
    }
    if (mech == 0) {
        ge_ds_cat(&cmd, "AUTH PLAIN ");
        st_b64_encode(&cmd, r.s ? r.s : "", r.len, false);
    } else if (!challenge) {
        ge_ds_cat(&cmd, "AUTH LOGIN");
    } else {
        st_b64_encode(&cmd, r.s ? r.s : "", r.len, false);
    }
    ge_ds_cat(&cmd, "\r\n");
    (void)s_command(s, cmd.s, cmd.len);
    if (r.s) OPENSSL_cleanse(r.s, r.len);
    if (cmd.s) OPENSSL_cleanse(cmd.s, cmd.len);
    ge_ds_free(&r);
    ge_ds_free(&cmd);
}

static void s_mail(scall *s)
{
    if (s->msg.non_ascii_addr && !s->info.smtp_utf8) {
        s_drop(s, "internal client error: Envelope contains non-ascii chars but server does not support SMTPUTF8");
        return;
    }
    bool ascii = true;
    for (size_t i = 0; i < s->msg.data.len; i++)
        if ((uint8_t)s->msg.data.s[i] >= 128) ascii = false;
    if (!ascii && !s->info.eight_bit_mime) {
        s_drop(s, "internal client error: Message contains non-ascii chars but server does not support 8BITMIME");
        return;
    }
    ge_ds cmd = {0};
    st_ds_printf(&cmd, "MAIL FROM:<%s>", s->msg.from ? s->msg.from : "");
    if (s->msg.non_ascii_addr) ge_ds_cat(&cmd, " SMTPUTF8");
    if (!ascii) ge_ds_cat(&cmd, " BODY=8BITMIME");
    ge_ds_cat(&cmd, "\r\n");
    s->st = S_MAIL;
    (void)s_command(s, cmd.s, cmd.len);
    ge_ds_free(&cmd);
}

static void s_after_ehlo(scall *s)
{
    if (s->mode == ST_SMTP_TLS_REQUIRED && !s->after_starttls) {
        if (!s->info.starttls) {
            s_drop(s, "internal client error: STARTTLS is not supported on this server");
            return;
        }
        s->st = S_STARTTLS;
        s_write(s, "STARTTLS\r\n", 10);
        return;
    }
    if (s->user) {
        if (s->info.auth_plain)
            s->auth_mech = 0;
        else if (s->info.auth_login)
            s->auth_mech = 1;
        else {
            s_drop(s, "internal client error: No compatible authentication mechanism was found");
            return;
        }
        s->challenges = 10;
        s->st = S_AUTH;
        s_auth_cmd(s, s->auth_mech, nullptr, 0);
        return;
    }
    s_mail(s);
}

/* Réponse complète et positive : étape suivante. */
static void s_step(scall *s, const st_smtp_resp *r)
{
    switch (s->st) {
    case S_GREET: s_ehlo(s, S_EHLO); return;
    case S_EHLO:
    case S_EHLO2: {
        /* lettre 0.11.24 passe une ligne faite de blancs (0.11.23 paniquait) */
        int k = st_smtp_server_info(r, &s->info);
        if (k == 1) {
            s_abort(s, "response error: Could not read server name");
            return;
        }
        s_after_ehlo(s);
        return;
    }
    case S_STARTTLS:
        /* `starttls` (lettre 0.11.24) : rien ne doit suivre la réponse à STARTTLS avant la poignée
         * de main ; des octets déjà reçus en clair seraient lus ensuite comme venus par TLS
         * (injection de réponses, GHSA-q3jf-wmp2-47pg). Connexion abandonnée sans rien envoyer. */
        if (evbuffer_get_length(bufferevent_get_input(s->bev))) {
            s_drop(s, "response error: unexpected data after the STARTTLS reply");
            return;
        }
        s->after_starttls = true;
        s_start_tls(s);
        return;
    case S_AUTH: {
        if (s->challenges > 0 && r->code == 334) {
            s->challenges--;
            ge_ds d = {0};
            size_t i = 0;
            /* first_word */
            const char *l = r->n ? r->lines[0] : "";
            while (l[i] == ' ' || l[i] == '\t') i++;
            size_t j = i;
            while (l[j] && l[j] != ' ' && l[j] != '\t' && l[j] != '\r' && l[j] != '\n' && l[j] != '\f' &&
                   l[j] != '\v')
                j++;
            if (j == i) {
                s_drop(s, "response error: Could not read auth challenge");
                return;
            }
            uint8_t *dec = nullptr;
            size_t dn = 0;
            ge_ds e = {0};
            if (st_b64_decode(l + i, j - i, &dec, &dn, &e) != 0) {
                ge_ds_cat(&d, "response error: ");
                ge_ds_catn(&d, e.s, e.len);
                ge_ds_free(&e);
                s_drop(s, d.s ? d.s : "");
                ge_ds_free(&d);
                return;
            }
            ge_ds_free(&e);
            if (!ge_utf8_valid((const char *)dec, dn)) {
                free(dec);
                s_drop(s, "response error: invalid utf-8 sequence");
                return;
            }
            if (s->auth_mech == 0) {
                free(dec);
                s_drop(s, "internal client error: This mechanism does not expect a challenge");
                return;
            }
            if (st_smtp_login_answer((const char *)dec, dn) < 0) {
                free(dec);
                s_drop(s, "internal client error: Unrecognized challenge");
                return;
            }
            s_auth_cmd(s, 1, (const char *)dec, dn);
            free(dec);
            return;
        }
        if (s->challenges == 0) {
            s_drop(s, "response error: Unexpected number of challenges");
            return;
        }
        s_mail(s);
        return;
    }
    case S_MAIL:
        s->rcpt = 0;
        [[fallthrough]];
    case S_RCPT:
        if (s->st == S_RCPT) s->rcpt++;
        if (s->rcpt < s->msg.n_to) {
            ge_ds cmd = {0};
            st_ds_printf(&cmd, "RCPT TO:<%s>\r\n", s->msg.to[s->rcpt]);
            s->st = S_RCPT;
            (void)s_command(s, cmd.s, cmd.len);
            ge_ds_free(&cmd);
            return;
        }
        s->st = S_DATA;
        s_write(s, "DATA\r\n", 6);
        return;
    case S_DATA: {
        /* `expect_reply(PositiveIntermediate)` (lettre 0.11.24) : une réponse positive d'une autre
         * classe répond à une autre commande ; connexion abandonnée sans QUIT. */
        if (r->code / 100 != 3) {
            ge_ds t = {0};
            st_ds_printf(&t, "response error: unexpected reply code %u", (unsigned)r->code);
            s_drop(s, t.s ? t.s : "");
            ge_ds_free(&t);
            return;
        }
        ge_ds d = {0};
        st_smtp_data(&d, s->msg.data.s, s->msg.data.len);
        s->st = S_MSG;
        s->parti = true;
        s_write(s, d.s, d.len);
        ge_ds_free(&d);
        return;
    }
    case S_MSG:
        /* `expect_reply(PositiveCompletion)` (lettre 0.11.24) : un message non accepté n'est
         * pas compté comme envoyé ; connexion abandonnée sans QUIT. */
        if (r->code / 100 != 2) {
            ge_ds t = {0};
            st_ds_printf(&t, "response error: unexpected reply code %u", (unsigned)r->code);
            s_drop(s, t.s ? t.s : "");
            ge_ds_free(&t);
            return;
        }
        /* envoyé : QUIT sans erreur (`abort` après `send`) */
        s->st = S_QUIT;
        s_write(s, "QUIT\r\n", 6);
        return;
    case S_QUIT: s_finish(s); return;
    default: return;
    }
}

/* Erreur d'une réponse : sans QUIT avant EHLO et pour le premier AUTH, avec QUIT sinon. */
static void s_resp_error(scall *s, const char *e)
{
    if (s->st == S_QUIT) {
        s_finish(s);
        return;
    }
    if (s->st == S_GREET || (s->st == S_AUTH && s->challenges == 10)) {
        s_drop(s, e);
        return;
    }
    s_abort(s, e);
}

/* `read_response` (lettre 0.11.24) : une ligne (jusqu'au LF) à la fois, prise au fil des octets
 * reçus ; plus de borne de 1000 octets par ligne, la réponse entière bornée à 100 000 octets.
 * Le LF est cherché après les octets déjà parcourus (s->scan) et seule la ligne trouvée est
 * rendue contiguë : une ligne reçue octet par octet reste en temps linéaire. */
static void s_read(struct bufferevent *bev, void *arg)
{
    scall *s = arg;
    if (s->st == S_CONNECT || s->st == S_TLS) return;
    struct evbuffer *in = bufferevent_get_input(bev);
    for (;;) {
        size_t n = evbuffer_get_length(in);
        if (!n && !s->eof) return;
        size_t room = st_smtp_reader_room(s->rd), lim = n < room ? n : room;
        struct evbuffer_ptr f = {.pos = -1};
        if (s->scan < lim) {
            struct evbuffer_ptr a, e;
            if (evbuffer_ptr_set(in, &a, s->scan, EVBUFFER_PTR_SET) == 0 &&
                evbuffer_ptr_set(in, &e, lim, EVBUFFER_PTR_SET) == 0)
                f = evbuffer_search_range(in, "\n", 1, &a, &e);
        }
        st_smtp_resp r;
        ge_ds e = {0};
        st_smtp_parse pr;
        if (f.pos < 0) {
            s->scan = lim;
            pr = st_smtp_read_stall(s->rd, n, s->eof, &e);
        } else {
            size_t ln = (size_t)f.pos + 1;
            s->scan = 0;
            const char *p = (const char *)evbuffer_pullup(in, (ev_ssize_t)ln);
            if (!p) {
                s_drop(s, "network error: mémoire épuisée");
                return;
            }
            pr = st_smtp_read_line(s->rd, p, ln, &r, &e);
            (void)evbuffer_drain(in, ln);
            if (pr == ST_SMTP_PARSE_INCOMPLETE) continue;
        }
        if (pr == ST_SMTP_PARSE_INCOMPLETE) {
            ge_ds_free(&e);
            return;
        }
        s->scan = 0;
        if (pr == ST_SMTP_PARSE_ERROR) {
            s_resp_error(s, e.s ? e.s : "");
            ge_ds_free(&e);
            return;
        }
        ge_ds_free(&e);
        if (s->st == S_MSG) s->parti = false; /* accepté ou refusé : plus de doute */
        unsigned sev = r.code / 100;
        if (sev == 2 || sev == 3) {
            struct bufferevent *b0 = s->bev;
            s_step(s, &r);
            st_smtp_resp_free(&r);
            /* fini, ou passage en TLS : la lecture reprend par les rappels du nouveau canal */
            if (s->done || s->st == S_TLS || s->bev != b0) return;
            if (!s->eof && !evbuffer_get_length(in)) return;
            continue;
        }
        ge_ds t = {0};
        st_smtp_code_error(&t, &r);
        st_smtp_resp_free(&r);
        s_resp_error(s, t.s ? t.s : "");
        ge_ds_free(&t);
        return;
    }
}

static void s_abort_live(live *l)
{
    scall *s = (scall *)l;
    s->cb(s->ctx, "abandon", false, s->parti);
    s_free(s);
}

bool st_smtp_send(struct event_base *base, st_smtp_mode mode, const char *host, uint16_t port, const char *user,
                  const char *pass, const st_mail_msg *msg, st_smtp_cb cb, void *ctx)
{
    scall *s = calloc(1, sizeof *s);
    if (!s) return false;
    live_add(&s->lv, s_abort_live);
    s->base = base;
    s->mode = mode;
    s->port = port;
    s->cb = cb;
    s->ctx = ctx;
    s->host = st_strdup(host);
    s->user = user ? st_strdup(user) : nullptr;
    s->pass = pass ? st_strdup(pass) : nullptr;
    s->conn_t = evtimer_new(base, s_conn_timeout, s);
    s->defer = event_new(base, -1, 0, s_defer_cb, s);
    s->total = evtimer_new(base, s_total_cb, s);
    s->rd = st_smtp_reader_new();
    ge_ds_catn(&s->msg.data, msg->data.s, msg->data.len);
    s->msg.from = msg->from ? st_strdup(msg->from) : nullptr;
    s->msg.to = calloc(msg->n_to + 1, sizeof *s->msg.to);
    for (size_t i = 0; s->msg.to && i < msg->n_to; i++) s->msg.to[i] = st_strdup(msg->to[i]);
    s->msg.n_to = s->msg.to ? msg->n_to : 0;
    s->msg.non_ascii_addr = msg->non_ascii_addr;
    bool ok = s->host && s->conn_t && s->defer && s->total && s->rd && !s->msg.data.oom && s->msg.to && (!user || s->user) &&
              (!pass || s->pass) && (!msg->from || s->msg.from);
    for (size_t i = 0; ok && i < s->msg.n_to; i++)
        if (!s->msg.to[i]) ok = false;
    struct timeval tot = {(time_t)smtp_total_s, 0};
    if (!ok || event_add(s->total, &tot) != 0) {
        s_free(s);
        return false;
    }
    s->res = st_resolve_start(base, host, port, SMTP_TIMEOUT_S, s_resolu, s);
    if (!s->res) {
        s_free(s);
        return false;
    }
    return true;
}

/* ---- lecture d'une réponse sans réseau (essais, fuzz) ------------------------------------ */

int st_http_parse_response(const uint8_t *p, size_t n, st_http_result *out)
{
    hcall c = {0};
    struct evbuffer *in = evbuffer_new();
    if (!in) return -1;
    (void)evbuffer_add(in, p, n);
    c.st = H_SENT;
    ge_ds_catn(&c.r.body, "", 0);
    int ret = 0;
    while (c.st == H_SENT) {
        int r = h_head(&c, in);
        if (r == 0) {
            c.r.kind = ST_HTTP_REQUEST;
            ge_ds_cat(&c.r.chain, "client error (SendRequest): connection closed before message completed");
            ret = 1;
            break;
        }
        if (r < 0) {
            c.r.kind = ST_HTTP_REQUEST;
            ret = 1;
            break;
        }
        if (r == 2) continue;
        if (c.r.status >= 200 && c.r.status < 300) {
            c.r.kind = ST_HTTP_OK;
            break;
        }
        c.r.kind = ST_HTTP_STATUS;
        c.st = H_BODY;
        if (!h_body(&c, in)) c.r.body_ok = c.framing == 0;
    }
    evbuffer_free(in);
    *out = c.r;
    return ret;
}
