/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/garde.rs, partie pure (voir st_garde.h). */
#include "station/st_garde.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include "station/st_etats.h"
#include "station/st_valid.h"
#include "st_util.h"

static void lower(char *p, size_t n)
{
    for (size_t k = 0; k < n; k++)
        if (p[k] >= 'A' && p[k] <= 'Z') p[k] = (char)(p[k] + 32);
}

void st_host_name(ge_ds *d, const char *host, size_t n)
{
    ge_sv h = ge_sv_trim(ge_sv_of(host, n));
    ge_sv name;
    size_t colons = 0;
    for (size_t k = 0; k < h.n; k++) colons += h.p[k] == ':';
    if (h.n && h.p[0] == '[') {
        size_t e = 1;
        while (e < h.n && h.p[e] != ']') e++;
        name = ge_sv_of(h.p + 1, e - 1);
    } else if (colons > 1) {
        name = h;
    } else {
        size_t e = 0;
        while (e < h.n && h.p[e] != ':') e++;
        name = ge_sv_of(h.p, e);
    }
    while (name.n && name.p[name.n - 1] == '.') name.n--;
    size_t at = d->len;
    ge_ds_catn(d, "", 0);
    ge_ds_sv(d, name);
    if (!d->oom) lower(d->s + at, d->len - at);
}

void st_declared_hosts(const char *env, char ***out, size_t *n)
{
    *out = nullptr;
    *n = 0;
    if (!env) return;
    size_t cap = 0;
    const char *p = env;
    for (;;) {
        const char *c = strchr(p, ',');
        size_t l = c ? (size_t)(c - p) : strlen(p);
        ge_sv s = ge_sv_trim(ge_sv_of(p, l));
        while (s.n && s.p[s.n - 1] == '.') s.n--;
        if (s.n) {
            if (*n == cap) {
                cap = cap ? cap * 2 : 4;
                char **nv = realloc(*out, cap * sizeof *nv);
                if (!nv) return;
                *out = nv;
            }
            char *x = st_strndup(s.p, s.n);
            if (!x) return;
            lower(x, s.n);
            (*out)[(*n)++] = x;
        }
        if (!c) break;
        p = c + 1;
    }
}

bool st_host_allowed(const char *host, size_t n, char *const *declared, size_t nd)
{
    ge_ds d = {0};
    st_host_name(&d, host, n);
    bool ok = false;
    if (d.len) {
        bool dot = memchr(d.s, '.', d.len) != nullptr;
        ok = st_rust_ip_addr_ok(d.s, d.len) || !dot || (d.len >= 6 && memcmp(d.s + d.len - 6, ".local", 6) == 0);
        for (size_t k = 0; !ok && k < nd; k++) ok = strlen(declared[k]) == d.len && memcmp(declared[k], d.s, d.len) == 0;
    }
    ge_ds_free(&d);
    return ok;
}

static bool ends(const char *s, size_t n, const char *suf, size_t *keep)
{
    size_t l = strlen(suf);
    if (n >= l && memcmp(s + n - l, suf, l) == 0) {
        *keep = n - l;
        return true;
    }
    return false;
}

bool st_origin_allowed(const char *origin, const char *host, const char *sfs)
{
    if (!origin) return !(sfs && strcmp(sfs, "same-origin") != 0 && strcmp(sfs, "none") != 0);
    ge_sv o = ge_sv_trim(ge_sv_cstr(origin));
    size_t i = 0;
    while (i + 3 <= o.n && memcmp(o.p + i, "://", 3) != 0) i++;
    if (i + 3 > o.n) return false;
    ge_sv scheme = ge_sv_of(o.p, i), rest = ge_sv_of(o.p + i + 3, o.n - i - 3);
    size_t al = 0;
    while (al < rest.n && rest.p[al] != '/') al++;
    char *auth = st_strndup(rest.p, al);
    if (!auth) return false;
    lower(auth, al);
    const char *def;
    if (ge_sv_eq(scheme, "http"))
        def = ":80";
    else if (ge_sv_eq(scheme, "https"))
        def = ":443";
    else {
        free(auth);
        return false;
    }
    size_t keep;
    if (ends(auth, al, def, &keep)) al = keep;
    ge_sv h = ge_sv_trim(ge_sv_cstr(host ? host : ""));
    char *hc = st_strndup(h.p, h.n);
    if (!hc) {
        free(auth);
        return false;
    }
    lower(hc, h.n);
    size_t hl = h.n;
    if (ends(hc, hl, ":80", &keep) || ends(hc, hl, ":443", &keep)) hl = keep;
    bool ok = al == hl && memcmp(auth, hc, al) == 0;
    free(auth);
    free(hc);
    return ok;
}

bool st_is_write(const char *method, const char *upgrade)
{
    bool read = !strcmp(method, "GET") || !strcmp(method, "HEAD") || !strcmp(method, "OPTIONS");
    if (!read) return true;
    if (!upgrade) return false;
    const char *ws = "websocket";
    if (strlen(upgrade) != 9) return false;
    for (int k = 0; k < 9; k++) {
        char c = upgrade[k];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != ws[k]) return false;
    }
    return true;
}

