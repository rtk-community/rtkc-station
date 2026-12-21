/* Hatanaka (Compact RINEX 3.0) : port de crates/gnss-engine/src/crinex.rs (lot 2d). */
#include "gnss_engine/ge_crinex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ge_text.h"
#include "gnss_codec/gc_rs.h"

#define ORDER 3

/* ---- Erreurs ---------------------------------------------------------------------------- */
void ge_crx_error_free(ge_crx_error *e)
{
    if (!e) return;
    ge_string_free(&e->msg);
    e->line = 0;
}

size_t ge_crx_error_format(const ge_crx_error *e, char *out, size_t cap)
{
    if (!e) return 0;
    int k = snprintf(out, cap, "Hatanaka, ligne %zu : %.*s", e->line, (int)e->msg.len, e->msg.s ? e->msg.s : "");
    return k < 0 ? 0 : (size_t)k;
}

/* Remplit *err (GC_ERR_DOMAIN) ; GC_ERR_NOMEM si le message ne peut être copié. */
static int fail(ge_crx_error *err, size_t line, const char *msg)
{
    if (!err) return GC_ERR_DOMAIN;
    ge_string_free(&err->msg);
    err->line = line;
    size_t n = strlen(msg);
    err->msg.s = malloc(n + 1);
    if (!err->msg.s) return GC_ERR_NOMEM;
    memcpy(err->msg.s, msg, n + 1);
    err->msg.len = n;
    return GC_ERR_DOMAIN;
}

/* « {prefix}« {v} »» : message avec une valeur citée. */
static int fail_quoted(ge_crx_error *err, size_t line, const char *prefix, ge_sv v)
{
    ge_ds d = {0};
    ge_ds_cat(&d, prefix);
    ge_ds_cat(&d, "« ");
    ge_ds_sv(&d, v);
    ge_ds_cat(&d, " »");
    if (d.oom) {
        ge_ds_free(&d);
        return GC_ERR_NOMEM;
    }
    int rc = fail(err, line, d.s);
    ge_ds_free(&d);
    return rc;
}

/* ---- Série de différences ----------------------------------------------------------------- */
typedef struct {
    bool has;
    int64_t d[10];
    size_t n, max;
} series;

static series series_start(int64_t v, size_t max)
{
    series s = {.has = true, .n = 0, .max = max};
    s.d[0] = v;
    return s;
}

static int64_t series_push(series *s, int64_t v)
{
    size_t n = s->n + 1 < s->max ? s->n + 1 : s->max;
    int64_t nd[10] = {0};
    nd[0] = v;
    for (size_t k = 1; k <= n; k++) nd[k] = gc_wrap_sub(nd[k - 1], s->d[k - 1]);
    memcpy(s->d, nd, sizeof nd);
    s->n = n;
    return nd[n];
}

static int64_t series_apply(series *s, int64_t diff)
{
    size_t n = s->n + 1 < s->max ? s->n + 1 : s->max;
    int64_t nd[10] = {0};
    nd[n] = diff;
    for (size_t k = n; k-- > 0;) nd[k] = gc_wrap_add(nd[k + 1], s->d[k]);
    memcpy(s->d, nd, sizeof nd);
    s->n = n;
    return nd[0];
}

/* ---- Outils de texte ---------------------------------------------------------------------- */
static bool is_boundary(ge_sv s, size_t i)
{
    if (i == 0 || i == s.n) return true;
    if (i > s.n) return false;
    return ((unsigned char)s.p[i] & 0xC0) != 0x80;
}

/* `s.get(a..b)`. */
static bool sv_get(ge_sv s, size_t a, size_t b, ge_sv *out)
{
    if (a > b || b > s.n || !is_boundary(s, a) || !is_boundary(s, b)) return false;
    *out = (ge_sv){s.p + a, b - a};
    return true;
}

/* `String::from_utf8_lossy` ajouté à d (3 octets au plus par octet lu). */
static void ds_lossy(ge_ds *d, const uint8_t *p, size_t n)
{
    if (d->oom || n == 0) return;
    size_t cap;
    if (ckd_mul(&cap, n, (size_t)3) || ckd_add(&cap, cap, (size_t)1)) {
        d->oom = true;
        return;
    }
    char *tmp = malloc(cap);
    if (!tmp) {
        d->oom = true;
        return;
    }
    size_t got = 0;
    if (gc_utf8_lossy(p, n, tmp, cap, &got) != GC_OK) {
        free(tmp);
        d->oom = true;
        return;
    }
    ge_ds_catn(d, tmp, got);
    free(tmp);
}

static bool sv_contains(ge_sv s, const char *lit)
{
    size_t m = strlen(lit);
    for (size_t i = 0; i + m <= s.n; i++)
        if (memcmp(s.p + i, lit, m) == 0) return true;
    return false;
}

/* `c as char` d'un octet (Latin-1) ajouté en UTF-8. */
static void ds_latin1(ge_ds *d, uint8_t c)
{
    if (c < 0x80) {
        ge_ds_ch(d, (char)c);
    } else {
        char b[2] = {(char)(0xC0 | (c >> 6)), (char)(0x80 | (c & 0x3F))};
        ge_ds_catn(d, b, 2);
    }
}

/* Ajoute un entier i64 (`{}`). */
static void ds_i64(ge_ds *d, int64_t v) { ge_ds_int(d, v, 0, false); }

/* `text_diff` en octets bruts (avant `from_utf8_lossy`). Rend la longueur sans espaces finales. */
static size_t text_diff(const uint8_t *nw, size_t nn, const uint8_t *old, size_t on, uint8_t *out)
{
    size_t n = nn > on ? nn : on;
    for (size_t i = 0; i < n; i++) {
        uint8_t a = i < nn ? nw[i] : ' ';
        uint8_t b = i < on ? old[i] : ' ';
        out[i] = a == b ? ' ' : (a == ' ' ? '&' : a);
    }
    while (n > 0 && out[n - 1] == ' ') n--;
    return n;
}

