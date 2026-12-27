/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Analyse d'URL (url 2.5.8 parser.rs, host.rs), IDNA (idna 1.1.0 uts46.rs, punycode.rs) et
 * NFC (UAX 15) sur les tables tirées d'ICU4X (voir st_url.h). */
#include "station/st_url.h"

#include <stdlib.h>
#include <string.h>

#include "station/st_valid.h"
#include "st_idna_tables.h"
#include "st_util.h"

#define NELEM(a) (sizeof(a) / sizeof *(a))

/* ---- Vecteur de points de code ------------------------------------------------------------ */
typedef struct {
    uint32_t *v;
    size_t n, cap;
    bool oom;
} cpv;

static void cp_push(cpv *b, uint32_t c)
{
    if (b->oom) return;
    if (b->n == b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 64;
        uint32_t *p = realloc(b->v, nc * sizeof *p);
        if (!p) {
            b->oom = true;
            return;
        }
        b->v = p;
        b->cap = nc;
    }
    b->v[b->n++] = c;
}

/* `b.v + off` sans arithmétique sur un pointeur nul (tampon vide). */
static const uint32_t *cp_at(const cpv *b, size_t off) { return b->v ? b->v + off : nullptr; }

static void cp_free(cpv *b)
{
    free(b->v);
    *b = (cpv){0};
}

/* UTF-8 → points de code (séquence invalide : U+FFFD, un octet à la fois). */
static size_t utf8_next(const uint8_t *s, size_t n, size_t i, uint32_t *cp)
{
    uint8_t b = s[i];
    if (b < 0x80) {
        *cp = b;
        return i + 1;
    }
    size_t len = b >= 0xF0 && b <= 0xF4 ? 4 : b >= 0xE0 ? 3 : b >= 0xC2 && b < 0xE0 ? 2 : 0;
    if (!len || i + len > n) {
        *cp = 0xFFFD;
        return i + 1;
    }
    uint32_t c = b & (len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
    for (size_t k = 1; k < len; k++) {
        if ((s[i + k] & 0xC0) != 0x80) {
            *cp = 0xFFFD;
            return i + 1;
        }
        c = c << 6 | (s[i + k] & 0x3F);
    }
    if ((len == 3 && c < 0x800) || (len == 4 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c <= 0xDFFF)) {
        *cp = 0xFFFD;
        return i + 1;
    }
    *cp = c;
    return i + len;
}

static void put_cp(ge_ds *d, uint32_t c)
{
    char b[4];
    size_t n;
    if (c < 0x80) {
        b[0] = (char)c;
        n = 1;
    } else if (c < 0x800) {
        b[0] = (char)(0xC0 | c >> 6);
        b[1] = (char)(0x80 | (c & 0x3F));
        n = 2;
    } else if (c < 0x10000) {
        b[0] = (char)(0xE0 | c >> 12);
        b[1] = (char)(0x80 | (c >> 6 & 0x3F));
        b[2] = (char)(0x80 | (c & 0x3F));
        n = 3;
    } else {
        b[0] = (char)(0xF0 | c >> 18);
        b[1] = (char)(0x80 | (c >> 12 & 0x3F));
        b[2] = (char)(0x80 | (c >> 6 & 0x3F));
        b[3] = (char)(0x80 | (c & 0x3F));
        n = 4;
    }
    ge_ds_catn(d, b, n);
}

/* ---- Tables ------------------------------------------------------------------------------- */
static const uint32_t *range_find(const uint32_t (*r)[3], size_t n, uint32_t c)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (r[m][1] < c)
            lo = m + 1;
        else if (r[m][0] > c)
            hi = m;
        else
            return r[m];
    }
    return nullptr;
}

static uint32_t prop(uint32_t c)
{
    const uint32_t *r = range_find(IDNA_PROP_RANGES, NELEM(IDNA_PROP_RANGES), c);
    return r ? r[2] : 0;
}

enum {
    P_LTR = 1 << 0,
    P_NSM = 1 << 1,
    P_EN = 1 << 2,
    P_AN = 1 << 3,
    P_RTL = 1 << 4,
    P_FIRST = 1 << 5,
    P_LAST_LTR = 1 << 6,
    P_LAST_RTL = 1 << 7,
    P_MID_LTR = 1 << 8,
    P_MID_RTL = 1 << 9,
    P_JT_T = 1 << 10,
    P_JT_LD = 1 << 11,
    P_JT_RD = 1 << 12,
    P_MARK = 1 << 13,
    P_VIRAMA = 1 << 14,
};

static uint8_t ccc(uint32_t c)
{
    const uint32_t *r = range_find(CCC_RANGES, NELEM(CCC_RANGES), c);
    return r ? (uint8_t)r[2] : 0;
}

/* Correspondance d'une table (plages + explicites) ; ajoute le résultat. */
static void map_with(const uint32_t (*r)[3], size_t nr, const uint32_t (*e)[3], size_t ne, const uint32_t *data,
                     uint32_t c, cpv *out)
{
    const uint32_t *x = range_find(r, nr, c);
    uint32_t kind = x ? x[2] : 0;
    switch (kind) {
    case 0: cp_push(out, c); return;
    case 1: cp_push(out, 0xFFFD); return;
    case 2: return;
    default: {
        size_t lo = 0, hi = ne;
        while (lo < hi) {
            size_t m = (lo + hi) / 2;
            if (e[m][0] < c)
                lo = m + 1;
            else if (e[m][0] > c)
                hi = m;
            else {
                for (uint32_t k = 0; k < e[m][2]; k++) cp_push(out, data[e[m][1] + k]);
                return;
            }
        }
        cp_push(out, c);
    }
    }
}

#define SBASE 0xAC00u
#define LBASE 0x1100u
#define VBASE 0x1161u
#define TBASE 0x11A7u
#define LCOUNT 19u
#define VCOUNT 21u
#define TCOUNT 28u
#define NCOUNT (VCOUNT * TCOUNT)
#define SCOUNT (LCOUNT * NCOUNT)

static void decompose(uint32_t c, cpv *out)
{
    if (c >= SBASE && c < SBASE + SCOUNT) {
        uint32_t s = c - SBASE;
        cp_push(out, LBASE + s / NCOUNT);
        cp_push(out, VBASE + s % NCOUNT / TCOUNT);
        if (s % TCOUNT) cp_push(out, TBASE + s % TCOUNT);
        return;
    }
    map_with(NFD_RANGES, NELEM(NFD_RANGES), NFD_EXPL, NELEM(NFD_EXPL), NFD_DATA, c, out);
}

static uint32_t compose_pair(uint32_t a, uint32_t b)
{
    if (a >= LBASE && a < LBASE + LCOUNT && b >= VBASE && b < VBASE + VCOUNT)
        return SBASE + ((a - LBASE) * VCOUNT + (b - VBASE)) * TCOUNT;
    if (a >= SBASE && a < SBASE + SCOUNT && (a - SBASE) % TCOUNT == 0 && b > TBASE && b < TBASE + TCOUNT)
        return a + (b - TBASE);
    size_t lo = 0, hi = NELEM(NFC_PAIRS);
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        const uint32_t *p = NFC_PAIRS[m];
        if (p[0] < a || (p[0] == a && p[1] < b))
            lo = m + 1;
        else if (p[0] > a || p[1] > b)
            hi = m;
        else
            return p[2];
    }
    return 0;
}

/* NFC d'une suite de points de code (en place dans out). */
static void nfc(const uint32_t *in, size_t n, cpv *out)
{
    out->n = 0;
    for (size_t i = 0; i < n; i++) decompose(in[i], out);
    if (out->oom || !out->n) return;
    uint32_t *b = out->v;
    size_t m = out->n;
    /* Ordre canonique (tri stable des marques). */
    for (size_t i = 1; i < m; i++) {
        uint8_t c = ccc(b[i]);
        if (!c) continue;
        size_t j = i;
        while (j > 0 && ccc(b[j - 1]) > c) {
            uint32_t t = b[j];
            b[j] = b[j - 1];
            b[j - 1] = t;
            j--;
        }
    }
    size_t starter = 0, w = 1;
    int last = ccc(b[0]) ? 256 : 0;
    for (size_t i = 1; i < m; i++) {
        uint32_t ch = b[i];
        int cl = ccc(ch);
        uint32_t comp = compose_pair(b[starter], ch);
        if (comp && (last < cl || last == 0)) {
            b[starter] = comp;
        } else {
            if (cl == 0) starter = w;
            last = cl;
            b[w++] = ch;
        }
    }
    out->n = w;
}

static void decode_utf8(const uint8_t *s, size_t n, cpv *out)
{
    for (size_t i = 0; i < n;) {
        uint32_t c;
        i = utf8_next(s, n, i, &c);
        cp_push(out, c);
    }
}

