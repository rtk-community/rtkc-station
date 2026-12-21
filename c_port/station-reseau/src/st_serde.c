/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Extracteur `Json<T>` d'axum 0.8 (serde_json 1.0.154, serde_path_to_error), structures
 * plates. Voir st_serde.h. Chaque fonction reprend la fonction de serde_json de même nom
 * (de.rs, read.rs : SliceRead) : mêmes octets consommés, mêmes erreurs, mêmes positions. */
#include "station/st_serde.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_json.h"
#include "station/st_valid.h"
#include "../../station/src/st_util.h"

enum { CAT_DATA = 0, CAT_SYNTAX = 1 };

typedef struct {
    const uint8_t *p;
    size_t n, i;
    bool err;
    int cat;
    ge_ds msg;
    bool has_pos;
    size_t line, col;
    ge_ds path; /* chemin serde_path_to_error */
    bool has_path;
    bool deny; /* deny_unknown_fields */
    const sf_nested *nest; /* structures imbriquées (point 6) */
    size_t nnest;
    bool path_unk; /* chemin fait du seul segment inconnu « ? » (non écrit) */
    bool path_seq; /* premier segment du chemin : indice de séquence (« [i] ») */
} rd;

static void position_of(const rd *r, size_t i, size_t *line, size_t *col)
{
    size_t start = 0, nl = 0;
    for (size_t k = 0; k < i; k++)
        if (r->p[k] == '\n') start = k + 1;
    for (size_t k = 0; k < start; k++) nl += r->p[k] == '\n';
    *line = 1 + nl;
    *col = i - start;
}

/* Erreur de syntaxe à l'indice `at`. */
static bool syn_at(rd *r, const char *code, size_t at)
{
    r->err = true;
    r->cat = CAT_SYNTAX;
    ge_ds_cat(&r->msg, code);
    r->has_pos = true;
    position_of(r, at, &r->line, &r->col);
    return false;
}
static bool error(rd *r, const char *code) { return syn_at(r, code, r->i); }
static bool peek_error(rd *r, const char *code) { return syn_at(r, code, r->i + 1 < r->n ? r->i + 1 : r->n); }
/* Erreur de données sans position (fixée plus tard par fix_position). */
static bool data(rd *r)
{
    r->err = true;
    r->cat = CAT_DATA;
    r->has_pos = false;
    return false;
}
static void fix_position(rd *r)
{
    if (r->err && !r->has_pos) {
        r->has_pos = true;
        position_of(r, r->i, &r->line, &r->col);
    }
}

static int ws(rd *r)
{
    while (r->i < r->n && (r->p[r->i] == ' ' || r->p[r->i] == '\n' || r->p[r->i] == '\t' || r->p[r->i] == '\r'))
        r->i++;
    return r->i < r->n ? r->p[r->i] : -1;
}

static int peek_or_null(const rd *r) { return r->i < r->n ? r->p[r->i] : 0; }

