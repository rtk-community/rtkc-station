/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Lecteur TOML (voir st_toml.h). Suit toml_parser 1.1.5 (lexème « atome », jonction des
 * scalaires, décodeur des scalaires) et toml 1.2.1 (de/parser : tables courantes, implicites,
 * pointées, en ligne, tableaux de tables), et toml_datetime 1.1.3 (lecture et affichage). */
#include "station/st_toml.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"
#include "st_util.h"

/* ---- Valeurs ----------------------------------------------------------------------------- */
static st_tv *tv_new(st_tv_kind k)
{
    st_tv *v = calloc(1, sizeof *v);
    if (v) v->kind = k;
    return v;
}

void st_tv_free(st_tv *v)
{
    if (!v) return;
    free(v->s);
    for (size_t k = 0; k < v->n; k++) st_tv_free(v->items[k]);
    free(v->items);
    for (size_t k = 0; k < v->nk; k++) {
        free(v->kv[k].k);
        st_tv_free(v->kv[k].v);
    }
    free(v->kv);
    free(v);
}

static int kcmp(const char *a, size_t an, const char *b, size_t bn)
{
    size_t m = an < bn ? an : bn;
    int c = m ? memcmp(a, b, m) : 0;
    return c ? c : (an < bn ? -1 : an > bn ? 1 : 0);
}

static size_t tfind(const st_tv *t, const char *k, size_t kn, bool *found)
{
    size_t lo = 0, hi = t->nk;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = kcmp(t->kv[mid].k, t->kv[mid].kn, k, kn);
        if (!c) {
            *found = true;
            return mid;
        }
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    *found = false;
    return lo;
}

const st_tv *st_tv_getn(const st_tv *t, const char *k, size_t kn)
{
    if (!t || t->kind != ST_TV_TAB) return nullptr;
    bool f;
    size_t at = tfind(t, k, kn, &f);
    return f ? t->kv[at].v : nullptr;
}
const st_tv *st_tv_get(const st_tv *t, const char *k) { return st_tv_getn(t, k, strlen(k)); }
static st_tv *tget(st_tv *t, const char *k, size_t kn) { return (st_tv *)st_tv_getn(t, k, kn); }

/* Insère (clé absente) ; v pris. */
static bool tinsert(st_tv *t, const char *k, size_t kn, st_tv *v)
{
    bool f;
    size_t at = tfind(t, k, kn, &f);
    if (f) {
        st_tv_free(v);
        return false;
    }
    if (t->nk == t->capk) {
        size_t nc = t->capk ? t->capk * 2 : 8;
        st_tkv *n2 = realloc(t->kv, nc * sizeof *n2);
        if (!n2) {
            st_tv_free(v);
            return false;
        }
        t->kv = n2;
        t->capk = nc;
    }
    char *kc = st_strndup(k, kn);
    if (!kc) {
        st_tv_free(v);
        return false;
    }
    memmove(t->kv + at + 1, t->kv + at, (t->nk - at) * sizeof *t->kv);
    t->kv[at] = (st_tkv){kc, kn, v};
    t->nk++;
    return true;
}

/* Retire et rend la valeur (clé gardée par l'appelant). */
static st_tv *tremove(st_tv *t, const char *k, size_t kn)
{
    bool f;
    size_t at = tfind(t, k, kn, &f);
    if (!f) return nullptr;
    st_tv *v = t->kv[at].v;
    free(t->kv[at].k);
    memmove(t->kv + at, t->kv + at + 1, (t->nk - at - 1) * sizeof *t->kv);
    t->nk--;
    return v;
}

static bool apush(st_tv *a, st_tv *v)
{
    if (a->n == a->cap) {
        size_t nc = a->cap ? a->cap * 2 : 4;
        st_tv **n2 = realloc(a->items, nc * sizeof *n2);
        if (!n2) {
            st_tv_free(v);
            return false;
        }
        a->items = n2;
        a->cap = nc;
    }
    a->items[a->n++] = v;
    return true;
}

/* ---- Conversions des entiers ------------------------------------------------------------- */
bool st_tv_as_i64(const st_tv *v, int64_t *out)
{
    if (!v || v->kind != ST_TV_INT || v->big) return false;
    const st_u128 I64_MAXM = st_u128_of(INT64_MAX);
    if (v->neg) {
        const st_u128 I64_MINM = st_u128_pow2(63);
        if (st_u128_cmp(v->mag, I64_MINM) > 0) return false;
        *out = st_u128_eq(v->mag, I64_MINM) ? INT64_MIN : -(int64_t)v->mag.lo;
        return true;
    }
    if (st_u128_cmp(v->mag, I64_MAXM) > 0) return false;
    *out = (int64_t)v->mag.lo;
    return true;
}
bool st_tv_as_u64(const st_tv *v, uint64_t *out)
{
    if (!v || v->kind != ST_TV_INT || v->big) return false;
    if (v->neg) {
        if (v->mag.hi || v->mag.lo) return false;
        *out = 0;
        return true;
    }
    if (v->mag.hi) return false;
    *out = v->mag.lo;
    return true;
}
bool st_tv_as_f64(const st_tv *v, double *out)
{
    if (!v) return false;
    if (v->kind == ST_TV_FLOAT) {
        *out = v->f;
        return true;
    }
    if (v->kind != ST_TV_INT || v->big) return false;
    int64_t i;
    if (st_tv_as_i64(v, &i)) {
        *out = (double)i;
        return true;
    }
    if (!v->neg && !v->mag.hi) {
        *out = (double)v->mag.lo;
        return true;
    }
    if (v->neg) {
        /* au-delà de i128 : |v| > 2^127 */
        if (st_u128_cmp(v->mag, st_u128_pow2(127)) > 0) return false;
        /* i128 → f64 : arrondi au plus près de la valeur absolue, puis signe */
        *out = -st_u128_to_double(v->mag);
        return true;
    }
    *out = st_u128_to_double(v->mag); /* i128 positif ou u128 */
    return true;
}
bool st_tv_all_i64(const st_tv *v)
{
    if (!v) return true;
    int64_t i;
    if (v->kind == ST_TV_INT) return st_tv_as_i64(v, &i);
    for (size_t k = 0; k < v->n; k++)
        if (!st_tv_all_i64(v->items[k])) return false;
    for (size_t k = 0; k < v->nk; k++)
        if (!st_tv_all_i64(v->kv[k].v)) return false;
    return true;
}