/* `text_apply`. */
static size_t text_apply(const uint8_t *diff, size_t dn, const uint8_t *old, size_t on, uint8_t *out)
{
    size_t n = dn > on ? dn : on;
    for (size_t i = 0; i < n; i++) {
        if (i < dn && diff[i] == '&')
            out[i] = ' ';
        else if (i >= dn || diff[i] == ' ')
            out[i] = i < on ? old[i] : ' ';
        else
            out[i] = diff[i];
    }
    return n;
}

static bool all_digits(ge_sv s)
{
    for (size_t i = 0; i < s.n; i++)
        if (s.p[i] < '0' || s.p[i] > '9') return false;
    return true;
}

/* `parse_fixed`. */
static int parse_fixed(ge_sv s, size_t decimals, size_t line, int64_t *out, ge_crx_error *err)
{
    ge_sv t = ge_sv_trim(s);
    ge_sv in = t, frac = {t.p + t.n, 0};
    for (size_t i = 0; i < t.n; i++)
        if (t.p[i] == '.') {
            in = (ge_sv){t.p, i};
            frac = (ge_sv){t.p + i + 1, t.n - i - 1};
            break;
        }
    if (frac.n > decimals || !all_digits(frac)) return fail_quoted(err, line, "valeur illisible ", t);
    bool neg = in.n > 0 && in.p[0] == '-';
    while (in.n > 0 && (in.p[0] == '-' || in.p[0] == '+')) {
        in.p++;
        in.n--;
    }
    if (!all_digits(in)) return fail_quoted(err, line, "valeur illisible ", t);
    char digits[64];
    size_t total;
    if (ckd_add(&total, in.n, decimals) || total >= sizeof digits) {
        /* plus de 19 chiffres significatifs possibles : zéros de tête ? on vérifie comme Rust */
        ge_ds d = {0};
        ge_ds_sv(&d, in);
        ge_ds_sv(&d, frac);
        ge_ds_rep(&d, '0', decimals - frac.n);
        if (d.oom) {
            ge_ds_free(&d);
            return GC_ERR_NOMEM;
        }
        int64_t v;
        bool ok = ge_parse_int((ge_sv){d.s, d.len}, INT64_MIN, INT64_MAX, &v);
        ge_ds_free(&d);
        if (!ok) return fail_quoted(err, line, "valeur hors limites ", t);
        *out = neg ? gc_wrap_sub(0, v) : v;
        return GC_OK;
    }
    size_t k = 0;
    memcpy(digits, in.p, in.n);
    k += in.n;
    memcpy(digits + k, frac.p, frac.n);
    k += frac.n;
    for (size_t i = frac.n; i < decimals; i++) digits[k++] = '0';
    int64_t v;
    if (!ge_parse_int((ge_sv){digits, k}, INT64_MIN, INT64_MAX, &v))
        return fail_quoted(err, line, "valeur hors limites ", t);
    *out = neg ? gc_wrap_sub(0, v) : v;
    return GC_OK;
}

/* `format_fixed(v, decimals, width)` ajouté à d. */
static void ds_fixed(ge_ds *d, int64_t v, uint32_t decimals, size_t width)
{
    uint64_t p = 1;
    for (uint32_t i = 0; i < decimals; i++) p *= 10;
    uint64_t a = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    char b[64];
    int k = snprintf(b, sizeof b, "%s%llu.%0*llu", v < 0 ? "-" : "", (unsigned long long)(a / p), (int)decimals,
                     (unsigned long long)(a % p));
    size_t n = k < 0 ? 0 : (size_t)k;
    if (n < width) ge_ds_rep(d, ' ', width - n);
    ge_ds_catn(d, b, n);
}

/* Lit `SYS / # / OBS TYPES` d'une ligne d'en-tête. */
static void obs_type_line(ge_sv l, size_t types[256], bool has[256])
{
    ge_sv x;
    if (!ge_sv_get_from(l, 60, &x) || !ge_sv_starts_with(x, "SYS / # / OBS TYPES")) return;
    uint8_t b0 = (uint8_t)l.p[0];
    if (b0 == ' ') return;
    ge_sv f;
    uint64_t n;
    if (sv_get(l, 3, 6, &f) && ge_parse_uint(ge_sv_trim(f), SIZE_MAX, &n)) {
        types[b0] = (size_t)n;
        has[b0] = true;
    }
}

static bool end_of_header(ge_sv l)
{
    ge_sv x;
    return ge_sv_get_from(l, 60, &x) && ge_sv_starts_with(x, "END OF HEADER");
}

/* ---- État d'un satellite ------------------------------------------------------------------ */
typedef struct {
    uint8_t id[3];
    size_t nt;
    series *vals;
    uint8_t *flags; /* 2 × nt */
    bool taken;
} sat_state;

static void sat_free(sat_state *s)
{
    free(s->vals);
    free(s->flags);
    s->vals = nullptr;
    s->flags = nullptr;
}

typedef struct {
    sat_state *v;
    size_t n, cap;
} sat_map;

static void map_free(sat_map *m)
{
    for (size_t i = 0; i < m->n; i++) sat_free(&m->v[i]);
    free(m->v);
    m->v = nullptr;
    m->n = m->cap = 0;
}

static int id_cmp(const void *a, const void *b)
{
    const sat_state *x = a, *y = b;
    int c = memcmp(x->id, y->id, 3);
    if (c) return c;
    /* même identifiant : ordre d'insertion (adresse dans le tableau d'origine) gardé par l'appelant */
    return 0;
}

/* `remove(&id)` sur une table triée : rend l'entrée (marquée prise) ou nullptr. */
static sat_state *map_take(sat_map *m, const uint8_t id[3])
{
    size_t lo = 0, hi = m->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = memcmp(m->v[mid].id, id, 3);
        if (c == 0) {
            if (m->v[mid].taken) return nullptr;
            m->v[mid].taken = true;
            return &m->v[mid];
        }
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return nullptr;
}