/* ---- Chaînes (SliceRead) ----------------------------------------------------------------- */
static int hexd(uint8_t c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool decode_hex_escape(rd *r, uint16_t *out)
{
    if (r->n - r->i >= 4) {
        const uint8_t *q = r->p + r->i;
        r->i += 4;
        int a = hexd(q[0]), b = hexd(q[1]), c = hexd(q[2]), d = hexd(q[3]);
        if (a < 0 || b < 0 || c < 0 || d < 0) return error(r, "invalid escape");
        *out = (uint16_t)(a << 12 | b << 8 | c << 4 | d);
        return true;
    }
    r->i = r->n;
    return error(r, "EOF while parsing a string");
}

static void push_cp(ge_ds *o, uint32_t n) { ge_ds_cp(o, n); }

static bool parse_unicode_escape(rd *r, ge_ds *o)
{
    uint16_t n;
    if (!decode_hex_escape(r, &n)) return false;
    if (n >= 0xDC00 && n <= 0xDFFF) return error(r, "lone leading surrogate in hex escape");
    if (n < 0xD800 || n > 0xDBFF) {
        push_cp(o, n);
        return true;
    }
    if (r->i >= r->n) return error(r, "EOF while parsing a string");
    if (r->p[r->i] != '\\') {
        r->i++;
        return error(r, "unexpected end of hex escape");
    }
    r->i++;
    if (r->i >= r->n) return error(r, "EOF while parsing a string");
    if (r->p[r->i] != 'u') {
        r->i++;
        return error(r, "unexpected end of hex escape");
    }
    r->i++;
    uint16_t n2;
    if (!decode_hex_escape(r, &n2)) return false;
    if (n2 < 0xDC00 || n2 > 0xDFFF) return error(r, "lone leading surrogate in hex escape");
    push_cp(o, ((((uint32_t)n - 0xD800) << 10) | ((uint32_t)n2 - 0xDC00)) + 0x10000);
    return true;
}

static bool parse_escape(rd *r, ge_ds *o)
{
    if (r->i >= r->n) return error(r, "EOF while parsing a string");
    uint8_t c = r->p[r->i++];
    switch (c) {
    case '"': ge_ds_ch(o, '"'); break;
    case '\\': ge_ds_ch(o, '\\'); break;
    case '/': ge_ds_ch(o, '/'); break;
    case 'b': ge_ds_ch(o, '\b'); break;
    case 'f': ge_ds_ch(o, '\f'); break;
    case 'n': ge_ds_ch(o, '\n'); break;
    case 'r': ge_ds_ch(o, '\r'); break;
    case 't': ge_ds_ch(o, '\t'); break;
    case 'u': return parse_unicode_escape(r, o);
    default: return error(r, "invalid escape");
    }
    return true;
}

/* Valide l'UTF-8 et rend l'indice du premier octet invalide (`valid_up_to`). */
static size_t valid_up_to(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t w = gc_utf8_decode((const uint8_t *)s + i, n - i, &cp);
        if (w == 0) return i;
        i += w;
    }
    return n;
}

/* `parse_str` (validate = vrai) : le guillemet ouvrant est déjà consommé. */
static bool parse_str(rd *r, ge_ds *o)
{
    for (;;) {
        size_t a = r->i;
        while (r->i < r->n && r->p[r->i] != '"' && r->p[r->i] != '\\' && r->p[r->i] >= 0x20) r->i++;
        ge_ds_catn(o, (const char *)r->p + a, r->i - a);
        if (r->i == r->n) return error(r, "EOF while parsing a string");
        uint8_t c = r->p[r->i];
        if (c == '"') {
            r->i++;
            size_t v = valid_up_to(o->s ? o->s : "", o->len);
            if (v < o->len) {
                r->err = true;
                r->cat = CAT_SYNTAX;
                ge_ds_cat(&r->msg, "invalid unicode code point");
                r->has_pos = true;
                position_of(r, r->i, &r->line, &r->col);
                size_t back = o->len - v;
                r->col = r->col > back ? r->col - back : 0;
                return false;
            }
            return true;
        }
        if (c == '\\') {
            r->i++;
            if (!parse_escape(r, o)) return false;
            continue;
        }
        r->i++;
        return error(r, "control character (\\u0000-\\u001F) found while parsing a string");
    }
}

static bool ignore_str(rd *r)
{
    for (;;) {
        while (r->i < r->n && r->p[r->i] != '"' && r->p[r->i] != '\\' && r->p[r->i] >= 0x20) r->i++;
        if (r->i == r->n) return error(r, "EOF while parsing a string");
        uint8_t c = r->p[r->i];
        if (c == '"') {
            r->i++;
            return true;
        }
        if (c == '\\') {
            r->i++;
            if (r->i >= r->n) return error(r, "EOF while parsing a string");
            uint8_t e = r->p[r->i++];
            if (e == 'u') {
                uint16_t x;
                if (!decode_hex_escape(r, &x)) return false;
            } else if (!strchr("\"\\/bfnrt", e) || e == 0) {
                return error(r, "invalid escape");
            }
            continue;
        }
        return error(r, "control character (\\u0000-\\u001F) found while parsing a string");
    }
}

static bool parse_ident(rd *r, const char *rest)
{
    for (; *rest; rest++) {
        if (r->i >= r->n) return error(r, "EOF while parsing a value");
        if (r->p[r->i++] != (uint8_t)*rest) return error(r, "expected ident");
    }
    return true;
}

/* ---- Nombres ----------------------------------------------------------------------------- */
typedef enum { PN_U64, PN_I64, PN_F64 } pn_kind;
typedef struct {
    pn_kind k;
    uint64_t u;
    int64_t i;
    double f;
} pnum;

