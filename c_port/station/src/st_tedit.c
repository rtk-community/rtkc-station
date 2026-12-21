/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Document TOML sans perte (voir st_tedit.h). Suit toml_edit 0.25.19 : parser/document.rs,
 * key.rs, value.rs, array.rs, inline_table.rs (portée des décors), table.rs, inline_table.rs,
 * array.rs (insert, remove), encode.rs (Display) ; lexèmes de toml_parser 1.1.5 (lexer/mod.rs,
 * jonction des scalaires de parser/document.rs) ; toml_writer 1.2.0 (string.rs, value.rs) pour
 * les valeurs et clés neuves. L'acceptation (grammaire, décodage, doublons, tables redéfinies)
 * est celle de st_toml_parse (même toml_parser), complétée des refus propres à toml_edit
 * (entiers au-delà de i64, flottants qui débordent, profondeur 80) ; les valeurs sont décodées
 * par le même lecteur. */
#include "station/st_tedit.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_toml.h"
#include "st_util.h"

/* ---- Chaînes brutes, décors, clés -------------------------------------------------------- */
static bool raw_set(st_te_raw *r, const char *p, size_t n)
{
    free(r->s);
    r->s = nullptr;
    r->n = 0;
    r->has = true;
    if (!n) return true;
    r->s = malloc(n);
    if (!r->s) {
        r->has = false;
        return false;
    }
    memcpy(r->s, p, n);
    r->n = n;
    return true;
}

static void raw_free(st_te_raw *r)
{
    free(r->s);
    *r = (st_te_raw){0};
}

static bool raw_copy(st_te_raw *d, const st_te_raw *s)
{
    *d = (st_te_raw){0};
    if (!s->has) return true;
    return raw_set(d, s->s, s->n);
}

static void decor_free(st_te_decor *d)
{
    raw_free(&d->pre);
    raw_free(&d->suf);
}

static bool decor_copy(st_te_decor *d, const st_te_decor *s)
{
    *d = (st_te_decor){0};
    if (!raw_copy(&d->pre, &s->pre) || !raw_copy(&d->suf, &s->suf)) {
        decor_free(d);
        return false;
    }
    return true;
}

static void key_free(st_te_key *k)
{
    free(k->k);
    raw_free(&k->repr);
    decor_free(&k->leaf);
    decor_free(&k->dotted);
    *k = (st_te_key){0};
}

static bool key_copy(st_te_key *d, const st_te_key *s)
{
    *d = (st_te_key){0};
    d->k = malloc(s->kn ? s->kn : 1);
    if (!d->k) return false;
    if (s->kn) memcpy(d->k, s->k, s->kn);
    d->kn = s->kn;
    if (!raw_copy(&d->repr, &s->repr) || !decor_copy(&d->leaf, &s->leaf) || !decor_copy(&d->dotted, &s->dotted)) {
        key_free(d);
        return false;
    }
    return true;
}

static bool key_new(st_te_key *d, const char *k, size_t kn)
{
    *d = (st_te_key){0};
    d->k = malloc(kn ? kn : 1);
    if (!d->k) return false;
    if (kn) memcpy(d->k, k, kn);
    d->kn = kn;
    return true;
}

/* `Key::fmt` */
static void key_fmt(st_te_key *k)
{
    raw_free(&k->repr);
    decor_free(&k->leaf);
    decor_free(&k->dotted);
}

/* ---- Nœuds -------------------------------------------------------------------------------- */
static st_te *node(st_te_kind k)
{
    st_te *v = calloc(1, sizeof *v);
    if (v) v->kind = k;
    return v;
}

void st_te_free(st_te *v)
{
    if (!v) return;
    decor_free(&v->decor);
    raw_free(&v->repr);
    raw_free(&v->trailing);
    free(v->s);
    for (size_t i = 0; i < v->n; i++) st_te_free(v->el[i]);
    free(v->el);
    for (size_t i = 0; i < v->ne; i++) {
        key_free(&v->e[i].key);
        st_te_free(v->e[i].v);
    }
    free(v->e);
    free(v);
}

st_te *st_te_clone(const st_te *s)
{
    st_te *d = node(s->kind);
    if (!d) return nullptr;
    d->i = s->i;
    d->f = s->f;
    d->b = s->b;
    d->implicit = s->implicit;
    d->dotted = s->dotted;
    d->has_pos = s->has_pos;
    d->pos = s->pos;
    d->trailing_comma = s->trailing_comma;
    bool ok = decor_copy(&d->decor, &s->decor) && raw_copy(&d->repr, &s->repr) && raw_copy(&d->trailing, &s->trailing);
    if (ok && s->s) {
        d->s = malloc(s->sn ? s->sn : 1);
        ok = d->s != nullptr;
        if (ok && s->sn) memcpy(d->s, s->s, s->sn);
        d->sn = s->sn;
    }
    if (ok && s->n) {
        d->el = calloc(s->n, sizeof *d->el);
        ok = d->el != nullptr;
        if (ok) d->cap = s->n;
        for (size_t i = 0; ok && i < s->n; i++) {
            d->el[i] = st_te_clone(s->el[i]);
            ok = d->el[i] != nullptr;
            if (ok) d->n = i + 1;
        }
    }
    if (ok && s->ne) {
        d->e = calloc(s->ne, sizeof *d->e);
        ok = d->e != nullptr;
        if (ok) d->cape = s->ne;
        for (size_t i = 0; ok && i < s->ne; i++) {
            ok = key_copy(&d->e[i].key, &s->e[i].key);
            if (ok) {
                d->e[i].v = st_te_clone(s->e[i].v);
                if (!d->e[i].v) {
                    key_free(&d->e[i].key);
                    ok = false;
                }
            }
            if (ok) d->ne = i + 1;
        }
    }
    if (!ok) {
        st_te_free(d);
        return nullptr;
    }
    return d;
}

st_te *st_te_str(const char *s, size_t n)
{
    st_te *v = node(ST_TE_STR);
    if (!v) return nullptr;
    v->s = malloc(n ? n : 1);
    if (!v->s) {
        free(v);
        return nullptr;
    }
    if (n) memcpy(v->s, s, n);
    v->sn = n;
    return v;
}

st_te *st_te_int(int64_t x)
{
    st_te *v = node(ST_TE_INT);
    if (v) v->i = x;
    return v;
}

st_te *st_te_float(double x)
{
    st_te *v = node(ST_TE_FLOAT);
    if (v) v->f = x;
    return v;
}

st_te *st_te_bool(bool x)
{
    st_te *v = node(ST_TE_BOOL);
    if (v) v->b = x;
    return v;
}

st_te *st_te_arr(void) { return node(ST_TE_ARR); }
st_te *st_te_table(void) { return node(ST_TE_TAB); }
st_te *st_te_aot(void) { return node(ST_TE_AOT); }

bool st_te_push(st_te *a, st_te *v)
{
    if (a->n == a->cap) {
        size_t nc = a->cap ? a->cap * 2 : 4;
        st_te **p = realloc(a->el, nc * sizeof *p);
        if (!p) {
            st_te_free(v);
            return false;
        }
        a->el = p;
        a->cap = nc;
    }
    a->el[a->n++] = v;
    return true;
}

st_te *st_te_take_at(st_te *a, size_t i)
{
    if (i >= a->n) return nullptr;
    st_te *v = a->el[i];
    memmove(a->el + i, a->el + i + 1, (a->n - i - 1) * sizeof *a->el);
    a->n--;
    return v;
}