static bool map_push(sat_map *m, sat_state s)
{
    if (m->n == m->cap) {
        size_t nc = m->cap ? m->cap * 2 : 16;
        sat_state *q = realloc(m->v, nc * sizeof *q);
        if (!q) return false;
        m->v = q;
        m->cap = nc;
    }
    m->v[m->n++] = s;
    return true;
}

/* Fin d'époque : la nouvelle table remplace l'ancienne ; un identifiant en double garde sa
 * dernière insertion (`HashMap::insert`). */
static void map_finish(sat_map *old, sat_map *nw)
{
    map_free(old);
    /* tri stable par insertion : on trie (id, rang) */
    for (size_t i = 0; i < nw->n; i++) {
        /* garde la dernière occurrence : on marque les précédentes */
        nw->v[i].taken = false;
    }
    for (size_t i = 0; i < nw->n; i++)
        for (size_t j = i + 1; j < nw->n && !nw->v[i].taken; j++)
            if (memcmp(nw->v[i].id, nw->v[j].id, 3) == 0) nw->v[i].taken = true;
    size_t k = 0;
    for (size_t i = 0; i < nw->n; i++) {
        if (nw->v[i].taken)
            sat_free(&nw->v[i]);
        else
            nw->v[k++] = nw->v[i];
    }
    nw->n = k;
    if (k > 1) qsort(nw->v, k, sizeof *nw->v, id_cmp);
    *old = *nw;
    *nw = (sat_map){0};
}

/* Après une erreur en cours d'époque : les entrées prises sont retirées de l'ancienne table. */
static void map_drop_taken(sat_map *m)
{
    size_t k = 0;
    for (size_t i = 0; i < m->n; i++) {
        if (m->v[i].taken)
            sat_free(&m->v[i]);
        else
            m->v[k++] = m->v[i];
    }
    m->n = k;
}

/* ---- Compression -------------------------------------------------------------------------- */
typedef struct {
    char *p;
    size_t n;
} line_buf;

struct ge_crx_compressor {
    char *program, *date;
    size_t program_len, date_len;
    size_t line_no;
    bool started, in_header;
    size_t types[256];
    bool has_type[256];
    bool has_epoch;
    char *ep;
    size_t ep_len, ep_line, need;
    line_buf *body;
    size_t n_body, cap_body;
    size_t event_left;
    bool has_prev;
    uint8_t *prev;
    size_t prev_len;
    series clock;
    sat_map sats;
    ge_ds out;
};

static char *dup_bytes(const char *p, size_t n)
{
    char *q = malloc(n + 1);
    if (!q) return nullptr;
    if (n) memcpy(q, p, n);
    q[n] = 0;
    return q;
}

int ge_crx_compressor_new(const char *program, size_t program_len, const char *date, size_t date_len,
                          ge_crx_compressor **out)
{
    if (!out || (!program && program_len) || (!date && date_len)) return GC_ERR_NULL;
    *out = nullptr;
    ge_crx_compressor *c = calloc(1, sizeof *c);
    if (!c) return GC_ERR_NOMEM;
    c->program = dup_bytes(program, program_len);
    c->date = dup_bytes(date, date_len);
    if (!c->program || !c->date) {
        free(c->program);
        free(c->date);
        free(c);
        return GC_ERR_NOMEM;
    }
    c->program_len = program_len;
    c->date_len = date_len;
    c->in_header = true;
    *out = c;
    return GC_OK;
}

static void body_clear(ge_crx_compressor *c)
{
    for (size_t i = 0; i < c->n_body; i++) free(c->body[i].p);
    c->n_body = 0;
}

void ge_crx_compressor_free(ge_crx_compressor *c)
{
    if (!c) return;
    free(c->program);
    free(c->date);
    free(c->ep);
    body_clear(c);
    free(c->body);
    free(c->prev);
    map_free(&c->sats);
    ge_ds_free(&c->out);
    free(c);
}

static int take_out(ge_ds *d, ge_string *out)
{
    if (d->oom) {
        ge_ds_free(d);
        d->oom = false;
        return GC_ERR_NOMEM;
    }
    out->s = d->s;
    out->len = d->len;
    *d = (ge_ds){0};
    return GC_OK;
}

int ge_crx_compressor_take(ge_crx_compressor *c, ge_string *out)
{
    if (!c || !out) return GC_ERR_NULL;
    *out = (ge_string){0};
    return take_out(&c->out, out);
}

int ge_crx_compressor_finish(ge_crx_compressor *c, ge_string *out, ge_crx_error *err)
{
    if (!c || !out) return GC_ERR_NULL;
    *out = (ge_string){0};
    if (c->in_header) return fail(err, c->line_no, "pas de « END OF HEADER »");
    if (c->has_epoch || c->event_left > 0) return fail(err, c->line_no, "dernière époque tronquée");
    return take_out(&c->out, out);
}