static bool digit(int c) { return c >= '0' && c <= '9'; }

/* Exposant : chiffres après e/E (le signe éventuel consommé) ; dépassement d'i32 comme
 * parse_exponent_overflow. *zero : mantisse nulle ; positive : signe du nombre. */
static bool scan_exponent(rd *r, bool zero_significand)
{
    r->i++; /* e ou E */
    bool positive_exp = true;
    int c = peek_or_null(r);
    if (c == '+') {
        r->i++;
    } else if (c == '-') {
        r->i++;
        positive_exp = false;
    }
    if (r->i >= r->n) return error(r, "EOF while parsing a value");
    uint8_t nx = r->p[r->i++];
    if (!digit(nx)) return error(r, "invalid number");
    int32_t exp = nx - '0';
    while (digit(peek_or_null(r))) {
        int d = r->p[r->i++] - '0';
        if (exp > (INT32_MAX - d) / 10) {
            if (!zero_significand && positive_exp) return error(r, "number out of range");
            while (digit(peek_or_null(r))) r->i++;
            return true;
        }
        exp = exp * 10 + d;
    }
    return true;
}

/* `parse_any_number(positive)` après le signe éventuel : valeur ou erreur. `start` : indice du
 * premier caractère du nombre (signe compris), pour relire la valeur flottante. */
static bool parse_number_any(rd *r, bool positive, size_t start, pnum *out)
{
    if (r->i >= r->n) return error(r, "EOF while parsing a value");
    uint8_t c = r->p[r->i++];
    uint64_t sig = 0;
    bool overflow = false, is_float = false;
    if (c == '0') {
        if (digit(peek_or_null(r))) return peek_error(r, "invalid number");
    } else if (c >= '1' && c <= '9') {
        sig = c - '0';
        while (digit(peek_or_null(r))) {
            uint64_t d = (uint64_t)(r->p[r->i] - '0');
            if (!overflow && (sig > (UINT64_MAX - d) / 10)) overflow = true;
            if (!overflow) sig = sig * 10 + d;
            r->i++;
        }
    } else {
        return error(r, "invalid number");
    }
    bool zero = !overflow && sig == 0;
    if (overflow) is_float = true;
    int p = peek_or_null(r);
    if (p == '.') {
        is_float = true;
        r->i++;
        bool any = false;
        while (digit(peek_or_null(r))) {
            if (r->p[r->i] != '0') zero = false;
            r->i++;
            any = true;
        }
        if (!any) {
            if (r->i < r->n) return peek_error(r, "invalid number");
            return peek_error(r, "EOF while parsing a value");
        }
        p = peek_or_null(r);
    }
    if (p == 'e' || p == 'E') {
        is_float = true;
        if (!scan_exponent(r, zero)) return false;
    }
    if (!is_float) {
        if (positive) {
            *out = (pnum){PN_U64, sig, 0, 0};
            return true;
        }
        int64_t neg = (int64_t)(0 - sig);
        if (neg >= 0) {
            *out = (pnum){PN_F64, 0, 0, -(double)sig};
            return true;
        }
        *out = (pnum){PN_I64, 0, neg, 0};
        return true;
    }
    /* valeur flottante : même lecture que serde_json (st_json) */
    sj *v = sj_parse((const char *)r->p + start, r->i - start);
    double f;
    if (!v || !sj_as_f64(v, &f) || isinf(f)) {
        sj_free(v);
        return error(r, "number out of range");
    }
    if (v->kind == SJ_F64) f = v->f;
    sj_free(v);
    *out = (pnum){PN_F64, 0, 0, f};
    return true;
}

static void unexpected_number(ge_ds *d, const pnum *x)
{
    if (x->k == PN_U64)
        st_ds_printf(d, "integer `%llu`", (unsigned long long)x->u);
    else if (x->k == PN_I64)
        st_ds_printf(d, "integer `%lld`", (long long)x->i);
    else {
        /* serde_json : JsonUnexpected écrit le flottant par zmij, comme sa sérialisation */
        ge_ds_cat(d, "floating point `");
        sj *v = sj_f64(x->f);
        sj_write(d, v);
        sj_free(v);
        ge_ds_ch(d, '`');
    }
}

