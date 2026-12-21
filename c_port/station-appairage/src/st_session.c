/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de la partie réseau de station-core/src/pairing.rs (lot A, tranche 2) : `resolve` (annonce
 * publique, puis port des stations), `discover`, `Session::start_with` (clé ed25519 de session,
 * aléa engagé, certificat du premier serveur vérifié contre l'AC reçue avant toute révélation),
 * `request` (requêtes signées, AC épinglée), `poll_meta`, `cancel`, `confirm`. Voir
 * st_appairage.h. Les erreurs sont rendues comme `{e}` d'anyhow (texte du dernier contexte). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_provenance.h"
#include "station/st_appairage.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>

#include "station/st_netc.h"
#include "station/st_pairing.h"
#include "station/st_uiauth.h"
#include "station/st_url.h"
#include "../../station/src/st_util.h"

#define MAX_BODY (32u * 1024u)

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ---- Lecture d'une annonce (`announce`, `answers_as_hub`) ---------------------------------- */
typedef void (*probe_cb)(void *arg, sj *announce, bool answered);

typedef struct {
    struct event_base *base;
    void *ctx;
    char *origin;
    bool announce_only, second;
    probe_cb cb;
    void *arg;
} probe_t;

static void probe_get(probe_t *p, const char *suffix, unsigned timeout_s);

static void probe_done(void *arg, st_http_result *r)
{
    probe_t *p = arg;
    if (!p->second) {
        sj *v = nullptr;
        if (r->kind == ST_HTTP_OK && r->body_ok && !r->too_large && r->body.len <= 8192) {
            v = sj_parse(r->body.s ? r->body.s : "", r->body.len);
            const sj *sv = v ? sj_get(v, "service") : nullptr;
            const char *s;
            size_t n;
            if (!(sv && sj_as_str(sv, &s, &n) && n == sizeof "rtkc-hub" - 1 && memcmp(s, "rtkc-hub", n) == 0)) {
                sj_free(v);
                v = nullptr;
            }
        }
        if (v || p->announce_only) {
            p->cb(p->arg, v, v != nullptr);
            free(p->origin);
            free(p);
            return;
        }
        p->second = true;
        probe_get(p, "/api/v1/station-ca", 3);
        return;
    }
    p->cb(p->arg, nullptr, r->kind == ST_HTTP_OK);
    free(p->origin);
    free(p);
}

static void probe_get(probe_t *p, const char *suffix, unsigned timeout_s)
{
    ge_ds url = {0};
    st_ds_printf(&url, "%s%s", p->origin, suffix);
    st_http_req rq = {.method = "GET", .url = url.s ? url.s : "", .accept_any = true, .timeout_s = timeout_s,
                      .tls_ctx = p->ctx, .limit = 8193, .no_user_agent = true};
    bool ok = !url.oom && st_http_request(p->base, &rq, probe_done, p);
    ge_ds_free(&url);
    if (!ok) {
        p->cb(p->arg, nullptr, false);
        free(p->origin);
        free(p);
    }
}

static void probe(struct event_base *base, void *ctx, const char *origin, bool announce_only, unsigned timeout_s,
                  probe_cb cb, void *arg)
{
    probe_t *p = calloc(1, sizeof *p);
    if (!p || !(p->origin = st_strdup(origin))) {
        free(p);
        cb(arg, nullptr, false);
        return;
    }
    p->base = base;
    p->ctx = ctx;
    p->announce_only = announce_only;
    p->cb = cb;
    p->arg = arg;
    probe_get(p, "/.well-known/rtkc-hub", timeout_s);
}

/* ---- resolve ------------------------------------------------------------------------------- */
void st_pair_found_free(st_pair_found *f)
{
    if (!f) return;
    free(f->name);
    free(f->host);
    free(f->url);
    *f = (st_pair_found){0};
}

/* Nom montré pour un hub trouvé dont l'annonce n'a pas de nom (ou d'avant l'annonce) : « RTKC Hub »
 * pour le programme unique (décision du propriétaire du 17/12/2026, tout renommer en rtkc), le texte
 * exact du Rust (« Hub de RTK Community ») pour les éditions (parité). Un hub qui annonce son nom garde le
 * sien, tel quel. Exportée pour l'essai (st_appairage.h). */
char *st_pair_hub_name(const sj *v)
{
    const sj *n = v ? sj_get(v, "name") : nullptr;
    const char *p = st_prov_texte("Hub de RTK Community", "RTKC Hub");
    size_t k = strlen(p);
    if (n) (void)sj_as_str(n, &p, &k);
    ge_sv t = ge_sv_take_chars((ge_sv){p, k}, 120);
    return st_strndup(t.p, t.n);
}

static uint16_t port_of(const sj *v)
{
    const sj *p = v ? sj_get(v, "pairing_port") : nullptr;
    uint64_t u;
    return p && p->kind == SJ_U64 && sj_as_u64(p, &u) && u <= 65535 ? (uint16_t)u : ST_PAIR_DEFAULT_PORT;
}

typedef struct {
    struct event_base *base;
    void *ctx;
    char *input, *host, *scheme;
    bool has_port;
    uint16_t port;
    char **origins;
    size_t no, io;
    sj *ann;    /* annonce lue (origine io) */
    char **tries;
    size_t nt, it;
    int phase; /* 0 : annonces, 1 : adresses de l'annonce, 2 : repli */
    st_pair_resolve_cb cb;
    void *arg;
} resolve_t;

static void resolve_free(resolve_t *r)
{
    st_netc_ca_free(r->ctx);
    free(r->input);
    free(r->host);
    free(r->scheme);
    for (size_t i = 0; i < r->no; i++) free(r->origins[i]);
    free(r->origins);
    for (size_t i = 0; i < r->nt; i++) free(r->tries[i]);
    free(r->tries);
    sj_free(r->ann);
    free(r);
}

static void resolve_end(resolve_t *r, st_pair_found *f, const char *err)
{
    st_pair_resolve_cb cb = r->cb;
    void *arg = r->arg;
    char *e = err ? st_strdup(err) : nullptr;
    resolve_free(r);
    cb(arg, f, f ? nullptr : e ? e : "mémoire épuisée");
    if (f) st_pair_found_free(f); /* prêté le temps du rappel */
    free(e);
}

static void push_unique(char ***v, size_t *n, char *s)
{
    if (!s) return;
    for (size_t i = 0; i < *n; i++)
        if (strcmp((*v)[i], s) == 0) {
            free(s);
            return;
        }
    char **w = realloc(*v, (*n + 1) * sizeof *w);
    if (!w) {
        free(s);
        return;
    }
    *v = w;
    w[(*n)++] = s;
}

static char *with(const resolve_t *r, const char *scheme, bool has, uint16_t port)
{
    ge_ds d = {0};
    if (has)
        st_ds_printf(&d, "%s://%s:%u", scheme, r->host, (unsigned)port);
    else
        st_ds_printf(&d, "%s://%s", scheme, r->host);
    return st_ds_take(&d);
}

static char *normalized(const char *s)
{
    ge_ds v = {0}, e = {0};
    bool ok = st_pair_normalize(s, strlen(s), &v, &e);
    ge_ds_free(&e);
    if (!ok) {
        ge_ds_free(&v);
        return nullptr;
    }
    return st_ds_take(&v);
}

static void resolve_step(resolve_t *r);

static void resolve_tried(void *arg, sj *ann, bool answered)
{
    resolve_t *r = arg;
    sj_free(ann);
    if (answered) {
        st_pair_found f = {r->phase == 1 ? st_pair_hub_name(r->ann) : st_strdup(st_prov_texte("Hub de RTK Community", "RTKC Hub")), st_strdup(r->host),
                           st_strdup(r->tries[r->it])};
        if (!f.name || !f.host || !f.url) {
            st_pair_found_free(&f);
            resolve_end(r, nullptr, nullptr);
            return;
        }
        resolve_end(r, &f, nullptr);
        return;
    }
    r->it++;
    resolve_step(r);
}

static void resolve_announced(void *arg, sj *ann, bool answered)
{
    resolve_t *r = arg;
    (void)answered;
    if (!ann) {
        r->io++;
        resolve_step(r);
        return;
    }
    sj_free(r->ann);
    r->ann = ann;
    for (size_t i = 0; i < r->nt; i++) free(r->tries[i]);
    r->nt = r->it = 0;
    const sj *pu = sj_get(ann, "pairing_url");
    const char *p;
    size_t n;
    if (pu && sj_as_str(pu, &p, &n)) {
        char *s = st_strndup(p, n);
        if (s) push_unique(&r->tries, &r->nt, normalized(s));
        free(s);
    }
    ge_ds d = {0};
    st_ds_printf(&d, "https://%s:%u", r->host, (unsigned)port_of(ann));
    if (!d.oom) push_unique(&r->tries, &r->nt, normalized(d.s));
    ge_ds_free(&d);
    r->phase = 1;
    resolve_step(r);
}

static void resolve_step(resolve_t *r)
{
    if (r->phase == 1) {
        if (r->it < r->nt) {
            probe(r->base, r->ctx, r->tries[r->it], false, 3, resolve_tried, r);
            return;
        }
        r->phase = 0;
        r->io++;
    }
    if (r->phase == 0) {
        if (r->io < r->no) {
            probe(r->base, r->ctx, r->origins[r->io], true, 3, resolve_announced, r);
            return;
        }
        /* Hub d'avant l'annonce : l'adresse HTTPS donnée, sinon le port des stations. */
        r->phase = 2;
        for (size_t i = 0; i < r->nt; i++) free(r->tries[i]);
        r->nt = r->it = 0;
        sj_free(r->ann);
        r->ann = nullptr;
        char *a = strcmp(r->scheme, "https") == 0 ? with(r, "https", r->has_port, r->port) : nullptr;
        char *b = with(r, "https", true, ST_PAIR_DEFAULT_PORT);
        /* `normalize_address` réussie seulement (sans dédoublonnage, comme le Rust) */
        char *na = a ? normalized(a) : nullptr, *nb = b ? normalized(b) : nullptr;
        free(a);
        free(b);
        char **t = calloc(2, sizeof *t);
        if (!t) {
            free(na);
            free(nb);
            resolve_end(r, nullptr, nullptr);
            return;
        }
        r->tries = t;
        if (na) t[r->nt++] = na;
        if (nb) t[r->nt++] = nb;
    }
    if (r->it < r->nt) {
        probe(r->base, r->ctx, r->tries[r->it], false, 3, resolve_tried, r);
        return;
    }
    ge_ds m = {0};
    st_ds_printf(&m,
                 "aucun %s ne répond à « %s » : vérifier l'adresse (IP ou nom du hub), que le hub est allumé et "
                 "que la station peut le joindre (même réseau ou tunnel)",
                 st_prov_texte("Hub de RTK Community", "RTKC Hub"), r->input);
    resolve_end(r, nullptr, m.s ? m.s : "");
    ge_ds_free(&m);
}

void st_pair_resolve(struct event_base *base, const char *input, st_pair_resolve_cb cb, void *arg)
{
    ge_sv t = ge_sv_trim(ge_sv_cstr(input));
    ge_ds m = {0};
    if (t.n == 0) {
        cb(arg, nullptr, "adresse du hub manquante : l'indiquer, par exemple 192.0.2.8 ou hub.exemple.fr");
        return;
    }
    ge_ds full = {0};
    bool has_scheme = false;
    for (size_t i = 0; i + 3 <= t.n; i++)
        if (memcmp(t.p + i, "://", 3) == 0) has_scheme = true;
    if (!has_scheme) ge_ds_cat(&full, "http://");
    ge_ds_catn(&full, t.p, t.n);
    st_url u;
    ge_sv h = {nullptr, 0};
    bool parsed = !full.oom && st_url_parse(full.s, full.len, &u) == ST_URL_OK;
    ge_ds_free(&full);
    if (!parsed || !st_url_host_str(&u, &h) || h.n == 0) {
        if (parsed) st_url_free(&u);
        st_ds_printf(&m, "adresse « %.*s » illisible : indiquer l'adresse IP ou le nom du hub, par exemple 192.0.2.8",
                     (int)t.n, t.p);
        cb(arg, nullptr, m.s ? m.s : "");
        ge_ds_free(&m);
        return;
    }
    ge_sv pw;
    if (st_url_username(&u).n || st_url_password(&u, &pw)) {
        st_url_free(&u);
        cb(arg, nullptr, "pas d'identifiant ni de mot de passe dans l'adresse du hub");
        return;
    }
    ge_sv sc = st_url_scheme(&u);
    if (!ge_sv_eq(sc, "http") && !ge_sv_eq(sc, "https")) {
        st_url_free(&u);
        st_ds_printf(&m, "adresse « %.*s » illisible : indiquer l'adresse IP ou le nom du hub", (int)t.n, t.p);
        cb(arg, nullptr, m.s ? m.s : "");
        ge_ds_free(&m);
        return;
    }
    resolve_t *r = calloc(1, sizeof *r);
    if (!r) {
        st_url_free(&u);
        cb(arg, nullptr, "mémoire épuisée");
        return;
    }
    r->base = base;
    r->cb = cb;
    r->arg = arg;
    r->input = st_strndup(t.p, t.n);
    /* host_of : IPv6 sans crochets → entre crochets */
    ge_ds hd = {0};
    bool v6 = memchr(h.p, ':', h.n) && h.p[0] != '[';
    if (v6) ge_ds_ch(&hd, '[');
    ge_ds_catn(&hd, h.p, h.n);
    if (v6) ge_ds_ch(&hd, ']');
    r->host = st_ds_take(&hd);
    r->scheme = st_strndup(sc.p, sc.n);
    r->has_port = u.has_port;
    r->port = u.port;
    st_url_free(&u);
    r->ctx = st_netc_insecure_new();
    if (!r->input || !r->host || !r->scheme || !r->ctx) {
        resolve_end(r, nullptr, "vérification impossible pour l'instant : réessayer");
        return;
    }
    push_unique(&r->origins, &r->no, with(r, r->scheme, r->has_port, r->port));
    push_unique(&r->origins, &r->no, with(r, "http", false, 0));
    push_unique(&r->origins, &r->no, with(r, "https", true, ST_PAIR_DEFAULT_PORT));
    push_unique(&r->origins, &r->no, with(r, "https", false, 0));
    resolve_step(r);
}

/* ---- discover ------------------------------------------------------------------------------ */
/* `local_ipv4` : adresse privée de l'interface de sortie (UDP `connect`, aucun paquet). */
static bool local_ipv4(uint8_t out[4])
{
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(9)};
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);
    struct sockaddr_in me;
    socklen_t ml = sizeof me;
    bool ok = connect(s, (struct sockaddr *)&a, sizeof a) == 0 && getsockname(s, (struct sockaddr *)&me, &ml) == 0;
    close(s);
    if (!ok) return false;
    memcpy(out, &me.sin_addr, 4);
    return out[0] == 10 || (out[0] == 172 && out[1] >= 16 && out[1] <= 31) || (out[0] == 192 && out[1] == 168);
}