static int epoch_out(ge_crx_compressor *c, ge_sv l, size_t ln, const line_buf *body, size_t n, ge_crx_error *err)
{
    /* texte de l'époque : 41 premiers octets puis les identifiants */
    size_t tl;
    if (ckd_mul(&tl, n, (size_t)3) || ckd_add(&tl, tl, (size_t)41)) return GC_ERR_NOMEM;
    uint8_t *text = malloc(tl);
    if (!text) return GC_ERR_NOMEM;
    size_t k0 = l.n < 41 ? l.n : 41;
    memcpy(text, l.p, k0);
    memset(text + k0, ' ', 41 - k0);
    for (size_t i = 0; i < n; i++) {
        if (body[i].n < 3) {
            free(text);
            return fail(err, ln, "ligne de satellite trop courte");
        }
        memcpy(text + 41 + 3 * i, body[i].p, 3);
    }
    if (!c->has_prev) {
        size_t from = c->out.len;
        ds_lossy(&c->out, text, tl);
        ge_ds_trim_end_from(&c->out, from);
        map_free(&c->sats);
        c->clock.has = false;
    } else {
        size_t m = tl > c->prev_len ? tl : c->prev_len;
        uint8_t *d = malloc(m ? m : 1);
        if (!d) {
            free(text);
            return GC_ERR_NOMEM;
        }
        size_t dn = text_diff(text, tl, c->prev, c->prev_len, d);
        ds_lossy(&c->out, d, dn);
        free(d);
    }
    ge_ds_ch(&c->out, '\n');
    free(c->prev);
    c->prev = text;
    c->prev_len = tl;
    c->has_prev = true;
    /* horloge du récepteur */
    ge_sv clk;
    bool has_clk = ge_sv_get_from(l, 41, &clk);
    if (has_clk) {
        clk = ge_sv_trim((ge_sv){l.p + 41, l.n - 41});
        has_clk = clk.n > 0;
    }
    if (has_clk) {
        int64_t v;
        int rc = parse_fixed(clk, 12, ln, &v, err);
        if (rc != GC_OK) return rc;
        if (c->clock.has) {
            ds_i64(&c->out, series_push(&c->clock, v));
        } else {
            ge_ds_ch(&c->out, '0' + ORDER);
            ge_ds_ch(&c->out, '&');
            ds_i64(&c->out, v);
            c->clock = series_start(v, ORDER);
        }
    } else {
        c->clock.has = false;
    }
    ge_ds_ch(&c->out, '\n');
    sat_map next = {0};
    int rc = GC_OK;
    ge_ds line = {0};
    for (size_t k = 0; k < n && rc == GC_OK; k++) {
        ge_sv s = {body[k].p, body[k].n};
        const uint8_t *b = (const uint8_t *)s.p;
        uint8_t id[3] = {b[0], b[1], b[2]};
        if (!c->has_type[b[0]]) {
            rc = fail(err, ln + 1 + k, "système absent de l'en-tête");
            break;
        }
        size_t nt = c->types[b[0]];
        sat_state *st = map_take(&c->sats, id);
        bool fresh = st == nullptr;
        sat_state ns = {.id = {id[0], id[1], id[2]}, .nt = nt};
        size_t two;
        if (ckd_mul(&two, nt, (size_t)2)) {
            rc = GC_ERR_NOMEM;
            break;
        }
        ns.vals = calloc(nt ? nt : 1, sizeof *ns.vals);
        ns.flags = malloc(two ? two : 1);
        if (!ns.vals || !ns.flags) {
            sat_free(&ns);
            rc = GC_ERR_NOMEM;
            break;
        }
        line.len = 0;
        if (line.s) line.s[0] = 0;
        for (size_t t = 0; t < nt; t++) {
            size_t at = 3 + 16 * t;
            size_t end = at + 14 < s.n ? at + 14 : s.n;
            ge_sv f = {"", 0};
            if (!sv_get(s, at, end, &f)) f = (ge_sv){"", 0};
            series prev = {0};
            if (st && t < st->nt && st->vals[t].has) {
                prev = st->vals[t];
                st->vals[t].has = false;
            }
            if (t > 0) ge_ds_ch(&line, ' ');
            if (ge_sv_trim(f).n == 0) {
                ns.vals[t].has = false;
            } else {
                int64_t v;
                rc = parse_fixed(f, 3, ln + 1 + k, &v, err);
                if (rc != GC_OK) break;
                if (prev.has) {
                    ds_i64(&line, series_push(&prev, v));
                    ns.vals[t] = prev;
                } else {
                    ge_ds_ch(&line, '0' + ORDER);
                    ge_ds_ch(&line, '&');
                    ds_i64(&line, v);
                    ns.vals[t] = series_start(v, ORDER);
                }
            }
            ns.flags[2 * t] = at + 14 < s.n ? b[at + 14] : ' ';
            ns.flags[2 * t + 1] = at + 15 < s.n ? b[at + 15] : ' ';
        }
        if (rc != GC_OK) {
            sat_free(&ns);
            break;
        }
        /* indicateurs */
        ge_ds fd = {0};
        if (fresh) {
            for (size_t i = 0; i < two; i++) ds_latin1(&fd, ns.flags[i] == ' ' ? '&' : ns.flags[i]);
        } else {
            size_t m = two > st->nt * 2 ? two : st->nt * 2;
            uint8_t *d = malloc(m ? m : 1);
            if (!d) {
                sat_free(&ns);
                rc = GC_ERR_NOMEM;
                break;
            }
            size_t dn = text_diff(ns.flags, two, st->flags, st->nt * 2, d);
            ds_lossy(&fd, d, dn);
            free(d);
        }
        if (fd.len > 0) {
            ge_ds_ch(&line, ' ');
            ge_ds_catn(&line, fd.s, fd.len);
        }
        bool oom = fd.oom || line.oom;
        ge_ds_free(&fd);
        if (oom) {
            sat_free(&ns);
            rc = GC_ERR_NOMEM;
            break;
        }
        ge_sv tr = ge_sv_trim_end((ge_sv){line.s ? line.s : "", line.len});
        ge_ds_sv(&c->out, tr);
        ge_ds_ch(&c->out, '\n');
        if (!map_push(&next, ns)) {
            sat_free(&ns);
            rc = GC_ERR_NOMEM;
            break;
        }
    }
    ge_ds_free(&line);
    if (rc != GC_OK) {
        map_free(&next);
        map_drop_taken(&c->sats);
        return rc;
    }
    map_finish(&c->sats, &next);
    return c->out.oom ? GC_ERR_NOMEM : GC_OK;
}