/* map_normalize : correspondance UTS 46 de chaque caractère, puis NFC. */
static void map_normalize(const uint32_t *in, size_t n, cpv *out)
{
    cpv t = {0};
    for (size_t i = 0; i < n; i++)
        map_with(IDNA_MAP_RANGES, NELEM(IDNA_MAP_RANGES), IDNA_MAP_EXPL, NELEM(IDNA_MAP_EXPL), IDNA_MAP_DATA, in[i], &t);
    out->oom |= t.oom;
    nfc(t.v, t.n, out);
    cp_free(&t);
}

static void normalize_validate(const uint32_t *in, size_t n, cpv *out)
{
    /* La construction compare les deux tableaux de données en entier.
     * Garder les intervalles NV : ils diffèrent de ceux du mappage. */
    static_assert(sizeof IDNA_MAP_EXPL == sizeof IDNA_NV_EXPL);
    static_assert(sizeof IDNA_MAP_DATA == sizeof IDNA_NV_DATA);
    cpv t = {0};
    for (size_t i = 0; i < n; i++)
        map_with(IDNA_NV_RANGES, NELEM(IDNA_NV_RANGES), IDNA_MAP_EXPL, NELEM(IDNA_MAP_EXPL), IDNA_MAP_DATA, in[i], &t);
    out->oom |= t.oom;
    nfc(t.v, t.n, out);
    cp_free(&t);
}

static bool to_utf8(const cpv *v, ge_ds *out)
{
    for (size_t i = 0; i < v->n; i++) put_cp(out, v->v[i]);
    return !v->oom && !out->oom;
}

bool st_idna_map_normalize(const char *s, size_t n, ge_ds *out)
{
    cpv in = {0}, o = {0};
    decode_utf8((const uint8_t *)s, n, &in);
    map_normalize(in.v, in.n, &o);
    bool ok = !in.oom && to_utf8(&o, out);
    cp_free(&in);
    cp_free(&o);
    return ok;
}

bool st_idna_normalize_validate(const char *s, size_t n, ge_ds *out)
{
    cpv in = {0}, o = {0};
    decode_utf8((const uint8_t *)s, n, &in);
    normalize_validate(in.v, in.n, &o);
    bool ok = !in.oom && to_utf8(&o, out);
    cp_free(&in);
    cp_free(&o);
    return ok;
}

bool st_nfc(const char *s, size_t n, ge_ds *out)
{
    cpv in = {0}, o = {0};
    decode_utf8((const uint8_t *)s, n, &in);
    nfc(in.v, in.n, &o);
    bool ok = !in.oom && to_utf8(&o, out);
    cp_free(&in);
    cp_free(&o);
    return ok;
}

/* ---- Punycode (RFC 3492, punycode.rs) ---------------------------------------------------- */
#define PC_BASE 36u
#define PC_TMIN 1u
#define PC_TMAX 26u
#define PC_SKEW 38u
#define PC_DAMP 700u
#define PC_BIAS 72u
#define PC_N 0x80u
#define PUNY_DECODE_MAX 2000u
#define PUNY_ENCODE_MAX 1000u

static uint32_t adapt(uint32_t delta, uint32_t num_points, bool first)
{
    delta /= first ? PC_DAMP : 2;
    delta += delta / num_points;
    uint32_t k = 0;
    while (delta > ((PC_BASE - PC_TMIN) * PC_TMAX) / 2) {
        delta /= PC_BASE - PC_TMIN;
        k += PC_BASE;
    }
    return k + (((PC_BASE - PC_TMIN + 1) * delta) / (delta + PC_SKEW));
}

/* Décodage interne : `bytes` (octets, lettres capitales admises) ou points de code (minuscules
 * seulement). Faux : refusé. */
static bool puny_decode(const uint32_t *in, size_t n, bool bytes, cpv *out)
{
    size_t pos = SIZE_MAX;
    for (size_t i = n; i-- > 0;)
        if (in[i] == '-') {
            pos = i;
            break;
        }
    size_t base_len = 0, start = 0;
    if (pos != SIZE_MAX) {
        base_len = pos;
        start = pos > 0 ? pos + 1 : 0;
    }
    typedef struct {
        size_t at;
        uint32_t c;
    } ins;
    ins *v = malloc((n + 1) * sizeof *v);
    if (!v) {
        out->oom = true;
        return false;
    }
    size_t nv = 0;
    uint32_t length = (uint32_t)base_len, code_point = PC_N, bias = PC_BIAS, i = 0;
    size_t p = start;
    bool ok = true;
    while (ok && p < n) {
        uint32_t previous_i = i, weight = 1, k = PC_BASE;
        for (;;) {
            if (p >= n) {
                ok = false;
                break;
            }
            uint32_t b = in[p++], digit;
            if (b >= '0' && b <= '9')
                digit = b - '0' + 26;
            else if (b >= 'a' && b <= 'z')
                digit = b - 'a';
            else if (bytes && b >= 'A' && b <= 'Z')
                digit = b - 'A';
            else {
                ok = false;
                break;
            }
            uint32_t prod;
            if (ckd_mul(&prod, digit, weight) || ckd_add(&i, i, prod)) {
                ok = false;
                break;
            }
            uint32_t t = k <= bias ? PC_TMIN : k >= bias + PC_TMAX ? PC_TMAX : k - bias;
            if (digit < t) break;
            if (ckd_mul(&weight, weight, PC_BASE - t)) {
                ok = false;
                break;
            }
            k += PC_BASE;
        }
        if (!ok) break;
        bias = adapt(i - previous_i, length + 1, previous_i == 0);
        if (ckd_add(&code_point, code_point, i / (length + 1))) {
            ok = false;
            break;
        }
        i %= length + 1;
        if (code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF)) {
            ok = false;
            break;
        }
        for (size_t q = 0; q < nv; q++)
            if (v[q].at >= i) v[q].at++;
        v[nv++] = (ins){i, code_point};
        length++;
        i++;
    }
    if (ok) {
        /* Tri par position (stable). */
        for (size_t a = 1; a < nv; a++) {
            ins x = v[a];
            size_t b = a;
            while (b > 0 && v[b - 1].at > x.at) {
                v[b] = v[b - 1];
                b--;
            }
            v[b] = x;
        }
        size_t total = base_len + nv, bi = 0, ii = 0;
        for (size_t posn = 0; posn < total; posn++) {
            if (ii < nv && v[ii].at == posn) {
                cp_push(out, v[ii++].c);
            } else if (bi < base_len) {
                uint32_t c = in[bi++];
                if (c >= 'A' && c <= 'Z') c += 32;
                cp_push(out, c);
            }
        }
    }
    free(v);
    return ok;
}

static void puny_encode(const uint32_t *in, size_t n, ge_ds *out)
{
    uint32_t input_length = (uint32_t)n, basic = 0;
    for (size_t i = 0; i < n; i++)
        if (in[i] < 0x80) {
            ge_ds_ch(out, (char)in[i]);
            basic++;
        }
    if (basic) ge_ds_ch(out, '-');
    uint32_t code_point = PC_N, delta = 0, bias = PC_BIAS, processed = basic;
    while (processed < input_length) {
        uint32_t m = UINT32_MAX;
        for (size_t i = 0; i < n; i++)
            if (in[i] >= code_point && in[i] < m) m = in[i];
        delta += (m - code_point) * (processed + 1);
        code_point = m;
        for (size_t i = 0; i < n; i++) {
            uint32_t c = in[i];
            if (c < code_point) delta++;
            if (c == code_point) {
                uint32_t q = delta;
                for (uint32_t k = PC_BASE;; k += PC_BASE) {
                    uint32_t t = k <= bias ? PC_TMIN : k >= bias + PC_TMAX ? PC_TMAX : k - bias;
                    if (q < t) break;
                    uint32_t v = t + (q - t) % (PC_BASE - t);
                    ge_ds_ch(out, (char)(v < 26 ? 'a' + v : '0' + v - 26));
                    q = (q - t) / (PC_BASE - t);
                }
                ge_ds_ch(out, (char)(q < 26 ? 'a' + q : '0' + q - 26));
                bias = adapt(delta, processed + 1, processed == basic);
                delta = 0;
                processed++;
            }
        }
        delta++;
        code_point++;
    }
}

/* ---- UTS 46 (uts46.rs, process en mode « fail fast ») ------------------------------------- */
/* Liste URL : majuscules, contrôles et espace, DEL, et %#/:<>?@[\]^| */
/* Liste ASCII interdite : `AsciiDenyList::URL`, ou `EMPTY` (majuscules seules) si `empty`. */
static bool denied_in(bool empty, uint32_t c)
{
    if (c >= 128) return false;
    if (c >= 'A' && c <= 'Z') return true;
    if (empty) return false;
    if (c <= ' ' || c == 0x7F) return true;
    return strchr("%#/:<>?@[\\]^|", (int)c) != nullptr && c != 0;
}

static bool is_passthrough_ascii_label(const uint8_t *l, size_t n)
{
    if (n >= 4 && l[2] == '-' && l[3] == '-') return false;
    if (!n) return true;
    if (!(l[0] >= 'a' && l[0] <= 'z')) return false;
    for (size_t i = 1; i < n; i++)
        if (!((l[i] >= 'a' && l[i] <= 'z') || (l[i] >= '0' && l[i] <= '9') || l[i] == '-')) return false;
    return l[n - 1] != '-';
}