static bool ignore_number(rd *r)
{
    if (r->i >= r->n) {
        r->i = r->n;
        return error(r, "invalid number");
    }
    uint8_t c = r->p[r->i++];
    if (c == '0') {
        if (digit(peek_or_null(r))) return peek_error(r, "invalid number");
    } else if (c >= '1' && c <= '9') {
        while (digit(peek_or_null(r))) r->i++;
    } else {
        return error(r, "invalid number");
    }
    int p = peek_or_null(r);
    if (p == '.') {
        r->i++;
        bool any = false;
        while (digit(peek_or_null(r))) {
            r->i++;
            any = true;
        }
        if (!any) return peek_error(r, "invalid number");
        p = peek_or_null(r);
    }
    if (p == 'e' || p == 'E') {
        r->i++;
        int s = peek_or_null(r);
        if (s == '+' || s == '-') r->i++;
        if (r->i >= r->n) {
            return error(r, "invalid number");
        }
        if (!digit(r->p[r->i++])) return error(r, "invalid number");
        while (digit(peek_or_null(r))) r->i++;
    }
    return true;
}

/* `ignore_value` (IgnoredAny : profondeur non bornée). */
static bool ignore_value(rd *r)
{
    char *stack = nullptr;
    size_t ns = 0, cap = 0;
    int enclosing = 0;
    bool ok = false;
    for (;;) {
        int peek = ws(r);
        if (peek < 0) {
            peek_error(r, "EOF while parsing a value");
            goto out;
        }
        int frame = 0;
        switch (peek) {
        case 'n':
            r->i++;
            if (!parse_ident(r, "ull")) goto out;
            break;
        case 't':
            r->i++;
            if (!parse_ident(r, "rue")) goto out;
            break;
        case 'f':
            r->i++;
            if (!parse_ident(r, "alse")) goto out;
            break;
        case '-':
            r->i++;
            if (!ignore_number(r)) goto out;
            break;
        case '"':
            r->i++;
            if (!ignore_str(r)) goto out;
            break;
        case '[':
        case '{':
            if (enclosing) {
                if (ns == cap) {
                    size_t nc = cap ? cap * 2 : 16;
                    char *q = realloc(stack, nc);
                    if (!q) goto out;
                    stack = q;
                    cap = nc;
                }
                stack[ns++] = (char)enclosing;
                enclosing = 0;
            }
            r->i++;
            frame = peek;
            break;
        default:
            if (digit(peek)) {
                if (!ignore_number(r)) goto out;
                break;
            }
            peek_error(r, "expected value");
            goto out;
        }
        bool accept_comma;
        if (frame) {
            accept_comma = false;
        } else if (enclosing) {
            accept_comma = true;
            frame = enclosing;
            enclosing = 0;
        } else if (ns) {
            accept_comma = true;
            frame = stack[--ns];
        } else {
            ok = true;
            goto out;
        }
        for (;;) {
            int c = ws(r);
            if (c == ',' && accept_comma) {
                r->i++;
                break;
            }
            if ((c == ']' && frame == '[') || (c == '}' && frame == '{')) {
                /* fin du conteneur */
            } else if (c >= 0) {
                if (accept_comma) {
                    peek_error(r, frame == '[' ? "expected `,` or `]`" : "expected `,` or `}`");
                    goto out;
                }
                break;
            } else {
                peek_error(r, frame == '[' ? "EOF while parsing a list" : "EOF while parsing an object");
                goto out;
            }
            r->i++;
            if (!ns) {
                ok = true;
                goto out;
            }
            frame = stack[--ns];
            accept_comma = true;
        }
        if (frame == '{') {
            int c = ws(r);
            if (c == '"') {
                r->i++;
            } else if (c >= 0) {
                peek_error(r, "key must be a string");
                goto out;
            } else {
                peek_error(r, "EOF while parsing an object");
                goto out;
            }
            if (!ignore_str(r)) goto out;
            c = ws(r);
            if (c == ':') {
                r->i++;
            } else if (c >= 0) {
                peek_error(r, "expected `:`");
                goto out;
            } else {
                peek_error(r, "EOF while parsing an object");
                goto out;
            }
        }
        enclosing = frame;
    }
out:
    free(stack);
    return ok;
}