typedef struct discover_t discover_t;
typedef struct {
    discover_t *d;
    char *host, *scheme;
    uint16_t port;
} dprobe_t;

struct discover_t {
    struct event_base *base;
    void *ctx;
    dprobe_t *jobs;
    size_t nj, next, running;
    sj *found;
    st_pair_discover_cb cb;
    void *arg;
};

static void discover_next(discover_t *d);

static int cmp_host(const void *a, const void *b)
{
    const char *x, *y;
    size_t xn, yn;
    (void)sj_as_str(sj_get(*(sj *const *)a, "host"), &x, &xn);
    (void)sj_as_str(sj_get(*(sj *const *)b, "host"), &y, &yn);
    int c = memcmp(x, y, xn < yn ? xn : yn);
    return c ? c : (xn > yn) - (xn < yn);
}

static void discover_got(void *arg, sj *v, bool answered)
{
    (void)answered;
    dprobe_t *j = arg;
    discover_t *d = j->d;
    d->running--;
    if (v) {
        char *url = nullptr;
        const sj *pu = sj_get(v, "pairing_url");
        const char *p;
        size_t n;
        ge_ds needle = {0};
        st_ds_printf(&needle, "//%s", j->host);
        if (pu && sj_as_str(pu, &p, &n)) {
            char *s = st_strndup(p, n);
            char *a = s ? normalized(s) : nullptr;
            free(s);
            if (a && needle.s && strstr(a, needle.s)) url = a;
            else free(a);
        }
        ge_ds_free(&needle);
        if (!url) {
            ge_ds t = {0};
            st_ds_printf(&t, "https://%s:%u", j->host, (unsigned)port_of(v));
            url = t.s ? normalized(t.s) : nullptr;
            ge_ds_free(&t);
        }
        bool dup = false;
        for (size_t i = 0; i < sj_len(d->found); i++) {
            const char *h;
            size_t hn;
            if (sj_as_str(sj_get(sj_at(d->found, i), "host"), &h, &hn) && hn == strlen(j->host) &&
                memcmp(h, j->host, hn) == 0)
                dup = true;
        }
        char *name = st_pair_hub_name(v);
        if (url && name && !dup) {
            sj *f = sj_obj();
            if (f && sj_set(f, "name", sj_str(name)) && sj_set(f, "host", sj_str(j->host)) && sj_set(f, "url", sj_str(url)))
                (void)sj_push(d->found, f);
            else
                sj_free(f);
        }
        free(name);
        free(url);
        sj_free(v);
    }
    discover_next(d);
}