static bool has_puny_prefix(const uint8_t *l, size_t n)
{
    return n >= 4 && (l[0] | 0x20) == 'x' && (l[1] | 0x20) == 'n' && l[2] == '-' && l[3] == '-';
}

typedef enum { AL_ASCII, AL_PUNY, AL_OTHER } al_kind;
typedef struct {
    al_kind k;
    const uint8_t *p;
    size_t n;
} al;

typedef struct {
    cpv buf;
    al *labels;
    size_t nl, capl;
    bool oom;
    bool empty_deny;
} idna_st;



static bool al_push(idna_st *s, al_kind k, const uint8_t *p, size_t n)
{
    if (s->nl == s->capl) {
        size_t nc = s->capl ? s->capl * 2 : 8;
        al *q = realloc(s->labels, nc * sizeof *q);
        if (!q) {
            s->oom = true;
            return false;
        }
        s->labels = q;
        s->capl = nc;
    }
    s->labels[s->nl++] = (al){k, p, n};
    return true;
}

static bool joining_ok(const uint32_t *v, size_t n, ptrdiff_t step, uint32_t mask)
{
    for (size_t i = 0; i < n; i++) {
        uint32_t p = prop(v[step > 0 ? i : n - 1 - i]);
        if (p & mask) return true;
        if (p & P_JT_T) continue;
        return false;
    }
    return false;
}

/* check_label (Hyphens::Allow) : faux si refusé. */
static bool check_label(const uint32_t *l, size_t n, bool first_mark, bool ctxj)
{
    if (first_mark && n && (prop(l[0]) & P_MARK)) return false;
    if (ctxj)
        for (size_t i = 0; i < n; i++) {
            uint32_t c = l[i];
            if (c != 0x200C && c != 0x200D) continue;
            if (i == 0) return false;
            if (prop(l[i - 1]) & P_VIRAMA) continue;
            if (c == 0x200D) return false;
            if (!joining_ok(l, i, -1, P_JT_LD) || !joining_ok(l + i + 1, n - i - 1, 1, P_JT_RD)) return false;
        }
    bool ascii = true;
    for (size_t i = 0; i < n; i++)
        if (l[i] >= 0x80) ascii = false;
    if (!ascii && n > PUNY_ENCODE_MAX) return false;
    return true;
}

/* after_punycode_decode : faux si refusé. */
static bool after_puny(idna_st *s, size_t cls, const cpv *dec)
{
    cpv t = {0};
    normalize_validate(dec->v, dec->n, &t);
    bool ok = !t.oom;
    for (size_t i = 0; ok && i < t.n; i++) {
        uint32_t c = t.v[i];
        if (c == 0xFFFD || c == '.' || denied_in(s->empty_deny, c)) ok = false;
        cp_push(&s->buf, c);
    }
    if (ok)
        for (size_t i = 0; i < dec->n && cls + i < s->buf.n; i++)
            if (s->buf.v[cls + i] != dec->v[i]) ok = false;
    if (t.oom) s->oom = true;
    cp_free(&t);
    return ok;
}

static bool is_bidi(const cpv *b)
{
    for (size_t i = 0; i < b->n; i++) {
        uint32_t c = b->v[i];
        if (c < 0x590) continue;
        if (c >= 0x900 && c <= 0xFB1C) continue;
        if (c >= 0x1F000 && c <= 0x3FFFF) continue;
        if (c >= 0xFF00 && c <= 0x107FF) continue;
        if (c >= 0x11000 && c <= 0x1E7FF) continue;
        if (prop(c) & P_RTL) return true;
    }
    return false;
}

static bool bidi_ok(const cpv *b)
{
    size_t s = 0;
    while (s <= b->n) {
        size_t e = s;
        while (e < b->n && b->v[e] != '.') e++;
        const uint32_t *l = b->v + s;
        size_t n = e - s;
        if (n) {
            uint32_t fp = prop(l[0]);
            if (!(fp & P_FIRST)) return false;
            bool ltr = fp & P_LTR;
            size_t last = n;
            while (last > 1 && (prop(l[last - 1]) & P_NSM)) last--;
            if (last > 1) {
                uint32_t lp = prop(l[last - 1]);
                if (!(lp & (ltr ? P_LAST_LTR : P_LAST_RTL))) return false;
                int num = 0;
                for (size_t i = 1; i + 1 < last; i++) {
                    uint32_t p = prop(l[i]);
                    if (ltr) {
                        if (!(p & P_MID_LTR)) return false;
                    } else {
                        if (!(p & P_MID_RTL)) return false;
                        if (num == 0) {
                            if (p & P_EN)
                                num = 1;
                            else if (p & P_AN)
                                num = 2;
                        } else if ((num == 1 && (p & P_AN)) || (num == 2 && (p & P_EN))) {
                            return false;
                        }
                    }
                }
                if (!ltr && ((num == 1 && (lp & P_AN)) || (num == 2 && (lp & P_EN)))) return false;
            }
        }
        s = e + 1;
    }
    return true;
}

static int idna_to_ascii(const uint8_t *d, size_t n, ge_ds *out, bool empty_deny);

int st_idna_to_ascii(const uint8_t *d, size_t n, ge_ds *out) { return idna_to_ascii(d, n, out, false); }

int st_idna_to_ascii_empty(const uint8_t *d, size_t n, ge_ds *out) { return idna_to_ascii(d, n, out, true); }

static int idna_to_ascii(const uint8_t *d, size_t n, ge_ds *out, bool empty_deny)
{
    size_t i = 0, mrls = 0;
    for (; i < n; i++) {
        if (d[i] >= 'a' && d[i] <= 'z') continue;
        if (d[i] == '.') {
            mrls = i + 1;
            continue;
        }
        break;
    }
    if (i == n) {
        ge_ds_catn(out, (const char *)d, n);
        return out->oom ? -1 : 0;
    }
    idna_st s = {0};
    s.empty_deny = empty_deny;
    int ret = 1;
    size_t pass = mrls;
    bool seen = false, in_prefix = true;
    size_t a = mrls;
    for (;;) {
        size_t b = a;
        while (b < n && d[b] != '.') b++;
        const uint8_t *label = d + a;
        size_t ln = b - a;
        if (in_prefix && is_passthrough_ascii_label(label, ln)) {
            if (seen) pass++;
            seen = true;
            pass += ln;
        } else {
            if (seen) {
                if (in_prefix)
                    pass++;
                else
                    cp_push(&s.buf, '.');
            }
            seen = true;
            in_prefix = false;
            size_t cls = s.buf.n;
            if (ln) {
                size_t pos = ln;
                for (size_t k = 0; k < ln; k++)
                    if (label[k] >= 0x80) {
                        pos = k;
                        break;
                    }
                size_t an = pos == ln ? ln : pos == 0 ? 0 : pos - 1;
                const uint8_t *na = label + an;
                size_t nn = ln - an;
                bool npa = false;
                if (!nn) {
                    if (has_puny_prefix(label, an)) {
                        if (label[an - 1] == '-' || an - 4 > PUNY_DECODE_MAX) goto out;
                        cpv in = {0}, dec = {0};
                        for (size_t k = 4; k < an; k++) cp_push(&in, label[k]);
                        bool okd = puny_decode(in.v, in.n, true, &dec);
                        cp_free(&in);
                        bool ok = okd && after_puny(&s, cls, &dec) &&
                                  check_label(cp_at(&s.buf, cls), s.buf.n - cls, true, true);
                        cp_free(&dec);
                        if (!ok) goto out;
                        al_push(&s, AL_PUNY, label, ln);
                        goto next_label;
                    }
                    npa = true;
                }
                for (size_t k = 0; k < an; k++) {
                    uint32_t c = label[k];
                    if (denied_in(empty_deny, c)) {
                        if (!(c >= 'A' && c <= 'Z')) goto out;
                        c += 32;
                    }
                    cp_push(&s.buf, c);
                }
                if (npa) {
                    al_push(&s, AL_ASCII, label, ln);
                    goto next_label;
                }
                al_push(&s, AL_OTHER, nullptr, 0);
                bool first_mark = an == 0, ctxj = nn != 0;
                cpv in = {0}, mp = {0};
                decode_utf8(na, nn, &in);
                map_normalize(in.v, in.n, &mp);
                cp_free(&in);
                if (mp.oom) {
                    cp_free(&mp);
                    s.oom = true;
                    goto out;
                }
                for (size_t k = 0; k <= mp.n; k++) {
                    uint32_t c = k < mp.n ? mp.v[k] : 0;
                    if (k < mp.n && denied_in(empty_deny, c)) c = 0xFFFD;
                    if (k == mp.n || c == '.') {
                        const uint32_t *lb = cp_at(&s.buf, cls);
                        size_t lbn = s.buf.n - cls;
                        if (lbn >= 4 && lb && lb[0] == 'x' && lb[1] == 'n' && lb[2] == '-' && lb[3] == '-') {
                            for (size_t q = cls + 4; q < s.buf.n; q++)
                                if (s.buf.v[q] >= 0x80) {
                                    cp_free(&mp);
                                    goto out;
                                }
                            if (s.buf.v[s.buf.n - 1] == '-' || lbn - 4 > PUNY_DECODE_MAX) {
                                cp_free(&mp);
                                goto out;
                            }
                            cpv dec = {0};
                            bool okd = puny_decode(s.buf.v + cls + 4, lbn - 4, false, &dec);
                            if (!okd) {
                                cp_free(&dec);
                                cp_free(&mp);
                                goto out;
                            }
                            first_mark = ctxj = true;
                            s.buf.n = cls;
                            bool ok = after_puny(&s, cls, &dec);
                            cp_free(&dec);
                            if (!ok) {
                                cp_free(&mp);
                                goto out;
                            }
                        }
                        if (!check_label(cp_at(&s.buf, cls), s.buf.n - cls, first_mark, ctxj)) {
                            cp_free(&mp);
                            goto out;
                        }
                        if (k == mp.n) break;
                        cp_push(&s.buf, '.');
                        cls = s.buf.n;
                        first_mark = ctxj = true;
                        al_push(&s, AL_OTHER, nullptr, 0);
                    } else {
                        if (c == 0xFFFD) {
                            cp_free(&mp);
                            goto out;
                        }
                        cp_push(&s.buf, c);
                    }
                }
                cp_free(&mp);
            } else {
                al_push(&s, AL_ASCII, label, ln);
            }
        }
    next_label:
        if (s.oom || s.buf.oom) goto out;
        if (b >= n) break;
        a = b + 1;
    }
    if (is_bidi(&s.buf) && !bidi_ok(&s.buf)) goto out;
    if (pass == n) {
        ge_ds_catn(out, (const char *)d, n);
    } else {
        ge_ds_catn(out, (const char *)d, pass);
        size_t ls = 0, li = 0;
        for (size_t k = 0; k <= s.buf.n; k++) {
            if (k < s.buf.n && s.buf.v[k] != '.') continue;
            if (li) ge_ds_ch(out, '.');
            const al *x = li < s.nl ? &s.labels[li] : nullptr;
            const uint32_t *l = cp_at(&s.buf, ls);
            size_t n2 = k - ls;
            if (x && x->k != AL_OTHER) {
                for (size_t q = 0; q < x->n; q++) {
                    char ch = (char)x->p[q];
                    ge_ds_ch(out, ch >= 'A' && ch <= 'Z' ? (char)(ch + 32) : ch);
                }
            } else {
                bool ascii = true;
                for (size_t q = 0; q < n2; q++)
                    if (l[q] >= 0x80) ascii = false;
                if (ascii) {
                    for (size_t q = 0; q < n2; q++) ge_ds_ch(out, (char)l[q]);
                } else {
                    ge_ds_cat(out, "xn--");
                    puny_encode(l, n2, out);
                }
            }
            li++;
            ls = k + 1;
        }
    }
    ret = out->oom ? -1 : 0;
out:
    if (s.oom || s.buf.oom) ret = -1;
    cp_free(&s.buf);
    free(s.labels);
    return ret;
}

