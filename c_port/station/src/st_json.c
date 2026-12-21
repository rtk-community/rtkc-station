/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Valeur JSON à la manière de serde_json::Value 1.0.154 (voir st_json.h). */
#include "station/st_json.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../../engine/src/ge_json.h"
#include "gnss_codec/gc_rs.h"
#include "st_pow10.h"

/* ---- Construction ------------------------------------------------------------------------ */
static sj *nv(sj_kind k)
{
    sj *v = calloc(1, sizeof *v);
    if (v) v->kind = k;
    return v;
}

sj *sj_null(void) { return nv(SJ_NULL); }
sj *sj_bool(bool b)
{
    sj *v = nv(SJ_BOOL);
    if (v) v->b = b;
    return v;
}
sj *sj_u64(uint64_t u)
{
    sj *v = nv(SJ_U64);
    if (v) v->u = u;
    return v;
}
sj *sj_i64(int64_t i)
{
    if (i >= 0) return sj_u64((uint64_t)i);
    sj *v = nv(SJ_I64);
    if (v) v->i = i;
    return v;
}
sj *sj_f64(double f)
{
    if (!isfinite(f)) return sj_null();
    sj *v = nv(SJ_F64);
    if (v) v->f = f;
    return v;
}
sj *sj_strn(const char *p, size_t n)
{
    sj *v = nv(SJ_STR);
    if (!v) return nullptr;
    v->s.p = malloc(n + 1);
    if (!v->s.p) {
        free(v);
        return nullptr;
    }
    if (n) memcpy(v->s.p, p, n);
    v->s.p[n] = 0;
    v->s.n = n;
    return v;
}
sj *sj_str(const char *s) { return sj_strn(s, strlen(s)); }
sj *sj_arr(void) { return nv(SJ_ARR); }
sj *sj_obj(void) { return nv(SJ_OBJ); }

void sj_free(sj *v)
{
    if (!v) return;
    switch (v->kind) {
    case SJ_STR: free(v->s.p); break;
    case SJ_ARR:
        for (size_t k = 0; k < v->a.n; k++) sj_free(v->a.v[k]);
        free(v->a.v);
        break;
    case SJ_OBJ:
        for (size_t k = 0; k < v->o.n; k++) {
            free(v->o.m[k].k);
            sj_free(v->o.m[k].v);
        }
        free(v->o.m);
        break;
    default: break;
    }
    free(v);
}

bool sj_push(sj *arr, sj *v)
{
    if (!arr || !v || arr->kind != SJ_ARR) {
        sj_free(v);
        return false;
    }
    if (arr->a.n == arr->a.cap) {
        size_t nc = arr->a.cap ? arr->a.cap * 2 : 4;
        sj **nvv = realloc(arr->a.v, nc * sizeof *nvv);
        if (!nvv) {
            sj_free(v);
            return false;
        }
        arr->a.v = nvv;
        arr->a.cap = nc;
    }
    arr->a.v[arr->a.n++] = v;
    return true;
}

static int key_cmp(const char *a, size_t an, const char *b, size_t bn)
{
    size_t m = an < bn ? an : bn;
    int c = m ? memcmp(a, b, m) : 0;
    if (c) return c;
    return an < bn ? -1 : an > bn ? 1 : 0;
}