static void discover_next(discover_t *d)
{
    while (d->running < 64 && d->next < d->nj) {
        dprobe_t *j = &d->jobs[d->next++];
        ge_ds o = {0};
        if ((strcmp(j->scheme, "http") == 0 && j->port == 80) || (strcmp(j->scheme, "https") == 0 && j->port == 443))
            st_ds_printf(&o, "%s://%s", j->scheme, j->host);
        else
            st_ds_printf(&o, "%s://%s:%u", j->scheme, j->host, (unsigned)j->port);
        d->running++;
        probe(d->base, d->ctx, o.s ? o.s : "", true, 1, discover_got, j);
        ge_ds_free(&o);
    }
    if (d->running == 0 && d->next >= d->nj) {
        sj *f = d->found;
        if (f && f->kind == SJ_ARR && f->a.n > 1) qsort(f->a.v, f->a.n, sizeof *f->a.v, cmp_host);
        st_pair_discover_cb cb = d->cb;
        void *arg = d->arg;
        for (size_t i = 0; i < d->nj; i++) free(d->jobs[i].host);
        free(d->jobs);
        st_netc_ca_free(d->ctx);
        free(d);
        cb(arg, f);
    }
}

void st_pair_discover(struct event_base *base, st_pair_discover_cb cb, void *arg)
{
    uint8_t me[4];
    discover_t *d = calloc(1, sizeof *d);
    sj *found = sj_arr();
    if (!d || !found || !local_ipv4(me) || !(d->ctx = st_netc_insecure_new())) {
        free(d);
        cb(arg, found);
        return;
    }
    d->base = base;
    d->found = found;
    d->cb = cb;
    d->arg = arg;
    d->jobs = calloc(254 * 2, sizeof *d->jobs);
    for (unsigned k = 1; d->jobs && k <= 254; k++) {
        if (k == me[3]) continue;
        char h[16];
        snprintf(h, sizeof h, "%u.%u.%u.%u", me[0], me[1], me[2], k);
        d->jobs[d->nj++] = (dprobe_t){d, st_strdup(h), (char *)"http", 80};
        d->jobs[d->nj++] = (dprobe_t){d, st_strdup(h), (char *)"https", ST_PAIR_DEFAULT_PORT};
    }
    discover_next(d);
}