/* ---- Analyse d'URL (parser.rs, host.rs) -------------------------------------------------- */
typedef enum { SCH_FILE, SCH_SPECIAL, SCH_OTHER } sch_t;

typedef struct {
    const char *s;
    size_t i, n;
} inp;

static uint32_t raw_cp(const inp *in, size_t i, size_t *nexti)
{
    uint32_t c;
    *nexti = utf8_next((const uint8_t *)in->s, in->n, i, &c);
    return c;
}

static bool is_tabnl(uint32_t c) { return c == '\t' || c == '\n' || c == '\r'; }

/* `Input::next` : caractère suivant hors tabulation et fin de ligne (UINT32_MAX : fin). */
static uint32_t in_next(inp *in)
{
    while (in->i < in->n) {
        size_t j;
        uint32_t c = raw_cp(in, in->i, &j);
        in->i = j;
        if (!is_tabnl(c)) return c;
    }
    return UINT32_MAX;
}

static uint32_t in_peek(const inp *in)
{
    inp t = *in;
    return in_next(&t);
}

static bool in_starts(const inp *in, const char *lit, inp *rest)
{
    inp t = *in;
    for (const char *p = lit; *p; p++)
        if (in_next(&t) != (uint32_t)(unsigned char)*p) return false;
    if (rest) *rest = t;
    return true;
}

static bool is_special(sch_t t) { return t != SCH_OTHER; }

typedef struct {
    ge_ds *ser;
    bool oom;
} psr;

static const char HEX[] = "0123456789ABCDEF";

/* Jeux d'encodage (percent_encoding) : octets non ASCII et contrôles toujours encodés. */
enum { SET_CONTROLS, SET_FRAGMENT, SET_PATH, SET_USERINFO, SET_QUERY, SET_SPECIAL_QUERY };

static bool in_set(uint8_t b, int set)
{
    if (b < 0x20 || b >= 0x7F) return true;
    switch (set) {
    case SET_CONTROLS: return false;
    case SET_FRAGMENT: return strchr(" \"<>`", b) != nullptr;
    case SET_PATH: return strchr(" \"<>`#?{}", b) != nullptr;
    case SET_USERINFO: return strchr(" \"<>`#?{}/:;=@[\\]^|", b) != nullptr;
    case SET_QUERY: return strchr(" \"#<>", b) != nullptr;
    case SET_SPECIAL_QUERY: return strchr(" \"#<>'", b) != nullptr;
    }
    return false;
}

static void pct(ge_ds *d, const char *s, size_t n, int set)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t b = (uint8_t)s[i];
        if (in_set(b, set)) {
            char e[3] = {'%', HEX[b >> 4], HEX[b & 15]};
            ge_ds_catn(d, e, 3);
        } else {
            ge_ds_ch(d, (char)b);
        }
    }
}

static int default_port(const ge_ds *ser, uint32_t scheme_end)
{
    ge_sv s = {ser->s, scheme_end};
    if (ge_sv_eq(s, "http") || ge_sv_eq(s, "ws")) return 80;
    if (ge_sv_eq(s, "https") || ge_sv_eq(s, "wss")) return 443;
    if (ge_sv_eq(s, "ftp")) return 21;
    return -1;
}

/* Hôte analysé : domaine (texte), IPv4 (u32) ou IPv6 (8 mots). */
typedef struct {
    st_host_kind k;
    ge_ds dom;
    uint32_t v4;
    uint16_t v6[8];
} host_t;

static bool hexd(uint32_t c, unsigned *v)
{
    if (c >= '0' && c <= '9')
        *v = c - '0';
    else if (c >= 'a' && c <= 'f')
        *v = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F')
        *v = c - 'A' + 10;
    else
        return false;
    return true;
}

static st_url_err parse_ipv6(const char *in, size_t len, uint16_t pieces[8])
{
    memset(pieces, 0, 8 * sizeof *pieces);
    size_t pp = 0, i = 0;
    int compress = -1;
    bool v4 = false;
    if (len < 2) return ST_URL_INVALID_IPV6;
    if (in[0] == ':') {
        if (in[1] != ':') return ST_URL_INVALID_IPV6;
        i = 2;
        pp = 1;
        compress = 1;
    }
    while (i < len) {
        if (pp == 8) return ST_URL_INVALID_IPV6;
        if (in[i] == ':') {
            if (compress >= 0) return ST_URL_INVALID_IPV6;
            i++;
            pp++;
            compress = (int)pp;
            continue;
        }
        size_t start = i, end = len < start + 4 ? len : start + 4;
        uint16_t value = 0;
        unsigned dv;
        while (i < end && hexd((unsigned char)in[i], &dv)) {
            value = (uint16_t)(value * 16 + dv);
            i++;
        }
        if (i < len) {
            if (in[i] == '.') {
                if (i == start) return ST_URL_INVALID_IPV6;
                i = start;
                if (pp > 6) return ST_URL_INVALID_IPV6;
                v4 = true;
            } else if (in[i] == ':') {
                i++;
                if (i == len) return ST_URL_INVALID_IPV6;
            } else {
                return ST_URL_INVALID_IPV6;
            }
        }
        if (v4) break;
        pieces[pp++] = value;
    }
    if (v4) {
        if (pp > 6) return ST_URL_INVALID_IPV6;
        int seen = 0;
        while (i < len) {
            if (seen > 0) {
                if (seen < 4 && in[i] == '.')
                    i++;
                else
                    return ST_URL_INVALID_IPV6;
            }
            int piece = -1;
            while (i < len && in[i] >= '0' && in[i] <= '9') {
                int dg = in[i] - '0';
                if (piece < 0)
                    piece = dg;
                else if (piece == 0)
                    return ST_URL_INVALID_IPV6;
                else {
                    piece = piece * 10 + dg;
                    if (piece > 255) return ST_URL_INVALID_IPV6;
                }
                i++;
            }
            if (piece < 0) return ST_URL_INVALID_IPV6;
            pieces[pp] = (uint16_t)(pieces[pp] * 0x100 + piece);
            seen++;
            if (seen == 2 || seen == 4) pp++;
        }
        if (seen != 4) return ST_URL_INVALID_IPV6;
    }
    if (i < len) return ST_URL_INVALID_IPV6;
    if (compress >= 0) {
        size_t swaps = pp - (size_t)compress;
        pp = 7;
        while (swaps > 0) {
            uint16_t t = pieces[pp];
            pieces[pp] = pieces[(size_t)compress + swaps - 1];
            pieces[(size_t)compress + swaps - 1] = t;
            swaps--;
            pp--;
        }
    } else if (pp != 8) {
        return ST_URL_INVALID_IPV6;
    }
    return ST_URL_OK;
}

