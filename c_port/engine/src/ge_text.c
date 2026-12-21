/* Texte à la manière de Rust : voir ge_text.h. */
#include "ge_text.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"

ge_sv ge_sv_cstr(const char *s) { return (ge_sv){s, s ? strlen(s) : 0}; }

void ge_lines_init(ge_lines *l, const char *text, size_t n)
{
    l->text = text;
    l->n = text ? n : 0;
    l->pos = 0;
}

bool ge_lines_next(ge_lines *l, ge_sv *line)
{
    if (l->pos >= l->n) return false;
    const char *a = l->text + l->pos;
    const char *nl = memchr(a, '\n', l->n - l->pos);
    size_t len = nl ? (size_t)(nl - a) : l->n - l->pos;
    size_t e = len;
    if (nl && e > 0 && a[e - 1] == '\r') e--;
    *line = (ge_sv){a, e};
    l->pos += nl ? len + 1 : len;
    return true;
}

ge_sv ge_sv_trim(ge_sv s)
{
    size_t a, b;
    if (s.n == 0) return (ge_sv){s.p, 0};
    gc_str_trim(s.p, s.n, &a, &b);
    return (ge_sv){s.p + a, b - a};
}

ge_sv ge_sv_trim_start(ge_sv s)
{
    size_t a, b;
    if (s.n == 0) return (ge_sv){s.p, 0};
    gc_str_trim(s.p, s.n, &a, &b);
    if (a == b) return (ge_sv){s.p + s.n, 0};
    return (ge_sv){s.p + a, s.n - a};
}

ge_sv ge_sv_trim_end(ge_sv s)
{
    size_t a, b;
    if (s.n == 0) return (ge_sv){s.p, 0};
    gc_str_trim(s.p, s.n, &a, &b);
    if (a == b) return (ge_sv){s.p, 0};
    return (ge_sv){s.p, b};
}

bool ge_sv_eq(ge_sv s, const char *lit)
{
    size_t n = strlen(lit);
    return s.n == n && (n == 0 || memcmp(s.p, lit, n) == 0);
}

bool ge_sv_eq_sv(ge_sv a, ge_sv b) { return a.n == b.n && (a.n == 0 || memcmp(a.p, b.p, a.n) == 0); }

int ge_sv_cmp(ge_sv a, ge_sv b)
{
    size_t m = a.n < b.n ? a.n : b.n;
    int c = m ? memcmp(a.p, b.p, m) : 0;
    if (c) return c < 0 ? -1 : 1;
    return a.n < b.n ? -1 : a.n > b.n ? 1 : 0;
}

bool ge_sv_starts_with(ge_sv s, const char *lit)
{
    size_t n = strlen(lit);
    return s.n >= n && (n == 0 || memcmp(s.p, lit, n) == 0);
}

static unsigned char lower(unsigned char c) { return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + 32) : c; }

bool ge_sv_eq_ignore_ascii_case(ge_sv a, ge_sv b)
{
    if (a.n != b.n) return false;
    for (size_t i = 0; i < a.n; i++)
        if (lower((unsigned char)a.p[i]) != lower((unsigned char)b.p[i])) return false;
    return true;
}

/* Caractère à la position i : longueur (≥ 1) et vrai s'il s'agit d'un espace Unicode. */
static size_t char_at(ge_sv s, size_t i, bool *space)
{
    uint32_t cp;
    size_t w = gc_utf8_decode((const uint8_t *)s.p + i, s.n - i, &cp);
    if (!w) {
        *space = false;
        return 1;
    }
    *space = gc_is_unicode_whitespace(cp);
    return w;
}

bool ge_ws_next(ge_ws_iter *it, ge_sv *tok)
{
    ge_sv s = it->s;
    size_t i = it->pos;
    bool sp;
    while (i < s.n) {
        size_t w = char_at(s, i, &sp);
        if (!sp) break;
        i += w;
    }
    if (i >= s.n) {
        it->pos = s.n;
        return false;
    }
    size_t a = i;
    while (i < s.n) {
        size_t w = char_at(s, i, &sp);
        if (sp) break;
        i += w;
    }
    *tok = (ge_sv){s.p + a, i - a};
    it->pos = i;
    return true;
}