/* ---- Tables (IndexMap) -------------------------------------------------------------------- */
static size_t tfind(const st_te *t, const char *k, size_t kn)
{
    for (size_t i = 0; i < t->ne; i++)
        if (t->e[i].key.kn == kn && (!kn || memcmp(t->e[i].key.k, k, kn) == 0)) return i;
    return SIZE_MAX;
}

/* Ajoute (clé k prise) en fin ; faux : mémoire (k et v libérés). */
static bool tappend(st_te *t, st_te_key *k, st_te *v)
{
    if (t->ne == t->cape) {
        size_t nc = t->cape ? t->cape * 2 : 4;
        st_te_ent *p = realloc(t->e, nc * sizeof *p);
        if (!p) {
            key_free(k);
            st_te_free(v);
            return false;
        }
        t->e = p;
        t->cape = nc;
    }
    t->e[t->ne].key = *k;
    t->e[t->ne].v = v;
    t->ne++;
    *k = (st_te_key){0};
    return true;
}

/* shift_remove : rend l'entrée (clé et valeur à libérer par l'appelant). */
static st_te_ent tshift(st_te *t, size_t i)
{
    st_te_ent e = t->e[i];
    memmove(t->e + i, t->e + i + 1, (t->ne - i - 1) * sizeof *t->e);
    t->ne--;
    return e;
}

st_te *st_te_getn(const st_te *t, const char *k, size_t kn)
{
    if (!t || (t->kind != ST_TE_TAB && t->kind != ST_TE_ITAB)) return nullptr;
    size_t i = tfind(t, k, kn);
    return i == SIZE_MAX ? nullptr : t->e[i].v;
}

st_te *st_te_get(const st_te *t, const char *k) { return st_te_getn(t, k, strlen(k)); }

bool st_te_is_value(const st_te *v) { return v && v->kind != ST_TE_TAB && v->kind != ST_TE_AOT; }
bool st_te_is_table_like(const st_te *v) { return v && (v->kind == ST_TE_TAB || v->kind == ST_TE_ITAB); }

bool st_te_insert(st_te *t, const char *k, st_te *v)
{
    if (!v) return false;
    if (t->kind == ST_TE_ITAB && !st_te_is_value(v)) {
        st_te_free(v);
        return false;
    }
    size_t kn = strlen(k);
    size_t i = tfind(t, k, kn);
    if (i != SIZE_MAX) {
        key_fmt(&t->e[i].key);
        st_te_free(t->e[i].v);
        t->e[i].v = v;
        return true;
    }
    st_te_key nk;
    if (!key_new(&nk, k, kn)) {
        st_te_free(v);
        return false;
    }
    return tappend(t, &nk, v);
}

st_te *st_te_take(st_te *t, const char *k)
{
    if (!st_te_is_table_like(t)) return nullptr;
    size_t i = tfind(t, k, strlen(k));
    if (i == SIZE_MAX) return nullptr;
    st_te_ent e = tshift(t, i);
    key_free(&e.key);
    return e.v;
}

void st_te_remove(st_te *t, const char *k) { st_te_free(st_te_take(t, k)); }

bool st_te_as_str(const st_te *v, const char **s, size_t *n)
{
    if (!v || v->kind != ST_TE_STR) return false;
    *s = v->s;
    *n = v->sn;
    return true;
}

bool st_te_str_eq(const st_te *v, const char *s)
{
    size_t n = strlen(s);
    return v && v->kind == ST_TE_STR && v->sn == n && (!n || memcmp(v->s, s, n) == 0);
}

bool st_te_set_decor(st_te *v, const st_te_decor *d)
{
    st_te_decor c;
    if (!decor_copy(&c, d)) return false;
    decor_free(&v->decor);
    v->decor = c;
    return true;
}

/* ---- Lexèmes (toml_parser lexer/mod.rs) --------------------------------------------------- */
typedef enum {
    TK_DOT,
    TK_EQ,
    TK_COMMA,
    TK_LSB,
    TK_RSB,
    TK_LCB,
    TK_RCB,
    TK_WS,
    TK_COMMENT,
    TK_NL,
    TK_LIT,
    TK_BAS,
    TK_MLLIT,
    TK_MLBAS,
    TK_ATOM,
} tk_kind;

typedef struct {
    tk_kind k;
    size_t a, b;
} tk;

static const char *find2(const char *p, const char *end, const char *lit, size_t ln)
{
    for (; p + ln <= end; p++)
        if (memcmp(p, lit, ln) == 0) return p;
    return nullptr;
}

static size_t lex_one(const char *t, size_t n, size_t i, tk_kind *kind)
{
    const char *end = t + n;
    unsigned char c = (unsigned char)t[i];
    switch (c) {
    case '.': *kind = TK_DOT; return i + 1;
    case '=': *kind = TK_EQ; return i + 1;
    case ',': *kind = TK_COMMA; return i + 1;
    case '[': *kind = TK_LSB; return i + 1;
    case ']': *kind = TK_RSB; return i + 1;
    case '{': *kind = TK_LCB; return i + 1;
    case '}': *kind = TK_RCB; return i + 1;
    case ' ':
    case '\t':
        *kind = TK_WS;
        while (i < n && (t[i] == ' ' || t[i] == '\t')) i++;
        return i;
    case '#':
        *kind = TK_COMMENT;
        while (i < n && t[i] != '\r' && t[i] != '\n') i++;
        return i;
    case '\r':
        *kind = TK_NL;
        return i + 1 < n && t[i + 1] == '\n' ? i + 2 : i + 1;
    case '\n': *kind = TK_NL; return i + 1;
    case '\'':
        if (n - i >= 3 && memcmp(t + i, "'''", 3) == 0) {
            *kind = TK_MLLIT;
            const char *f = find2(t + i + 3, end, "'''", 3);
            size_t j = f ? (size_t)(f - t) + 3 : n;
            if (j < n && t[j] == '\'') {
                j++;
                if (j < n && t[j] == '\'') j++;
            }
            return j;
        }
        *kind = TK_LIT;
        for (size_t j = i + 1; j < n; j++) {
            if (t[j] == '\'') return j + 1;
            if (t[j] == '\n') return j;
        }
        return n;
    case '"':
        if (n - i >= 3 && memcmp(t + i, "\"\"\"", 3) == 0) {
            *kind = TK_MLBAS;
            size_t j = i + 3;
            for (;;) {
                size_t q = j;
                while (q < n && t[q] != '\\' && !(n - q >= 3 && memcmp(t + q, "\"\"\"", 3) == 0)) q++;
                if (q >= n) {
                    j = n;
                    break;
                }
                if (t[q] == '"') {
                    j = q + 3;
                    break;
                }
                j = q + 1;
                if (j < n && (t[j] == '\\' || t[j] == '"')) j++;
            }
            if (j < n && t[j] == '"') {
                j++;
                if (j < n && t[j] == '"') j++;
            }
            return j;
        }
        *kind = TK_BAS;
        for (size_t j = i + 1; j < n;) {
            if (t[j] == '"') return j + 1;
            if (t[j] == '\n') return j;
            if (t[j] == '\\') {
                j++;
                if (j < n && (t[j] == '\\' || t[j] == '"')) j++;
                continue;
            }
            j++;
        }
        return n;
    default:
        *kind = TK_ATOM;
        while (i < n && !strchr(".=,[]{} \t#\r\n", t[i])) i++;
        return i;
    }
}