static void write_ipv6(ge_ds *d, const uint16_t p[8])
{
    int longest = -1, ll = -1, start = -1;
    for (int i = 0; i <= 8; i++) {
        if (i < 8 && p[i] == 0) {
            if (start < 0) start = i;
        } else {
            if (start >= 0 && i - start > ll) {
                longest = start;
                ll = i - start;
            }
            start = -1;
        }
    }
    int cs = -1, ce = -2;
    if (ll >= 2) {
        cs = longest;
        ce = longest + ll;
    }
    int i = 0;
    while (i < 8) {
        if (i == cs) {
            ge_ds_ch(d, ':');
            if (i == 0) ge_ds_ch(d, ':');
            if (ce < 8)
                i = ce;
            else
                break;
        }
        st_ds_printf(d, "%x", (unsigned)p[i]);
        if (i < 7) ge_ds_ch(d, ':');
        i++;
    }
}

/* parse_ipv4number : 0 nombre, 1 débordement (Ok(None)), -1 refusé. */
static int ipv4_number(const char *s, size_t n, uint32_t *out)
{
    if (!n) return -1;
    unsigned r = 10;
    if (n >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        n -= 2;
        r = 16;
    } else if (n >= 2 && s[0] == '0') {
        s++;
        n--;
        r = 8;
    }
    if (!n) {
        *out = 0;
        return 0;
    }
    uint64_t v = 0;
    bool over = false;
    for (size_t i = 0; i < n; i++) {
        unsigned dv;
        if (!hexd((unsigned char)s[i], &dv) || dv >= r) return -1;
        if (!over) {
            v = v * r + dv;
            if (v > UINT32_MAX) over = true;
        }
    }
    if (over) return 1;
    *out = (uint32_t)v;
    return 0;
}

static bool ends_in_a_number(const char *s, size_t n)
{
    size_t e = n;
    size_t b = e;
    while (b > 0 && s[b - 1] != '.') b--;
    if (b == e) {
        /* dernier vide : le précédent, s'il existe */
        if (b == 0) return false;
        e = b - 1;
        b = e;
        while (b > 0 && s[b - 1] != '.') b--;
    }
    const char *last = s + b;
    size_t ln = e - b;
    bool digits = ln > 0;
    for (size_t i = 0; i < ln; i++)
        if (!(last[i] >= '0' && last[i] <= '9')) digits = false;
    if (digits) return true;
    uint32_t v;
    return ipv4_number(last, ln, &v) >= 0;
}

static st_url_err parse_ipv4(const char *s, size_t n, uint32_t *out)
{
    const char *parts[256];
    size_t lens[256], np = 0, a = 0;
    for (size_t i = 0; i <= n; i++)
        if (i == n || s[i] == '.') {
            if (np == 256) return ST_URL_INVALID_IPV4;
            parts[np] = s + a;
            lens[np++] = i - a;
            a = i + 1;
        }
    if (np && lens[np - 1] == 0) np--;
    if (np > 4 || np == 0) return ST_URL_INVALID_IPV4;
    uint32_t nums[4];
    for (size_t k = 0; k < np; k++)
        if (ipv4_number(parts[k], lens[k], &nums[k]) != 0) return ST_URL_INVALID_IPV4;
    uint32_t ip = nums[np - 1];
    size_t m = np - 1;
    if (m && ip > (UINT32_MAX >> (8 * m))) return ST_URL_INVALID_IPV4;
    for (size_t k = 0; k < m; k++)
        if (nums[k] > 255) return ST_URL_INVALID_IPV4;
    for (size_t k = 0; k < m; k++) ip += nums[k] << (8 * (3 - k));
    *out = ip;
    return ST_URL_OK;
}

/* Host::parse_cow (hôte d'un schéma spécial). */
static st_url_err host_parse(const char *s, size_t n, host_t *h)
{
    if (n && s[0] == '[') {
        if (s[n - 1] != ']' || n < 2) return ST_URL_INVALID_IPV6;
        h->k = ST_HOST_V6;
        return parse_ipv6(s + 1, n - 2, h->v6);
    }
    ge_ds dec = {0};
    for (size_t i = 0; i < n; i++) {
        unsigned a, b;
        if (s[i] == '%' && i + 2 < n + 0 && hexd((unsigned char)s[i + 1], &a) && hexd((unsigned char)s[i + 2], &b)) {
            ge_ds_ch(&dec, (char)(a * 16 + b));
            i += 2;
        } else {
            ge_ds_ch(&dec, s[i]);
        }
    }
    if (dec.oom) return ST_URL_OOM;
    int r = st_idna_to_ascii((const uint8_t *)(dec.s ? dec.s : ""), dec.len, &h->dom);
    ge_ds_free(&dec);
    if (r < 0) return ST_URL_OOM;
    if (r) return ST_URL_IDNA;
    if (!h->dom.len) return ST_URL_EMPTY_HOST;
    if (ends_in_a_number(h->dom.s, h->dom.len)) {
        h->k = ST_HOST_V4;
        return parse_ipv4(h->dom.s, h->dom.len, &h->v4);
    }
    h->k = ST_HOST_DOMAIN;
    return ST_URL_OK;
}

static st_url_err host_parse_opaque(const char *s, size_t n, host_t *h)
{
    if (n && s[0] == '[') {
        if (s[n - 1] != ']' || n < 2) return ST_URL_INVALID_IPV6;
        h->k = ST_HOST_V6;
        return parse_ipv6(s + 1, n - 2, h->v6);
    }
    for (size_t i = 0; i < n; i++)
        if (memchr("\0\t\n\r #/:<>?@[\\]^|", s[i], 18)) return ST_URL_INVALID_DOMAIN_CHAR;
    h->k = ST_HOST_DOMAIN;
    pct(&h->dom, s, n, SET_CONTROLS);
    return h->dom.oom ? ST_URL_OOM : ST_URL_OK;
}

static void host_write(ge_ds *d, const host_t *h)
{
    switch (h->k) {
    case ST_HOST_DOMAIN: ge_ds_catn(d, h->dom.s ? h->dom.s : "", h->dom.len); break;
    case ST_HOST_V4:
        st_ds_printf(d, "%u.%u.%u.%u", h->v4 >> 24, h->v4 >> 16 & 255, h->v4 >> 8 & 255, h->v4 & 255);
        break;
    case ST_HOST_V6:
        ge_ds_ch(d, '[');
        write_ipv6(d, h->v6);
        ge_ds_ch(d, ']');
        break;
    default: break;
    }
}

/* Texte d'un morceau d'entrée sans tabulations ni fins de ligne (`count` caractères). */
static void take_chars(inp *in, size_t count, ge_ds *out)
{
    for (size_t k = 0; k < count; k++) {
        size_t a = in->i;
        uint32_t c = in_next(in);
        if (c == UINT32_MAX) break;
        size_t j;
        (void)raw_cp(in, a, &j);
        while (is_tabnl(raw_cp(in, a, &j))) a = j;
        ge_ds_catn(out, in->s + a, in->i - a);
    }
}

static st_url_err parse_host(inp *in, sch_t t, host_t *h)
{
    bool inside = false, ignored = false;
    size_t count = 0, bytes = 0;
    for (size_t i = in->i; i < in->n;) {
        size_t j;
        uint32_t c = raw_cp(in, i, &j);
        if (c == ':' && !inside) break;
        if (c == '\\' && is_special(t)) break;
        if (c == '/' || c == '?' || c == '#') break;
        if (is_tabnl(c))
            ignored = true;
        else {
            if (c == '[') inside = true;
            if (c == ']') inside = false;
            count++;
        }
        bytes += j - i;
        i = j;
    }
    ge_ds hs = {0};
    if (ignored) {
        take_chars(in, count, &hs);
    } else {
        ge_ds_catn(&hs, in->s + in->i, bytes);
        for (size_t k = 0; k < count; k++) (void)in_next(in);
    }
    if (hs.oom) {
        ge_ds_free(&hs);
        return ST_URL_OOM;
    }
    st_url_err e;
    if (t == SCH_SPECIAL && !hs.len)
        e = ST_URL_EMPTY_HOST;
    else if (!is_special(t))
        e = host_parse_opaque(hs.s ? hs.s : "", hs.len, h);
    else
        e = host_parse(hs.s ? hs.s : "", hs.len, h);
    ge_ds_free(&hs);
    return e;
}