/* ---- Lecteur ----------------------------------------------------------------------------- */
typedef struct {
    const unsigned char *p;
    size_t n, i;
    bool err;
    int depth;
} rd;

static int pk(const rd *r) { return r->i < r->n ? r->p[r->i] : -1; }
static int pk2(const rd *r, size_t o) { return r->i + o < r->n ? r->p[r->i + o] : -1; }
static bool tok_start(int c)
{
    return c == '.' || c == '=' || c == ',' || c == '[' || c == ']' || c == '{' || c == '}' || c == ' ' ||
           c == '\t' || c == '#' || c == '\r' || c == '\n';
}
static void ws(rd *r)
{
    while (r->i < r->n && (r->p[r->i] == ' ' || r->p[r->i] == '\t')) r->i++;
}
/* Commentaire : '#' puis caractères non-eol (0x09, 0x20-0x7E, octets ≥ 0x80). */
static void comment(rd *r)
{
    r->i++;
    while (r->i < r->n && r->p[r->i] != '\n' && r->p[r->i] != '\r') {
        unsigned char c = r->p[r->i];
        if (!(c == 0x09 || (c >= 0x20 && c <= 0x7E) || c >= 0x80)) r->err = true;
        r->i++;
    }
}
/* Fin de ligne : LF ou CRLF (CR seul refusé). Faux si pas de fin de ligne ici. */
static bool newline(rd *r)
{
    if (pk(r) == '\n') {
        r->i++;
        return true;
    }
    if (pk(r) == '\r') {
        r->i++;
        if (pk(r) == '\n')
            r->i++;
        else
            r->err = true;
        return true;
    }
    return false;
}
/* ws-comment-newline */
static void wcn(rd *r)
{
    for (;;) {
        ws(r);
        if (pk(r) == '#') comment(r);
        if (!newline(r)) return;
    }
}