/* ---- Lecture (toml_edit, dossier parser) -------------------------------------------------------- */
#define TE_LIMIT 80

typedef struct {
    size_t a, b;
    bool has;
} span;

typedef struct {
    const char *t;
    tk *k;
    size_t nk, i;
    bool bad, oom;
    /* état du document */
    st_te *root, *cur;
    span trailing;
    bool has_header;
    st_te_key *hpath;
    size_t hn;
    st_te_key hkey;
    bool hkey_ok, harray;
    int64_t position;
} ps;

static const tk *peek(const ps *p, size_t o) { return p->i + o < p->nk ? &p->k[p->i + o] : nullptr; }
static const tk *next(ps *p) { return p->i < p->nk ? &p->k[p->i++] : nullptr; }

static void sp_add(span *s, size_t a, size_t b)
{
    if (!s->has) {
        s->a = a;
        s->has = true;
    }
    s->b = b;
}

static bool raw_span(ps *p, st_te_raw *r, size_t a, size_t b)
{
    if (!raw_set(r, p->t + a, b - a)) {
        p->oom = true;
        return false;
    }
    return true;
}

/* Décode par le lecteur de st_toml : `<brut> = 0` (clé) ou `v = <brut>` (valeur). */
static st_tv *decode_doc(ps *p, const char *pre, size_t a, size_t b, const char *post)
{
    ge_ds d = {0};
    ge_ds_cat(&d, pre);
    ge_ds_catn(&d, p->t + a, b - a);
    ge_ds_cat(&d, post);
    if (d.oom) {
        ge_ds_free(&d);
        p->oom = true;
        return nullptr;
    }
    st_tv *v = st_toml_parse(d.s, d.len);
    ge_ds_free(&d);
    if (!v) p->bad = true;
    return v;
}

static bool is_key_tk(tk_kind k) { return k == TK_ATOM || k == TK_LIT || k == TK_BAS || k == TK_MLLIT || k == TK_MLBAS; }

/* Clé simple (toml_edit key.rs close_key) : décodée, représentation d'origine, décor pointé. */
static bool simple_key(ps *p, const tk *kt, span pre, span suf, st_te_key *out)
{
    *out = (st_te_key){0};
    const char *k = p->t + kt->a;
    size_t kn = kt->b - kt->a;
    st_tv *tv = nullptr;
    if (kt->k != TK_ATOM) {
        tv = decode_doc(p, "", kt->a, kt->b, " = 0\n");
        if (!tv || tv->nk != 1) {
            st_tv_free(tv);
            p->bad = true;
            return false;
        }
        k = tv->kv[0].k;
        kn = tv->kv[0].kn;
    }
    bool ok = key_new(out, k, kn);
    st_tv_free(tv);
    if (!ok) {
        p->oom = true;
        return false;
    }
    size_t pa = pre.has ? pre.a : kt->a, pb = pre.has ? pre.b : kt->a;
    size_t sa = suf.has ? suf.a : kt->b, sb = suf.has ? suf.b : kt->b;
    if (!raw_span(p, &out->repr, kt->a, kt->b) || !raw_span(p, &out->dotted.pre, pa, pb) ||
        !raw_span(p, &out->dotted.suf, sa, sb)) {
        key_free(out);
        return false;
    }
    return true;
}

static void path_free(st_te_key *path, size_t n)
{
    for (size_t i = 0; i < n; i++) key_free(&path[i]);
    free(path);
}

static bool more_key(const ps *p)
{
    const tk *a = peek(p, 0), *b = peek(p, 1);
    if (a && a->k == TK_DOT) return true;
    return a && a->k == TK_WS && b && b->k == TK_DOT;
}

/* on_key : chemin (clés avant la dernière) et dernière clé. */
static bool on_key(ps *p, const tk *first, st_te_key **path, size_t *np, st_te_key *last)
{
    *path = nullptr;
    *np = 0;
    const tk *cur = first;
    span pre = {0}, suf = {0};
    bool have_last = false;
    st_te_key lk = {0};
    size_t cap = 0;
#define CLOSE_KEY()                                                                                 \
    do {                                                                                            \
        if (cur) {                                                                                  \
            st_te_key nk;                                                                           \
            if (!simple_key(p, cur, pre, suf, &nk)) goto fail;                                      \
            cur = nullptr;                                                                          \
            pre = (span){0};                                                                        \
            suf = (span){0};                                                                        \
            if (have_last) {                                                                        \
                if (*np == cap) {                                                                   \
                    size_t nc = cap ? cap * 2 : 4;                                                  \
                    st_te_key *q = realloc(*path, nc * sizeof *q);                                  \
                    if (!q) {                                                                       \
                        key_free(&nk);                                                              \
                        p->oom = true;                                                              \
                        goto fail;                                                                  \
                    }                                                                               \
                    *path = q;                                                                      \
                    cap = nc;                                                                       \
                }                                                                                   \
                (*path)[(*np)++] = lk;                                                              \
            }                                                                                       \
            lk = nk;                                                                                \
            have_last = true;                                                                       \
        }                                                                                           \
    } while (0)
    if (more_key(p)) {
        const tk *e;
        while ((e = next(p))) {
            if (is_key_tk(e->k)) {
                cur = e;
                if (!more_key(p)) break;
            } else if (e->k == TK_WS) {
                if (cur)
                    suf = (span){e->a, e->b, true};
                else
                    pre = (span){e->a, e->b, true};
            } else if (e->k == TK_DOT) {
                CLOSE_KEY();
            } else {
                p->bad = true;
                goto fail;
            }
        }
    }
    CLOSE_KEY();
#undef CLOSE_KEY
    if (!have_last) {
        p->bad = true;
        goto fail;
    }
    if (*np >= TE_LIMIT) {
        p->bad = true;
        goto fail;
    }
    *last = lk;
    return true;
fail:
    if (have_last) key_free(&lk);
    path_free(*path, *np);
    *path = nullptr;
    *np = 0;
    return false;
}

static st_te *value(ps *p, int depth);

/* Scalaire : chaîne, ou atomes joints (points, « blanc + atome »). */
static st_te *scalar(ps *p, const tk *first)
{
    size_t a = first->a, b = first->b;
    if (first->k == TK_ATOM || first->k == TK_DOT) {
        for (;;) {
            const tk *n0 = peek(p, 0);
            if (!n0) break;
            if (n0->k == TK_DOT || n0->k == TK_ATOM) {
                b = n0->b;
                p->i++;
                continue;
            }
            if (n0->k == TK_WS) {
                const tk *n1 = peek(p, 1);
                if (n1 && n1->k == TK_ATOM) {
                    b = n1->b;
                    p->i += 2;
                    continue;
                }
            }
            break;
        }
    }
    st_tv *tv = decode_doc(p, "v = ", a, b, "\n");
    if (!tv) return nullptr;
    const st_tv *x = st_tv_get(tv, "v");
    st_te *v = nullptr;
    if (!x) {
        p->bad = true;
    } else {
        switch (x->kind) {
        case ST_TV_STR:
            v = st_te_str(x->s, x->sn);
            break;
        case ST_TV_INT: {
            int64_t i;
            if (!st_tv_as_i64(x, &i)) {
                p->bad = true; /* integer number overflowed */
                break;
            }
            v = st_te_int(i);
            break;
        }
        case ST_TV_FLOAT: {
            if (isinf(x->f)) {
                size_t s = a;
                if (s < b && (p->t[s] == '+' || p->t[s] == '-')) s++;
                bool alpha = true;
                for (size_t j = s; j < b; j++) {
                    unsigned char c = (unsigned char)p->t[j];
                    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) alpha = false;
                }
                if (!alpha) {
                    p->bad = true; /* floating-point number overflowed */
                    break;
                }
            }
            v = st_te_float(x->f);
            break;
        }
        case ST_TV_BOOL: v = st_te_bool(x->b); break;
        case ST_TV_DT:
            v = st_te_str(x->s, x->sn);
            if (v) v->kind = ST_TE_DT;
            break;
        default: p->bad = true; break;
        }
        if (!v && !p->bad) p->oom = true;
    }
    st_tv_free(tv);
    if (v && !raw_span(p, &v->repr, a, b)) {
        st_te_free(v);
        return nullptr;
    }
    return v;
}