int ge_crx_compressor_push_line(ge_crx_compressor *c, const char *raw, size_t rn, ge_crx_error *err)
{
    if (!c || (!raw && rn)) return GC_ERR_NULL;
    c->line_no++;
    size_t ln = c->line_no;
    ge_sv l = ge_sv_trim_end((ge_sv){raw ? raw : "", rn});
    if (!c->started) {
        ge_sv v;
        double version = 0.0;
        if (!sv_get(l, 0, 9, &v) || !ge_parse_f64(ge_sv_trim(v), &version)) version = 0.0;
        if (!(version >= 3.0 && version < 5.0) || l.n < 21 || l.p[20] != 'O')
            return fail(err, ln, "RINEX d'observations 3.x ou 4.x attendu");
        c->started = true;
        ge_ds_pad(&c->out, ge_sv_cstr("3.0"), 20, false, SIZE_MAX);
        ge_ds_pad(&c->out, ge_sv_cstr("COMPACT RINEX FORMAT"), 40, false, SIZE_MAX);
        ge_ds_pad(&c->out, ge_sv_cstr("CRINEX VERS   / TYPE"), 20, false, SIZE_MAX);
        ge_ds_ch(&c->out, '\n');
        ge_ds_pad(&c->out, (ge_sv){c->program, c->program_len}, 40, false, 40);
        ge_ds_pad(&c->out, (ge_sv){c->date, c->date_len}, 20, false, 20);
        ge_ds_cat(&c->out, "CRINEX PROG / DATE\n");
    }
    if (c->in_header) {
        obs_type_line(l, c->types, c->has_type);
        if (end_of_header(l)) c->in_header = false;
        ge_ds_sv(&c->out, l);
        ge_ds_ch(&c->out, '\n');
        return c->out.oom ? GC_ERR_NOMEM : GC_OK;
    }
    if (c->event_left > 0) {
        ge_ds_sv(&c->out, l);
        ge_ds_ch(&c->out, '\n');
        c->event_left--;
        return c->out.oom ? GC_ERR_NOMEM : GC_OK;
    }
    if (c->has_epoch) {
        if (c->n_body == c->cap_body) {
            size_t nc = c->cap_body ? c->cap_body * 2 : 16;
            line_buf *q = realloc(c->body, nc * sizeof *q);
            if (!q) return GC_ERR_NOMEM;
            c->body = q;
            c->cap_body = nc;
        }
        char *p = dup_bytes(l.p, l.n);
        if (!p) return GC_ERR_NOMEM;
        c->body[c->n_body++] = (line_buf){p, l.n};
        if (c->n_body == c->need) {
            c->has_epoch = false;
            char *ep = c->ep;
            size_t ep_len = c->ep_len, eln = c->ep_line, nb = c->n_body;
            line_buf *body = c->body;
            c->ep = nullptr;
            c->body = nullptr;
            c->n_body = c->cap_body = 0;
            int rc = epoch_out(c, (ge_sv){ep, ep_len}, eln, body, nb, err);
            for (size_t i = 0; i < nb; i++) free(body[i].p);
            free(body);
            free(ep);
            return rc;
        }
        return GC_OK;
    }
    if (l.n == 0) return GC_OK;
    if (l.p[0] != '>' || l.n < 35) return fail(err, ln, "ligne d'époque attendue");
    uint8_t flag = (uint8_t)l.p[31];
    ge_sv f;
    uint64_t n;
    if (!sv_get(l, 32, 35, &f) || !ge_parse_uint(ge_sv_trim(f), SIZE_MAX, &n))
        return fail(err, ln, "nombre de satellites illisible");
    if (flag >= '2' && flag <= '6') {
        ge_ds_sv(&c->out, l);
        ge_ds_ch(&c->out, '\n');
        c->event_left = (size_t)n;
        free(c->prev);
        c->prev = nullptr;
        c->prev_len = 0;
        c->has_prev = false;
        return c->out.oom ? GC_ERR_NOMEM : GC_OK;
    }
    if (flag != '0' && flag != '1') return fail(err, ln, "indicateur d'époque inconnu");
    if (n == 0) return epoch_out(c, l, ln, nullptr, 0, err);
    free(c->ep);
    c->ep = dup_bytes(l.p, l.n);
    if (!c->ep) return GC_ERR_NOMEM;
    c->ep_len = l.n;
    c->ep_line = ln;
    c->need = (size_t)n;
    c->has_epoch = true;
    body_clear(c);
    return GC_OK;
}

int ge_crx_compress(const char *rnx, size_t n, const char *program, size_t program_len, const char *date,
                    size_t date_len, ge_string *out, ge_crx_error *err)
{
    if ((!rnx && n) || !out) return GC_ERR_NULL;
    *out = (ge_string){0};
    ge_crx_compressor *c;
    int rc = ge_crx_compressor_new(program, program_len, date, date_len, &c);
    if (rc != GC_OK) return rc;
    ge_lines it;
    ge_lines_init(&it, rnx ? rnx : "", n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        rc = ge_crx_compressor_push_line(c, l.p, l.n, err);
        if (rc != GC_OK) {
            ge_crx_compressor_free(c);
            return rc;
        }
    }
    rc = ge_crx_compressor_finish(c, out, err);
    ge_crx_compressor_free(c);
    return rc;
}

/* ---- Écrivain ----------------------------------------------------------------------------- */
struct ge_crx_writer {
    ge_crx_sink sink;
    void *ctx;
    ge_crx_compressor *c;
    ge_ds pending;
};

int ge_crx_writer_new(ge_crx_sink sink, void *ctx, const char *program, size_t program_len, const char *date,
                      size_t date_len, ge_crx_writer **out)
{
    if (!sink || !out) return GC_ERR_NULL;
    *out = nullptr;
    ge_crx_writer *w = calloc(1, sizeof *w);
    if (!w) return GC_ERR_NOMEM;
    int rc = ge_crx_compressor_new(program, program_len, date, date_len, &w->c);
    if (rc != GC_OK) {
        free(w);
        return rc;
    }
    w->sink = sink;
    w->ctx = ctx;
    *out = w;
    return GC_OK;
}