static void put_cp(ge_ds *d, uint32_t cp)
{
    uint8_t b[4];
    size_t l = gc_utf8_encode(cp, b);
    ge_ds_catn(d, (const char *)b, l);
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Échappement après '\' (r->i sur le caractère suivant). */
static void escape(rd *r, ge_ds *d)
{
    int c = pk(r);
    if (c < 0) {
        r->err = true;
        return;
    }
    r->i++;
    int nd = 0;
    switch (c) {
    case 'b': ge_ds_ch(d, 8); return;
    case 'e': ge_ds_ch(d, 0x1b); return;
    case 'f': ge_ds_ch(d, 12); return;
    case 'n': ge_ds_ch(d, '\n'); return;
    case 'r': ge_ds_ch(d, '\r'); return;
    case 't': ge_ds_ch(d, '\t'); return;
    case '\\': ge_ds_ch(d, '\\'); return;
    case '"': ge_ds_ch(d, '"'); return;
    case 'x': nd = 2; break;
    case 'u': nd = 4; break;
    case 'U': nd = 8; break;
    default: r->err = true; r->i--; return;
    }
    uint32_t v = 0;
    for (int k = 0; k < nd; k++) {
        int h = hexv(pk(r));
        if (h < 0) {
            r->err = true;
            return;
        }
        v = v * 16 + (uint32_t)h;
        r->i++;
    }
    if (v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) {
        r->err = true;
        return;
    }
    put_cp(d, v);
}

static bool basic_unescaped(unsigned char c)
{
    return c == ' ' || c == '\t' || c == 0x21 || (c >= 0x23 && c <= 0x5B) || (c >= 0x5D && c <= 0x7E) || c >= 0x80;
}
static bool literal_char(unsigned char c)
{
    return c == 0x09 || (c >= 0x20 && c <= 0x26) || (c >= 0x28 && c <= 0x7E) || c >= 0x80;
}

/* Chaîne (r->i sur le guillemet ouvrant). `multi_ok` : faux pour une clé. */
static bool string(rd *r, ge_ds *d, bool multi_ok)
{
    unsigned char q = r->p[r->i];
    bool ml = pk2(r, 1) == q && pk2(r, 2) == q;
    if (ml) {
        if (!multi_ok) r->err = true;
        r->i += 3;
        /* fin de ligne juste après l'ouverture : retirée */
        if (pk(r) == '\n')
            r->i++;
        else if (pk(r) == '\r' && pk2(r, 1) == '\n')
            r->i += 2;
        for (;;) {
            int c = pk(r);
            if (c < 0) {
                r->err = true;
                return false;
            }
            if (c == q) {
                size_t k = 0;
                while (pk2(r, k) == q) k++;
                if (k >= 3) {
                    size_t extra = k - 3 > 2 ? 2 : k - 3;
                    for (size_t z = 0; z < extra; z++) ge_ds_ch(d, (char)q);
                    r->i += 3 + extra;
                    return true;
                }
                for (size_t z = 0; z < k; z++) ge_ds_ch(d, (char)q);
                r->i += k;
                continue;
            }
            if (c == '\n' || c == '\r') {
                size_t at = r->i;
                if (!newline(r)) return false;
                ge_ds_catn(d, (const char *)r->p + at, r->i - at);
                continue;
            }
            if (q == '"' && c == '\\') {
                r->i++;
                /* barre oblique de fin de ligne : ws* newline, puis blancs et fins de ligne */
                size_t save = r->i;
                ws(r);
                if (pk(r) == '\n' || pk(r) == '\r') {
                    for (;;) {
                        ws(r);
                        if (!newline(r)) break;
                    }
                    continue;
                }
                r->i = save;
                escape(r, d);
                continue;
            }
            unsigned char b = (unsigned char)c;
            if (q == '"' ? !(basic_unescaped(b)) : !(literal_char(b))) r->err = true;
            ge_ds_ch(d, (char)b);
            r->i++;
        }
    }
    r->i++;
    for (;;) {
        int c = pk(r);
        if (c < 0 || c == '\n' || c == '\r') {
            r->err = true;
            return false;
        }
        if (c == q) {
            r->i++;
            return true;
        }
        if (q == '"' && c == '\\') {
            r->i++;
            escape(r, d);
            continue;
        }
        unsigned char b = (unsigned char)c;
        if (q == '"' ? !basic_unescaped(b) : !literal_char(b)) r->err = true;
        ge_ds_ch(d, (char)b);
        r->i++;
    }
}

/* ---- Clés -------------------------------------------------------------------------------- */
typedef struct {
    ge_ds *k;
    size_t n, cap;
} keypath;

static void kp_free(keypath *kp)
{
    for (size_t i = 0; i < kp->n; i++) ge_ds_free(&kp->k[i]);
    free(kp->k);
    kp->k = nullptr;
    kp->n = kp->cap = 0;
}

static bool unquoted_char(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

static bool simple_key(rd *r, ge_ds *d)
{
    int c = pk(r);
    ge_ds_catn(d, "", 0);
    if (c == '"' || c == '\'') return string(r, d, false) && !r->err;
    size_t s = r->i;
    while (r->i < r->n && !tok_start(r->p[r->i])) r->i++;
    if (r->i == s) {
        r->err = true;
        return false;
    }
    for (size_t k = s; k < r->i; k++)
        if (!unquoted_char(r->p[k])) r->err = true;
    ge_ds_catn(d, (const char *)r->p + s, r->i - s);
    return !r->err;
}

static bool key(rd *r, keypath *kp)
{
    for (;;) {
        if (kp->n == kp->cap) {
            size_t nc = kp->cap ? kp->cap * 2 : 4;
            ge_ds *n2 = realloc(kp->k, nc * sizeof *n2);
            if (!n2) return false;
            kp->k = n2;
            kp->cap = nc;
        }
        kp->k[kp->n] = (ge_ds){0};
        kp->n++;
        if (!simple_key(r, &kp->k[kp->n - 1])) return false;
        size_t save = r->i;
        ws(r);
        if (pk(r) != '.') {
            r->i = save;
            return true;
        }
        r->i++;
        ws(r);
    }
}

/* ---- Dates (toml_datetime) --------------------------------------------------------------- */
typedef enum { DT_DIGITS, DT_DASH, DT_COLON, DT_DOT, DT_T, DT_SPACE, DT_Z, DT_PLUS, DT_UNKNOWN, DT_END } dtk;
typedef struct {
    const char *s;
    size_t n, i;
} dtlex;
static dtk dt_next(dtlex *l, size_t *a, size_t *b)
{
    if (l->i >= l->n) return DT_END;
    *a = l->i;
    char c = l->s[l->i];
    if (c >= '0' && c <= '9') {
        while (l->i < l->n && l->s[l->i] >= '0' && l->s[l->i] <= '9') l->i++;
        *b = l->i;
        return DT_DIGITS;
    }
    l->i++;
    *b = l->i;
    switch (c) {
    case '-': return DT_DASH;
    case ':': return DT_COLON;
    case 'T':
    case 't': return DT_T;
    case ' ': return DT_SPACE;
    case 'Z':
    case 'z': return DT_Z;
    case '+': return DT_PLUS;
    case '.': return DT_DOT;
    default: l->i = l->n; *b = l->n; return DT_UNKNOWN;
    }
}
static dtk dt_peek(const dtlex *l)
{
    dtlex c = *l;
    size_t a, b;
    return dt_next(&c, &a, &b);
}
static bool num(const char *s, size_t a, size_t b, uint64_t max, uint64_t *out)
{
    /* `str::parse` d'un entier non signé : chiffres seulement ici */
    uint64_t v = 0;
    for (size_t k = a; k < b; k++) {
        if (ckd_mul(&v, v, 10) || ckd_add(&v, v, (uint64_t)(s[k] - '0'))) return false;
    }
    if (v > max) return false;
    *out = v;
    return true;
}

static bool datetime(const char *s, size_t n, ge_ds *out)
{
    dtlex l = {s, n, 0};
    size_t a, b;
    bool has_date = false, has_time = false, has_off = false, has_sec = false, has_ns = false;
    uint64_t year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    uint32_t ns = 0;
    int off_min = 0;
    bool off_z = false;
    if (dt_next(&l, &a, &b) != DT_DIGITS) return false;
    size_t d0a = a, d0b = b;
    dtk sep = dt_next(&l, &a, &b);
    if (sep == DT_DASH) {
        size_t ma, mb, da, db;
        if (dt_next(&l, &ma, &mb) != DT_DIGITS) return false;
        if (dt_next(&l, &a, &b) != DT_DASH) return false;
        if (dt_next(&l, &da, &db) != DT_DIGITS) return false;
        if (d0b - d0a != 4 || mb - ma != 2 || db - da != 2) return false;
        if (!num(s, d0a, d0b, 65535, &year) || !num(s, ma, mb, 255, &month) || !num(s, da, db, 255, &day)) return false;
        if (month < 1 || month > 12) return false;
        bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
        uint64_t md = month == 2 ? (leap ? 29 : 28) : (month == 4 || month == 6 || month == 9 || month == 11) ? 30 : 31;
        if (day < 1 || day > md) return false;
        has_date = true;
    } else if (sep == DT_COLON) {
        l.i = 0;
    } else {
        return false;
    }
    bool partial = !has_date;
    if (has_date) {
        dtk t = dt_next(&l, &a, &b);
        if (t == DT_T || t == DT_SPACE)
            partial = true;
        else if (t != DT_END)
            return false;
    }
    if (partial) {
        size_t ha, hb, mia, mib, sa = 0, sb = 0, na = 0, nb = 0;
        if (dt_next(&l, &ha, &hb) != DT_DIGITS) return false;
        if (dt_next(&l, &a, &b) != DT_COLON) return false;
        if (dt_next(&l, &mia, &mib) != DT_DIGITS) return false;
        if (dt_peek(&l) == DT_COLON) {
            dt_next(&l, &a, &b);
            if (dt_next(&l, &sa, &sb) != DT_DIGITS) return false;
            has_sec = true;
        }
        if (has_sec && dt_peek(&l) == DT_DOT) {
            dt_next(&l, &a, &b);
            if (dt_next(&l, &na, &nb) != DT_DIGITS) return false;
            has_ns = true;
        }
        if (hb - ha != 2 || mib - mia != 2) return false;
        if (has_sec && sb - sa != 2) return false;
        if (!num(s, ha, hb, 255, &hour) || !num(s, mia, mib, 255, &minute)) return false;
        if (has_sec && !num(s, sa, sb, 255, &second)) return false;
        if (has_ns) {
            /* s_to_nanoseconds : les 9 premiers chiffres */
            uint32_t p = 100000000;
            for (size_t k = na; k < nb && k - na < 9; k++, p /= 10) ns += p * (uint32_t)(s[k] - '0');
        }
        if (hour > 23 || minute > 59 || second > 60) return false;
        has_time = true;
    }
    if (has_date && has_time) {
        dtk t = dt_next(&l, &a, &b);
        if (t == DT_Z) {
            has_off = off_z = true;
        } else if (t == DT_PLUS || t == DT_DASH) {
            int sign = t == DT_PLUS ? 1 : -1;
            size_t ha, hb, ma, mb;
            if (dt_next(&l, &ha, &hb) != DT_DIGITS) return false;
            if (dt_next(&l, &a, &b) != DT_COLON) return false;
            if (dt_next(&l, &ma, &mb) != DT_DIGITS) return false;
            if (hb - ha != 2 || mb - ma != 2) return false;
            uint64_t oh, om;
            if (!num(s, ha, hb, 255, &oh) || !num(s, ma, mb, 255, &om)) return false;
            if (oh > 23 || om > 59) return false;
            off_min = sign * (int)(oh * 60 + om);
            has_off = true;
        } else if (t != DT_END) {
            return false;
        }
    }
    if (l.i < l.n) return false; /* lexer.unknown() */
    if (has_date) st_ds_printf(out, "%04u-%02u-%02u", (unsigned)year, (unsigned)month, (unsigned)day);
    if (has_time) {
        if (has_date) ge_ds_ch(out, 'T');
        st_ds_printf(out, "%02u:%02u", (unsigned)hour, (unsigned)minute);
        if (has_sec || has_ns) st_ds_printf(out, ":%02u", (unsigned)second);
        if (has_ns) {
            char f[16];
            snprintf(f, sizeof f, "%09u", ns);
            size_t fl = 9;
            while (fl > 0 && f[fl - 1] == '0') fl--;
            if (!fl) fl = 1;
            ge_ds_ch(out, '.');
            ge_ds_catn(out, f, fl);
        }
    }
    if (has_off) {
        if (off_z) {
            ge_ds_ch(out, 'Z');
        } else {
            int m = off_min < 0 ? -off_min : off_min;
            st_ds_printf(out, "%c%02d:%02d", off_min < 0 ? '-' : '+', m / 60, m % 60);
        }
    }
    return true;
}

/* ---- Scalaires (decoder/scalar.rs) ------------------------------------------------------- */
typedef enum { SK_INVALID, SK_INT, SK_FLOAT, SK_BOOL, SK_DT } skind;

static bool is_d(unsigned char c) { return c >= '0' && c <= '9'; }

/* ensure_dec_uint : avance *i ; erreur si aucun chiffre ou zéro en tête interdit. */
static bool dec_uint(const char *s, size_t n, size_t *i, bool zero_prefix)
{
    size_t start = *i, count = 0;
    while (*i < n && (is_d((unsigned char)s[*i]) || s[*i] == '_')) {
        if (s[*i] != '_') count++;
        (*i)++;
    }
    if (count == 0) return false;
    if (count >= 2 && s[start] == '0' && !zero_prefix) return false;
    return true;
}

static bool ensure_float(const char *s, size_t n)
{
    size_t i = 0;
    bool ok = dec_uint(s, n, &i, false);
    if (i < n && s[i] == '.') {
        i++;
        ok &= dec_uint(s, n, &i, true);
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-')) i++;
        ok &= dec_uint(s, n, &i, true);
    }
    return ok && i == n;
}

static bool any_digit(unsigned char b, bool fl)
{
    if (fl) return is_d(b);
    return is_d(b) || (b >= 'a' && b <= 'f') || (b >= 'A' && b <= 'F');
}

/* decode_float_or_integer : retire les '_' (chacun entre deux chiffres). */
static bool strip_underscores(const char *s, size_t n, bool fl, ge_ds *out)
{
    bool ok = true;
    for (size_t i = 0; i < n; i++) {
        if (s[i] != '_') {
            ge_ds_ch(out, s[i]);
            continue;
        }
        if (i == 0 || !any_digit((unsigned char)s[i - 1], fl) || i + 1 >= n || !any_digit((unsigned char)s[i + 1], fl))
            ok = false;
    }
    return ok;
}

static bool radixed_ok(const char *s, size_t n, int radix)
{
    bool ok = true;
    size_t i = 0;
    if (n && (s[0] == '+' || s[0] == '-')) {
        ok = false;
        i = 1;
    }
    for (; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '_') continue;
        bool v = radix == 16 ? hexv(c) >= 0 : radix == 8 ? (c >= '0' && c <= '7') : radix == 2 ? (c == '0' || c == '1') : is_d(c);
        if (!v) ok = false;
    }
    return ok;
}

typedef struct {
    skind k;
    int radix;
    ge_ds out; /* texte décodé */
} scal;

static bool scal_dt_float_int(scal *sc, const char *raw, size_t rn, const char *v, size_t vn)
{
    size_t de = 0;
    while (de < vn && is_d((unsigned char)v[de])) de++;
    if (de == vn) {
        sc->k = SK_INT;
        sc->radix = 10;
        if (v[0] == '0') return false; /* ensure_no_leading_zero */
        return strip_underscores(raw, rn, false, &sc->out);
    }
    const char *rest = v + de;
    size_t rl = vn - de;
    if (rest[0] == '-' || rest[0] == ':') {
        sc->k = SK_DT;
        ge_ds_catn(&sc->out, raw, rn);
        return true;
    }
    if (memchr(rest, ' ', rl)) return false;
    bool isf = memchr(rest, '.', rl) || memchr(rest, 'e', rl) || memchr(rest, 'E', rl);
    if (isf) {
        sc->k = SK_FLOAT;
        if (!ensure_float(v, vn)) return false;
        return strip_underscores(raw, rn, true, &sc->out);
    }
    if (rest[0] == '_') {
        sc->k = SK_INT;
        sc->radix = 10;
        if (v[0] == '0') return false;
        return strip_underscores(raw, rn, false, &sc->out);
    }
    return false;
}

static bool scal_zero(scal *sc, const char *raw, size_t rn, const char *v, size_t vn, bool sgn)
{
    if (vn == 1) {
        sc->k = SK_INT;
        sc->radix = 10;
        return strip_underscores(raw, rn, false, &sc->out);
    }
    char rx = v[1];
    int radix = 0;
    bool ok = true;
    switch (rx) {
    case 'x':
    case 'X': radix = 16; ok = rx == 'x'; break;
    case 'o':
    case 'O': radix = 8; ok = rx == 'o'; break;
    case 'b':
    case 'B': radix = 2; ok = rx == 'b'; break;
    case 'd':
    case 'D': radix = 10; ok = false; break; /* préfixe redondant */
    default: return scal_dt_float_int(sc, raw, rn, v, vn);
    }
    if (memchr(v, ' ', vn)) return false;
    if (sgn) ok = false;
    sc->k = SK_INT;
    sc->radix = radix;
    if (!radixed_ok(v + 2, vn - 2, radix)) return false;
    ok &= strip_underscores(v + 2, vn - 2, false, &sc->out);
    return ok;
}

static bool scalar_decode(scal *sc, const char *s, size_t n)
{
    ge_ds_catn(&sc->out, "", 0);
    if (!n) return false;
    unsigned char first = (unsigned char)s[0];
    if (!is_d(first) && memchr(s, ' ', n)) return false;
    switch (first) {
    case '+':
    case '-': {
        size_t i = 1;
        bool ok = true;
        while (i < n && (s[i] == '+' || s[i] == '-')) {
            ok = false; /* signe redondant */
            i++;
        }
        if (i >= n) return false;
        const char *v = s + i;
        size_t vn = n - i;
        unsigned char f = (unsigned char)v[0];
        if (f == '_' || (f >= '1' && f <= '9')) return scal_dt_float_int(sc, s, n, v, vn) && ok;
        if (f == '0') return scal_zero(sc, s, n, v, vn, true) && ok;
        if (f == '.') {
            sc->k = SK_FLOAT;
            return ensure_float(s, n) && strip_underscores(s, n, true, &sc->out) && ok;
        }
        if (f == 'i' || f == 'I' || f == 'n' || f == 'N') {
            sc->k = SK_FLOAT;
            const char *sym = (f == 'i' || f == 'I') ? "inf" : "nan";
            ge_ds_free(&sc->out);
            ge_ds_catn(&sc->out, "", 0);
            ge_ds_catn(&sc->out, s, n);
            return ok && vn == 3 && memcmp(v, sym, 3) == 0;
        }
        return false;
    }
    case '_': return scal_dt_float_int(sc, s, n, s, n);
    case '0': return scal_zero(sc, s, n, s, n, false);
    case '.':
        sc->k = SK_FLOAT;
        return ensure_float(s, n) && strip_underscores(s, n, true, &sc->out);
    case 't':
    case 'T':
        sc->k = SK_BOOL;
        return n == 4 && memcmp(s, "true", 4) == 0;
    case 'f':
    case 'F':
        sc->k = SK_BOOL;
        return n == 5 && memcmp(s, "false", 5) == 0;
    case 'i':
    case 'I':
        sc->k = SK_FLOAT;
        ge_ds_catn(&sc->out, s, n);
        return n == 3 && memcmp(s, "inf", 3) == 0;
    case 'n':
    case 'N':
        sc->k = SK_FLOAT;
        ge_ds_catn(&sc->out, s, n);
        return n == 3 && memcmp(s, "nan", 3) == 0;
    default:
        if (first >= '1' && first <= '9') return scal_dt_float_int(sc, s, n, s, n);
        return false;
    }
}

/* Valeur entière d'un texte décodé (signe éventuel, chiffres de la base). */
static void int_value(st_tv *v, const char *s, size_t n, int radix)
{
    size_t i = 0;
    if (radix == 10 && n && (s[0] == '+' || s[0] == '-')) {
        v->neg = s[0] == '-';
        i = 1;
    }
    if (i >= n) v->big = true;
    st_u128 m = {0};
    for (; i < n; i++) {
        int d = hexv((unsigned char)s[i]);
        if (d < 0 || d >= radix) {
            v->big = true;
            return;
        }
        /* m × radix + d au-delà de 2^128 − 1 : refusé partout */
        if (st_u128_ckd_mul(&m, m, (uint64_t)radix) || st_u128_ckd_add(&m, m, (uint64_t)d)) {
            v->big = true;
            return;
        }
    }
    v->mag = m;
    if (v->neg && !m.hi && !m.lo) v->neg = false;
}

static st_tv *scalar(rd *r)
{
    /* atome, puis '.'/atomes joints, et blancs suivis d'un atome */
    size_t s = r->i;
    while (r->i < r->n && !tok_start(r->p[r->i])) r->i++;
    for (;;) {
        int c = pk(r);
        if (c == '.') {
            r->i++;
            while (r->i < r->n && !tok_start(r->p[r->i])) r->i++;
            continue;
        }
        if (c == ' ' || c == '\t') {
            size_t save = r->i;
            ws(r);
            int d = pk(r);
            if (d >= 0 && !tok_start(d) && d != '"' && d != '\'') {
                while (r->i < r->n && !tok_start(r->p[r->i])) r->i++;
                continue;
            }
            r->i = save;
        }
        break;
    }
    const char *raw = (const char *)r->p + s;
    size_t rn = r->i - s;
    scal sc = {SK_INVALID, 10, {0}};
    bool ok = scalar_decode(&sc, raw, rn);
    st_tv *v = nullptr;
    if (ok) {
        switch (sc.k) {
        case SK_BOOL:
            v = tv_new(ST_TV_BOOL);
            if (v) v->b = raw[0] == 't';
            break;
        case SK_INT:
            v = tv_new(ST_TV_INT);
            if (v) int_value(v, sc.out.s, sc.out.len, sc.radix);
            break;
        case SK_FLOAT: {
            v = tv_new(ST_TV_FLOAT);
            if (!v) break;
            const char *t = sc.out.s;
            size_t tn = sc.out.len;
            bool neg = tn && t[0] == '-';
            const char *u = (tn && (t[0] == '-' || t[0] == '+')) ? t + 1 : t;
            if (!strcmp(u, "inf")) {
                v->f = neg ? -INFINITY : INFINITY;
            } else if (!strcmp(u, "nan")) {
                v->f = neg ? -NAN : NAN;
            } else if (!gc_parse_f64(t, tn, &v->f) || isinf(v->f)) {
                ok = false; /* débordement (to_f64) */
            }
            break;
        }
        case SK_DT: {
            v = tv_new(ST_TV_DT);
            ge_ds d = {0};
            ge_ds_catn(&d, "", 0);
            if (!v || !datetime(sc.out.s, sc.out.len, &d)) {
                ok = false;
                ge_ds_free(&d);
                break;
            }
            v->sn = d.len;
            v->s = st_ds_take(&d);
            break;
        }
        default: ok = false;
        }
    }
    ge_ds_free(&sc.out);
    if (!ok || !v) {
        st_tv_free(v);
        r->err = true;
        return nullptr;
    }
    return v;
}

/* ---- Valeurs ----------------------------------------------------------------------------- */
static st_tv *value(rd *r);

static st_tv *array(rd *r)
{
    r->i++;
    st_tv *a = tv_new(ST_TV_ARR);
    if (!a) return nullptr;
    for (;;) {
        wcn(r);
        if (pk(r) == ']') {
            r->i++;
            return a;
        }
        st_tv *v = value(r);
        if (!v || !apush(a, v)) {
            st_tv_free(a);
            return nullptr;
        }
        wcn(r);
        if (pk(r) == ',') {
            r->i++;
            continue;
        }
        if (pk(r) == ']') {
            r->i++;
            return a;
        }
        st_tv_free(a);
        r->err = true;
        return nullptr;
    }
}

/* descend_path de inline_table.rs (dotted = vrai). */
static st_tv *inline_descend(rd *r, st_tv *t, const keypath *kp, size_t upto)
{
    for (size_t i = 0; i < upto; i++) {
        st_tv *c = tget(t, kp->k[i].s, kp->k[i].len);
        if (!c) {
            c = tv_new(ST_TV_TAB);
            if (!c) return nullptr;
            c->implicit = c->dotted = c->inl = true;
            if (!tinsert(t, kp->k[i].s, kp->k[i].len, c)) return nullptr;
        } else if (c->kind != ST_TV_TAB || !c->implicit) {
            r->err = true;
            return nullptr;
        }
        t = c;
    }
    return t;
}

static st_tv *inline_table(rd *r)
{
    if (++r->depth > 500) { /* garde de pile du C (le Rust n'en a pas) */
        r->err = true;
        return nullptr;
    }
    r->i++;
    st_tv *t = tv_new(ST_TV_TAB);
    if (!t) return nullptr;
    t->inl = true;
    for (;;) {
        wcn(r);
        if (pk(r) == '}') {
            r->i++;
            r->depth--;
            return t;
        }
        keypath kp = {0};
        if (!key(r, &kp)) {
            kp_free(&kp);
            st_tv_free(t);
            r->err = true;
            return nullptr;
        }
        /* TOML 1.1 (toml_parser 1.1.5, on_inline_table_open) : blancs,
         * commentaires et fins de ligne admis autour du `=`. */
        wcn(r);
        if (pk(r) != '=') {
            kp_free(&kp);
            st_tv_free(t);
            r->err = true;
            return nullptr;
        }
        r->i++;
        wcn(r);
        st_tv *v = value(r);
        if (!v) {
            kp_free(&kp);
            st_tv_free(t);
            return nullptr;
        }
        st_tv *parent = inline_descend(r, t, &kp, kp.n - 1);
        ge_ds *k = &kp.k[kp.n - 1];
        /* `table.is_dotted() == path.is_empty()` */
        bool mixed = parent && parent->dotted == (kp.n == 1);
        if (!parent || mixed || !tinsert(parent, k->s, k->len, v)) {
            if (!parent || mixed) st_tv_free(v);
            kp_free(&kp);
            st_tv_free(t);
            r->err = true;
            return nullptr;
        }
        kp_free(&kp);
        wcn(r);
        if (pk(r) == ',') {
            r->i++;
            continue;
        }
        if (pk(r) == '}') {
            r->i++;
            r->depth--;
            return t;
        }
        st_tv_free(t);
        r->err = true;
        return nullptr;
    }
}

static st_tv *value(rd *r)
{
    if (++r->depth > 500) {
        r->err = true;
        return nullptr;
    }
    int c = pk(r);
    st_tv *v = nullptr;
    if (c == '"' || c == '\'') {
        ge_ds d = {0};
        ge_ds_catn(&d, "", 0);
        if (string(r, &d, true) && !r->err) {
            v = tv_new(ST_TV_STR);
            if (v) {
                v->sn = d.len;
                v->s = st_ds_take(&d);
            }
        }
        ge_ds_free(&d);
        if (!v) r->err = true;
    } else if (c == '[') {
        v = array(r);
    } else if (c == '{') {
        v = inline_table(r);
    } else if (c < 0 || tok_start(c)) {
        r->err = true;
    } else {
        v = scalar(r);
    }
    r->depth--;
    if (r->err) {
        st_tv_free(v);
        return nullptr;
    }
    return v;
}

/* ---- Document (de/parser/document.rs) ---------------------------------------------------- */
/* descend_path du document : `dotted` pour une clé pointée. */
static st_tv *doc_descend(rd *r, st_tv *t, const keypath *kp, size_t upto, bool dotted)
{
    for (size_t i = 0; i < upto; i++) {
        st_tv *c = tget(t, kp->k[i].s, kp->k[i].len);
        if (!c) {
            c = tv_new(ST_TV_TAB);
            if (!c) return nullptr;
            c->implicit = true;
            c->dotted = dotted;
            if (!tinsert(t, kp->k[i].s, kp->k[i].len, c)) return nullptr;
        } else if (c->kind == ST_TV_ARR) {
            if (!c->aot || !c->n || c->items[c->n - 1]->kind != ST_TV_TAB) {
                r->err = true;
                return nullptr;
            }
            c = c->items[c->n - 1];
        } else if (c->kind == ST_TV_TAB) {
            if (c->inl) {
                r->err = true;
                return nullptr;
            }
            if (dotted && c->implicit) c->dotted = true;
            if (dotted && !c->implicit) {
                r->err = true;
                return nullptr;
            }
        } else {
            r->err = true;
            return nullptr;
        }
        t = c;
    }
    return t;
}

typedef struct {
    st_tv *root, *cur;
    bool has_header, header_array, header_has_key;
    keypath header; /* chemin complet (dernière clé comprise) */
} state;

static void finish_table(rd *r, state *s)
{
    st_tv *prev = s->cur;
    s->cur = tv_new(ST_TV_TAB);
    if (!s->has_header) {
        st_tv_free(s->root);
        s->root = prev;
        return;
    }
    s->has_header = false;
    if (!s->header_has_key) {
        st_tv_free(prev);
        kp_free(&s->header);
        return;
    }
    keypath *h = &s->header;
    st_tv *parent = doc_descend(r, s->root, h, h->n - 1, false);
    ge_ds *k = &h->k[h->n - 1];
    if (!parent) {
        st_tv_free(prev);
    } else if (s->header_array) {
        st_tv *a = tget(parent, k->s, k->len);
        if (!a) {
            a = tv_new(ST_TV_ARR);
            if (!a) {
                st_tv_free(prev);
                r->err = true;
            } else {
                a->aot = true;
                if (!tinsert(parent, k->s, k->len, a)) a = nullptr;
            }
        }
        if (a && a->kind == ST_TV_ARR && a->aot) {
            if (!apush(a, prev)) r->err = true;
        } else {
            if (a) st_tv_free(prev);
            r->err = true;
        }
    } else {
        /* `insert` (version optimisée : remplace une entrée existante, jamais attendue ici) */
        st_tv *old = tremove(parent, k->s, k->len);
        st_tv_free(old);
        if (!tinsert(parent, k->s, k->len, prev)) r->err = true;
    }
    kp_free(&s->header);
}

static void start_table(rd *r, state *s, keypath *h, bool is_array)
{
    if (!is_array && h->n) {
        st_tv *parent = doc_descend(r, s->root, h, h->n - 1, false);
        ge_ds *k = &h->k[h->n - 1];
        st_tv *old = parent ? tremove(parent, k->s, k->len) : nullptr;
        if (old) {
            if (old->kind == ST_TV_TAB && old->implicit && !old->dotted) {
                st_tv_free(s->cur);
                s->cur = old;
            } else {
                r->err = true;
                if (old->kind == ST_TV_TAB) {
                    st_tv_free(s->cur);
                    s->cur = old;
                } else {
                    st_tv_free(old);
                }
            }
        }
    }
    if (s->cur) {
        s->cur->implicit = false;
        s->cur->dotted = false;
    }
    s->has_header = true;
    s->header_array = is_array;
    s->header_has_key = h->n > 0;
    s->header = *h;
    *h = (keypath){0};
}

static void key_value(rd *r, state *s, keypath *kp, st_tv *v)
{
    bool dotted = kp->n > 1;
    st_tv *parent = doc_descend(r, s->cur, kp, kp->n - 1, dotted);
    if (!parent || (dotted && !parent->implicit)) {
        st_tv_free(v);
        r->err = true;
        return;
    }
    ge_ds *k = &kp->k[kp->n - 1];
    if (!tinsert(parent, k->s, k->len, v)) r->err = true;
}

/* Fin d'expression : blancs, commentaire, fin de ligne ou de texte. */
static void end_of_expr(rd *r)
{
    ws(r);
    if (pk(r) == '#') comment(r);
    if (pk(r) < 0) return;
    if (!newline(r)) r->err = true;
}

st_tv *st_toml_parse(const char *text, size_t n)
{
    if (!text && n) return nullptr;
    if (n && !ge_utf8_valid(text, n)) return nullptr;
    rd r = {(const unsigned char *)(text ? text : ""), n, 0, false, 0};
    if (n >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) r.i = 3;
    state s = {tv_new(ST_TV_TAB), tv_new(ST_TV_TAB), false, false, false, {0}};
    if (!s.root || !s.cur) {
        st_tv_free(s.root);
        st_tv_free(s.cur);
        return nullptr;
    }
    while (!r.err) {
        ws(&r);
        int c = pk(&r);
        if (c < 0) break;
        if (c == '#') {
            end_of_expr(&r);
            continue;
        }
        if (newline(&r)) continue;
        if (c == '[') {
            bool arr = pk2(&r, 1) == '[';
            r.i += arr ? 2 : 1;
            ws(&r);
            keypath kp = {0};
            bool ok = key(&r, &kp);
            ws(&r);
            if (ok && pk(&r) == ']' && (!arr || pk2(&r, 1) == ']')) {
                r.i += arr ? 2 : 1;
            } else {
                r.err = true;
            }
            if (r.err) {
                kp_free(&kp);
                break;
            }
            finish_table(&r, &s);
            if (!s.cur) r.err = true;
            if (r.err) {
                kp_free(&kp);
                break;
            }
            start_table(&r, &s, &kp, arr);
            end_of_expr(&r);
            continue;
        }
        keypath kp = {0};
        if (!key(&r, &kp)) {
            kp_free(&kp);
            r.err = true;
            break;
        }
        ws(&r);
        if (pk(&r) != '=') {
            kp_free(&kp);
            r.err = true;
            break;
        }
        r.i++;
        ws(&r);
        st_tv *v = value(&r);
        if (!v) {
            kp_free(&kp);
            r.err = true;
            break;
        }
        key_value(&r, &s, &kp, v);
        kp_free(&kp);
        end_of_expr(&r);
    }
    if (!r.err) finish_table(&r, &s);
    kp_free(&s.header);
    st_tv_free(s.cur);
    if (r.err) {
        st_tv_free(s.root);
        return nullptr;
    }
    return s.root;
}