static bool is_windows_drive_letter(const char *s, size_t n)
{
    return n == 2 && ((s[0] | 32) >= 'a' && (s[0] | 32) <= 'z') && (s[1] == ':' || s[1] == '|');
}

static bool starts_with_wdl(const char *s, size_t n)
{
    return n >= 2 && ((s[0] | 32) >= 'a' && (s[0] | 32) <= 'z') && (s[1] == ':' || s[1] == '|') &&
           (n == 2 || s[2] == '/' || s[2] == '\\' || s[2] == '?' || s[2] == '#');
}

static bool is_normalized_wdl(const char *s, size_t n) { return is_windows_drive_letter(s, n) && s[1] == ':'; }

static bool path_starts_with_wdl(const char *s, size_t n)
{
    return n && (s[0] == '/' || s[0] == '\\' || s[0] == '?' || s[0] == '#') && starts_with_wdl(s + 1, n - 1);
}

static void pop_path(ge_ds *s, sch_t t, size_t path_start)
{
    if (s->len > path_start) {
        size_t k = s->len;
        while (k > path_start && s->s[k - 1] != '/') k--;
        size_t seg = k;
        if (!(t == SCH_FILE && is_normalized_wdl(s->s + seg, s->len - seg))) {
            s->len = seg;
            s->s[seg] = 0;
        }
    }
}

static void shorten_path(ge_ds *s, sch_t t, size_t path_start)
{
    if (s->len == path_start) return;
    if (t == SCH_FILE && is_normalized_wdl(s->s + path_start, s->len - path_start)) return;
    pop_path(s, t, path_start);
}

static void truncate_ds(ge_ds *s, size_t n)
{
    if (n < s->len) {
        s->len = n;
        s->s[n] = 0;
    }
}

static bool ends_slash(const ge_ds *s) { return s->len && s->s[s->len - 1] == '/'; }

static bool last_slash_removable(const ge_ds *s, size_t path_start)
{
    size_t k = s->len - 1;
    while (k > 0 && s->s[k - 1] != '/') k--;
    if (k == 0) return false;
    size_t seg = k - 1;
    return seg >= path_start && !path_starts_with_wdl(s->s + seg, s->len - seg);
}

static void parse_path(ge_ds *ser, sch_t t, bool *has_host, size_t path_start, inp *in)
{
    for (;;) {
        size_t seg_start = ser->len;
        bool ends_with_slash = false;
        size_t start = in->i;
        for (;;) {
            size_t before = in->i;
            if (in->i >= in->n) {
                pct(ser, in->s + start, in->i - start, SET_PATH);
                break;
            }
            size_t j;
            uint32_t c = raw_cp(in, in->i, &j);
            in->i = j;
            if (is_tabnl(c)) {
                pct(ser, in->s + start, before - start, SET_PATH);
                start = in->i;
            } else if (c == '/' || (c == '\\' && is_special(t))) {
                pct(ser, in->s + start, before - start, SET_PATH);
                ge_ds_ch(ser, '/');
                ends_with_slash = true;
                break;
            } else if (c == '?' || c == '#') {
                pct(ser, in->s + start, before - start, SET_PATH);
                in->i = before;
                break;
            } else if (t == SCH_FILE && ser->len > path_start &&
                       is_normalized_wdl(ser->s + path_start + 1, ser->len - path_start - 1)) {
                pct(ser, in->s + start, before - start, SET_PATH);
                start = before;
                ge_ds_ch(ser, '/');
                seg_start++;
            }
        }
        if (ser->oom) return;
        size_t sb_end = ends_with_slash ? ser->len - 1 : ser->len;
        ge_sv seg = {ser->s + seg_start, sb_end - seg_start};
        static const char *const DD[] = {"..", "%2e%2e", "%2e%2E", "%2E%2e", "%2E%2E", "%2e.", "%2E.", ".%2e", ".%2E"};
        static const char *const D1[] = {".", "%2e", "%2E"};
        bool dd = false, d1 = false;
        for (size_t k = 0; k < NELEM(DD); k++) dd |= ge_sv_eq(seg, DD[k]);
        for (size_t k = 0; k < NELEM(D1); k++) d1 |= ge_sv_eq(seg, D1[k]);
        if (dd) {
            truncate_ds(ser, seg_start);
            if (ends_slash(ser) && last_slash_removable(ser, path_start)) truncate_ds(ser, ser->len - 1);
            shorten_path(ser, t, path_start);
            if (ends_with_slash && !ends_slash(ser)) ge_ds_ch(ser, '/');
        } else if (d1) {
            truncate_ds(ser, seg_start);
            if (!ends_slash(ser)) ge_ds_ch(ser, '/');
        } else if (t == SCH_FILE && seg_start == path_start + 1 && is_windows_drive_letter(seg.p, seg.n)) {
            char c0 = seg.p[0];
            truncate_ds(ser, seg_start);
            ge_ds_ch(ser, c0);
            ge_ds_ch(ser, ':');
            if (ends_with_slash) ge_ds_ch(ser, '/');
            if (*has_host) *has_host = false;
        }
        if (!ends_with_slash) break;
    }
    if (t == SCH_FILE && !ser->oom) {
        size_t k = path_start;
        while (k < ser->len && ser->s[k] == '/') k++;
        ge_ds tail = {0};
        ge_ds_catn(&tail, ser->s + k, ser->len - k);
        truncate_ds(ser, path_start);
        ge_ds_ch(ser, '/');
        ge_ds_catn(ser, tail.s ? tail.s : "", tail.len);
        if (tail.oom) ser->oom = true;
        ge_ds_free(&tail);
    }
}

static void parse_path_start(ge_ds *ser, sch_t t, bool *has_host, inp *in)
{
    size_t path_start = ser->len;
    inp rest = *in;
    uint32_t c = in_next(&rest);
    if (is_special(t)) {
        if (!ends_slash(ser)) {
            ge_ds_ch(ser, '/');
            if (c == '/' || c == '\\') {
                *in = rest;
                parse_path(ser, t, has_host, path_start, in);
                return;
            }
        }
        parse_path(ser, t, has_host, path_start, in);
        return;
    }
    if (c == '?' || c == '#') return;
    if (c != UINT32_MAX && c != '/') ge_ds_ch(ser, '/');
    parse_path(ser, t, has_host, path_start, in);
}

static void parse_cbab_path(ge_ds *ser, inp *in)
{
    for (;;) {
        inp before = *in;
        size_t a = in->i;
        uint32_t c = in_next(in);
        if (c == UINT32_MAX) return;
        if (c == '?' || c == '#') {
            *in = before;
            return;
        }
        size_t j;
        while (is_tabnl(raw_cp(in, a, &j))) a = j;
        pct(ser, in->s + a, in->i - a, SET_CONTROLS);
    }
}

static void query_fragment(ge_ds *ser, sch_t t, inp *in, st_url *u)
{
    uint32_t c = in_next(in);
    if (c == UINT32_MAX) return;
    if (c == '?') {
        u->has_query = true;
        u->query_start = (uint32_t)ser->len;
        ge_ds_ch(ser, '?');
        int set = is_special(t) ? SET_SPECIAL_QUERY : SET_QUERY;
        bool frag = false;
        size_t start = in->i;
        while (in->i < in->n) {
            size_t j;
            uint32_t x = raw_cp(in, in->i, &j);
            size_t before = in->i;
            in->i = j;
            if (is_tabnl(x)) {
                pct(ser, in->s + start, before - start, set);
                start = in->i;
            } else if (x == '#') {
                pct(ser, in->s + start, before - start, set);
                frag = true;
                break;
            }
        }
        if (!frag) {
            pct(ser, in->s + start, in->i - start, set);
            return;
        }
    }
    u->has_fragment = true;
    u->fragment_start = (uint32_t)ser->len;
    ge_ds_ch(ser, '#');
    size_t start = in->i;
    while (in->i < in->n) {
        size_t j;
        uint32_t x = raw_cp(in, in->i, &j);
        size_t before = in->i;
        in->i = j;
        if (is_tabnl(x)) {
            pct(ser, in->s + start, before - start, SET_FRAGMENT);
            start = in->i;
        }
    }
    pct(ser, in->s + start, in->i - start, SET_FRAGMENT);
}