static bool set_decor(ps *p, st_te_decor *d, size_t pa, size_t pb, size_t sa, size_t sb)
{
    decor_free(d);
    return raw_span(p, &d->pre, pa, pb) && raw_span(p, &d->suf, sa, sb);
}

static st_te *array(ps *p, const tk *open, int depth)
{
    st_te *r = node(ST_TE_ARR);
    if (!r) {
        p->oom = true;
        return nullptr;
    }
    span pre = {0}, suf = {0};
    st_te *cur = nullptr;
    bool has_ts = true;
    size_t ts = open->b;
    const tk *e;
    while ((e = next(p))) {
        switch (e->k) {
        case TK_WS:
        case TK_COMMENT:
        case TK_NL:
            sp_add(cur ? &suf : &pre, e->a, e->b);
            break;
        case TK_COMMA:
        case TK_RSB:
            if (cur) {
                size_t sa = suf.has ? suf.a : e->a, sb = suf.has ? suf.b : e->a;
                if (!set_decor(p, &cur->decor, pre.a, pre.b, sa, sb) || !st_te_push(r, cur)) {
                    if (!p->oom) p->oom = true;
                    goto fail;
                }
                cur = nullptr;
                pre = suf = (span){0};
            }
            if (e->k == TK_COMMA) {
                has_ts = true;
                ts = e->b;
                break;
            }
            r->trailing_comma = has_ts && r->n > 0;
            if (!raw_span(p, &r->trailing, has_ts ? ts : e->a, e->a)) goto fail;
            return r;
        case TK_LSB:
        case TK_LCB:
        case TK_LIT:
        case TK_BAS:
        case TK_MLLIT:
        case TK_MLBAS:
        case TK_ATOM:
        case TK_DOT: {
            if (cur) goto bad;
            has_ts = false;
            if (!pre.has) pre = (span){e->a, e->a, true};
            p->i--;
            cur = value(p, depth);
            if (!cur) goto fail;
            break;
        }
        default: goto bad;
        }
    }
bad:
    p->bad = true;
fail:
    st_te_free(cur);
    st_te_free(r);
    return nullptr;
}

/* descend_path d'une table en ligne (dotted = vrai). */
static st_te *inline_descend(ps *p, st_te *t, const st_te_key *path, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        size_t j = tfind(t, path[i].k, path[i].kn);
        if (j == SIZE_MAX) {
            st_te *nt = node(ST_TE_ITAB);
            st_te_key k;
            if (!nt || !key_copy(&k, &path[i])) {
                st_te_free(nt);
                p->oom = true;
                return nullptr;
            }
            nt->implicit = true;
            nt->dotted = true;
            if (!tappend(t, &k, nt)) {
                p->oom = true;
                return nullptr;
            }
            t = nt;
        } else {
            st_te *x = t->e[j].v;
            if (x->kind != ST_TE_ITAB || !x->implicit) {
                p->bad = true;
                return nullptr;
            }
            t = x;
        }
    }
    return t;
}

static st_te *inline_table(ps *p, const tk *open, int depth)
{
    st_te *r = node(ST_TE_ITAB);
    if (!r) {
        p->oom = true;
        return nullptr;
    }
    span pre = {0}, suf = {0};
    st_te_key *path = nullptr, key = {0};
    size_t np = 0;
    bool have_key = false, seen_eq = false;
    st_te *cur = nullptr;
    bool has_ts = true;
    size_t ts = open->b;
    const tk *e;
    while ((e = next(p))) {
        switch (e->k) {
        case TK_WS:
        case TK_COMMENT:
        case TK_NL: {
            bool is_pre = seen_eq ? cur == nullptr : !have_key;
            sp_add(is_pre ? &pre : &suf, e->a, e->b);
            break;
        }
        case TK_EQ:
            if (!have_key || seen_eq) goto bad;
            seen_eq = true;
            {
                size_t sa = suf.has ? suf.a : e->a, sb = suf.has ? suf.b : e->a;
                if (!set_decor(p, &key.leaf, pre.a, pre.b, sa, sb)) goto fail;
            }
            pre = suf = (span){0};
            break;
        case TK_COMMA:
        case TK_RCB: {
            seen_eq = false;
            if (have_key && cur) {
                size_t sa = suf.has ? suf.a : e->a, sb = suf.has ? suf.b : e->a;
                if (!set_decor(p, &cur->decor, pre.a, pre.b, sa, sb)) goto fail;
                st_te *t = inline_descend(p, r, path, np);
                if (!t) goto fail;
                if (t->dotted == (np == 0) || tfind(t, key.k, key.kn) != SIZE_MAX) goto bad;
                st_te *v = cur;
                cur = nullptr;
                if (!tappend(t, &key, v)) {
                    p->oom = true;
                    goto fail;
                }
                have_key = false;
                path_free(path, np);
                path = nullptr;
                np = 0;
                pre = suf = (span){0};
            } else if (have_key || cur) {
                goto bad;
            }
            if (e->k == TK_COMMA) {
                has_ts = true;
                ts = e->b;
                break;
            }
            r->trailing_comma = has_ts && r->ne > 0;
            if (!raw_span(p, &r->trailing, has_ts ? ts : e->a, e->a)) goto fail;
            return r;
        }
        default:
            if (!seen_eq) {
                if (have_key || !is_key_tk(e->k)) goto bad;
                has_ts = false;
                if (!pre.has) pre = (span){e->a, e->a, true};
                if (!on_key(p, e, &path, &np, &key)) goto fail;
                have_key = true;
            } else {
                if (cur) goto bad;
                if (!pre.has) pre = (span){e->a, e->a, true};
                p->i--;
                cur = value(p, depth);
                if (!cur) goto fail;
            }
            break;
        }
    }
bad:
    p->bad = true;
fail:
    st_te_free(cur);
    if (have_key) key_free(&key);
    path_free(path, np);
    st_te_free(r);
    return nullptr;
}

