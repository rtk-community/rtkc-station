/* Sémantique Rust reproduite en C : voir gc_rs.h. */
#include "gnss_codec/gc_rs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool gc_constellation_valid(int c) { return c >= GC_GPS && c <= GC_NAVIC; }

const char *gc_strerror(int code)
{
    switch (code) {
    case GC_OK: return "ok";
    case GC_NONE: return "aucun résultat";
    case GC_ERR_NULL: return "pointeur NULL";
    case GC_ERR_BUF: return "tampon de sortie trop petit";
    case GC_ERR_NOMEM: return "mémoire épuisée";
    case GC_ERR_ARG: return "argument hors domaine";
    case GC_ERR_DOMAIN: return "erreur du domaine";
    default: return "code inconnu";
    }
}

/* ------------------------------------------------------------------------------------------ */
/* Conversions saturantes (`as`). */

int64_t gc_f64_as_i64(double x)
{
    if (isnan(x)) return 0;
    if (x >= 9223372036854775808.0) return INT64_MAX;
    if (x <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)x;
}

uint64_t gc_f64_as_u64(double x)
{
    if (!(x > -1.0)) return 0; /* NaN, négatifs */
    if (x >= 18446744073709551616.0) return UINT64_MAX;
    return (uint64_t)x;
}

uint32_t gc_f64_as_u32(double x)
{
    if (!(x > -1.0)) return 0;
    if (x >= 4294967296.0) return UINT32_MAX;
    return (uint32_t)x;
}

uint16_t gc_f64_as_u16(double x)
{
    if (!(x > -1.0)) return 0;
    if (x >= 65536.0) return UINT16_MAX;
    return (uint16_t)x;
}

uint8_t gc_f64_as_u8(double x)
{
    if (!(x > -1.0)) return 0;
    if (x >= 256.0) return UINT8_MAX;
    return (uint8_t)x;
}

/* ------------------------------------------------------------------------------------------ */
/* Arithmétique entière. */

static int64_t from_u64(uint64_t u)
{
    /* Conversion modulo 2^64 sans comportement défini par l'implémentation. */
    if (u <= (uint64_t)INT64_MAX) return (int64_t)u;
    return -(int64_t)(~u) - 1;
}

int64_t gc_wrap_add(int64_t a, int64_t b) { return from_u64((uint64_t)a + (uint64_t)b); }
int64_t gc_wrap_sub(int64_t a, int64_t b) { return from_u64((uint64_t)a - (uint64_t)b); }
int64_t gc_wrap_mul(int64_t a, int64_t b) { return from_u64((uint64_t)a * (uint64_t)b); }

int64_t gc_div_euclid(int64_t a, int64_t b)
{
    int64_t q = a / b;
    if (a % b < 0) q -= 1;
    return q;
}

int64_t gc_rem_euclid(int64_t a, int64_t b)
{
    int64_t r = a % b;
    if (r < 0) r += b;
    return r;
}

double gc_clamp(double x, double lo, double hi)
{
    if (x < lo) x = lo;
    if (x > hi) x = hi;
    return x;
}

int gc_total_cmp(double a, double b)
{
    uint64_t ua, ub;
    memcpy(&ua, &a, 8);
    memcpy(&ub, &b, 8);
    /* Négatifs : on inverse tous les bits sauf le signe ; comparaison signée ensuite. */
    if (ua >> 63) ua ^= UINT64_C(0x7FFFFFFFFFFFFFFF);
    if (ub >> 63) ub ^= UINT64_C(0x7FFFFFFFFFFFFFFF);
    int64_t sa = from_u64(ua), sb = from_u64(ub);
    return (sa > sb) - (sa < sb);
}

/* ------------------------------------------------------------------------------------------ */
/* UTF-8. */

