/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Caster NTRIP local, partie sans réseau (lot A, tranche 2). Voir st_lcaster.h. */
#include "station/st_version.h"
#include "station/st_provenance.h"
#include "station/st_lcaster.h"
#include "st_table.h"

#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>

#include "station/st_uiauth.h"
#include "../../station/src/st_util.h"

/* En-tête Server du caster local : nouveau nom dans le programme unique (décision du 17/12/2026). */
#define AGENT st_prov_texte("RTK Community-Station/" ST_VERSION, "RTKC-Station/" ST_VERSION)

void st_lc_request_free(st_lc_request *r)
{
    free(r->path);
    free(r->authorization);
    *r = (st_lc_request){0};
}

/* Copie de n octets, octets nuls compris, plus un zéro final. */
static char *copie(const char *p, size_t n)
{
    char *c = malloc(n + 1);
    if (!c) return nullptr;
    if (n) memcpy(c, p, n);
    c[n] = 0;
    return c;
}

bool st_lc_parse_request(const char *head, size_t n, st_lc_request *out)
{
    *out = (st_lc_request){0};
    size_t i = 0;
    bool first = true;
    while (i <= n) {
        size_t j = i;
        while (j + 1 < n && !(head[j] == '\r' && head[j + 1] == '\n')) j++;
        if (j + 1 >= n) j = n;
        ge_sv line = ge_sv_of(head + i, j - i);
        if (first) {
            first = false;
            ge_ws_iter it = ge_ws(line);
            ge_sv m, p;
            if (!ge_ws_next(&it, &m) || !ge_sv_eq(m, "GET") || !ge_ws_next(&it, &p)) return false;
            out->path = copie(p.p, p.n);
            if (!out->path) return false;
            out->path_len = p.n;
        } else {
            const char *c = memchr(line.p, ':', line.n);
            if (c) {
                ge_sv k = ge_sv_trim(ge_sv_of(line.p, (size_t)(c - line.p)));
                ge_sv v = ge_sv_trim(ge_sv_of(c + 1, line.n - (size_t)(c - line.p) - 1));
                if (ge_sv_eq_ignore_ascii_case(k, ge_sv_cstr("ntrip-version")) &&
                    ge_sv_eq_ignore_ascii_case(v, ge_sv_cstr("Ntrip/2.0")))
                    out->v2 = true;
                if (ge_sv_eq_ignore_ascii_case(k, ge_sv_cstr("authorization"))) {
                    free(out->authorization);
                    out->authorization = copie(v.p, v.n);
                    out->authorization_len = v.n;
                    if (!out->authorization) {
                        st_lc_request_free(out);
                        return false;
                    }
                }
            }
        }
        if (j >= n) break;
        i = j + 2;
    }
    return true;
}

bool st_lc_authorized(const st_lc_settings *s, const char *header)
{
    return st_lc_authorized_n(s, header, header ? strlen(header) : 0);
}

bool st_lc_authorized_n(const st_lc_settings *s, const char *header, size_t n)
{
    if (!s->user) return true;
    if (!header) return false;
    if (n < 6 || !(memcmp(header, "Basic ", 6) == 0 || memcmp(header, "basic ", 6) == 0)) return false;
    /* reste trimé puis décodé : un octet nul n'est ni un blanc ni du base64, donc refusé */
    ge_sv t = ge_sv_trim(ge_sv_of(header + 6, n - 6));
    uint8_t *raw = nullptr;
    size_t rn = 0;
    ge_ds err = {0};
    int r = st_b64_decode(t.p, t.n, &raw, &rn, &err);
    ge_ds_free(&err);
    if (r != 0) return false;
    size_t ul = strlen(s->user), pl = strlen(s->password);
    bool ok = rn == ul + 1 + pl;
    if (ok) {
        uint8_t acc = 0;
        for (size_t i = 0; i < rn; i++) {
            uint8_t w = i < ul ? (uint8_t)s->user[i] : i == ul ? (uint8_t)':' : (uint8_t)s->password[i - ul - 1];
            acc |= raw[i] ^ w;
        }
        ok = acc == 0;
    }
    if (raw) OPENSSL_cleanse(raw, rn);
    free(raw);
    return ok;
}