/* ---- Session ------------------------------------------------------------------------------- */
struct st_pair_session {
    struct event_base *base;
    void *pinned;   /* AC épinglée */
    void *open_ctx; /* première requête, sans vérification (libéré à sa fin) */
    st_pair_key key;
    char *origin, *path, *ca, *public_key;
    uint64_t deadline;
    char code[10];
    uint8_t nonce[16];
    /* ouverture */
    st_pair_start_cb start_cb;
    void *start_arg;
};

const char *st_pair_session_code(const st_pair_session *s) { return s->code; }
bool st_pair_session_expired(const st_pair_session *s) { return mono_ms() >= s->deadline; }

void st_pair_session_free(st_pair_session *s)
{
    if (!s) return;
    st_netc_ca_free(s->pinned);
    st_netc_ca_free(s->open_ctx);
    st_pair_key_clear(&s->key);
    OPENSSL_cleanse(s->nonce, sizeof s->nonce);
    free(s->origin);
    free(s->path);
    free(s->ca);
    free(s->public_key);
    free(s);
}

/* `body(response)` : 429 → HubBusy ; autre refus ; corps borné à 32 Kio ; JSON. Rend 0 et v, 1
 * (HubBusy), ou -1 et le texte. */
static int reply_body(const st_http_result *r, sj **v, ge_ds *err)
{
    *v = nullptr;
    if (r->status == 429) return 1;
    if (r->kind != ST_HTTP_OK) {
        st_ds_printf(err, "appairage refusé (HTTP %d)", r->status);
        return -1;
    }
    if (r->too_large || r->body.len > MAX_BODY) {
        ge_ds_cat(err, "réponse d'appairage trop grande");
        return -1;
    }
    if (!r->body_ok) {
        ge_ds_cat(err, "error decoding response body");
        return -1;
    }
    *v = sj_parse(r->body.s ? r->body.s : "", r->body.len);
    if (!*v) {
        ge_ds_cat(err, "réponse d'appairage illisible");
        return -1;
    }
    return 0;
}