/* depth : tables en ligne et tableaux englobants (RecursionGuard, 80 au plus). */
static st_te *value(ps *p, int depth)
{
    const tk *e = next(p);
    if (!e) {
        p->bad = true;
        return nullptr;
    }
    if ((e->k == TK_LCB || e->k == TK_LSB) && depth + 1 > TE_LIMIT) {
        p->bad = true;
        return nullptr;
    }
    switch (e->k) {
    case TK_LCB: return inline_table(p, e, depth + 1);
    case TK_LSB: return array(p, e, depth + 1);
    case TK_LIT:
    case TK_BAS:
    case TK_MLLIT:
    case TK_MLBAS:
    case TK_ATOM:
    case TK_DOT: return scalar(p, e);
    default: p->bad = true; return nullptr;
    }
}

/* ws_comment_newline : blancs et commentaire jusqu'à la fin de ligne (consommée, hors portée). */
static span ws_comment_newline(ps *p)
{
    span s = {0};
    const tk *e;
    while ((e = next(p))) {
        if (e->k == TK_NL) break;
        if (e->k == TK_WS || e->k == TK_COMMENT)
            sp_add(&s, e->a, e->b);
        else
            p->bad = true;
    }
    return s;
}

static bool take_trailing(ps *p, st_te_raw *r)
{
    span s = p->trailing;
    p->trailing = (span){0};
    *r = (st_te_raw){0};
    return raw_span(p, r, s.has ? s.a : 0, s.has ? s.b : 0);
}

/* descend_path du document. */
static st_te *doc_descend(ps *p, st_te *t, const st_te_key *path, size_t n, bool dotted)
{
    for (size_t i = 0; i < n; i++) {
        size_t j = tfind(t, path[i].k, path[i].kn);
        if (j == SIZE_MAX) {
            st_te *nt = node(ST_TE_TAB);
            st_te_key k;
            if (!nt || !key_copy(&k, &path[i])) {
                st_te_free(nt);
                p->oom = true;
                return nullptr;
            }
            nt->implicit = true;
            nt->dotted = dotted;
            if (!tappend(t, &k, nt)) {
                p->oom = true;
                return nullptr;
            }
            t = nt;
            continue;
        }
        st_te *x = t->e[j].v;
        if (x->kind == ST_TE_AOT) {
            if (!x->n) {
                p->bad = true;
                return nullptr;
            }
            t = x->el[x->n - 1];
        } else if (x->kind == ST_TE_TAB) {
            if (dotted && x->implicit) x->dotted = true;
            if (dotted && !x->implicit) {
                p->bad = true;
                return nullptr;
            }
            t = x;
        } else {
            p->bad = true;
            return nullptr;
        }
    }
    return t;
}

static void header_clear(ps *p)
{
    path_free(p->hpath, p->hn);
    p->hpath = nullptr;
    p->hn = 0;
    if (p->hkey_ok) key_free(&p->hkey);
    p->hkey_ok = false;
    p->has_header = false;
}

static bool finish_table(ps *p)
{
    st_te *prev = p->cur;
    p->cur = nullptr;
    if (!prev) {
        prev = node(ST_TE_TAB);
        if (!prev) {
            p->oom = true;
            return false;
        }
    }
    if (!p->has_header) {
        st_te_free(p->root);
        p->root = prev;
        return true;
    }
    st_te *parent = doc_descend(p, p->root, p->hpath, p->hn, false);
    if (!parent) {
        st_te_free(prev);
        header_clear(p);
        return false;
    }
    size_t j = tfind(parent, p->hkey.k, p->hkey.kn);
    if (p->harray) {
        st_te *a;
        if (j == SIZE_MAX) {
            a = node(ST_TE_AOT);
            if (!a) {
                st_te_free(prev);
                p->oom = true;
                header_clear(p);
                return false;
            }
            if (!tappend(parent, &p->hkey, a)) {
                p->hkey_ok = false;
                st_te_free(prev);
                p->oom = true;
                header_clear(p);
                return false;
            }
            p->hkey_ok = false;
        } else {
            a = parent->e[j].v;
            if (a->kind != ST_TE_AOT) {
                st_te_free(prev);
                p->bad = true;
                header_clear(p);
                return false;
            }
        }
        if (!st_te_push(a, prev)) {
            p->oom = true;
            header_clear(p);
            return false;
        }
    } else {
        if (j != SIZE_MAX) {
            /* IndexMap::insert sur une clé présente : clé gardée, valeur remplacée. */
            st_te_free(parent->e[j].v);
            parent->e[j].v = prev;
        } else if (!tappend(parent, &p->hkey, prev)) {
            p->hkey_ok = false;
            p->oom = true;
            header_clear(p);
            return false;
        } else {
            p->hkey_ok = false;
        }
    }
    header_clear(p);
    return true;
}

static bool start_table(ps *p, st_te_decor *decor)
{
    st_te *cur = nullptr;
    if (!p->harray) {
        st_te *parent = doc_descend(p, p->root, p->hpath, p->hn, false);
        if (!parent) return false;
        size_t j = tfind(parent, p->hkey.k, p->hkey.kn);
        if (j != SIZE_MAX) {
            st_te_ent old = tshift(parent, j);
            key_free(&old.key);
            if (old.v->kind == ST_TE_TAB && old.v->implicit && !old.v->dotted) {
                cur = old.v;
            } else {
                st_te_free(old.v);
                p->bad = true;
                return false;
            }
        }
    }
    if (!cur) cur = node(ST_TE_TAB);
    if (!cur) {
        p->oom = true;
        return false;
    }
    p->position++;
    decor_free(&cur->decor);
    cur->decor = *decor;
    *decor = (st_te_decor){0};
    cur->implicit = false;
    cur->dotted = false;
    cur->has_pos = true;
    cur->pos = p->position;
    p->cur = cur;
    return true;
}

static bool header(ps *p, const tk *open)
{
    if (!finish_table(p)) return false;
    st_te_decor decor = {0};
    if (!take_trailing(p, &decor.pre)) return false;
    bool is_array = false;
    const tk *n0 = peek(p, 0);
    if (n0 && n0->k == TK_LSB && n0->a == open->b) {
        is_array = true;
        p->i++;
    }
    span pre = {0}, suf = {0};
    st_te_key *path = nullptr, key = {0};
    size_t np = 0;
    bool have = false;
    const tk *e;
    bool closed = false;
    while ((e = next(p))) {
        if (e->k == TK_RSB) {
            if (is_array) {
                const tk *n1 = peek(p, 0);
                if (!n1 || n1->k != TK_RSB || n1->a != e->b) break;
                p->i++;
            }
            closed = true;
            break;
        }
        if (e->k == TK_WS) {
            if (have)
                suf = (span){e->a, e->b, true};
            else
                pre = (span){e->a, e->b, true};
            continue;
        }
        if (!is_key_tk(e->k) || have) break;
        if (!pre.has) pre = (span){e->a, e->a, true};
        if (!suf.has) suf = (span){e->b, e->b, true};
        if (!on_key(p, e, &path, &np, &key)) {
            decor_free(&decor);
            return false;
        }
        have = true;
    }
    if (!closed || !have) {
        p->bad = true;
        if (have) key_free(&key);
        path_free(path, np);
        decor_free(&decor);
        return false;
    }
    if (!set_decor(p, &key.leaf, pre.a, pre.b, suf.a, suf.b)) {
        key_free(&key);
        path_free(path, np);
        decor_free(&decor);
        return false;
    }
    span s = ws_comment_newline(p);
    if (!raw_span(p, &decor.suf, s.has ? s.a : 0, s.has ? s.b : 0)) {
        key_free(&key);
        path_free(path, np);
        decor_free(&decor);
        return false;
    }
    p->hpath = path;
    p->hn = np;
    p->hkey = key;
    p->hkey_ok = true;
    p->harray = is_array;
    p->has_header = true;
    bool ok = start_table(p, &decor);
    decor_free(&decor);
    return ok;
}