/* `peek_invalid_type(exp)` : erreur de type (données) ou de syntaxe, position fixée. */
static bool peek_invalid_type(rd *r, const char *exp)
{
    int c = peek_or_null(r);
    ge_ds u = {0};
    bool ok = true;
    if (c == 'n') {
        r->i++;
        ok = parse_ident(r, "ull");
        ge_ds_cat(&u, "null");
    } else if (c == 't') {
        r->i++;
        ok = parse_ident(r, "rue");
        ge_ds_cat(&u, "boolean `true`");
    } else if (c == 'f') {
        r->i++;
        ok = parse_ident(r, "alse");
        ge_ds_cat(&u, "boolean `false`");
    } else if (c == '-' || digit(c)) {
        size_t start = r->i;
        if (c == '-') r->i++;
        pnum x;
        ok = parse_number_any(r, c != '-', start, &x);
        if (ok) unexpected_number(&u, &x);
    } else if (c == '"') {
        r->i++;
        ge_ds s = {0};
        ok = parse_str(r, &s);
        if (ok) {
            ge_ds_cat(&u, "string ");
            st_debug_str(&u, s.s ? s.s : "", s.len);
        }
        ge_ds_free(&s);
    } else if (c == '[') {
        ge_ds_cat(&u, "sequence");
    } else if (c == '{') {
        ge_ds_cat(&u, "map");
    } else {
        ge_ds_free(&u);
        return peek_error(r, "expected value");
    }
    if (!ok) {
        ge_ds_free(&u);
        return false;
    }
    st_ds_printf(&r->msg, "invalid type: %s, expected %s", u.s ? u.s : "", exp);
    ge_ds_free(&u);
    data(r);
    fix_position(r);
    return false;
}

/* ---- Champs ------------------------------------------------------------------------------ */
static bool visit_map(rd *r, const char *name, const sf_field *f, size_t nf, sf_value *out);
static bool visit_seq(rd *r, const char *name, const sf_field *f, size_t nf, sf_value *out);
static bool end_map(rd *r);
static bool end_seq(rd *r);

/* `deserialize_struct` d'une structure imbriquée : visite, fin du conteneur toujours évaluée,
 * position d'une erreur de données fixée après elle (comme `fix_position`). */
static bool de_struct(rd *r, const sf_field *fld, sf_value *v)
{
    const sf_nested *f = nullptr;
    for (size_t k = 0; k < r->nnest; k++)
        if (r->nest[k].field == fld) f = &r->nest[k];
    if (!f) return error(r, "unknown struct");
    int c = ws(r);
    if (c < 0) return peek_error(r, "EOF while parsing a value");
    if (c != '{' && c != '[') {
        ge_ds e = {0};
        st_ds_printf(&e, "struct %s", f->name);
        bool ok = peek_invalid_type(r, e.s ? e.s : "");
        ge_ds_free(&e);
        return ok;
    }
    v->sub = calloc(f->nsub + 1, sizeof *v->sub);
    if (!v->sub) return error(r, "memory");
    v->nsub = f->nsub;
    r->i++;
    bool save = r->deny;
    r->deny = f->deny;
    bool ok = c == '{' ? visit_map(r, f->name, f->sub, f->nsub, v->sub) : visit_seq(r, f->name, f->sub, f->nsub, v->sub);
    r->deny = save;
    rd tail = *r;
    tail.msg = (ge_ds){0};
    tail.path = (ge_ds){0};
    tail.err = false;
    bool end = c == '{' ? end_map(&tail) : end_seq(&tail);
    r->i = tail.i;
    if (ok && !end) {
        ok = false;
        r->err = true;
        r->cat = tail.cat;
        r->has_pos = tail.has_pos;
        r->line = tail.line;
        r->col = tail.col;
        ge_ds_free(&r->msg);
        r->msg = tail.msg;
        tail.msg = (ge_ds){0};
    }
    ge_ds_free(&tail.msg);
    ge_ds_free(&tail.path);
    fix_position(r);
    return ok;
}

static bool de_string(rd *r, sf_value *v)
{
    int c = ws(r);
    if (c < 0) return peek_error(r, "EOF while parsing a value");
    if (c != '"') return peek_invalid_type(r, "a string");
    r->i++;
    ge_ds s = {0};
    if (!parse_str(r, &s)) {
        ge_ds_free(&s);
        return false;
    }
    v->sn = s.len;
    v->s = st_ds_take(&s);
    if (!v->s) return false;
    return true;
}