static bool text_of(const sj *v, const char *k, const char **p, size_t *n)
{
    const sj *x = v && v->kind == SJ_OBJ ? sj_get(v, k) : nullptr;
    return x && sj_as_str(x, p, n);
}

/* Erreur d'envoi : refus du certificat épinglé (`certificate_refusal`) ou « hub injoignable ». */
static void send_error(ge_ds *err, const st_http_result *r)
{
    if (r->cert) {
        const char *why = r->cert == 1   ? "il n'est pas signé par l'autorité de certification enregistrée pour ce hub"
                          : r->cert == 2 ? "il ne porte pas l'adresse utilisée pour joindre le hub"
                          : r->cert == 3 ? "il est expiré"
                          : r->cert == 4 ? "il n'est pas encore valable (horloge de la station ?)"
                                         : "il est invalide";
        st_ds_printf(err,
                     "certificat du hub refusé : %s. Aucune donnée ni jeton n'a été envoyé ; si le hub a changé "
                     "d'autorité, refaire l'appairage",
                     why);
    } else {
        ge_ds_cat(err, "hub injoignable");
    }
}

typedef void (*sreq_cb)(st_pair_session *s, void *arg, int rc, sj *v, const char *err);

typedef struct {
    st_pair_session *s;
    sreq_cb cb;
    void *arg;
} sreq_t;

static void sreq_done(void *arg, st_http_result *r)
{
    sreq_t *q = arg;
    st_pair_session *s = q->s;
    sreq_cb cb = q->cb;
    void *a = q->arg;
    free(q);
    ge_ds err = {0};
    sj *v = nullptr;
    int rc;
    if (r->kind == ST_HTTP_BUILDER || r->kind == ST_HTTP_REQUEST) {
        send_error(&err, r);
        rc = -1;
    } else {
        rc = reply_body(r, &v, &err);
        if (rc == 0 && mono_ms() >= s->deadline) {
            sj_free(v);
            v = nullptr;
            ge_ds_cat(&err, "demande expirée");
            rc = -1;
        }
    }
    cb(s, a, rc, v, err.s ? err.s : "");
    ge_ds_free(&err);
}

/* `request(method, suffix, value)` : requête signée, AC épinglée. */
static void sreq(st_pair_session *s, const char *method, const char *suffix, const sj *value, unsigned timeout_s,
                 sreq_cb cb, void *arg)
{
    if (mono_ms() >= s->deadline) {
        cb(s, arg, -1, nullptr, "demande expirée");
        return;
    }
    ge_ds path = {0}, body = {0}, msg = {0}, sig = {0}, url = {0};
    st_ds_printf(&path, "%s%s", s->path, suffix);
    if (value) sj_write(&body, value);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    int64_t t = (int64_t)ts.tv_sec;
    char tv[24];
    snprintf(tv, sizeof tv, "%lld", (long long)t);
    bool ok = !path.oom && !body.oom &&
              st_pair_sign(&s->key, method, path.s, t, body.s ? body.s : "", body.len, &msg, &sig);
    st_ds_printf(&url, "%s%s", s->origin, path.s ? path.s : "");
    sreq_t *q = ok && !url.oom ? malloc(sizeof *q) : nullptr;
    if (q) {
        *q = (sreq_t){s, cb, arg};
        st_kv h[3] = {{"x-pairing-time", tv}, {"x-pairing-signature", sig.s}, {"content-type", "application/json"}};
        st_http_req rq = {.method = method, .url = url.s, .h = h, .nh = 3, .accept_any = true, .has_body = body.len > 0,
                          .body = body.s ? body.s : "", .n = body.len, .timeout_s = timeout_s ? timeout_s : 10,
                          .tls_ctx = s->pinned, .limit = MAX_BODY + 1, .no_user_agent = true};
        if (!st_http_request(s->base, &rq, sreq_done, q)) {
            free(q);
            q = nullptr;
        }
    }
    ge_ds_free(&path);
    ge_ds_free(&body);
    ge_ds_free(&msg);
    ge_ds_free(&sig);
    ge_ds_free(&url);
    if (!q) cb(s, arg, -1, nullptr, "mémoire épuisée");
}

static void start_end(st_pair_session *s, bool ok, int busy, const char *err)
{
    st_pair_start_cb cb = s->start_cb;
    void *arg = s->start_arg;
    if (!ok) {
        st_pair_session_free(s);
        s = nullptr;
    }
    cb(arg, s, busy == 1, err);
}