/* ---- PerAddress -------------------------------------------------------------------------- */
#define NS 1000000000ull

void st_per_address_init(st_per_address *p) { memset(p, 0, sizeof *p); }
void st_per_address_free(st_per_address *p)
{
    for (size_t k = 0; k < p->n; k++) free(p->e[k].key);
    free(p->e);
    memset(p, 0, sizeof *p);
}

static st_addr_entry *find(const st_per_address *p, const char *key)
{
    for (size_t k = 0; k < p->n; k++)
        if (strcmp(p->e[k].key, key) == 0) return &p->e[k];
    return nullptr;
}

static uint64_t since(uint64_t now, uint64_t t) { return now > t ? now - t : 0; } /* duration_since saturée */

bool st_per_address_locked(const st_per_address *p, const char *key, uint64_t now, uint64_t *secs)
{
    const st_addr_entry *e = find(p, key);
    if (!e || !e->locked || !(e->until > now)) return false;
    uint64_t s = (e->until - now) / NS;
    *secs = s ? s : 1;
    return true;
}

bool st_per_address_fail(st_per_address *p, const char *key, uint64_t now, uint64_t *secs)
{
    if (p->n > 5000) {
        size_t k = 0;
        for (size_t i = 0; i < p->n; i++) {
            if (since(now, p->e[i].last) < 3600 * NS)
                p->e[k++] = p->e[i];
            else
                free(p->e[i].key);
        }
        p->n = k;
    }
    st_addr_entry *e = find(p, key);
    if (!e) {
        if (p->n == p->cap) {
            size_t nc = p->cap ? p->cap * 2 : 8;
            st_addr_entry *nv = realloc(p->e, nc * sizeof *nv);
            if (!nv) return false;
            p->e = nv;
            p->cap = nc;
        }
        char *k = st_strdup(key);
        if (!k) return false;
        p->e[p->n] = (st_addr_entry){k, 0, now, false, 0};
        e = &p->e[p->n++];
    }
    if (since(now, e->last) > 3600 * NS) e->fails = 0;
    e->fails++;
    e->last = now;
    if (e->fails <= ST_FREE_FAILURES) return false;
    uint32_t sh = e->fails - ST_FREE_FAILURES - 1;
    if (sh > 10) sh = 10;
    uint64_t s = 30ull << sh;
    if (s > 900) s = 900;
    e->locked = true;
    e->until = now + s * NS;
    *secs = s;
    return true;
}

void st_per_address_success(st_per_address *p, const char *key)
{
    st_addr_entry *e = find(p, key);
    if (!e) return;
    free(e->key);
    *e = p->e[--p->n];
}

/* ---- Oubli ------------------------------------------------------------------------------- */
void st_token_hash(const char *token, size_t n, char out[65])
{
    ge_sv t = ge_sv_trim(ge_sv_of(token, n));
    unsigned char md[32];
    unsigned int l = 0;
    if (!EVP_Digest(t.p, t.n, md, &l, EVP_sha256(), nullptr)) memset(md, 0, sizeof md);
    for (int k = 0; k < 32; k++) snprintf(out + 2 * k, 3, "%02x", md[k]);
    OPENSSL_cleanse(md, sizeof md);
}

void st_oubli_issue_with(st_oubli *o, uint64_t now, const char *token)
{
    st_token_hash(token, strlen(token), o->hash);
    o->pending = true;
    o->until = now + ST_RESET_TTL_NS;
}

bool st_oubli_issue(st_oubli *o, uint64_t now, char out[49])
{
    unsigned char b[24];
    if (RAND_bytes(b, sizeof b) != 1) memset(b, 0, sizeof b); /* le Rust ignore aussi l'échec */
    for (int k = 0; k < 24; k++) snprintf(out + 2 * k, 3, "%02x", b[k]);
    OPENSSL_cleanse(b, sizeof b);
    st_oubli_issue_with(o, now, out);
    return true;
}

bool st_oubli_consume(st_oubli *o, const char *token, size_t n, uint64_t now)
{
    if (!o->pending) return false;
    char h[65];
    st_token_hash(token, n, h);
    bool ok = o->until > now && strcmp(h, o->hash) == 0;
    OPENSSL_cleanse(h, sizeof h);
    if (ok) st_oubli_cancel(o);
    return ok;
}

void st_oubli_cancel(st_oubli *o)
{
    OPENSSL_cleanse(o->hash, sizeof o->hash);
    o->pending = false;
}

void st_garde_note_at(const char *base, const char *title, const char *reason, const char *cause, const char *todo,
                      int64_t id_ms, const char *at_utc)
{
    st_etats_record_event_at(base, "securite", "warn", title, reason, cause, todo, id_ms, at_utc);
}