static bool de_field(rd *r, const sf_field *f, sf_value *v)
{
    v->present = true;
    switch (f->kind) {
    case SF_STRING:
        return de_string(r, v);
    case SF_OPT_STRING:
        if (ws(r) == 'n') {
            r->i++;
            if (!parse_ident(r, "ull")) return false;
            v->is_null = true;
            return true;
        }
        return de_string(r, v);
    case SF_BOOL: {
        int c = ws(r);
        if (c < 0) return peek_error(r, "EOF while parsing a value");
        if (c == 't') {
            r->i++;
            v->b = true;
            return parse_ident(r, "rue");
        }
        if (c == 'f') {
            r->i++;
            v->b = false;
            return parse_ident(r, "alse");
        }
        return peek_invalid_type(r, "a boolean");
    }
    case SF_OPT_BOOL:
        if (ws(r) == 'n') {
            r->i++;
            if (!parse_ident(r, "ull")) return false;
            v->is_null = true;
            return true;
        }
        return de_field(r, &(sf_field){f->name, SF_BOOL, false}, v);
    case SF_OPT_USIZE:
        if (ws(r) == 'n') {
            r->i++;
            if (!parse_ident(r, "ull")) return false;
            v->is_null = true;
            return true;
        }
        return de_field(r, &(sf_field){f->name, SF_USIZE, false}, v);
    case SF_IGNORE:
        return ignore_value(r);
    case SF_STRUCT:
        return de_struct(r, f, v);
    case SF_USIZE: {
        int c = ws(r);
        if (c < 0) return peek_error(r, "EOF while parsing a value");
        if (c != '-' && !digit(c)) return peek_invalid_type(r, "usize");
        size_t start = r->i;
        if (c == '-') r->i++;
        pnum x;
        if (!parse_number_any(r, c != '-', start, &x)) return false;
        if (x.k == PN_U64) {
            v->u = x.u;
            return true;
        }
        ge_ds u = {0};
        unexpected_number(&u, &x);
        st_ds_printf(&r->msg, "invalid %s: %s, expected usize", x.k == PN_I64 ? "value" : "type", u.s ? u.s : "");
        ge_ds_free(&u);
        data(r);
        fix_position(r);
        return false;
    }
    }
    return false;
}

/* Segment de chemin (clé d'objet ou indice de séquence). */
static void set_path_key(rd *r, const char *k, size_t n)
{
    ge_ds_free(&r->path);
    ge_ds_catn(&r->path, k, n);
    r->has_path = true;
    r->path_unk = false;
    r->path_seq = false;
}

static bool key_error(rd *r, const char *code)
{
    bool ok = peek_error(r, code);
    set_path_key(r, "?", 1);
    r->path_unk = true;
    return ok;
}

/* Segment devant le chemin d'une erreur levée plus bas (structure imbriquée) : « a.b », « a[0] » ;
 * `seq` : le segment ajouté est un indice de séquence. */
static void push_path(rd *r, const char *k, size_t n, bool nested, bool seq)
{
    if (!nested || !r->has_path) {
        set_path_key(r, k, n);
        r->path_seq = seq;
        return;
    }
    ge_ds p = {0};
    ge_ds_catn(&p, k, n);
    if (!r->path_seq) ge_ds_ch(&p, '.');
    ge_ds_catn(&p, r->path.s ? r->path.s : "", r->path.len);
    ge_ds_free(&r->path);
    r->path = p;
    r->path_unk = false;
    r->path_seq = seq;
}

static bool end_map(rd *r)
{
    int c = ws(r);
    if (c == '}') {
        r->i++;
        return true;
    }
    if (c == ',') return peek_error(r, "trailing comma");
    if (c >= 0) return peek_error(r, "trailing characters");
    return peek_error(r, "EOF while parsing an object");
}

static bool end_seq(rd *r)
{
    int c = ws(r);
    if (c == ']') {
        r->i++;
        return true;
    }
    if (c == ',') {
        r->i++;
        int d = ws(r);
        return peek_error(r, d == ']' ? "trailing comma" : "trailing characters");
    }
    if (c >= 0) return peek_error(r, "trailing characters");
    return peek_error(r, "EOF while parsing a list");
}