static void revealed(st_pair_session *s, void *arg, int rc, sj *v, const char *err)
{
    (void)arg;
    if (rc) {
        start_end(s, false, rc, rc == 1 ? "trop de demandes en attente sur le hub : attendre quelques minutes ou les faire "
                                          "refuser par l'opérateur"
                                        : err);
        return;
    }
    const char *c, *st;
    size_t cn, sn;
    const char *why = nullptr;
    if (!text_of(v, "code", &c, &cn) || !text_of(v, "state", &st, &sn))
        why = "réponse d'appairage incomplète";
    else if (!(cn == strlen(s->code) && memcmp(c, s->code, cn) == 0) ||
             !((sn == 7 && memcmp(st, "pending", 7) == 0) || (sn == 8 && memcmp(st, "accepted", 8) == 0)))
        why = "le code du hub ne correspond pas à cette Station";
    sj_free(v);
    start_end(s, why == nullptr, 0, why);
}

/* Premier certificat (DER) vérifié contre l'AC reçue (racine seule) pour le nom de l'adresse. */
static bool leaf_ok(const uint8_t *der, size_t n, X509 *ca, const char *host)
{
    const unsigned char *p = der;
    X509 *leaf = d2i_X509(nullptr, &p, (long)n);
    X509_STORE *st = X509_STORE_new();
    X509_STORE_CTX *cx = X509_STORE_CTX_new();
    bool ok = leaf && st && cx && X509_STORE_add_cert(st, ca) == 1 && X509_STORE_CTX_init(cx, st, leaf, nullptr) == 1;
    if (ok) {
        X509_VERIFY_PARAM *vp = X509_STORE_CTX_get0_param(cx);
        X509_VERIFY_PARAM_set_purpose(vp, X509_PURPOSE_SSL_SERVER);
        unsigned char ip[16];
        if (inet_pton(AF_INET, host, ip) == 1 || inet_pton(AF_INET6, host, ip) == 1)
            ok = X509_VERIFY_PARAM_set1_ip_asc(vp, host) == 1;
        else
            ok = X509_VERIFY_PARAM_set1_host(vp, host, 0) == 1;
        ok = ok && X509_verify_cert(cx) == 1;
    }
    X509_STORE_CTX_free(cx);
    X509_STORE_free(st);
    X509_free(leaf);
    return ok;
}

/* `CertificateDer::from_pem_slice` : premier élément CERTIFICATE (DER brut). */
static bool first_pem_cert(const char *pem, size_t n, uint8_t **der, size_t *dn)
{
    BIO *b = BIO_new_mem_buf(pem, (int)n);
    bool found = false;
    while (b && !found) {
        char *name = nullptr, *header = nullptr;
        unsigned char *data = nullptr;
        long len = 0;
        if (PEM_read_bio(b, &name, &header, &data, &len) != 1) break;
        if (strcmp(name, "CERTIFICATE") == 0) {
            *der = malloc(len > 0 ? (size_t)len : 1);
            if (*der) {
                memcpy(*der, data, (size_t)len);
                *dn = (size_t)len;
                found = true;
            }
        }
        OPENSSL_free(name);
        OPENSSL_free(header);
        OPENSSL_free(data);
    }
    BIO_free(b);
    return found;
}