static bool keyval(ps *p, const tk *first)
{
    st_te_raw kpre;
    if (!take_trailing(p, &kpre)) return false;
    st_te_key *path, key;
    size_t np;
    if (!on_key(p, first, &path, &np, &key)) {
        raw_free(&kpre);
        return false;
    }
    st_te *v = nullptr;
    bool ok = false;
    const tk *e = next(p);
    span ks = {0};
    if (e && e->k == TK_WS) {
        ks = (span){e->a, e->b, true};
        e = next(p);
    }
    if (!e || e->k != TK_EQ) {
        p->bad = true;
        goto out;
    }
    raw_free(&key.leaf.pre);
    key.leaf.pre = kpre;
    kpre = (st_te_raw){0};
    if (!raw_span(p, &key.leaf.suf, ks.has ? ks.a : 0, ks.has ? ks.b : 0)) goto out;
    span vp = {0};
    const tk *w = peek(p, 0);
    if (w && w->k == TK_WS) {
        vp = (span){w->a, w->b, true};
        p->i++;
    }
    v = value(p, 0);
    if (!v) goto out;
    span vs = ws_comment_newline(p);
    if (p->bad) goto out;
    if (!set_decor(p, &v->decor, vp.has ? vp.a : 0, vp.has ? vp.b : 0, vs.has ? vs.a : 0, vs.has ? vs.b : 0)) goto out;
    if (!p->cur) {
        p->cur = node(ST_TE_TAB);
        if (!p->cur) {
            p->oom = true;
            goto out;
        }
    }
    st_te *parent = doc_descend(p, p->cur, path, np, np > 0);
    if (!parent) goto out;
    if ((np > 0 && !parent->implicit) || tfind(parent, key.k, key.kn) != SIZE_MAX) {
        p->bad = true;
        goto out;
    }
    if (!tappend(parent, &key, v)) {
        v = nullptr;
        p->oom = true;
        goto out_nokey;
    }
    v = nullptr;
    ok = true;
    goto out_nokey;
out:
    key_free(&key);
out_nokey:
    st_te_free(v);
    raw_free(&kpre);
    path_free(path, np);
    return ok;
}

int st_te_parse(const char *text, size_t n, st_te_doc *out)
{
    *out = (st_te_doc){0};
    /* Acceptation : même lecteur que toml::from_str, puis refus propres à toml_edit. */
    st_tv *chk = st_toml_parse(text, n);
    if (!chk) return 1;
    bool i64ok = st_tv_all_i64(chk);
    st_tv_free(chk);
    if (!i64ok) return 1;
    ps p = {.t = text};
    size_t cap = 64;
    p.k = malloc(cap * sizeof *p.k);
    if (!p.k) return -1;
    size_t i = n >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    while (i < n) {
        if (p.nk == cap) {
            cap *= 2;
            tk *q = realloc(p.k, cap * sizeof *q);
            if (!q) {
                free(p.k);
                return -1;
            }
            p.k = q;
        }
        tk_kind kind;
        size_t j = lex_one(text, n, i, &kind);
        p.k[p.nk++] = (tk){kind, i, j};
        i = j;
    }
    const tk *e;
    while (!p.bad && !p.oom && (e = next(&p))) {
        switch (e->k) {
        case TK_WS:
        case TK_COMMENT:
        case TK_NL: sp_add(&p.trailing, e->a, e->b); break;
        case TK_LSB: (void)header(&p, e); break;
        case TK_ATOM:
        case TK_LIT:
        case TK_BAS:
        case TK_MLLIT:
        case TK_MLBAS: (void)keyval(&p, e); break;
        default: p.bad = true; break;
        }
    }
    if (!p.bad && !p.oom) (void)finish_table(&p);
    st_te_raw tr = {0};
    if (!p.bad && !p.oom) (void)take_trailing(&p, &tr);
    header_clear(&p);
    st_te_free(p.cur);
    free(p.k);
    if (p.bad || p.oom || !p.root) {
        raw_free(&tr);
        st_te_free(p.root);
        return p.oom ? -1 : 1;
    }
    out->root = p.root;
    out->trailing = tr;
    return 0;
}

void st_te_doc_free(st_te_doc *d)
{
    st_te_free(d->root);
    raw_free(&d->trailing);
    *d = (st_te_doc){0};
}

/* ---- Écriture (encode.rs, toml_writer) ---------------------------------------------------- */
/* RawString::encode_with_default : les '\r' sont retirés. */
static void put_raw(ge_ds *d, const st_te_raw *r, const char *def)
{
    if (!r->has) {
        ge_ds_cat(d, def);
        return;
    }
    if (!r->n) return;
    size_t a = 0;
    for (size_t i = 0; i < r->n; i++)
        if (r->s[i] == '\r') {
            ge_ds_catn(d, r->s + a, i - a);
            a = i + 1;
        }
    ge_ds_catn(d, r->s + a, r->n - a);
}

static bool bare_byte(unsigned char b)
{
    return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || b == '-' || b == '_';
}

enum { ENC_LIT, ENC_BAS, ENC_MLLIT, ENC_MLBAS, ENC_NONE };

/* write_toml_value de toml_writer string.rs. */
static void write_str(ge_ds *d, const char *s, size_t n, int enc, bool subset, bool newline)
{
    static const char *const delim[] = {"'", "\"", "'''", "\"\"\"", ""};
    const char *dl = delim[enc];
    if (subset) {
        ge_ds_cat(d, dl);
        ge_ds_catn(d, s, n);
        ge_ds_cat(d, dl);
        return;
    }
    bool escaped = enc == ENC_BAS || enc == ENC_MLBAS;
    bool ml = enc == ENC_MLLIT || enc == ENC_MLBAS;
    ge_ds_cat(d, dl);
    if (newline && ml) ge_ds_ch(d, '\n');
    if (!escaped) {
        ge_ds_catn(d, s, n);
    } else {
        int maxq = ml ? 2 : 0;
        size_t i = 0;
        while (i < n) {
            size_t ue = i;
            const char *esc = nullptr;
            int q = 0;
            size_t j = i;
            for (; j < n; j++) {
                unsigned char b = (unsigned char)s[j];
                if (b == '"') {
                    q++;
                    if (maxq < q) {
                        esc = "\\\"";
                        break;
                    }
                } else {
                    q = 0;
                }
                bool stop = false;
                switch (b) {
                case 0x8: esc = "\\b"; stop = true; break;
                case 0x9: esc = "\\t"; stop = true; break;
                case 0xa:
                    if (!ml) {
                        esc = "\\n";
                        stop = true;
                    }
                    break;
                case 0xc: esc = "\\f"; stop = true; break;
                case 0xd: esc = "\\r"; stop = true; break;
                case 0x22: break;
                case 0x5c: esc = "\\\\"; stop = true; break;
                default:
                    if (b <= 0x1f || b == 0x7f) stop = true;
                    break;
                }
                if (stop) break;
                ue = j + 1;
            }
            ge_ds_catn(d, s + i, ue - i);
            size_t endp = ue + (esc ? 1 : 0);
            if (esc) ge_ds_cat(d, esc);
            i = endp;
            if (!esc && i < n) {
                char u[8];
                snprintf(u, sizeof u, "\\u%04X", (unsigned)(unsigned char)s[i]);
                ge_ds_cat(d, u);
                i++;
            }
        }
    }
    ge_ds_cat(d, dl);
}