static bool visit_map(rd *r, const char *name, const sf_field *f, size_t nf, sf_value *out)
{
    (void)name;
    bool first = true;
    for (;;) {
        int c = ws(r);
        if (c == '}') break;
        /* Erreurs de `next_key_seed` avant la clé : chemin « ? » (NonStringKey). */
        if (c == ',' && !first) {
            r->i++;
            c = ws(r);
        } else if (c >= 0) {
            if (!first) return key_error(r, "expected `,` or `}`");
            first = false;
        } else {
            return key_error(r, "EOF while parsing an object");
        }
        if (c == '}') return key_error(r, "trailing comma");
        if (c < 0) return key_error(r, "EOF while parsing a value");
        if (c != '"') return key_error(r, "key must be a string");
        r->i++;
        ge_ds key = {0};
        if (!parse_str(r, &key)) {
            ge_ds_free(&key);
            set_path_key(r, "?", 1);
            r->path_unk = true;
            return false;
        }
        size_t k = SIZE_MAX;
        for (size_t j = 0; j < nf; j++)
            if (strlen(f[j].name) == key.len && memcmp(f[j].name, key.s ? key.s : "", key.len) == 0) k = j;
        if (k == SIZE_MAX && r->deny) {
            ge_ds_cat(&r->msg, "unknown field `");
            ge_ds_catn(&r->msg, key.s ? key.s : "", key.len);
            if (nf == 0) {
                ge_ds_cat(&r->msg, "`, there are no fields");
            } else if (nf == 1) {
                st_ds_printf(&r->msg, "`, expected `%s`", f[0].name);
            } else if (nf == 2) {
                st_ds_printf(&r->msg, "`, expected `%s` or `%s`", f[0].name, f[1].name);
            } else {
                ge_ds_cat(&r->msg, "`, expected one of ");
                for (size_t j = 0; j < nf; j++) st_ds_printf(&r->msg, "%s`%s`", j ? ", " : "", f[j].name);
            }
            /* serde_path_to_error garde la clé lue (chemin) ; la position est fixée après end_map */
            set_path_key(r, key.s ? key.s : "", key.len);
            ge_ds_free(&key);
            return data(r);
        }
        if (k != SIZE_MAX && out[k].present) {
            ge_ds_free(&key);
            st_ds_printf(&r->msg, "duplicate field `%s`", f[k].name);
            return data(r);
        }
        /* parse_object_colon */
        c = ws(r);
        bool colon = true;
        if (c == ':')
            r->i++;
        else if (c >= 0)
            colon = peek_error(r, "expected `:`");
        else
            colon = peek_error(r, "EOF while parsing an object");
        if (!colon) {
            ge_ds_free(&key);
            return false;
        }
        bool ok = k != SIZE_MAX ? de_field(r, &f[k], &out[k]) : ignore_value(r);
        if (!ok) push_path(r, key.s ? key.s : "", key.len, k != SIZE_MAX && f[k].kind == SF_STRUCT, false);
        ge_ds_free(&key);
        if (!ok) return false;
    }
    for (size_t j = 0; j < nf; j++)
        if (!out[j].present && !f[j].has_default && f[j].kind != SF_OPT_STRING && f[j].kind != SF_OPT_BOOL &&
            f[j].kind != SF_OPT_USIZE) {
            st_ds_printf(&r->msg, "missing field `%s`", f[j].name);
            return data(r);
        }
    return true;
}

static bool visit_seq(rd *r, const char *name, const sf_field *f, size_t nf, sf_value *out)
{
    bool first = true;
    for (size_t j = 0; j < nf; j++) {
        int c = ws(r);
        bool none = false;
        if (c == ']') {
            none = true;
        } else if (c == ',' && !first) {
            r->i++;
            c = ws(r);
        } else if (c >= 0) {
            if (!first) return peek_error(r, "expected `,` or `]`");
            first = false;
        } else {
            return peek_error(r, "EOF while parsing a list");
        }
        if (!none) {
            if (c == ']') return peek_error(r, "trailing comma");
            if (c < 0) return peek_error(r, "EOF while parsing a value");
            if (!de_field(r, &f[j], &out[j])) {
                char seg[32];
                snprintf(seg, sizeof seg, "[%zu]", j);
                push_path(r, seg, strlen(seg), f[j].kind == SF_STRUCT, true);
                return false;
            }
            continue;
        }
        if (f[j].has_default) continue;
        st_ds_printf(&r->msg, "invalid length %zu, expected struct %s with %zu element%s", j, name, nf,
                     nf == 1 ? "" : "s");
        return data(r);
    }
    return true;
}