static void with_query_and_fragment(st_url *u, sch_t t, inp *in)
{
    ge_ds *ser = &u->ser;
    if (u->path_start == u->scheme_end + 1) {
        if (ser->len >= u->path_start + 2 && ser->s[u->path_start] == '/' && ser->s[u->path_start + 1] == '/') {
            ge_ds tail = {0};
            ge_ds_catn(&tail, ser->s + u->path_start, ser->len - u->path_start);
            truncate_ds(ser, u->path_start);
            ge_ds_cat(ser, "/.");
            ge_ds_catn(ser, tail.s, tail.len);
            if (tail.oom) ser->oom = true;
            ge_ds_free(&tail);
            u->path_start += 2;
        }
    }
    query_fragment(ser, t, in, u);
}

static st_url_err parse_userinfo(st_url *u, sch_t t, inp *in)
{
    ge_ds *ser = &u->ser;
    inp rem = *in;
    bool have_at = false;
    size_t at_count = 0, count = 0;
    inp after_at = rem;
    for (;;) {
        uint32_t c = in_next(&rem);
        if (c == UINT32_MAX) break;
        if (c == '@') {
            have_at = true;
            at_count = count;
            after_at = rem;
        } else if (c == '/' || c == '?' || c == '#' || (c == '\\' && is_special(t))) {
            break;
        }
        count++;
    }
    u->username_end = (uint32_t)ser->len;
    if (!have_at) return ST_URL_OK;
    if (at_count == 0) {
        uint32_t c = in_peek(&after_at);
        if (c == '/' || c == '?' || c == '#' || (is_special(t) && c == '\\')) return ST_URL_EMPTY_HOST;
        *in = after_at;
        return ST_URL_OK;
    }
    bool has_user_end = false, has_password = false, has_username = false;
    size_t left = at_count;
    while (left > 0) {
        size_t a = in->i;
        uint32_t c = in_next(in);
        size_t j;
        while (is_tabnl(raw_cp(in, a, &j))) a = j;
        left--;
        if (c == ':' && !has_user_end) {
            has_user_end = true;
            u->username_end = (uint32_t)ser->len;
            if (left > 0) {
                ge_ds_ch(ser, ':');
                has_password = true;
            }
        } else {
            if (!has_password) has_username = true;
            pct(ser, in->s + a, in->i - a, SET_USERINFO);
        }
    }
    if (!has_user_end) u->username_end = (uint32_t)ser->len;
    if (has_username || has_password) ge_ds_ch(ser, '@');
    *in = after_at;
    return ST_URL_OK;
}

static st_url_err parse_port(inp *in, int dflt, bool *has, uint16_t *port)
{
    uint32_t p = 0;
    bool any = false;
    for (;;) {
        inp rest = *in;
        uint32_t c = in_next(&rest);
        if (c == UINT32_MAX) break;
        if (c >= '0' && c <= '9') {
            p = p * 10 + (c - '0');
            if (p > 65535) return ST_URL_INVALID_PORT;
            any = true;
        } else if (c != '/' && c != '\\' && c != '?' && c != '#') {
            return ST_URL_INVALID_PORT;
        } else {
            break;
        }
        *in = rest;
    }
    *has = any && (int)p != dflt;
    *port = (uint16_t)p;
    return ST_URL_OK;
}

static st_url_err after_double_slash(st_url *u, sch_t t, inp *in)
{
    ge_ds *ser = &u->ser;
    ge_ds_cat(ser, "//");
    size_t before = ser->len;
    st_url_err e = parse_userinfo(u, t, in);
    if (e) return e;
    bool has_auth = before != ser->len;
    u->host_start = (uint32_t)ser->len;
    host_t h = {0};
    e = parse_host(in, t, &h);
    if (e) {
        ge_ds_free(&h.dom);
        return e;
    }
    host_write(ser, &h);
    u->host_end = (uint32_t)ser->len;
    bool empty_dom = h.k == ST_HOST_DOMAIN && !h.dom.len;
    u->host = empty_dom ? ST_HOST_NONE : h.k;
    ge_ds_free(&h.dom);
    if (empty_dom) {
        if (in_peek(in) == ':') return ST_URL_EMPTY_HOST;
        if (is_special(t)) return ST_URL_EMPTY_HOST;
    }
    inp rest;
    if (in_starts(in, ":", &rest)) {
        *in = rest;
        e = parse_port(in, default_port(ser, u->scheme_end), &u->has_port, &u->port);
        if (e) return e;
        if (u->has_port) st_ds_printf(ser, ":%u", (unsigned)u->port);
    }
    if (u->host == ST_HOST_NONE && has_auth) return ST_URL_EMPTY_HOST;
    u->path_start = (uint32_t)ser->len;
    bool hh = true;
    parse_path_start(ser, t, &hh, in);
    with_query_and_fragment(u, t, in);
    return ST_URL_OK;
}

/* file_host : faux pour une lettre de lecteur (entrée inchangée). */
static bool file_host(inp *in, ge_ds *hs)
{
    bool ignored = false;
    size_t count = 0, bytes = 0;
    for (size_t i = in->i; i < in->n;) {
        size_t j;
        uint32_t c = raw_cp(in, i, &j);
        if (c == '/' || c == '\\' || c == '?' || c == '#') break;
        if (is_tabnl(c))
            ignored = true;
        else
            count++;
        bytes += j - i;
        i = j;
    }
    inp rem = *in;
    if (ignored)
        take_chars(&rem, count, hs);
    else {
        ge_ds_catn(hs, in->s + in->i, bytes);
        for (size_t k = 0; k < count; k++) (void)in_next(&rem);
    }
    if (is_windows_drive_letter(hs->s ? hs->s : "", hs->len)) {
        truncate_ds(hs, 0);
        return false;
    }
    *in = rem;
    return true;
}

static st_url_err parse_file(st_url *u, inp *in)
{
    ge_ds *ser = &u->ser;
    u->scheme_end = 4;
    inp after_first = *in;
    uint32_t first = in_next(&after_first);
    if (first == '/' || first == '\\') {
        inp after_next = after_first;
        uint32_t next = in_next(&after_next);
        if (next == '/' || next == '\\') {
            ge_ds_cat(ser, "file://");
            u->host_start = 7;
            ge_ds hs = {0};
            inp rem = after_next;
            (void)file_host(&rem, &hs);
            bool has_host = false;
            host_t h = {0};
            if (hs.oom) {
                ge_ds_free(&hs);
                return ST_URL_OOM;
            }
            if (hs.len) {
                st_url_err e = host_parse(hs.s, hs.len, &h);
                if (e) {
                    ge_ds_free(&hs);
                    ge_ds_free(&h.dom);
                    return e;
                }
                if (!(h.k == ST_HOST_DOMAIN && h.dom.len == 9 && !memcmp(h.dom.s, "localhost", 9))) {
                    host_write(ser, &h);
                    has_host = true;
                    u->host = h.k;
                }
            }
            ge_ds_free(&hs);
            ge_ds_free(&h.dom);
            uint32_t host_end = (uint32_t)ser->len;
            bool hh = has_host;
            if (has_host) {
                parse_path_start(ser, SCH_FILE, &hh, &rem);
            } else {
                size_t ps = ser->len;
                ge_ds_ch(ser, '/');
                parse_path(ser, SCH_FILE, &hh, ps, &rem);
            }
            if (!hh) {
                memmove(ser->s + u->host_start, ser->s + host_end, ser->len - host_end + 1);
                ser->len -= host_end - u->host_start;
                host_end = u->host_start;
                u->host = ST_HOST_NONE;
            }
            u->username_end = u->host_start;
            u->host_end = host_end;
            u->path_start = host_end;
            query_fragment(ser, SCH_FILE, &rem, u);
            return ST_URL_OK;
        }
        ge_ds_cat(ser, "file://");
        u->username_end = u->host_start = u->host_end = u->path_start = 7;
        inp p = *in;
        parse_path(ser, SCH_FILE, &(bool){false}, 7, &p);
        query_fragment(ser, SCH_FILE, &p, u);
        return ST_URL_OK;
    }
    ge_ds_cat(ser, "file:///");
    u->username_end = u->host_start = u->host_end = u->path_start = 7;
    parse_path(ser, SCH_FILE, &(bool){false}, 7, in);
    query_fragment(ser, SCH_FILE, in, u);
    return ST_URL_OK;
}