void ge_crx_writer_free(ge_crx_writer *w)
{
    if (!w) return;
    ge_crx_compressor_free(w->c);
    ge_ds_free(&w->pending);
    free(w);
}

/* `push_line(&String::from_utf8_lossy(pending))`, pending vidé. */
static int push_pending(ge_crx_writer *w, ge_crx_error *err)
{
    ge_ds l = {0};
    ds_lossy(&l, (const uint8_t *)(w->pending.s ? w->pending.s : ""), w->pending.len);
    w->pending.len = 0;
    if (w->pending.s) w->pending.s[0] = 0;
    if (l.oom) {
        ge_ds_free(&l);
        return GC_ERR_NOMEM;
    }
    int rc = ge_crx_compressor_push_line(w->c, l.s ? l.s : "", l.len, err);
    ge_ds_free(&l);
    return rc;
}

static int flush_out(ge_crx_writer *w)
{
    ge_string s;
    int rc = ge_crx_compressor_take(w->c, &s);
    if (rc != GC_OK) return rc;
    if (s.len) rc = w->sink(w->ctx, s.s, s.len) == 0 ? GC_OK : GC_ERR_ARG;
    ge_string_free(&s);
    return rc;
}

int ge_crx_writer_write(ge_crx_writer *w, const void *buf, size_t n, ge_crx_error *err)
{
    if (!w || (!buf && n)) return GC_ERR_NULL;
    const char *b = buf;
    size_t start = 0;
    for (size_t i = 0; i < n; i++) {
        if (b[i] == '\n') {
            ge_ds_catn(&w->pending, b + start, i - start);
            if (w->pending.oom) return GC_ERR_NOMEM;
            int rc = push_pending(w, err);
            if (rc != GC_OK) return rc;
            start = i + 1;
        }
    }
    ge_ds_catn(&w->pending, b + start, n - start);
    if (w->pending.oom) return GC_ERR_NOMEM;
    return flush_out(w);
}

int ge_crx_writer_finish(ge_crx_writer *w, ge_crx_error *err)
{
    if (!w) return GC_ERR_NULL;
    if (w->pending.len > 0) {
        int rc = push_pending(w, err);
        if (rc != GC_OK) return rc;
    }
    ge_string rest;
    int rc = ge_crx_compressor_finish(w->c, &rest, err);
    if (rc != GC_OK) return rc;
    if (rest.len) rc = w->sink(w->ctx, rest.s, rest.len) == 0 ? GC_OK : GC_ERR_ARG;
    ge_string_free(&rest);
    return rc;
}

/* ---- Décompression ------------------------------------------------------------------------ */
typedef struct {
    ge_ds out;
    size_t limit;
} dout;

static int out_line(dout *o, ge_sv v, size_t number, ge_crx_error *err)
{
    size_t need = o->out.len;
    if (ckd_add(&need, need, v.n)) need = SIZE_MAX;
    if (need != SIZE_MAX && ckd_add(&need, need, (size_t)1)) need = SIZE_MAX;
    if (need > o->limit) return fail(err, number, "décompression CRINEX : limite de sortie dépassée");
    ge_ds_sv(&o->out, v);
    ge_ds_ch(&o->out, '\n');
    return o->out.oom ? GC_ERR_NOMEM : GC_OK;
}

typedef struct {
    ge_sv *v;
    size_t n, cap;
} sv_vec;

int ge_crx_decompress(const char *crx, size_t n, ge_string *out, ge_crx_error *err)
{
    return ge_crx_decompress_limited(crx, n, SIZE_MAX, out, err);
}

/* `trim` puis `parse::<usize>` du texte lossy d'octets. */
static bool parse_usize_lossy(const uint8_t *p, size_t n, uint64_t *v, bool *oom)
{
    ge_ds d = {0};
    ds_lossy(&d, p, n);
    if (d.oom) {
        ge_ds_free(&d);
        *oom = true;
        return false;
    }
    bool ok = ge_parse_uint(ge_sv_trim((ge_sv){d.s ? d.s : "", d.len}), SIZE_MAX, v);
    ge_ds_free(&d);
    return ok;
}