void st_serde_values_free(sf_value *v, size_t n)
{
    for (size_t i = 0; v && i < n; i++) {
        free(v[i].s);
        if (v[i].sub) {
            st_serde_values_free(v[i].sub, v[i].nsub);
            free(v[i].sub);
        }
        v[i] = (sf_value){0};
    }
}

static int serde_struct(const char *body, size_t n, const char *name, const sf_field *f, size_t nf, sf_value *out,
                        ge_ds *msg, bool deny, const sf_nested *nest, size_t nn);

int st_serde_struct_nested(const char *body, size_t n, const char *name, const sf_field *f, size_t nf, bool deny,
                           const sf_nested *nested, size_t nn, sf_value *out, ge_ds *msg)
{
    return serde_struct(body, n, name, f, nf, out, msg, deny, nested, nn);
}

int st_serde_struct(const char *body, size_t n, const char *name, const sf_field *f, size_t nf, sf_value *out,
                    ge_ds *msg)
{
    return serde_struct(body, n, name, f, nf, out, msg, false, nullptr, 0);
}

int st_serde_struct_deny(const char *body, size_t n, const char *name, const sf_field *f, size_t nf, sf_value *out,
                         ge_ds *msg)
{
    return serde_struct(body, n, name, f, nf, out, msg, true, nullptr, 0);
}

static int serde_struct(const char *body, size_t n, const char *name, const sf_field *f, size_t nf, sf_value *out,
                        ge_ds *msg, bool deny, const sf_nested *nest, size_t nn)
{
    rd r = {.p = (const uint8_t *)(body ? body : ""), .n = body ? n : 0, .deny = deny, .nest = nest, .nnest = nn};
    for (size_t j = 0; j < nf; j++) out[j] = (sf_value){0};
    int c = ws(&r);
    bool ok;
    if (c < 0) {
        ok = peek_error(&r, "EOF while parsing a value");
    } else if (c == '{' || c == '[') {
        r.i++;
        ok = c == '{' ? visit_map(&r, name, f, nf, out) : visit_seq(&r, name, f, nf, out);
        /* serde_json évalue toujours la fin du conteneur (n-uplet), même après une erreur */
        rd tail = r;
        tail.msg = (ge_ds){0};
        tail.path = (ge_ds){0};
        tail.err = false;
        bool end = c == '{' ? end_map(&tail) : end_seq(&tail);
        r.i = tail.i;
        if (ok && !end) {
            ok = false;
            r.err = true;
            r.cat = tail.cat;
            r.has_pos = tail.has_pos;
            r.line = tail.line;
            r.col = tail.col;
            ge_ds_free(&r.msg);
            r.msg = tail.msg;
            tail.msg = (ge_ds){0};
        }
        ge_ds_free(&tail.msg);
        ge_ds_free(&tail.path);
        fix_position(&r);
    } else {
        ge_ds e = {0};
        st_ds_printf(&e, "struct %s", name);
        ok = peek_invalid_type(&r, e.s ? e.s : "");
        ge_ds_free(&e);
    }
    if (ok && ws(&r) >= 0) {
        ok = peek_error(&r, "trailing characters");
        ge_ds_free(&r.path);
        ge_ds_cat(msg, "Failed to parse the request body as JSON: ");
        st_ds_printf(msg, "%s at line %zu column %zu", r.msg.s ? r.msg.s : "", r.line, r.col);
        ge_ds_free(&r.msg);
        st_serde_values_free(out, nf);
        return 400;
    }
    if (ok) {
        ge_ds_free(&r.msg);
        ge_ds_free(&r.path);
        return 0;
    }
    st_serde_values_free(out, nf);
    ge_ds_cat(msg, r.cat == CAT_DATA ? "Failed to deserialize the JSON body into the target type: "
                                     : "Failed to parse the request body as JSON: ");
    if (r.has_path && !r.path_unk) {
        ge_ds_catn(msg, r.path.s ? r.path.s : "", r.path.len);
        ge_ds_cat(msg, ": ");
    }
    ge_ds_cat(msg, r.msg.s ? r.msg.s : "");
    if (r.has_pos) st_ds_printf(msg, " at line %zu column %zu", r.line, r.col);
    ge_ds_free(&r.msg);
    ge_ds_free(&r.path);
    return r.cat == CAT_DATA ? 422 : 400;
}