bool ge_utf8_valid(const char *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t w = gc_utf8_decode((const uint8_t *)p + i, n - i, &cp);
        if (!w) return false;
        i += w;
    }
    return true;
}

ge_sv ge_field(ge_sv line, size_t start, size_t len)
{
    if (start >= line.n) return (ge_sv){line.p, 0};
    size_t end = (len > line.n - start) ? line.n : start + len;
    if (!ge_utf8_valid(line.p + start, end - start)) return (ge_sv){line.p, 0};
    return (ge_sv){line.p + start, end - start};
}

static bool is_boundary(ge_sv s, size_t i)
{
    if (i == 0 || i == s.n) return true;
    if (i > s.n) return false;
    return ((unsigned char)s.p[i] & 0xC0) != 0x80;
}

bool ge_sv_get_from(ge_sv s, size_t a, ge_sv *out)
{
    if (!is_boundary(s, a)) return false;
    *out = (ge_sv){s.p + a, s.n - a};
    return true;
}

bool ge_sv_first_char(ge_sv s, uint32_t *cp, size_t *len)
{
    if (s.n == 0) return false;
    size_t w = gc_utf8_decode((const uint8_t *)s.p, s.n, cp);
    if (!w) {
        *cp = 0xFFFD;
        w = 1;
    }
    if (len) *len = w;
    return true;
}

size_t ge_sv_chars(ge_sv s)
{
    size_t i = 0, c = 0;
    bool sp;
    while (i < s.n) {
        i += char_at(s, i, &sp);
        c++;
    }
    return c;
}

ge_sv ge_sv_take_chars(ge_sv s, size_t k)
{
    size_t i = 0, c = 0;
    bool sp;
    while (i < s.n && c < k) {
        i += char_at(s, i, &sp);
        c++;
    }
    return (ge_sv){s.p, i};
}

bool ge_parse_f64(ge_sv s, double *out) { return s.n && gc_parse_f64(s.p, s.n, out); }

bool ge_parse_int(ge_sv s, int64_t min, int64_t max, int64_t *out)
{
    if (s.n == 0) return false;
    size_t i = 0;
    bool neg = false;
    if (s.p[0] == '+' || s.p[0] == '-') {
        if (s.n == 1) return false;
        neg = s.p[0] == '-';
        i = 1;
    }
    int64_t v = 0;
    for (; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9') return false;
        int64_t dg = s.p[i] - '0';
        if (ckd_mul(&v, v, (int64_t)10) || (neg ? ckd_sub(&v, v, dg) : ckd_add(&v, v, dg))) return false;
        if (v < min || v > max) return false;
    }
    *out = v;
    return true;
}

bool ge_parse_uint(ge_sv s, uint64_t max, uint64_t *out)
{
    if (s.n == 0) return false;
    size_t i = 0;
    if (s.p[0] == '+') {
        if (s.n == 1) return false;
        i = 1;
    }
    uint64_t v = 0;
    for (; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9') return false;
        if (ckd_mul(&v, v, (uint64_t)10) || ckd_add(&v, v, (uint64_t)(s.p[i] - '0')) || v > max) return false;
    }
    *out = v;
    return true;
}

/* ---- Chaîne dynamique ----------------------------------------------------------------------- */
void ge_ds_free(ge_ds *d)
{
    if (!d) return;
    free(d->s);
    d->s = nullptr;
    d->len = d->cap = 0;
}

void ge_ds_catn(ge_ds *d, const char *p, size_t n)
{
    if (d->oom) return;
    size_t need;
    if (ckd_add(&need, d->len, n) || ckd_add(&need, need, (size_t)1)) {
        d->oom = true;
        return;
    }
    if (need > d->cap) {
        size_t nc = d->cap ? d->cap : 64;
        while (nc < need)
            if (ckd_mul(&nc, nc, (size_t)2)) {
                d->oom = true;
                return;
            }
        char *q = realloc(d->s, nc);
        if (!q) {
            d->oom = true;
            return;
        }
        d->s = q;
        d->cap = nc;
    }
    if (n) memcpy(d->s + d->len, p, n);
    d->len += n;
    d->s[d->len] = 0;
}