static int decompress_body(const sv_vec *lines, size_t eoh, dout *o, ge_crx_error *err)
{
    size_t types[256] = {0};
    bool has[256] = {false};
    for (size_t i = 2; i < eoh; i++) obs_type_line(lines->v[i], types, has);
    int rc;
    for (size_t i = 2; i <= eoh; i++)
        if ((rc = out_line(o, lines->v[i], 0, err)) != GC_OK) return rc;
    uint8_t *text = nullptr;
    size_t text_len = 0;
    bool has_text = false;
    series clock = {0};
    sat_map sats = {0}, next = {0};
    uint8_t *t = nullptr, *flags = nullptr, *idsb = nullptr;
    ge_ds epoch = {0}, rec = {0};
    size_t i = eoh + 1;
    rc = GC_OK;
    while (i < lines->n && rc == GC_OK) {
        ge_sv l = lines->v[i];
        size_t ln = i + 1;
        i++;
        if (l.n > 0 && l.p[0] == '&') continue;
        bool full = l.n > 0 && l.p[0] == '>';
        if (full && l.n >= 35 && l.p[31] >= '2' && l.p[31] <= '6') {
            ge_sv f;
            uint64_t ne;
            if (!sv_get(l, 32, 35, &f) || !ge_parse_uint(ge_sv_trim(f), SIZE_MAX, &ne)) {
                rc = fail(err, ln, "nombre de lignes de l'événement illisible");
                break;
            }
            if ((rc = out_line(o, l, ln, err)) != GC_OK) break;
            for (uint64_t q = 0; q < ne; q++) {
                if (i >= lines->n) {
                    rc = fail(err, i + 1, "événement tronqué");
                    break;
                }
                if ((rc = out_line(o, lines->v[i], i + 1, err)) != GC_OK) break;
                i++;
            }
            if (rc != GC_OK) break;
            has_text = false;
            continue;
        }
        size_t tn;
        free(t);
        t = nullptr;
        if (full) {
            map_free(&sats);
            clock.has = false;
            t = malloc(l.n ? l.n : 1);
            if (!t) {
                rc = GC_ERR_NOMEM;
                break;
            }
            memcpy(t, l.p, l.n);
            tn = l.n;
        } else {
            if (!has_text) {
                rc = fail(err, ln, "époque différentielle sans époque de départ");
                break;
            }
            size_t m = l.n > text_len ? l.n : text_len;
            t = malloc(m ? m : 1);
            if (!t) {
                rc = GC_ERR_NOMEM;
                break;
            }
            tn = text_apply((const uint8_t *)l.p, l.n, text, text_len, t);
        }
        if (tn < 35) {
            rc = fail(err, ln, "ligne d'époque trop courte");
            break;
        }
        uint64_t nsat;
        bool oom = false;
        if (!parse_usize_lossy(t + 32, 3, &nsat, &oom)) {
            rc = oom ? GC_ERR_NOMEM : fail(err, ln, "nombre de satellites illisible");
            break;
        }
        /* identifiants */
        size_t nb;
        if (ckd_mul(&nb, (size_t)nsat, (size_t)3)) {
            rc = GC_ERR_NOMEM;
            break;
        }
        free(idsb);
        idsb = malloc(nb ? nb : 1);
        if (!idsb) {
            rc = GC_ERR_NOMEM;
            break;
        }
        for (size_t k = 0; k < nsat; k++)
            for (size_t j = 0; j < 3; j++) {
                size_t at = 41 + 3 * k + j;
                idsb[3 * k + j] = at < tn ? t[at] : ' ';
            }
        /* horloge */
        if (i >= lines->n) {
            rc = fail(err, ln + 1, "ligne d'horloge absente");
            break;
        }
        ge_sv cl = lines->v[i];
        i++;
        bool has_clk = false;
        int64_t clk = 0;
        if (ge_sv_trim(cl).n == 0) {
            clock.has = false;
        } else {
            size_t amp = cl.n;
            for (size_t q = 0; q < cl.n; q++)
                if (cl.p[q] == '&') {
                    amp = q;
                    break;
                }
            if (amp < cl.n) {
                uint64_t m;
                if (!ge_parse_uint((ge_sv){cl.p, amp}, SIZE_MAX, &m)) {
                    rc = fail(err, ln + 1, "ordre illisible");
                    break;
                }
                if (!ge_parse_int(ge_sv_trim((ge_sv){cl.p + amp + 1, cl.n - amp - 1}), INT64_MIN, INT64_MAX, &clk)) {
                    rc = fail(err, ln + 1, "horloge illisible");
                    break;
                }
                clock = series_start(clk, m < 1 ? 1 : (m > 9 ? 9 : (size_t)m));
                has_clk = true;
            } else {
                int64_t d;
                if (!ge_parse_int(ge_sv_trim(cl), INT64_MIN, INT64_MAX, &d)) {
                    rc = fail(err, ln + 1, "horloge illisible");
                    break;
                }
                if (!clock.has) {
                    rc = fail(err, ln + 1, "différence d'horloge sans départ");
                    break;
                }
                clk = series_apply(&clock, d);
                has_clk = true;
            }
        }
        epoch.len = 0;
        ds_lossy(&epoch, t, tn < 41 ? tn : 41);
        ge_ds_trim_end_from(&epoch, 0);
        if (has_clk) {
            size_t ch = ge_sv_chars((ge_sv){epoch.s ? epoch.s : "", epoch.len});
            if (ch < 41) ge_ds_rep(&epoch, ' ', 41 - ch);
            ds_fixed(&epoch, clk, 12, 15);
        }
        if (epoch.oom) {
            rc = GC_ERR_NOMEM;
            break;
        }
        if ((rc = out_line(o, (ge_sv){epoch.s ? epoch.s : "", epoch.len}, ln, err)) != GC_OK) break;
        /* satellites */
        for (size_t k = 0; k < nsat && rc == GC_OK; k++) {
            const uint8_t *id = idsb + 3 * k;
            if (i >= lines->n) {
                rc = fail(err, i + 1, "ligne de satellite absente");
                break;
            }
            ge_sv dl = lines->v[i];
            size_t dn = i + 1;
            i++;
            if (!has[id[0]]) {
                rc = fail(err, dn, "système absent de l'en-tête");
                break;
            }
            size_t nt = types[id[0]];
            sat_state *st = map_take(&sats, id);
            size_t two;
            if (ckd_mul(&two, nt, (size_t)2)) {
                rc = GC_ERR_NOMEM;
                break;
            }
            /* champs : les nt premières espaces */
            ge_sv rest = dl;
            ge_sv *fields = malloc((nt ? nt : 1) * sizeof *fields);
            if (!fields) {
                rc = GC_ERR_NOMEM;
                break;
            }
            for (size_t q = 0; q < nt; q++) {
                size_t p = rest.n;
                for (size_t z = 0; z < rest.n; z++)
                    if (rest.p[z] == ' ') {
                        p = z;
                        break;
                    }
                if (p < rest.n) {
                    fields[q] = (ge_sv){rest.p, p};
                    rest = (ge_sv){rest.p + p + 1, rest.n - p - 1};
                } else {
                    fields[q] = rest;
                    rest = (ge_sv){rest.p + rest.n, 0};
                }
            }
            /* indicateurs */
            size_t on = st ? st->nt * 2 : two;
            size_t m = rest.n > on ? rest.n : on;
            if (m < two) m = two;
            free(flags);
            flags = malloc(m ? m : 1);
            uint8_t *oldf = st ? nullptr : malloc(two ? two : 1);
            if (!flags || (!st && !oldf)) {
                free(oldf);
                free(fields);
                rc = GC_ERR_NOMEM;
                break;
            }
            if (!st) memset(oldf, ' ', two);
            size_t fl = text_apply((const uint8_t *)rest.p, rest.n, st ? st->flags : oldf, on, flags);
            free(oldf);
            for (size_t q = fl; q < two; q++) flags[q] = ' ';
            sat_state ns = {.id = {id[0], id[1], id[2]}, .nt = nt};
            ns.vals = calloc(nt ? nt : 1, sizeof *ns.vals);
            ns.flags = malloc(two ? two : 1);
            if (!ns.vals || !ns.flags) {
                sat_free(&ns);
                free(fields);
                rc = GC_ERR_NOMEM;
                break;
            }
            memcpy(ns.flags, flags, two);
            rec.len = 0;
            ds_lossy(&rec, id, 3);
            for (size_t q = 0; q < nt; q++) {
                ge_sv f = fields[q];
                series prev = {0};
                if (st && q < st->nt && st->vals[q].has) {
                    prev = st->vals[q];
                    st->vals[q].has = false;
                }
                bool hv = false;
                int64_t v = 0;
                if (f.n == 0) {
                    ns.vals[q].has = false;
                } else {
                    size_t amp = f.n;
                    for (size_t z = 0; z < f.n; z++)
                        if (f.p[z] == '&') {
                            amp = z;
                            break;
                        }
                    if (amp < f.n) {
                        uint64_t mo;
                        if (!ge_parse_uint((ge_sv){f.p, amp}, SIZE_MAX, &mo)) {
                            rc = fail(err, dn, "ordre illisible");
                            break;
                        }
                        if (!ge_parse_int((ge_sv){f.p + amp + 1, f.n - amp - 1}, INT64_MIN, INT64_MAX, &v)) {
                            rc = fail_quoted(err, dn, "valeur illisible ", f);
                            break;
                        }
                        ns.vals[q] = series_start(v, mo < 1 ? 1 : (mo > 9 ? 9 : (size_t)mo));
                    } else {
                        int64_t d;
                        if (!ge_parse_int(f, INT64_MIN, INT64_MAX, &d)) {
                            rc = fail_quoted(err, dn, "valeur illisible ", f);
                            break;
                        }
                        if (!prev.has) {
                            rc = fail(err, dn, "différence sans départ de série");
                            break;
                        }
                        v = series_apply(&prev, d);
                        ns.vals[q] = prev;
                    }
                    hv = true;
                }
                if (hv)
                    ds_fixed(&rec, v, 3, 14);
                else
                    ge_ds_rep(&rec, ' ', 14);
                ds_latin1(&rec, flags[2 * q]);
                ds_latin1(&rec, flags[2 * q + 1]);
            }
            free(fields);
            if (rc != GC_OK) {
                sat_free(&ns);
                break;
            }
            if (rec.oom) {
                sat_free(&ns);
                rc = GC_ERR_NOMEM;
                break;
            }
            ge_sv tr = ge_sv_trim_end((ge_sv){rec.s ? rec.s : "", rec.len});
            if ((rc = out_line(o, tr, dn, err)) != GC_OK) {
                sat_free(&ns);
                break;
            }
            if (!map_push(&next, ns)) {
                sat_free(&ns);
                rc = GC_ERR_NOMEM;
                break;
            }
        }
        if (rc != GC_OK) break;
        map_finish(&sats, &next);
        free(text);
        text = t;
        text_len = tn;
        t = nullptr;
        has_text = true;
    }
    free(t);
    free(text);
    free(flags);
    free(idsb);
    map_free(&sats);
    map_free(&next);
    ge_ds_free(&epoch);
    ge_ds_free(&rec);
    return rc;
}