static void opened(void *arg, st_http_result *r)
{
    st_pair_session *s = arg;
    /* les objets TLS de la requête gardent leur propre référence au contexte */
    st_netc_ca_free(s->open_ctx);
    s->open_ctx = nullptr;
    ge_ds err = {0};
    sj *v = nullptr;
    uint8_t *der = nullptr;
    size_t dn = 0;
    X509 *ca = nullptr;
    const char *why = nullptr;
    int busy = 0;
    if (r->kind == ST_HTTP_BUILDER || r->kind == ST_HTTP_REQUEST) {
        why = "hub injoignable";
        goto fail;
    }
    if (!r->peer_der) {
        why = "certificat du serveur absent";
        goto fail;
    }
    int rc = reply_body(r, &v, &err);
    if (rc) {
        busy = rc;
        why = rc == 1 ? "trop de demandes en attente sur le hub : attendre quelques minutes ou les faire refuser par "
                        "l'opérateur"
                      : err.s;
        goto fail;
    }
    const char *p, *fa, *id, *hn;
    size_t n, fan, idn, hnn;
    if (!text_of(v, "ca_pem", &p, &n)) {
        why = "réponse d'appairage incomplète";
        goto fail;
    }
    if (!(s->ca = st_strndup(p, n))) goto oom;
    if (!first_pem_cert(s->ca, n, &der, &dn)) {
        why = "AC invalide";
        goto fail;
    }
    char fp[65];
    st_sha256_hex(der, dn, fp);
    if (!text_of(v, "ca_fingerprint_sha256", &fa, &fan)) {
        why = "réponse d'appairage incomplète";
        goto fail;
    }
    ge_ds adv = {0};
    for (size_t i = 0; i < fan; i++)
        if (fa[i] != ':') ge_ds_ch(&adv, (fa[i] >= 'A' && fa[i] <= 'Z') ? (char)(fa[i] + 32) : fa[i]);
    bool same = adv.len == 64 && memcmp(adv.s, fp, 64) == 0;
    ge_ds_free(&adv);
    if (!same) {
        why = "empreinte de l'AC incohérente";
        goto fail;
    }
    const unsigned char *dp = der;
    ca = d2i_X509(nullptr, &dp, (long)dn);
    if (!ca) {
        why = "AC refusée";
        goto fail;
    }
    /* nom du serveur : hôte de l'adresse (ServerName refuse « [::1] ») */
    st_url u;
    ge_sv hs;
    char *host = nullptr;
    if (st_url_parse(s->origin, strlen(s->origin), &u) == ST_URL_OK) {
        if (st_url_host_str(&u, &hs)) host = st_strndup(hs.p, hs.n);
        st_url_free(&u);
    }
    if (!host) {
        why = "adresse du hub sans nom d'hôte";
        goto fail;
    }
    if (host[0] == '[') {
        free(host);
        why = "invalid dns name";
        goto fail;
    }
    bool lok = leaf_ok(r->peer_der, r->peer_der_n, ca, host);
    free(host);
    if (!lok) {
        why = "le certificat du hub ne correspond pas à son AC ou à son adresse";
        goto fail;
    }
    if (!text_of(v, "id", &id, &idn)) {
        why = "réponse d'appairage incomplète";
        goto fail;
    }
    bool id_ok = idn >= 4 && memcmp(id, "pr1.", 4) == 0 && idn <= 64;
    for (size_t i = 0; id_ok && i < idn; i++) {
        unsigned char c = (unsigned char)id[i];
        id_ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '_' ||
                c == '-';
    }
    if (!id_ok) {
        why = "identifiant de demande invalide";
        goto fail;
    }
    ge_ds nonce = {0};
    st_b64_encode(&nonce, s->nonce, 16, false);
    if (!text_of(v, "hub_nonce", &hn, &hnn)) {
        ge_ds_free(&nonce);
        why = "réponse d'appairage incomplète";
        goto fail;
    }
    const char *cerr = nullptr;
    bool cok = st_pair_code(fp, 64, s->public_key, strlen(s->public_key), nonce.s ? nonce.s : "", nonce.len, hn, hnn,
                            s->code, &cerr);
    if (!cok) {
        ge_ds_free(&nonce);
        why = cerr;
        goto fail;
    }
    ge_ds ph = {0};
    st_ds_printf(&ph, "/api/v1/pairing/%.*s", (int)idn, id);
    s->path = st_ds_take(&ph);
    size_t nc = 0;
    s->pinned = st_netc_ca_new(s->ca, strlen(s->ca), &nc);
    sj *body = sj_obj();
    bool ok = s->path && s->pinned && body && sj_set(body, "station_nonce", sj_strn(nonce.s ? nonce.s : "", nonce.len));
    ge_ds_free(&nonce);
    sj_free(v);
    v = nullptr;
    free(der);
    X509_free(ca);
    ge_ds_free(&err);
    if (!ok) {
        sj_free(body);
        start_end(s, false, 0, "mémoire épuisée");
        return;
    }
    sreq(s, "POST", "/reveal", body, 10, revealed, nullptr);
    sj_free(body);
    return;
oom:
    why = "mémoire épuisée";
fail:
    sj_free(v);
    free(der);
    X509_free(ca);
    {
        char *w = st_strdup(why ? why : "");
        ge_ds_free(&err);
        start_end(s, false, busy, w ? w : "mémoire épuisée");
        free(w);
    }
}

void st_pair_session_start(struct event_base *base, const char *address, const char *name, const sj *extra,
                           st_pair_start_cb cb, void *arg)
{
    ge_ds origin = {0}, e = {0};
    if (!st_pair_normalize(address, strlen(address), &origin, &e)) {
        cb(arg, nullptr, false, e.s ? e.s : "");
        ge_ds_free(&origin);
        ge_ds_free(&e);
        return;
    }
    ge_ds_free(&e);
    st_pair_session *s = calloc(1, sizeof *s);
    if (!s) {
        ge_ds_free(&origin);
        cb(arg, nullptr, false, "mémoire épuisée");
        return;
    }
    s->base = base;
    s->origin = st_ds_take(&origin);
    s->start_cb = cb;
    s->start_arg = arg;
    ge_ds pub = {0};
    if (!st_pair_key_generate(&s->key)) {
        ge_ds_free(&pub);
        start_end(s, false, 0, "aléa indisponible");
        return;
    }
    if (!st_pair_key_public(&s->key, &pub) || RAND_bytes(s->nonce, 16) != 1) {
        ge_ds_free(&pub);
        start_end(s, false, 0, "clé indisponible");
        return;
    }
    s->public_key = st_ds_take(&pub);
    s->deadline = mono_ms() + 600000u;
    char commit[65];
    st_sha256_hex(s->nonce, 16, commit);
    sj *body = sj_obj();
    ge_sv nm = ge_sv_take_chars(ge_sv_cstr(name), 64);
    bool ok = body && s->origin && s->public_key && sj_set(body, "station_pub", sj_str(s->public_key)) &&
              sj_set(body, "commit", sj_str(commit)) && sj_set(body, "name", sj_strn(nm.p, nm.n));
    static const char *K[] = {"lat", "lon", "receivers", "mountpoints", "pipelines"};
    for (size_t i = 0; ok && extra && extra->kind == SJ_OBJ && i < 5; i++) {
        const sj *x = sj_get(extra, K[i]);
        if (x) ok = sj_set(body, K[i], sj_clone(x));
    }
    ge_ds js = {0}, url = {0};
    if (ok) sj_write(&js, body);
    sj_free(body);
    st_ds_printf(&url, "%s/api/v1/pairing", s->origin ? s->origin : "");
    void *ctx = ok ? st_netc_insecure_new() : nullptr;
    st_kv h[1] = {{"content-type", "application/json"}};
    st_http_req rq = {.method = "POST", .url = url.s ? url.s : "", .h = h, .nh = 1, .accept_any = true, .has_body = true,
                      .body = js.s ? js.s : "", .n = js.len, .timeout_s = 10, .tls_ctx = ctx, .limit = MAX_BODY + 1,
                      .no_user_agent = true};
    s->open_ctx = ctx;
    ok = ok && ctx && !js.oom && !url.oom && st_http_request(base, &rq, opened, s);
    ge_ds_free(&js);
    ge_ds_free(&url);
    if (!ok) start_end(s, false, 0, "mémoire épuisée");
}