static void default_str(ge_ds *d, const char *s, size_t n)
{
    bool subset = true;
    for (size_t i = 0; i < n; i++) {
        unsigned char b = (unsigned char)s[i];
        if (!bare_byte(b) && b != '.' && b != '/' && b != ' ' && b != ':') {
            subset = false;
            break;
        }
    }
    int sq = 0, dq = 0, psq = 0, pdq = 0;
    bool codes = false, esc = false, nl = false;
    if (!subset) {
        for (size_t i = 0; i < n; i++) {
            unsigned char b = (unsigned char)s[i];
            if (b == '\'') {
                psq = psq < 255 ? psq + 1 : 255;
                if (psq > sq) sq = psq;
            } else {
                psq = 0;
            }
            if (b == '"') {
                pdq = pdq < 255 ? pdq + 1 : 255;
                if (pdq > dq) dq = pdq;
            } else {
                pdq = 0;
            }
            if (b == '\\')
                esc = true;
            else if (b == '\t') {
            } else if (b == '\n')
                nl = true;
            else if (b <= 0x1f || b == 0x7f)
                codes = true;
        }
    }
    int enc;
    if (!(codes || esc || dq > 0 || nl))
        enc = ENC_BAS;
    else if (!(codes || sq > 0 || nl))
        enc = ENC_LIT;
    else if (!(codes || esc || dq > 2))
        enc = ENC_MLBAS;
    else if (!(codes || sq > 2))
        enc = ENC_MLLIT;
    else
        enc = nl ? ENC_MLBAS : ENC_BAS;
    write_str(d, s, n, enc, subset, nl);
}

static void default_key(ge_ds *d, const char *s, size_t n)
{
    bool unq = n > 0;
    for (size_t i = 0; i < n && unq; i++)
        if (!bare_byte((unsigned char)s[i])) unq = false;
    if (unq) {
        ge_ds_catn(d, s, n);
        return;
    }
    bool sq = false, dq = false, codes = false, esc = false;
    for (size_t i = 0; i < n; i++) {
        unsigned char b = (unsigned char)s[i];
        if (b == '\'')
            sq = true;
        else if (b == '"')
            dq = true;
        else if (b == '\\')
            esc = true;
        else if (b == '\t') {
        } else if (b <= 0x1f || b == 0x7f)
            codes = true;
    }
    int enc;
    if (!(codes || esc || dq))
        enc = ENC_BAS;
    else if (!(codes || sq))
        enc = ENC_LIT;
    else
        enc = ENC_BAS;
    write_str(d, s, n, enc, false, false);
}

static void default_float(ge_ds *d, double f)
{
    if (isnan(f)) {
        ge_ds_cat(d, signbit(f) ? "-nan" : "nan");
    } else if (f == 0.0) {
        ge_ds_cat(d, signbit(f) ? "-0.0" : "0.0");
    } else {
        ge_ds_disp(d, f);
        if (isfinite(f) && fmod(f, 1.0) == 0.0) ge_ds_cat(d, ".0");
    }
}

/* Représentations par défaut de toml_writer 1.2.0, exposées pour l'écriture façon
 * `toml::to_string_pretty` (station-cli). */
void st_te_fmt_str(ge_ds *d, const char *s, size_t n) { default_str(d, s, n); }
void st_te_fmt_key(ge_ds *d, const char *s, size_t n) { default_key(d, s, n); }
void st_te_fmt_float(ge_ds *d, double f) { default_float(d, f); }

static void put_key(ge_ds *d, const st_te_key *k)
{
    if (k->repr.has)
        ge_ds_catn(d, k->repr.s, k->repr.n);
    else
        default_key(d, k->k, k->kn);
}

static const st_te_decor EMPTY_DECOR = {0};

static void key_path(ge_ds *d, const st_te_key *const *path, size_t n, const char *d0, const char *d1, const st_te_decor *leaf)
{
    for (size_t i = 0; i < n; i++) {
        const st_te_decor *dot = &path[i]->dotted;
        if (i == 0) {
            put_raw(d, &leaf->pre, d0);
        } else {
            ge_ds_ch(d, '.');
            put_raw(d, &dot->pre, "");
        }
        put_key(d, path[i]);
        if (i + 1 == n)
            put_raw(d, &leaf->suf, d1);
        else
            put_raw(d, &dot->suf, "");
    }
}

typedef struct {
    const st_te_key **keys;
    size_t n;
    const st_te *v;
} kv_out;

typedef struct {
    kv_out *a;
    size_t n, cap;
    const st_te_key **path;
    size_t pn, pcap;
    bool oom;
} kvl;

static void kvl_push_path(kvl *l, const st_te_key *k)
{
    if (l->pn == l->pcap) {
        size_t nc = l->pcap ? l->pcap * 2 : 8;
        const st_te_key **q = realloc(l->path, nc * sizeof *q);
        if (!q) {
            l->oom = true;
            return;
        }
        l->path = q;
        l->pcap = nc;
    }
    l->path[l->pn++] = k;
}

static void kvl_add(kvl *l, const st_te *v)
{
    if (l->oom) return;
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 8;
        kv_out *q = realloc(l->a, nc * sizeof *q);
        if (!q) {
            l->oom = true;
            return;
        }
        l->a = q;
        l->cap = nc;
    }
    const st_te_key **keys = malloc(l->pn * sizeof *keys);
    if (!keys) {
        l->oom = true;
        return;
    }
    memcpy(keys, l->path, l->pn * sizeof *keys);
    l->a[l->n++] = (kv_out){keys, l->pn, v};
}

static void kvl_free(kvl *l)
{
    for (size_t i = 0; i < l->n; i++) free(l->a[i].keys);
    free(l->a);
    free(l->path);
}

static void inline_values(kvl *l, const st_te *t);

/* Table::append_all_values */
static void table_all_values(kvl *l, const st_te *t)
{
    for (size_t i = 0; i < t->ne && !l->oom; i++) {
        const st_te *v = t->e[i].v;
        kvl_push_path(l, &t->e[i].key);
        if (l->oom) return;
        if (v->kind == ST_TE_TAB)
            table_all_values(l, v);
        else if (v->kind == ST_TE_ITAB && v->dotted)
            inline_values(l, v);
        else if (v->kind != ST_TE_AOT)
            kvl_add(l, v);
        l->pn--;
    }
}

/* InlineTable::append_values */
static void inline_values(kvl *l, const st_te *t)
{
    for (size_t i = 0; i < t->ne && !l->oom; i++) {
        const st_te *v = t->e[i].v;
        kvl_push_path(l, &t->e[i].key);
        if (l->oom) return;
        if (v->kind == ST_TE_ITAB && v->dotted)
            inline_values(l, v);
        else if (v->kind == ST_TE_TAB)
            table_all_values(l, v);
        else if (v->kind != ST_TE_AOT)
            kvl_add(l, v);
        l->pn--;
    }
}