st_url_err st_url_parse(const char *s, size_t n, st_url *u)
{
    *u = (st_url){0};
    /* trim_matches(c0_control_or_space) */
    size_t a = 0, b = n;
    while (a < b && (unsigned char)s[a] <= ' ') a++;
    while (b > a && (unsigned char)s[b - 1] <= ' ') b--;
    inp in = {s, a, b};
    ge_ds *ser = &u->ser;
    st_url_err e = ST_URL_OK;
    /* parse_scheme */
    {
        uint32_t c0 = in_peek(&in);
        if (c0 == UINT32_MAX || !(c0 < 128 && ((c0 | 32) >= 'a' && (c0 | 32) <= 'z'))) {
            e = ST_URL_RELATIVE_WITHOUT_BASE;
            goto out;
        }
        bool done = false;
        for (;;) {
            uint32_t c = in_next(&in);
            if (c == UINT32_MAX) break;
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')
                ge_ds_ch(ser, (char)c);
            else if (c >= 'A' && c <= 'Z')
                ge_ds_ch(ser, (char)(c + 32));
            else if (c == ':') {
                done = true;
                break;
            } else
                break;
        }
        if (!done) {
            e = ST_URL_RELATIVE_WITHOUT_BASE;
            goto out;
        }
    }
    u->scheme_end = (uint32_t)ser->len;
    ge_sv sc = {ser->s, ser->len};
    sch_t t = ge_sv_eq(sc, "file") ? SCH_FILE
              : (ge_sv_eq(sc, "http") || ge_sv_eq(sc, "https") || ge_sv_eq(sc, "ws") || ge_sv_eq(sc, "wss") ||
                 ge_sv_eq(sc, "ftp"))
                  ? SCH_SPECIAL
                  : SCH_OTHER;
    ge_ds_ch(ser, ':');
    if (t == SCH_FILE) {
        truncate_ds(ser, 0);
        e = parse_file(u, &in);
    } else if (t == SCH_SPECIAL) {
        for (;;) {
            inp r = in;
            uint32_t c = in_next(&r);
            if (c != '/' && c != '\\') break;
            in = r;
        }
        e = after_double_slash(u, t, &in);
    } else {
        inp rest;
        if (in_starts(&in, "//", &rest)) {
            in = rest;
            e = after_double_slash(u, t, &in);
        } else {
            u->path_start = u->username_end = u->host_start = u->host_end = (uint32_t)ser->len;
            u->host = ST_HOST_NONE;
            if (in_starts(&in, "/", &rest)) {
                in = rest;
                ge_ds_ch(ser, '/');
                parse_path(ser, t, &(bool){false}, u->path_start, &in);
            } else {
                parse_cbab_path(ser, &in);
            }
            with_query_and_fragment(u, t, &in);
        }
    }
out:
    if (!e && ser->oom) e = ST_URL_OOM;
    if (e) st_url_free(u);
    return e;
}

void st_url_free(st_url *u)
{
    ge_ds_free(&u->ser);
    *u = (st_url){0};
}

const char *st_url_err_text(st_url_err e)
{
    switch (e) {
    case ST_URL_EMPTY_HOST: return "empty host";
    case ST_URL_IDNA: return "invalid international domain name";
    case ST_URL_INVALID_PORT: return "invalid port number";
    case ST_URL_INVALID_IPV4: return "invalid IPv4 address";
    case ST_URL_INVALID_IPV6: return "invalid IPv6 address";
    case ST_URL_INVALID_DOMAIN_CHAR: return "invalid domain character";
    case ST_URL_RELATIVE_WITHOUT_BASE: return "relative URL without a base";
    default: return "";
    }
}

static ge_sv slice(const st_url *u, size_t a, size_t b) { return (ge_sv){u->ser.s + a, b - a}; }

ge_sv st_url_scheme(const st_url *u) { return slice(u, 0, u->scheme_end); }

static bool has_authority(const st_url *u)
{
    return u->ser.len >= u->scheme_end + 3 && !memcmp(u->ser.s + u->scheme_end, "://", 3);
}

ge_sv st_url_username(const st_url *u)
{
    if (has_authority(u)) return slice(u, u->scheme_end + 3, u->username_end);
    return (ge_sv){"", 0};
}

bool st_url_password(const st_url *u, ge_sv *out)
{
    if (has_authority(u) && u->username_end < u->ser.len && u->ser.s[u->username_end] == ':') {
        *out = slice(u, u->username_end + 1, u->host_start - 1);
        return true;
    }
    return false;
}

bool st_url_host_str(const st_url *u, ge_sv *out)
{
    if (u->host == ST_HOST_NONE) return false;
    *out = slice(u, u->host_start, u->host_end);
    return true;
}

ge_sv st_url_path(const st_url *u)
{
    size_t e = u->has_query ? u->query_start : u->has_fragment ? u->fragment_start : u->ser.len;
    return slice(u, u->path_start, e);
}

bool st_url_query(const st_url *u, ge_sv *out)
{
    if (!u->has_query) return false;
    size_t e = u->has_fragment ? u->fragment_start : u->ser.len;
    *out = slice(u, u->query_start + 1, e);
    return true;
}

bool st_url_fragment(const st_url *u, ge_sv *out)
{
    if (!u->has_fragment) return false;
    *out = slice(u, u->fragment_start + 1, u->ser.len);
    return true;
}

bool st_url_cannot_be_a_base(const st_url *u)
{
    return !(u->scheme_end + 1 < u->ser.len && u->ser.s[u->scheme_end + 1] == '/');
}

/* ---- hub::check_url ----------------------------------------------------------------------- */
static bool rust_whitespace(uint32_t c)
{
    return (c >= 9 && c <= 13) || c == ' ' || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

bool st_ip_parse(const char *s, size_t n, bool *v6, uint8_t out[16])
{
    if (!st_rust_ip_addr_ok(s, n)) return false;
    memset(out, 0, 16);
    *v6 = memchr(s, ':', n) != nullptr;
    if (*v6) {
        uint16_t p[8];
        if (parse_ipv6(s, n, p) != ST_URL_OK) return false;
        for (int k = 0; k < 8; k++) {
            out[2 * k] = (uint8_t)(p[k] >> 8);
            out[2 * k + 1] = (uint8_t)p[k];
        }
        return true;
    }
    unsigned v = 0, k = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i == n || s[i] == '.') {
            out[k++] = (uint8_t)v;
            v = 0;
        } else {
            v = v * 10 + (unsigned)(s[i] - '0');
        }
    }
    return true;
}

static int hub_err(ge_ds *err, const char *m)
{
    ge_ds_cat(err, m);
    return -1;
}

int st_hub_check_url(const char *url, size_t n, bool *tls, ge_ds *norm, ge_ds *err)
{
    for (size_t i = 0; i < n;) {
        uint32_t c;
        i = utf8_next((const uint8_t *)url, n, i, &c);
        if (rust_whitespace(c) || c < 0x20 || (c >= 0x7F && c <= 0x9F) || c == '\\')
            return hub_err(err, "adresse du hub : caractères interdits");
    }
    st_url u;
    st_url_err e = st_url_parse(url, n, &u);
    if (e == ST_URL_OOM) return hub_err(err, "mémoire");
    if (e) return hub_err(err, "adresse du hub invalide");
    int ret = -1;
    ge_sv sc = st_url_scheme(&u), x;
    if (ge_sv_eq(sc, "https"))
        *tls = true;
    else if (ge_sv_eq(sc, "http"))
        *tls = false;
    else {
        ret = hub_err(err, "adresse du hub : https:// attendu");
        goto out;
    }
    if (st_url_username(&u).n || st_url_password(&u, &x) || st_url_query(&u, &x) || st_url_fragment(&u, &x) ||
        !ge_sv_eq(st_url_path(&u), "/")) {
        ret = hub_err(err, "adresse du hub : origine seule, sans identifiants, chemin, paramètres ni fragment");
        goto out;
    }
    ge_sv h = {"", 0};
    (void)st_url_host_str(&u, &h);
    while (h.n && h.p[0] == '[') {
        h.p++;
        h.n--;
    }
    while (h.n && h.p[h.n - 1] == ']') h.n--;
    bool v6;
    uint8_t ip[16];
    bool is_ip = st_ip_parse(h.p, h.n, &v6, ip);
    if (!is_ip) {
        bool ok = *tls && h.n <= 253 && memchr(h.p, '.', h.n);
        size_t a = 0;
        while (ok && a <= h.n) {
            size_t b = a;
            while (b < h.n && h.p[b] != '.') b++;
            size_t ln = b - a;
            if (!ln || ln > 63) ok = false;
            for (size_t k = a; ok && k < b; k++) {
                unsigned char ch = (unsigned char)h.p[k];
                bool alnum = (ch >= '0' && ch <= '9') || ((ch | 32) >= 'a' && (ch | 32) <= 'z');
                if (!(alnum || ch == '-') || ((k == a || k == b - 1) && !alnum)) ok = false;
            }
            a = b + 1;
        }
        if (!ok) {
            ret = hub_err(err, "adresse du hub : IP ou nom DNS complet en HTTPS requis");
            goto out;
        }
    }
    if (u.has_port && u.port == 0) {
        ret = hub_err(err, "adresse du hub : port nul interdit");
        goto out;
    }
    if (!*tls) {
        static const uint8_t one[16] = {[15] = 1};
        bool loop = is_ip && (v6 ? !memcmp(ip, one, 16) : ip[0] == 127);
        if (!loop) {
            ret = hub_err(err, "adresse du hub : HTTP n'est accepté que sur la boucle locale ; utiliser https:// et "
                               "l'AC du hub");
            goto out;
        }
    }
    size_t m = u.ser.len;
    while (m && u.ser.s[m - 1] == '/') m--;
    ge_ds_catn(norm, u.ser.s, m);
    ret = norm->oom ? -1 : 0;
out:
    st_url_free(&u);
    return ret;
}