static void clean(ge_ds *d, const char *t)
{
    for (; *t; t++) ge_ds_ch(d, (*t == ';' || *t == '\r' || *t == '\n') ? ' ' : *t);
}

static void describe(ge_ds *d, const st_lc_settings *s, const st_table *table, uint64_t now)
{
    double lat = s->has_approx ? s->lat : 0.0, lon = s->has_approx ? s->lon : 0.0;
    ge_ds_cat(d, "STR;");
    clean(d, s->mountpoint);
    ge_ds_ch(d, ';');
    clean(d, s->name);
    if (table) {
        st_table_describe(d, s, table, now);
        return;
    }
    /* Réseau et générateur : nouveau nom dans le programme unique (décision du 17/12/2026). */
    st_ds_printf(d, ";RTCM 3.3;;2;GNSS;%s;FRA;", st_prov_texte("RTK Community", "RTKC"));
    ge_ds_fixed(d, lat, 0, 1);
    ge_ds_ch(d, ';');
    ge_ds_fixed(d, lon, 0, 1);
    st_ds_printf(d, ";0;0;%s;none;%s;N;0;\r\nENDSOURCETABLE\r\n", st_prov_texte("Station de RTK Community", "RTKC Station"), s->user ? "B" : "N");
}

void st_lc_sourcetable(ge_ds *d, const st_lc_settings *s) { describe(d, s, nullptr, 0); }

void st_lc_sourcetable_response(ge_ds *d, const st_lc_settings *s, bool v2)
{
    st_table_response(d, s, v2, nullptr, 0);
}

void st_table_response(ge_ds *d, const st_lc_settings *s, bool v2, const st_table *table, uint64_t now)
{
    ge_ds body = {0};
    describe(&body, s, table, now);
    if (v2)
        st_ds_printf(d,
                     "HTTP/1.1 200 OK\r\nNtrip-Version: Ntrip/2.0\r\nServer: %s\r\nContent-Type: "
                     "gnss/sourcetable\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                     AGENT, body.len);
    else
        st_ds_printf(d, "SOURCETABLE 200 OK\r\nServer: %s\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\n\r\n",
                     AGENT, body.len);
    ge_ds_catn(d, body.s ? body.s : "", body.len);
    ge_ds_free(&body);
}

void st_lc_simple(ge_ds *d, bool v2, const char *code, const char *extra)
{
    st_ds_printf(d, "%s %s\r\n%sServer: %s\r\nConnection: close\r\nContent-Length: 0\r\n%s\r\n",
                 v2 ? "HTTP/1.1" : "HTTP/1.0", code, v2 ? "Ntrip-Version: Ntrip/2.0\r\n" : "", AGENT, extra);
}

void st_lc_attempts_free(st_lc_attempts *a)
{
    free(a->v);
    *a = (st_lc_attempts){0};
}

int st_lc_attempts_allow(st_lc_attempts *a, const uint8_t ip[16], int64_t now_ms)
{
    size_t k = 0;
    for (size_t i = 0; i < a->n; i++) {
        int64_t d = now_ms - a->v[i].start_ms;
        if (d < 0) d = 0; /* saturating_duration_since */
        if (d < 60000) a->v[k++] = a->v[i];
    }
    a->n = k;
    st_lc_attempt *e = nullptr;
    for (size_t i = 0; i < a->n && !e; i++)
        if (memcmp(a->v[i].ip, ip, 16) == 0) e = &a->v[i];
    if (a->n >= 1024 && !e) return 0;
    if (!e) {
        if (a->n == a->cap) {
            size_t c = a->cap ? a->cap * 2 : 16;
            st_lc_attempt *v = realloc(a->v, c * sizeof *v);
            if (!v) return -1;
            a->v = v;
            a->cap = c;
        }
        e = &a->v[a->n++];
        memcpy(e->ip, ip, 16);
        e->start_ms = now_ms;
        e->count = 0;
    }
    if (e->count >= 10) return 0;
    e->count++;
    return 1;
}
