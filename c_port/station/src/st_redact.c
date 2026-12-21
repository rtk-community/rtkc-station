/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/diag/redact.rs et de system::redact (voir st_redact.h). */
#include "station/st_redact.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"
#include "st_util.h"

static const char MASK[] = ST_REDACT_MASK;
#define MASK_LEN (sizeof MASK - 1)

/* Longueur du caractère en p[i] (un octet invalide compte pour un) et son point de code. */
static size_t ch_at(const char *p, size_t n, size_t i, uint32_t *cp)
{
    size_t l = gc_utf8_decode((const uint8_t *)p + i, n - i, cp);
    if (l == 0) {
        *cp = 0xFFFD;
        return 1;
    }
    return l;
}

static bool is_ws_at(const char *p, size_t n, size_t i, size_t *len)
{
    uint32_t cp;
    *len = ch_at(p, n, i, &cp);
    return gc_is_unicode_whitespace(cp);
}

/* ---- system::redact ---------------------------------------------------------------------- */
static bool code_char(unsigned char c)
{
    return (c >= 'A' && c <= 'Z' && c != 'I' && c != 'O') || (c >= '2' && c <= '9');
}
static bool alnum(unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

char *st_system_redact(const char *s, size_t n, size_t *out_n)
{
    const unsigned char *b = (const unsigned char *)s;
    ge_ds out = {0};
    ge_ds_catn(&out, "", 0);
    size_t i = 0;
    while (i < n) {
        if (i + 11 <= n && b[i + 5] == '-') {
            bool ok = true;
            for (size_t k = 0; k < 5 && ok; k++) ok = code_char(b[i + k]) && code_char(b[i + 6 + k]);
            if (ok && (i == 0 || !alnum(b[i - 1])) && (i + 11 == n || !alnum(b[i + 11]))) {
                ge_ds_cat(&out, "•••••-•••••");
                i += 11;
                continue;
            }
        }
        uint32_t cp;
        size_t l = ch_at(s, n, i, &cp);
        ge_ds_catn(&out, s + i, l);
        i += l;
    }
    if (out_n) *out_n = out.len;
    return st_ds_take(&out);
}

/* ---- secret_name ------------------------------------------------------------------------- */
static const char *const SECRET_NAMES[12] = {"password", "passwd", "pwd",    "pass",
                                             "token",    "secret", "api_key", "apikey",
                                             "auth",     "community", "cookie", "credential"};

static bool sv_ends(const char *p, size_t n, const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    return n >= la + lb && memcmp(p + n - la - lb, a, la) == 0 && memcmp(p + n - lb, b, lb) == 0;
}
static bool sv_starts(const char *p, size_t n, const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    return n >= la + lb && memcmp(p, a, la) == 0 && memcmp(p + la, b, lb) == 0;
}
static bool sv_has(const char *p, size_t n, const char *lit)
{
    return st_sv_contains(ge_sv_of(p, n), lit);
}

bool st_redact_secret_name(const char *name, size_t n)
{
    char *low = st_strndup(name, n);
    if (!low) return false;
    for (size_t k = 0; k < n; k++)
        if (low[k] >= 'A' && low[k] <= 'Z') low[k] = (char)(low[k] - 'A' + 'a');
    size_t a = 0, e = n;
    while (a < e && (low[a] == '"' || low[a] == '\'')) a++;
    while (e > a && (low[e - 1] == '"' || low[e - 1] == '\'')) e--;
    const char *p = low + a;
    size_t m = e - a;
    bool hit = false;
    for (size_t k = 0; k < 12 && !hit; k++) {
        const char *s = SECRET_NAMES[k];
        size_t sl = strlen(s);
        hit = (m == sl && memcmp(p, s, sl) == 0) || sv_ends(p, m, "_", s) || sv_ends(p, m, "-", s) ||
              sv_starts(p, m, s, "_") || (sl > 4 && sv_has(p, m, s));
    }
    free(low);
    return hit;
}

/* ---- url_credentials --------------------------------------------------------------------- */
static size_t find_lit(const char *p, size_t n, size_t from, const char *lit)
{
    size_t l = strlen(lit);
    for (size_t i = from; i + l <= n; i++)
        if (memcmp(p + i, lit, l) == 0) return i;
    return SIZE_MAX;
}

static void url_credentials(ge_ds *out, const char *s, size_t n)
{
    size_t rest = 0;
    for (;;) {
        size_t i = find_lit(s, n, rest, "://");
        if (i == SIZE_MAX) break;
        ge_ds_catn(out, s + rest, i + 3 - rest);
        rest = i + 3;
        size_t end = rest;
        while (end < n) {
            size_t l;
            if (is_ws_at(s, n, end, &l) || s[end] == '/' || s[end] == '"' || s[end] == '\'') break;
            end += l;
        }
        size_t at = SIZE_MAX;
        for (size_t k = rest; k < end; k++)
            if (s[k] == '@') at = k;
        if (at != SIZE_MAX) {
            size_t colon = SIZE_MAX;
            for (size_t k = rest; k < at; k++)
                if (s[k] == ':') {
                    colon = k;
                    break;
                }
            if (colon != SIZE_MAX) {
                ge_ds_catn(out, s + rest, colon - rest);
                ge_ds_ch(out, ':');
                ge_ds_cat(out, MASK);
            } else {
                ge_ds_cat(out, MASK);
            }
            ge_ds_catn(out, s + at, end - at);
            rest = end;
        }
    }
    ge_ds_catn(out, s + rest, n - rest);
}

/* ---- authorization ----------------------------------------------------------------------- */
static bool eq_ascii_ci(const char *p, size_t n, const char *lit)
{
    size_t l = strlen(lit);
    if (n != l) return false;
    for (size_t k = 0; k < n; k++) {
        unsigned char c = (unsigned char)p[k];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        if (c != (unsigned char)lit[k]) return false;
    }
    return true;
}

static size_t find_ci(const char *s, size_t n, const char *key)
{
    size_t l = strlen(key);
    for (size_t i = 0; i + l <= n; i++) {
        size_t k = 0;
        for (; k < l; k++) {
            unsigned char c = (unsigned char)s[i + k];
            if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
            if (c != (unsigned char)key[k]) break;
        }
        if (k == l) return i;
    }
    return SIZE_MAX;
}

static void authorization(ge_ds *out, const char *s, size_t n)
{
    static const char *const KEYS[3] = {"authorization:", "basic ", "bearer "};
    for (int q = 0; q < 3; q++) {
        size_t i = find_ci(s, n, KEYS[q]);
        if (i == SIZE_MAX) continue;
        size_t start = i + strlen(KEYS[q]);
        const char *tail = s + start;
        size_t tn = n - start;
        size_t skip = 0;
        while (skip < tn) {
            size_t l;
            if (!is_ws_at(tail, tn, skip, &l)) break;
            skip += l;
        }
        size_t tok_end = skip;
        while (tok_end < tn) {
            size_t l;
            if (is_ws_at(tail, tn, tok_end, &l) || tail[tok_end] == '"' || tail[tok_end] == ',')
                break;
            tok_end += l;
        }
        const char *word = tail + skip;
        size_t wl = tok_end - skip;
        if (q == 0 && (eq_ascii_ci(word, wl, "basic") || eq_ascii_ci(word, wl, "bearer"))) continue;
        if (wl >= 6 && !(wl == MASK_LEN && memcmp(word, MASK, MASK_LEN) == 0)) {
            ge_ds_catn(out, s, start + skip);
            ge_ds_cat(out, MASK);
            authorization(out, s + start + tok_end, n - start - tok_end);
            return;
        }
    }
    ge_ds_catn(out, s, n);
}

/* ---- assignments ------------------------------------------------------------------------- */
static bool ascii_ws(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }

static void assignments(ge_ds *out, const char *s, size_t n)
{
    const unsigned char *b = (const unsigned char *)s;
    size_t i = 0, last = 0;
    while (i < n) {
        unsigned char c = b[i];
        if (c == '=' || c == ':') {
            size_t j = i;
            while (j > 0 && (alnum(b[j - 1]) || b[j - 1] == '_' || b[j - 1] == '-' ||
                             b[j - 1] == '"' || b[j - 1] == '\''))
                j--;
            if (j < i && st_redact_secret_name(s + j, i - j)) {
                size_t k = i + 1;
                while (k < n && b[k] == ' ') k++;
                int quote = -1;
                if (k < n && (b[k] == '"' || b[k] == '\'')) quote = b[k++];
                size_t start = k;
                while (k < n) {
                    unsigned char ch = b[k];
                    bool stop = quote >= 0 ? ch == quote
                                           : (ascii_ws(ch) || ch == ',' || ch == ';' || ch == '&' ||
                                              ch == '}' || ch == ')');
                    if (stop) break;
                    k++;
                }
                if (k > start && !(k - start == MASK_LEN && memcmp(s + start, MASK, MASK_LEN) == 0)) {
                    ge_ds_catn(out, s + last, start - last);
                    ge_ds_cat(out, MASK);
                    last = k;
                    i = k;
                    continue;
                }
            }
        }
        i++;
    }
    ge_ds_catn(out, s + last, n - last);
}

char *st_redact_text(const char *s, size_t n, size_t *out_n)
{
    size_t an;
    char *a = st_system_redact(s, n, &an);
    if (!a) return nullptr;
    ge_ds b = {0}, c = {0}, d = {0};
    url_credentials(&b, a, an);
    free(a);
    ge_ds_catn(&b, "", 0);
    authorization(&c, b.s ? b.s : "", b.len);
    ge_ds_catn(&c, "", 0);
    assignments(&d, c.s ? c.s : "", c.len);
    ge_ds_catn(&d, "", 0);
    bool oom = b.oom || c.oom;
    ge_ds_free(&b);
    ge_ds_free(&c);
    if (oom) {
        ge_ds_free(&d);
        return nullptr;
    }
    if (out_n) *out_n = d.len;
    return st_ds_take(&d);
}

bool st_redact_json(sj *v)
{
    if (!v) return true;
    switch (v->kind) {
    case SJ_OBJ:
        for (size_t k = 0; k < v->o.n; k++) {
            sj *x = v->o.m[k].v;
            if (st_redact_secret_name(v->o.m[k].k, v->o.m[k].kn) && x->kind != SJ_NULL &&
                x->kind != SJ_BOOL) {
                sj *m = sj_str(MASK);
                if (!m) return false;
                sj_free(x);
                v->o.m[k].v = m;
            } else if (!st_redact_json(x)) {
                return false;
            }
        }
        return true;
    case SJ_ARR:
        for (size_t k = 0; k < v->a.n; k++)
            if (!st_redact_json(v->a.v[k])) return false;
        return true;
    case SJ_STR: {
        size_t tn;
        char *t = st_redact_text(v->s.p, v->s.n, &tn);
        if (!t) return false;
        free(v->s.p);
        v->s.p = t;
        v->s.n = tn;
        return true;
    }
    default: return true;
    }
}