/* Position de la clé (trouvée) ou d'insertion. */
static size_t find(const sj *o, const char *k, size_t kn, bool *found)
{
    size_t lo = 0, hi = o->o.n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = key_cmp(o->o.m[mid].k, o->o.m[mid].kn, k, kn);
        if (c == 0) {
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

bool sj_setn(sj *obj, const char *k, size_t kn, sj *v)
{
    if (!obj || !v || obj->kind != SJ_OBJ) {
        sj_free(v);
        return false;
    }
    bool found;
    size_t at = find(obj, k, kn, &found);
    if (found) {
        sj_free(obj->o.m[at].v);
        obj->o.m[at].v = v;
        return true;
    }
    if (obj->o.n == obj->o.cap) {
        size_t nc = obj->o.cap ? obj->o.cap * 2 : 4;
        sj_member *nm = realloc(obj->o.m, nc * sizeof *nm);
        if (!nm) {
            sj_free(v);
            return false;
        }
        obj->o.m = nm;
        obj->o.cap = nc;
    }
    char *kc = malloc(kn + 1);
    if (!kc) {
        sj_free(v);
        return false;
    }
    if (kn) memcpy(kc, k, kn);
    kc[kn] = 0;
    memmove(obj->o.m + at + 1, obj->o.m + at, (obj->o.n - at) * sizeof *obj->o.m);
    obj->o.m[at] = (sj_member){kc, kn, v};
    obj->o.n++;
    return true;
}

bool sj_set(sj *obj, const char *k, sj *v) { return sj_setn(obj, k, strlen(k), v); }

/* Insertion gardant les clés en double (après les égales : l'ordre de lecture est conservé). */
static bool setn_multi(sj *obj, const char *k, size_t kn, sj *v)
{
    size_t at = 0;
    while (at < obj->o.n && key_cmp(obj->o.m[at].k, obj->o.m[at].kn, k, kn) <= 0) at++;
    if (obj->o.n == obj->o.cap) {
        size_t nc = obj->o.cap ? obj->o.cap * 2 : 4;
        sj_member *nm = realloc(obj->o.m, nc * sizeof *nm);
        if (!nm) {
            sj_free(v);
            return false;
        }
        obj->o.m = nm;
        obj->o.cap = nc;
    }
    char *kc = malloc(kn + 1);
    if (!kc) {
        sj_free(v);
        return false;
    }
    if (kn) memcpy(kc, k, kn);
    kc[kn] = 0;
    memmove(obj->o.m + at + 1, obj->o.m + at, (obj->o.n - at) * sizeof *obj->o.m);
    obj->o.m[at] = (sj_member){kc, kn, v};
    obj->o.n++;
    return true;
}

bool sj_remove(sj *obj, const char *k)
{
    if (!obj || obj->kind != SJ_OBJ) return false;
    bool found;
    size_t at = find(obj, k, strlen(k), &found);
    if (!found) return false;
    free(obj->o.m[at].k);
    sj_free(obj->o.m[at].v);
    memmove(obj->o.m + at, obj->o.m + at + 1, (obj->o.n - at - 1) * sizeof *obj->o.m);
    obj->o.n--;
    return true;
}

sj *sj_clone(const sj *v)
{
    if (!v) return nullptr;
    switch (v->kind) {
    case SJ_NULL: return sj_null();
    case SJ_BOOL: return sj_bool(v->b);
    case SJ_U64: return sj_u64(v->u);
    case SJ_I64: return sj_i64(v->i);
    case SJ_F64: return sj_f64(v->f);
    case SJ_STR: return sj_strn(v->s.p, v->s.n);
    case SJ_ARR: {
        sj *a = sj_arr();
        for (size_t k = 0; a && k < v->a.n; k++) {
            sj *c = sj_clone(v->a.v[k]);
            if (!c || !sj_push(a, c)) {
                sj_free(a);
                return nullptr;
            }
        }
        return a;
    }
    case SJ_OBJ: {
        sj *o = sj_obj();
        for (size_t k = 0; o && k < v->o.n; k++) {
            sj *c = sj_clone(v->o.m[k].v);
            if (!c || !sj_setn(o, v->o.m[k].k, v->o.m[k].kn, c)) {
                sj_free(o);
                return nullptr;
            }
        }
        return o;
    }
    }
    return nullptr;
}

bool sj_eq(const sj *a, const sj *b)
{
    if (!a || !b) return sj_is_null(a) && sj_is_null(b);
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case SJ_NULL: return true;
    case SJ_BOOL: return a->b == b->b;
    case SJ_U64: return a->u == b->u;
    case SJ_I64: return a->i == b->i;
    case SJ_F64: return a->f == b->f;
    case SJ_STR: return a->s.n == b->s.n && memcmp(a->s.p, b->s.p, a->s.n) == 0;
    case SJ_ARR:
        if (a->a.n != b->a.n) return false;
        for (size_t k = 0; k < a->a.n; k++)
            if (!sj_eq(a->a.v[k], b->a.v[k])) return false;
        return true;
    case SJ_OBJ:
        if (a->o.n != b->o.n) return false;
        for (size_t k = 0; k < a->o.n; k++)
            if (key_cmp(a->o.m[k].k, a->o.m[k].kn, b->o.m[k].k, b->o.m[k].kn) ||
                !sj_eq(a->o.m[k].v, b->o.m[k].v))
                return false;
        return true;
    }
    return false;
}

/* ---- Accès ------------------------------------------------------------------------------- */
const sj *sj_get(const sj *obj, const char *k)
{
    if (!obj || obj->kind != SJ_OBJ) return nullptr;
    bool found;
    size_t at = find(obj, k, strlen(k), &found);
    return found ? obj->o.m[at].v : nullptr;
}
sj *sj_get_mut(sj *obj, const char *k) { return (sj *)sj_get(obj, k); }
const sj *sj_at(const sj *arr, size_t i)
{
    if (!arr || arr->kind != SJ_ARR || i >= arr->a.n) return nullptr;
    return arr->a.v[i];
}
bool sj_as_str(const sj *v, const char **p, size_t *n)
{
    if (!v || v->kind != SJ_STR) return false;
    *p = v->s.p;
    if (n) *n = v->s.n;
    return true;
}
bool sj_as_i64(const sj *v, int64_t *out)
{
    if (!v) return false;
    if (v->kind == SJ_U64 && v->u <= (uint64_t)INT64_MAX) {
        *out = (int64_t)v->u;
        return true;
    }
    if (v->kind == SJ_I64) {
        *out = v->i;
        return true;
    }
    return false;
}
bool sj_as_u64(const sj *v, uint64_t *out)
{
    if (!v || v->kind != SJ_U64) return false;
    *out = v->u;
    return true;
}
bool sj_as_f64(const sj *v, double *out)
{
    if (!v) return false;
    switch (v->kind) {
    case SJ_U64: *out = (double)v->u; return true;
    case SJ_I64: *out = (double)v->i; return true;
    case SJ_F64: *out = v->f; return true;
    default: return false;
    }
}
bool sj_as_bool(const sj *v, bool *out)
{
    if (!v || v->kind != SJ_BOOL) return false;
    *out = v->b;
    return true;
}
bool sj_is_null(const sj *v) { return !v || v->kind == SJ_NULL; }
size_t sj_len(const sj *v)
{
    if (!v) return 0;
    if (v->kind == SJ_ARR) return v->a.n;
    if (v->kind == SJ_OBJ) return v->o.n;
    return 0;
}

/* ---- Lecture ----------------------------------------------------------------------------- */
typedef struct {
    const unsigned char *p;
    size_t n, i;
    int depth; /* profondeur restante (128 au départ) */
    bool oom;
    bool multi; /* clés en double gardées (sj_parse_multi) */
} rd;

static int peekc(const rd *r) { return r->i < r->n ? r->p[r->i] : -1; }
/* peek_or_null : 0 en fin de texte. */
static int pk0(const rd *r) { return r->i < r->n ? r->p[r->i] : 0; }

static int ws(rd *r)
{
    while (r->i < r->n) {
        unsigned char c = r->p[r->i];
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r')
            r->i++;
        else
            return c;
    }
    return -1;
}

static sj *value(rd *r);

static bool ident(rd *r, const char *rest)
{
    for (; *rest; rest++) {
        if (r->i >= r->n || r->p[r->i] != (unsigned char)*rest) return false;
        r->i++;
    }
    return true;
}

/* serde_json de.rs : f64_from_parts sans float_roundtrip. */
static bool from_parts(bool positive, uint64_t sig, int32_t exponent, double *out)
{
    double f = (double)sig;
    for (;;) {
        uint32_t ae = exponent < 0 ? (uint32_t)0 - (uint32_t)exponent : (uint32_t)exponent;
        if (ae < 309) {
            double pw = ST_POW10[ae];
            if (exponent >= 0) {
                f *= pw;
                if (isinf(f)) return false;
            } else {
                f /= pw;
            }
            break;
        }
        if (f == 0.0) break;
        if (exponent >= 0) return false;
        f /= 1e308;
        exponent += 308;
    }
    *out = positive ? f : -f;
    return true;
}

static bool sat_add(int32_t a, int32_t b, int32_t *o)
{
    if (ckd_add(o, a, b)) *o = b > 0 ? INT32_MAX : INT32_MIN;
    return true;
}

static bool exponent_part(rd *r, bool positive, uint64_t sig, int32_t start, double *out)
{
    r->i++; /* e / E */
    bool pos_exp = true;
    int c = pk0(r);
    if (c == '+') {
        r->i++;
    } else if (c == '-') {
        r->i++;
        pos_exp = false;
    }
    if (r->i >= r->n) return false;
    c = r->p[r->i++];
    if (c < '0' || c > '9') return false;
    int32_t exp = c - '0';
    for (;;) {
        c = pk0(r);
        if (c < '0' || c > '9') break;
        r->i++;
        int32_t d = c - '0';
        int32_t t;
        if (ckd_mul(&t, exp, 10) || ckd_add(&t, t, d)) {
            /* parse_exponent_overflow */
            if (sig != 0 && pos_exp) return false;
            while (pk0(r) >= '0' && pk0(r) <= '9') r->i++;
            *out = positive ? 0.0 : -0.0;
            return true;
        }
        exp = t;
    }
    int32_t fin;
    sat_add(start, pos_exp ? exp : -exp, &fin);
    return from_parts(positive, sig, fin, out);
}

static bool decimal_part(rd *r, bool positive, uint64_t sig, int32_t before, double *out)
{
    r->i++; /* '.' */
    int32_t after = 0;
    for (;;) {
        int c = pk0(r);
        if (c < '0' || c > '9') break;
        uint64_t d = (uint64_t)(c - '0'), t;
        if (ckd_mul(&t, sig, 10) || ckd_add(&t, t, d)) {
            /* parse_decimal_overflow : chiffres suivants ignorés */
            int32_t e = before + after;
            while (pk0(r) >= '0' && pk0(r) <= '9') r->i++;
            int c2 = pk0(r);
            if (c2 == 'e' || c2 == 'E') return exponent_part(r, positive, sig, e, out);
            return from_parts(positive, sig, e, out);
        }
        r->i++;
        sig = t;
        after--;
    }
    if (after == 0) return false;
    int32_t e = before + after;
    int c = pk0(r);
    if (c == 'e' || c == 'E') return exponent_part(r, positive, sig, e, out);
    return from_parts(positive, sig, e, out);
}

static sj *number(rd *r, bool positive)
{
    if (r->i >= r->n) return nullptr;
    int c = r->p[r->i++];
    uint64_t sig;
    double f;
    if (c == '0') {
        int nx = pk0(r);
        if (nx >= '0' && nx <= '9') return nullptr;
        sig = 0;
    } else if (c >= '1' && c <= '9') {
        sig = (uint64_t)(c - '0');
        for (;;) {
            int d = pk0(r);
            if (d < '0' || d > '9') break;
            uint64_t t;
            if (ckd_mul(&t, sig, 10) || ckd_add(&t, t, (uint64_t)(d - '0'))) {
                /* parse_long_integer */
                int32_t e = 0;
                for (;;) {
                    int x = pk0(r);
                    if (x >= '0' && x <= '9') {
                        r->i++;
                        e++;
                    } else if (x == '.') {
                        if (!decimal_part(r, positive, sig, e, &f)) return nullptr;
                        return sj_f64(f);
                    } else if (x == 'e' || x == 'E') {
                        if (!exponent_part(r, positive, sig, e, &f)) return nullptr;
                        return sj_f64(f);
                    } else {
                        if (!from_parts(positive, sig, e, &f)) return nullptr;
                        return sj_f64(f);
                    }
                }
            }
            r->i++;
            sig = t;
        }
    } else {
        return nullptr;
    }
    int x = pk0(r);
    if (x == '.') {
        if (!decimal_part(r, positive, sig, 0, &f)) return nullptr;
        return sj_f64(f);
    }
    if (x == 'e' || x == 'E') {
        if (!exponent_part(r, positive, sig, 0, &f)) return nullptr;
        return sj_f64(f);
    }
    if (positive) return sj_u64(sig);
    int64_t neg = (int64_t)(0 - sig); /* wrapping_neg en complément à deux */
    if (neg >= 0) return sj_f64(-(double)sig);
    return sj_i64(neg);
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool hex4(rd *r, uint32_t *out)
{
    if (r->n - r->i < 4) return false;
    uint32_t v = 0;
    for (int k = 0; k < 4; k++) {
        int h = hexv(r->p[r->i + (size_t)k]);
        if (h < 0) return false;
        v = v * 16 + (uint32_t)h;
    }
    r->i += 4;
    *out = v;
    return true;
}

static bool dsput(ge_ds *d, uint32_t cp)
{
    uint8_t b[4];
    size_t n = gc_utf8_encode(cp, b);
    ge_ds_catn(d, (const char *)b, n);
    return !d->oom;
}

/* Chaîne : '"' déjà lu ; texte décodé dans d. */
static bool string(rd *r, ge_ds *d)
{
    for (;;) {
        if (r->i >= r->n) return false;
        size_t start = r->i;
        while (r->i < r->n && r->p[r->i] != '"' && r->p[r->i] != '\\' && r->p[r->i] >= 0x20) r->i++;
        if (r->i > start) {
            if (!ge_utf8_valid((const char *)r->p + start, r->i - start)) return false;
            ge_ds_catn(d, (const char *)r->p + start, r->i - start);
        }
        if (r->i >= r->n) return false;
        unsigned char c = r->p[r->i++];
        if (c == '"') return !d->oom;
        if (c < 0x20) return false;
        /* échappement */
        if (r->i >= r->n) return false;
        c = r->p[r->i++];
        switch (c) {
        case '"': ge_ds_ch(d, '"'); break;
        case '\\': ge_ds_ch(d, '\\'); break;
        case '/': ge_ds_ch(d, '/'); break;
        case 'b': ge_ds_ch(d, 8); break;
        case 'f': ge_ds_ch(d, 12); break;
        case 'n': ge_ds_ch(d, '\n'); break;
        case 'r': ge_ds_ch(d, '\r'); break;
        case 't': ge_ds_ch(d, '\t'); break;
        case 'u': {
            uint32_t n1;
            if (!hex4(r, &n1)) return false;
            if (n1 >= 0xDC00 && n1 <= 0xDFFF) return false;
            if (n1 < 0xD800 || n1 > 0xDBFF) {
                if (!dsput(d, n1)) return false;
                break;
            }
            if (r->i >= r->n || r->p[r->i] != '\\') return false;
            r->i++;
            if (r->i >= r->n || r->p[r->i] != 'u') return false;
            r->i++;
            uint32_t n2;
            if (!hex4(r, &n2)) return false;
            if (n2 < 0xDC00 || n2 > 0xDFFF) return false;
            if (!dsput(d, (((n1 - 0xD800) << 10) | (n2 - 0xDC00)) + 0x10000)) return false;
            break;
        }
        default: return false;
        }
    }
}

static sj *value(rd *r)
{
    int c = ws(r);
    if (c < 0) return nullptr;
    switch (c) {
    case 'n':
        r->i++;
        return ident(r, "ull") ? sj_null() : nullptr;
    case 't':
        r->i++;
        return ident(r, "rue") ? sj_bool(true) : nullptr;
    case 'f':
        r->i++;
        return ident(r, "alse") ? sj_bool(false) : nullptr;
    case '-':
        r->i++;
        return number(r, false);
    case '"': {
        r->i++;
        ge_ds d = {0};
        if (!string(r, &d)) {
            ge_ds_free(&d);
            return nullptr;
        }
        sj *v = sj_strn(d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        return v;
    }
    case '[': {
        if (--r->depth == 0) return nullptr;
        r->i++;
        sj *a = sj_arr();
        if (!a) return nullptr;
        int x = ws(r);
        if (x == ']') {
            r->i++;
            r->depth++;
            return a;
        }
        for (;;) {
            sj *e = value(r);
            if (!e || !sj_push(a, e)) {
                sj_free(a);
                return nullptr;
            }
            x = ws(r);
            if (x == ',') {
                r->i++;
                if (ws(r) == ']') { /* virgule finale */
                    sj_free(a);
                    return nullptr;
                }
                continue;
            }
            if (x == ']') {
                r->i++;
                r->depth++;
                return a;
            }
            sj_free(a);
            return nullptr;
        }
    }
    case '{': {
        if (--r->depth == 0) return nullptr;
        r->i++;
        sj *o = sj_obj();
        if (!o) return nullptr;
        int x = ws(r);
        if (x == '}') {
            r->i++;
            r->depth++;
            return o;
        }
        for (;;) {
            x = ws(r);
            if (x != '"') {
                sj_free(o);
                return nullptr;
            }
            r->i++;
            ge_ds k = {0};
            if (!string(r, &k) || ws(r) != ':') {
                ge_ds_free(&k);
                sj_free(o);
                return nullptr;
            }
            r->i++;
            sj *e = value(r);
            if (!e || !(r->multi ? setn_multi(o, k.s ? k.s : "", k.len, e) : sj_setn(o, k.s ? k.s : "", k.len, e))) {
                ge_ds_free(&k);
                sj_free(o);
                return nullptr;
            }
            ge_ds_free(&k);
            x = ws(r);
            if (x == ',') {
                r->i++;
                if (ws(r) == '}') {
                    sj_free(o);
                    return nullptr;
                }
                continue;
            }
            if (x == '}') {
                r->i++;
                r->depth++;
                return o;
            }
            sj_free(o);
            return nullptr;
        }
    }
    default:
        if (c >= '0' && c <= '9') return number(r, true);
        return nullptr;
    }
}

static sj *parse(const char *p, size_t n, bool multi)
{
    rd r = {(const unsigned char *)p, n, 0, 128, false, multi};
    if (!p && n) return nullptr;
    sj *v = value(&r);
    if (!v) return nullptr;
    if (ws(&r) >= 0) { /* TrailingCharacters */
        sj_free(v);
        return nullptr;
    }
    (void)peekc;
    return v;
}

sj *sj_parse(const char *p, size_t n) { return parse(p, n, false); }
sj *sj_parse_multi(const char *p, size_t n) { return parse(p, n, true); }

size_t sj_count_key(const sj *obj, const char *k)
{
    if (!obj || obj->kind != SJ_OBJ) return 0;
    size_t kn = strlen(k), c = 0;
    for (size_t i = 0; i < obj->o.n; i++)
        if (key_cmp(obj->o.m[i].k, obj->o.m[i].kn, k, kn) == 0) c++;
    return c;
}

/* ---- Écriture ---------------------------------------------------------------------------- */
static void wr(ge_ds *d, const sj *v, int indent, bool pretty)
{
    if (!v) {
        ge_ds_cat(d, "null");
        return;
    }
    switch (v->kind) {
    case SJ_NULL: ge_ds_cat(d, "null"); break;
    case SJ_BOOL: ge_ds_cat(d, v->b ? "true" : "false"); break;
    case SJ_U64: ge_ds_uint(d, v->u, 0, false); break;
    case SJ_I64: ge_ds_int(d, v->i, 0, false); break;
    case SJ_F64: ge_json_f64(d, v->f); break;
    case SJ_STR: ge_json_str(d, v->s.p, v->s.n); break;
    case SJ_ARR:
        ge_ds_ch(d, '[');
        if (v->a.n == 0) {
            ge_ds_ch(d, ']');
            break;
        }
        for (size_t k = 0; k < v->a.n; k++) {
            if (k) ge_ds_ch(d, ',');
            if (pretty) {
                ge_ds_ch(d, '\n');
                ge_ds_rep(d, ' ', (size_t)(indent + 1) * 2);
            }
            wr(d, v->a.v[k], indent + 1, pretty);
        }
        if (pretty) {
            ge_ds_ch(d, '\n');
            ge_ds_rep(d, ' ', (size_t)indent * 2);
        }
        ge_ds_ch(d, ']');
        break;
    case SJ_OBJ:
        ge_ds_ch(d, '{');
        if (v->o.n == 0) {
            ge_ds_ch(d, '}');
            break;
        }
        for (size_t k = 0; k < v->o.n; k++) {
            if (k) ge_ds_ch(d, ',');
            if (pretty) {
                ge_ds_ch(d, '\n');
                ge_ds_rep(d, ' ', (size_t)(indent + 1) * 2);
            }
            ge_json_str(d, v->o.m[k].k, v->o.m[k].kn);
            ge_ds_cat(d, pretty ? ": " : ":");
            wr(d, v->o.m[k].v, indent + 1, pretty);
        }
        if (pretty) {
            ge_ds_ch(d, '\n');
            ge_ds_rep(d, ' ', (size_t)indent * 2);
        }
        ge_ds_ch(d, '}');
        break;
    }
}

void sj_write(ge_ds *d, const sj *v) { wr(d, v, 0, false); }
void sj_write_pretty(ge_ds *d, const sj *v) { wr(d, v, 0, true); }