size_t gc_utf8_decode(const uint8_t *s, size_t n, uint32_t *cp)
{
    if (n == 0) return 0;
    uint8_t b = s[0];
    if (b < 0x80) {
        *cp = b;
        return 1;
    }
    size_t w;
    uint32_t c;
    if (b >= 0xC2 && b <= 0xDF) {
        w = 2;
        c = b & 0x1F;
    } else if (b >= 0xE0 && b <= 0xEF) {
        w = 3;
        c = b & 0x0F;
    } else if (b >= 0xF0 && b <= 0xF4) {
        w = 4;
        c = b & 0x07;
    } else {
        return 0;
    }
    if (n < w) return 0;
    uint8_t b1 = s[1];
    if (w == 3) {
        if (b == 0xE0 && (b1 < 0xA0 || b1 > 0xBF)) return 0;
        if (b == 0xED && (b1 < 0x80 || b1 > 0x9F)) return 0;
    } else if (w == 4) {
        if (b == 0xF0 && (b1 < 0x90 || b1 > 0xBF)) return 0;
        if (b == 0xF4 && (b1 < 0x80 || b1 > 0x8F)) return 0;
    }
    for (size_t i = 1; i < w; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        c = (c << 6) | (s[i] & 0x3F);
    }
    *cp = c;
    return w;
}