void ge_ds_cat(ge_ds *d, const char *s) { ge_ds_catn(d, s, strlen(s)); }
void ge_ds_sv(ge_ds *d, ge_sv s) { ge_ds_catn(d, s.p, s.n); }
void ge_ds_ch(ge_ds *d, char c) { ge_ds_catn(d, &c, 1); }
void ge_ds_rep(ge_ds *d, char c, size_t n)
{
    for (size_t i = 0; i < n; i++) ge_ds_catn(d, &c, 1);
}

void ge_ds_pad(ge_ds *d, ge_sv s, size_t width, bool right, size_t max_chars)
{
    ge_sv t = max_chars == SIZE_MAX ? s : ge_sv_take_chars(s, max_chars);
    size_t c = ge_sv_chars(t);
    size_t pad = width > c ? width - c : 0;
    if (right) ge_ds_rep(d, ' ', pad);
    ge_ds_sv(d, t);
    if (!right) ge_ds_rep(d, ' ', pad);
}

void ge_ds_uint(ge_ds *d, uint64_t v, size_t width, bool zero)
{
    char b[32];
    size_t k = sizeof b;
    do {
        b[--k] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    size_t n = sizeof b - k;
    ge_ds_rep(d, zero ? '0' : ' ', width > n ? width - n : 0);
    ge_ds_catn(d, b + k, n);
}

void ge_ds_int(ge_ds *d, int64_t v, size_t width, bool zero)
{
    uint64_t m = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    char b[32];
    size_t k = sizeof b;
    do {
        b[--k] = (char)('0' + m % 10);
        m /= 10;
    } while (m);
    size_t n = sizeof b - k + (v < 0);
    size_t pad = width > n ? width - n : 0;
    if (zero) {
        if (v < 0) ge_ds_ch(d, '-');
        ge_ds_rep(d, '0', pad);
    } else {
        ge_ds_rep(d, ' ', pad);
        if (v < 0) ge_ds_ch(d, '-');
    }
    ge_ds_catn(d, b + k, sizeof b - k);
}

void ge_ds_fixed(ge_ds *d, double v, int width, int prec)
{
    char b[512];
    size_t n = gc_fmt_fixed(b, sizeof b, v, prec, width, false);
    if (n >= sizeof b) n = sizeof b - 1;
    ge_ds_catn(d, b, n);
}

void ge_ds_sci(ge_ds *d, double v, int width, int prec)
{
    char body[160];
    const char *sign = (!isnan(v) && signbit(v)) ? "-" : "";
    if (isnan(v)) {
        snprintf(body, sizeof body, "NaN");
    } else if (isinf(v)) {
        snprintf(body, sizeof body, "inf");
    } else {
        char t[128];
        if (prec < 0) prec = 0;
        if (prec > 60) prec = 60;
        snprintf(t, sizeof t, "%.*E", prec, fabs(v));
        char *e = strchr(t, 'E');
        int ex = e ? atoi(e + 1) : 0;
        if (e) *e = 0;
        snprintf(body, sizeof body, "%.80sE%d", t, ex);
    }
    size_t tot = strlen(sign) + strlen(body);
    ge_ds_rep(d, ' ', width > 0 && (size_t)width > tot ? (size_t)width - tot : 0);
    ge_ds_cat(d, sign);
    ge_ds_cat(d, body);
}

void ge_ds_disp(ge_ds *d, double v)
{
    char b[512];
    size_t n = gc_fmt_display(b, sizeof b, v);
    if (n >= sizeof b) n = sizeof b - 1;
    ge_ds_catn(d, b, n);
}

void ge_ds_cp(ge_ds *d, uint32_t cp)
{
    uint8_t b[4];
    size_t n = gc_utf8_encode(cp, b);
    ge_ds_catn(d, (const char *)b, n);
}

void ge_ds_trim_end_from(ge_ds *d, size_t from)
{
    if (d->oom || from > d->len) return;
    ge_sv t = ge_sv_trim_end((ge_sv){d->s + from, d->len - from});
    d->len = from + t.n;
    if (d->s) d->s[d->len] = 0;
}