int ge_crx_decompress_limited(const char *crx, size_t n, size_t limit, ge_string *out, ge_crx_error *err)
{
    if ((!crx && n) || !out) return GC_ERR_NULL;
    *out = (ge_string){0};
    sv_vec lines = {0};
    ge_lines it;
    ge_lines_init(&it, crx ? crx : "", n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        if (lines.n == lines.cap) {
            size_t nc = lines.cap ? lines.cap * 2 : 64;
            ge_sv *q = realloc(lines.v, nc * sizeof *q);
            if (!q) {
                free(lines.v);
                return GC_ERR_NOMEM;
            }
            lines.v = q;
            lines.cap = nc;
        }
        lines.v[lines.n++] = l;
    }
    int rc;
    ge_sv x;
    if (lines.n < 3 || !ge_sv_starts_with(lines.v[0], "3.0") ||
        !sv_contains(lines.v[0], "CRINEX VERS")) {
        rc = fail(err, 1, "CRINEX 3.0 attendu");
        free(lines.v);
        return rc;
    }
    size_t eoh = SIZE_MAX;
    for (size_t i = 0; i < lines.n; i++)
        if (ge_sv_get_from(lines.v[i], 60, &x) && ge_sv_starts_with(x, "END OF HEADER")) {
            eoh = i;
            break;
        }
    if (eoh == SIZE_MAX) {
        rc = fail(err, 0, "pas de « END OF HEADER »");
        free(lines.v);
        return rc;
    }
    if (eoh < 2) {
        rc = fail(err, eoh + 1, "« END OF HEADER » dans l'en-tête CRINEX");
        free(lines.v);
        return rc;
    }
    dout o = {.limit = limit};
    rc = decompress_body(&lines, eoh, &o, err);
    free(lines.v);
    if (rc != GC_OK) {
        ge_ds_free(&o.out);
        return rc;
    }
    return take_out(&o.out, out);
}