size_t gc_utf8_encode(uint32_t cp, uint8_t out[4])
{
    if (cp < 0x80) {
        out[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (uint8_t)(0xC0 | (cp >> 6));
        out[1] = (uint8_t)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp >= 0xD800 && cp <= 0xDFFF) return 0;
    if (cp < 0x10000) {
        out[0] = (uint8_t)(0xE0 | (cp >> 12));
        out[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (uint8_t)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp <= 0x10FFFF) {
        out[0] = (uint8_t)(0xF0 | (cp >> 18));
        out[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (uint8_t)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;
}

bool gc_is_unicode_whitespace(uint32_t c)
{
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F ||
           c == 0x205F || c == 0x3000;
}

/* Longueur de l'espace Unicode qui commence en s[0..n], 0 sinon. */
static size_t ws_at(const uint8_t *s, size_t n)
{
    uint32_t cp;
    size_t w = gc_utf8_decode(s, n, &cp);
    return (w && gc_is_unicode_whitespace(cp)) ? w : 0;
}

void gc_str_trim(const char *str, size_t n, size_t *start, size_t *end)
{
    const uint8_t *s = (const uint8_t *)str;
    size_t a = 0, b = n;
    while (a < b) {
        size_t w = ws_at(s + a, b - a);
        if (!w) break;
        a += w;
    }
    while (b > a) {
        /* Début du dernier caractère : on recule sur les octets de continuation (3 au plus). */
        size_t k = b - 1, back = 0;
        while (k > a && back < 3 && (s[k] & 0xC0) == 0x80) {
            k--;
            back++;
        }
        size_t w = ws_at(s + k, b - k);
        if (!w || k + w != b) break;
        b = k;
    }
    *start = a;
    *end = b;
}

int gc_utf8_lossy(const uint8_t *in, size_t n, char *out, size_t cap, size_t *out_len)
{
    if ((!in && n) || (!out && cap)) return GC_ERR_NULL;
    size_t o = 0;
    size_t pos = 0;
#define PUT(byte)                                                                              \
    do {                                                                                       \
        if (o < cap) out[o] = (char)(byte);                                                    \
        o++;                                                                                   \
    } while (0)
    while (pos < n) {
        /* Une itération d'`Utf8Chunks::next` : partie valide puis séquence invalide. */
        size_t i = pos, valid_up_to = pos;
        while (i < n) {
            uint8_t byte = in[i++];
            if (byte >= 128) {
                int w = (byte >= 0xC2 && byte <= 0xDF)   ? 2
                        : (byte >= 0xE0 && byte <= 0xEF) ? 3
                        : (byte >= 0xF0 && byte <= 0xF4) ? 4
                                                         : 0;
#define SG(k) ((k) < n ? in[k] : 0)
#define CONT(v) ((v) >= 0x80 && (v) <= 0xBF)
                if (w == 2) {
                    if (!CONT(SG(i))) break;
                    i++;
                } else if (w == 3) {
                    uint8_t x = SG(i);
                    bool ok = (byte == 0xE0 && x >= 0xA0 && x <= 0xBF) ||
                              (byte >= 0xE1 && byte <= 0xEC && CONT(x)) ||
                              (byte == 0xED && x >= 0x80 && x <= 0x9F) ||
                              (byte >= 0xEE && byte <= 0xEF && CONT(x));
                    if (!ok) break;
                    i++;
                    if (!CONT(SG(i))) break;
                    i++;
                } else if (w == 4) {
                    uint8_t x = SG(i);
                    bool ok = (byte == 0xF0 && x >= 0x90 && x <= 0xBF) ||
                              (byte >= 0xF1 && byte <= 0xF3 && CONT(x)) ||
                              (byte == 0xF4 && x >= 0x80 && x <= 0x8F);
                    if (!ok) break;
                    i++;
                    if (!CONT(SG(i))) break;
                    i++;
                    if (!CONT(SG(i))) break;
                    i++;
                } else {
                    break;
                }
#undef SG
#undef CONT
            }
            valid_up_to = i;
        }
        for (size_t k = pos; k < valid_up_to; k++) PUT(in[k]);
        if (i > valid_up_to) {
            PUT(0xEF);
            PUT(0xBF);
            PUT(0xBD);
        }
        pos = i;
    }
#undef PUT
    if (out_len) *out_len = o;
    return o <= cap ? GC_OK : GC_ERR_BUF;
}

/* ------------------------------------------------------------------------------------------ */
/* Lecture des nombres. */

bool gc_parse_u8(const char *s, size_t n, uint8_t *out)
{
    if (!s || n == 0) return false;
    size_t i = 0;
    if (s[0] == '+' || s[0] == '-') {
        if (n == 1) return false;
        if (s[0] == '+') i = 1;
    }
    unsigned v = 0;
    for (; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (unsigned)(s[i] - '0');
        if (v > 255) return false;
    }
    *out = (uint8_t)v;
    return true;
}

static bool ieq(const char *s, size_t n, const char *lit)
{
    size_t m = strlen(lit);
    if (n != m) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != lit[i]) return false;
    }
    return true;
}

bool gc_parse_f64(const char *s, size_t n, double *out)
{
    if (!s || n == 0) return false;
    size_t i = 0;
    bool neg = false;
    if (s[0] == '+' || s[0] == '-') {
        neg = s[0] == '-';
        i = 1;
    }
    if (i == n) return false;
    const char *b = s + i;
    size_t m = n - i;
    if (ieq(b, m, "inf") || ieq(b, m, "infinity")) {
        *out = neg ? -INFINITY : INFINITY;
        return true;
    }
    if (ieq(b, m, "nan")) {
        *out = neg ? -NAN : NAN;
        return true;
    }
    size_t j = 0, digits = 0;
    while (j < m && b[j] >= '0' && b[j] <= '9') j++, digits++;
    if (j < m && b[j] == '.') {
        j++;
        while (j < m && b[j] >= '0' && b[j] <= '9') j++, digits++;
    }
    if (digits == 0) return false;
    if (j < m && (b[j] == 'e' || b[j] == 'E')) {
        j++;
        if (j < m && (b[j] == '+' || b[j] == '-')) j++;
        size_t ed = 0;
        while (j < m && b[j] >= '0' && b[j] <= '9') j++, ed++;
        if (ed == 0) return false;
    }
    if (j != m) return false;
    char local[256];
    char *buf = local;
    size_t need;
    if (ckd_add(&need, n, (size_t)1)) return false;
    if (need > sizeof local) {
        buf = malloc(need);
        if (!buf) return false;
    }
    memcpy(buf, s, n);
    buf[n] = 0;
    *out = strtod(buf, nullptr);
    if (buf != local) free(buf);
    return true;
}

/* ------------------------------------------------------------------------------------------ */
/* Écriture des flottants. */

static size_t emit(char *out, size_t cap, const char *sign, const char *body, int width,
                   bool zero_pad)
{
    size_t ls = strlen(sign), lb = strlen(body), total = ls + lb;
    size_t w = width > 0 ? (size_t)width : 0;
    size_t pad = w > total ? w - total : 0;
    size_t o = 0;
#define PUTC(ch)                                                                               \
    do {                                                                                       \
        if (cap && o < cap - 1) out[o] = (ch);                                                 \
        o++;                                                                                   \
    } while (0)
    if (zero_pad) {
        for (size_t k = 0; k < ls; k++) PUTC(sign[k]);
        for (size_t k = 0; k < pad; k++) PUTC('0');
    } else {
        for (size_t k = 0; k < pad; k++) PUTC(' ');
        for (size_t k = 0; k < ls; k++) PUTC(sign[k]);
    }
    for (size_t k = 0; k < lb; k++) PUTC(body[k]);
#undef PUTC
    if (cap) out[o < cap ? o : cap - 1] = 0;
    return o;
}

size_t gc_fmt_fixed(char *out, size_t cap, double v, int prec, int width, bool zero_pad)
{
    char body[400];
    const char *sign = (!isnan(v) && signbit(v)) ? "-" : "";
    if (prec < 0) prec = 0;
    if (prec > 60) prec = 60;
    if (isnan(v)) {
        strcpy(body, "NaN");
    } else if (isinf(v)) {
        strcpy(body, "inf");
    } else {
        snprintf(body, sizeof body, "%.*f", prec, fabs(v));
    }
    return emit(out, cap, sign, body, width, zero_pad);
}

static double reread(const char *digits, int exp10)
{
    char buf[64];
    snprintf(buf, sizeof buf, "%c.%se%d", digits[0], digits + 1, exp10);
    return strtod(buf, nullptr);
}

/* Incrémente une chaîne de p chiffres ; rend vrai s'il y a eu retenue (999 -> 100, exposant
 * + 1). */
static bool incr_digits(char *d, size_t p)
{
    size_t k = p;
    while (k > 0 && d[k - 1] == '9') d[--k] = '0';
    if (k == 0) {
        d[0] = '1';
        return true;
    }
    d[k - 1]++;
    return false;
}

size_t gc_fmt_display(char *out, size_t cap, double v)
{
    if (isnan(v)) return emit(out, cap, "", "NaN", 0, false);
    const char *sign = signbit(v) ? "-" : "";
    if (isinf(v)) return emit(out, cap, sign, "inf", 0, false);
    double a = fabs(v);
    if (a == 0.0) return emit(out, cap, sign, "0", 0, false);
    /* Développement décimal exact (767 chiffres significatifs au plus pour un f64). */
    char exact[900];
    snprintf(exact, sizeof exact, "%.800e", a);
    char all[810];
    size_t nall = 0;
    const char *q = exact;
    for (; *q && *q != 'e'; q++)
        if (*q >= '0' && *q <= '9' && nall < sizeof all - 1) all[nall++] = *q;
    all[nall] = 0;
    int e0 = (*q == 'e') ? atoi(q + 1) : 0;
    char digits[40] = "";
    int e = e0;
    /* Plus courte écriture qui se relit à l'identique ; à longueur égale, la plus proche, et sur
     * une égalité exacte celle d'en haut (comme `flt2dec::format_shortest` de Rust). */
    for (size_t p = 1; p <= 17; p++) {
        char dn[40], up[40];
        memcpy(dn, all, p);
        dn[p] = 0;
        memcpy(up, all, p);
        up[p] = 0;
        int eu = e0;
        if (incr_digits(up, p)) eu++;
        int cmp; /* reste après p chiffres comparé à une demi-unité */
        if (all[p] > '5') {
            cmp = 1;
        } else if (all[p] < '5') {
            cmp = -1;
        } else {
            cmp = 0;
            for (size_t k = p + 1; k < nall; k++)
                if (all[k] != '0') {
                    cmp = 1;
                    break;
                }
        }
        bool up_first = cmp >= 0;
        const char *c1 = up_first ? up : dn, *c2 = up_first ? dn : up;
        int x1 = up_first ? eu : e0, x2 = up_first ? e0 : eu;
        if (reread(c1, x1) == a) {
            strcpy(digits, c1);
            e = x1;
            break;
        }
        if (reread(c2, x2) == a) {
            strcpy(digits, c2);
            e = x2;
            break;
        }
    }
    /* Retire les zéros de fin. */
    size_t nd = strlen(digits);
    while (nd > 1 && digits[nd - 1] == '0') digits[--nd] = 0;
    char body[400];
    size_t o = 0;
    if (e < 0) {
        body[o++] = '0';
        body[o++] = '.';
        for (int z = 0; z < -e - 1; z++) body[o++] = '0';
        for (size_t z = 0; z < nd; z++) body[o++] = digits[z];
    } else if ((size_t)e + 1 >= nd) {
        for (size_t z = 0; z < nd; z++) body[o++] = digits[z];
        for (size_t z = nd; z < (size_t)e + 1; z++) body[o++] = '0';
    } else {
        for (size_t z = 0; z < nd; z++) {
            body[o++] = digits[z];
            if (z == (size_t)e) body[o++] = '.';
        }
    }
    body[o] = 0;
    return emit(out, cap, sign, body, 0, false);
}