/* ---- poll, cancel, confirm ----------------------------------------------------------------- */
typedef struct {
    st_pair_poll_cb cb;
    void *arg;
} poll_t;

static void polled(st_pair_session *s, void *arg, int rc, sj *v, const char *err)
{
    poll_t *p = arg;
    st_pair_poll_cb cb = p->cb;
    void *a = p->arg;
    free(p);
    if (rc) {
        cb(a, -1, nullptr, nullptr, nullptr, rc == 1 ? "trop de demandes en attente sur le hub : attendre quelques "
                                                       "minutes ou les faire refuser par l'opérateur"
                                                     : err);
        return;
    }
    char *state;
    sj *meta;
    bool has;
    st_pair_binding *b = calloc(1, sizeof *b);
    const char *why = nullptr;
    int r = b ? st_pair_poll_reply(v, s->code, s->ca, s->origin, &state, &meta, &has, b, &why) : -2;
    sj_free(v);
    if (r) {
        free(b);
        cb(a, -1, nullptr, nullptr, nullptr, r == -2 ? "mémoire épuisée" : why);
        return;
    }
    if (!has) {
        free(b);
        b = nullptr;
    }
    cb(a, 0, state, meta, b, nullptr);
}

void st_pair_session_poll(st_pair_session *s, st_pair_poll_cb cb, void *arg)
{
    poll_t *p = malloc(sizeof *p);
    if (!p) {
        cb(arg, -1, nullptr, nullptr, nullptr, "mémoire épuisée");
        return;
    }
    *p = (poll_t){cb, arg};
    sreq(s, "GET", "", nullptr, 10, polled, p);
}

typedef struct {
    st_pair_done_cb cb;
    void *arg;
    bool cancel;
} done_t;

static void acked(st_pair_session *s, void *arg, int rc, sj *v, const char *err)
{
    (void)s;
    done_t *d = arg;
    st_pair_done_cb cb = d->cb;
    void *a = d->arg;
    bool cancel = d->cancel;
    free(d);
    if (rc) {
        cb(a, rc == 1 ? "trop de demandes en attente sur le hub : attendre quelques minutes ou les faire refuser par "
                        "l'opérateur"
                      : err,
           nullptr);
        return;
    }
    const char *st;
    size_t n;
    char *state = nullptr;
    const char *why = nullptr;
    if (!text_of(v, "state", &st, &n))
        why = "réponse d'appairage incomplète";
    else if (cancel && !((n == 9 && memcmp(st, "cancelled", 9) == 0) || (n == 7 && memcmp(st, "refused", 7) == 0) ||
                         (n == 7 && memcmp(st, "expired", 7) == 0)))
        why = "annulation non acquittée";
    else if (!cancel && !(n == 4 && memcmp(st, "done", 4) == 0))
        why = "confirmation non acquittée";
    else
        state = st_strndup(st, n);
    sj_free(v);
    cb(a, why, state);
    free(state);
}

static void post_empty(st_pair_session *s, const char *suffix, unsigned timeout_s, bool cancel, st_pair_done_cb cb,
                       void *arg)
{
    done_t *d = malloc(sizeof *d);
    sj *o = sj_obj();
    if (!d || !o) {
        free(d);
        sj_free(o);
        cb(arg, "mémoire épuisée", nullptr);
        return;
    }
    *d = (done_t){cb, arg, cancel};
    sreq(s, "POST", suffix, o, timeout_s, acked, d);
    sj_free(o);
}

void st_pair_session_cancel(st_pair_session *s, st_pair_done_cb cb, void *arg)
{
    post_empty(s, "/withdraw", 5, true, cb, arg);
}

void st_pair_session_confirm(st_pair_session *s, st_pair_done_cb cb, void *arg)
{
    post_empty(s, "/confirm", 10, false, cb, arg);
}

/* `remember(base, url)` */
void st_pair_remember(const char *base, const char *url)
{
    ge_ds p = {0};
    st_ds_printf(&p, "%s/%s", base, ST_PAIR_LAST_HUB);
    FILE *f = p.oom ? nullptr : fopen(p.s, "w");
    if (f) {
        fprintf(f, "%s\n", url);
        fclose(f);
    }
    ge_ds_free(&p);
}

/* Propre au C (page Vigie « Réglages › Appairage ») : temps restant avant l'expiration de la
 * demande, en millisecondes (0 une fois expirée). */
uint64_t st_pair_session_remaining_ms(const st_pair_session *s)
{
    uint64_t now = mono_ms();
    return now >= s->deadline ? 0 : s->deadline - now;
}