/* Table::append_values */
static void table_values(kvl *l, const st_te *t)
{
    for (size_t i = 0; i < t->ne && !l->oom; i++) {
        const st_te *v = t->e[i].v;
        kvl_push_path(l, &t->e[i].key);
        if (l->oom) return;
        if (v->kind == ST_TE_TAB) {
            if (v->dotted) table_values(l, v);
        } else if (v->kind == ST_TE_ITAB && v->dotted) {
            inline_values(l, v);
        } else if (v->kind != ST_TE_AOT) {
            kvl_add(l, v);
        }
        l->pn--;
    }
}

static bool encode_value(ge_ds *d, const st_te *v, const char *d0, const char *d1);

static bool encode_value(ge_ds *d, const st_te *v, const char *d0, const char *d1)
{
    put_raw(d, &v->decor.pre, d0);
    switch (v->kind) {
    case ST_TE_ARR:
        ge_ds_ch(d, '[');
        for (size_t i = 0; i < v->n; i++) {
            if (i) ge_ds_ch(d, ',');
            if (!encode_value(d, v->el[i], i ? " " : "", "")) return false;
        }
        if (v->trailing_comma && v->n) ge_ds_ch(d, ',');
        put_raw(d, &v->trailing, "");
        ge_ds_ch(d, ']');
        break;
    case ST_TE_ITAB: {
        kvl l = {0};
        inline_values(&l, v);
        if (l.oom) {
            kvl_free(&l);
            return false;
        }
        ge_ds_ch(d, '{');
        for (size_t i = 0; i < l.n; i++) {
            if (i) ge_ds_ch(d, ',');
            key_path(d, l.a[i].keys, l.a[i].n, " ", " ", &l.a[i].keys[l.a[i].n - 1]->leaf);
            ge_ds_ch(d, '=');
            if (!encode_value(d, l.a[i].v, " ", i + 1 == l.n ? " " : "")) {
                kvl_free(&l);
                return false;
            }
        }
        kvl_free(&l);
        if (v->trailing_comma && v->ne) ge_ds_ch(d, ',');
        put_raw(d, &v->trailing, "");
        ge_ds_ch(d, '}');
        break;
    }
    default:
        if (v->repr.has)
            ge_ds_catn(d, v->repr.s, v->repr.n);
        else
            switch (v->kind) {
            case ST_TE_STR: default_str(d, v->s, v->sn); break;
            case ST_TE_DT: ge_ds_catn(d, v->s, v->sn); break;
            case ST_TE_INT: st_ds_i(d, v->i); break;
            case ST_TE_FLOAT: default_float(d, v->f); break;
            case ST_TE_BOOL: ge_ds_cat(d, v->b ? "true" : "false"); break;
            default: break;
            }
        break;
    }
    put_raw(d, &v->decor.suf, d1);
    return true;
}

typedef struct {
    int64_t pos;
    size_t ord;
    const st_te *t;
    const st_te_key **path;
    size_t pn;
    bool is_array;
} tab_out;

typedef struct {
    tab_out *a;
    size_t n, cap;
    int64_t last;
    const st_te_key **path;
    size_t pn, pcap;
    bool oom;
} tabl;

static void nested(tabl *l, const st_te *t, bool is_array)
{
    if (l->oom) return;
    if (!t->dotted) {
        if (t->has_pos) l->last = t->pos;
        if (l->n == l->cap) {
            size_t nc = l->cap ? l->cap * 2 : 16;
            tab_out *q = realloc(l->a, nc * sizeof *q);
            if (!q) {
                l->oom = true;
                return;
            }
            l->a = q;
            l->cap = nc;
        }
        const st_te_key **p = malloc((l->pn ? l->pn : 1) * sizeof *p);
        if (!p) {
            l->oom = true;
            return;
        }
        if (l->pn) memcpy(p, l->path, l->pn * sizeof *p);
        l->a[l->n] = (tab_out){l->last, l->n, t, p, l->pn, is_array};
        l->n++;
    }
    for (size_t i = 0; i < t->ne && !l->oom; i++) {
        const st_te *v = t->e[i].v;
        if (v->kind != ST_TE_TAB && v->kind != ST_TE_AOT) continue;
        if (l->pn == l->pcap) {
            size_t nc = l->pcap ? l->pcap * 2 : 8;
            const st_te_key **q = realloc(l->path, nc * sizeof *q);
            if (!q) {
                l->oom = true;
                return;
            }
            l->path = q;
            l->pcap = nc;
        }
        l->path[l->pn++] = &t->e[i].key;
        if (v->kind == ST_TE_TAB)
            nested(l, v, false);
        else
            for (size_t k = 0; k < v->n; k++)
                if (v->el[k]->kind == ST_TE_TAB) nested(l, v->el[k], true);
        l->pn--;
    }
}

static int tab_cmp(const void *x, const void *y)
{
    const tab_out *a = x, *b = y;
    int ka = a->pn != 0, kb = b->pn != 0;
    if (ka != kb) return ka - kb;
    if (a->pos != b->pos) return a->pos < b->pos ? -1 : 1;
    return a->ord < b->ord ? -1 : a->ord > b->ord;
}

static bool visit_table(ge_ds *d, const tab_out *o, bool *first)
{
    kvl l = {0};
    table_values(&l, o->t);
    if (l.oom) {
        kvl_free(&l);
        return false;
    }
    bool visible = !(o->t->implicit && l.n == 0);
    if (o->pn == 0) {
        if (l.n) *first = false;
    } else if (o->is_array || visible) {
        const char *d0 = *first ? "" : "\n";
        *first = false;
        const st_te_decor *leaf = &o->path[o->pn - 1]->leaf;
        const st_te_decor *kd = leaf;
        if (leaf->pre.has && memchr(leaf->pre.s ? leaf->pre.s : "", '\n', leaf->pre.n)) {
            put_raw(d, &leaf->pre, "");
            kd = &EMPTY_DECOR;
        }
        put_raw(d, &o->t->decor.pre, d0);
        ge_ds_cat(d, o->is_array ? "[[" : "[");
        key_path(d, o->path, o->pn, "", "", kd);
        ge_ds_cat(d, o->is_array ? "]]" : "]");
        put_raw(d, &o->t->decor.suf, "");
        ge_ds_ch(d, '\n');
    }
    for (size_t i = 0; i < l.n; i++) {
        key_path(d, l.a[i].keys, l.a[i].n, "", " ", &l.a[i].keys[l.a[i].n - 1]->leaf);
        ge_ds_ch(d, '=');
        if (!encode_value(d, l.a[i].v, " ", "")) {
            kvl_free(&l);
            return false;
        }
        ge_ds_ch(d, '\n');
    }
    kvl_free(&l);
    return true;
}

bool st_te_display(const st_te_doc *doc, ge_ds *d)
{
    put_raw(d, &doc->root->decor.pre, "");
    tabl l = {0};
    nested(&l, doc->root, false);
    bool ok = !l.oom;
    if (ok) {
        qsort(l.a, l.n, sizeof *l.a, tab_cmp);
        bool first = true;
        for (size_t i = 0; ok && i < l.n; i++) ok = visit_table(d, &l.a[i], &first);
    }
    for (size_t i = 0; i < l.n; i++) free(l.a[i].path);
    free(l.a);
    free(l.path);
    put_raw(d, &doc->root->decor.suf, "");
    put_raw(d, &doc->trailing, "");
    return ok && !d->oom;
}
