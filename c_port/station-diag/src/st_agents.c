/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/agents.rs (et agents/coordinate.rs, observation.rs). Voir st_agents.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_agents.h"
#include "station/st_hub_avis.h"

#include <math.h>
#include <stdarg.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "station/st_notify.h"
#include "station/st_system.h"
#include "sd_util.h"
#include "../../station/src/st_util.h"

#define SHORT_KEEP_MS (INT64_C(3) * 3600000)
#define SLOW_KEEP_MS (INT64_C(24) * 3600000)
#define SLOW_EVERY_MS INT64_C(300000)
#define RAISE_AFTER 2u
#define RESOLVE_AFTER 3u
#define EVENTS_MAX 200
#define ABSENT_LONG_MS (INT64_C(6) * 3600000)
#define POSITION_OFFSET_M 0.30

static int level_rank(const char *l)
{
    return !strcmp(l, "critical") ? 3 : !strcmp(l, "warning") ? 2 : !strcmp(l, "info") ? 1 : 0;
}

static void fx(ge_ds *d, double v, int prec) { ge_ds_fixed(d, v, 0, prec); }

/* `format!` de la forme « …{x:.p}… » : chaque « %.Nf » de fmt est rendu à la Rust. */
static char *fmt(const char *f, ...)
{
    ge_ds d = {0};
    va_list ap;
    va_start(ap, f);
    for (const char *p = f; *p; p++) {
        if (p[0] == '%' && p[1] == '.' && p[2] >= '0' && p[2] <= '9' && p[3] == 'f') {
            fx(&d, va_arg(ap, double), p[2] - '0');
            p += 3;
        } else if (p[0] == '%' && p[1] == 's') {
            ge_ds_cat(&d, va_arg(ap, const char *));
            p++;
        } else if (p[0] == '%' && p[1] == 'I') {
            st_ds_i(&d, va_arg(ap, long long));
            p++;
        } else if (p[0] == '%' && p[1] == 'U') {
            st_ds_u(&d, va_arg(ap, unsigned long long));
            p++;
        } else if (p[0] == '%' && p[1] == '%') {
            ge_ds_ch(&d, '%');
            p++;
        } else {
            ge_ds_ch(&d, *p);
        }
    }
    va_end(ap);
    return st_ds_take(&d);
}

/* ---- family_of, notified, noms ------------------------------------------------------------ */
void st_ag_family_of(ge_ds *d, const char *c)
{
    const char *colon = strchr(c, ':');
    size_t hn = colon ? (size_t)(colon - c) : strlen(c);
    char head[128];
    if (hn >= sizeof head) hn = sizeof head - 1;
    memcpy(head, c, hn);
    head[hn] = 0;
    static const struct {
        const char *h, *fam;
    } T[] = {{"signal.sats_low", "signal.sats"},
             {"signal.sats_drop", "signal.sats"},
             {"signal.cn0_low", "signal.cn0"},
             {"signal.cn0_drop", "signal.cn0"},
             {"diag.antenna", "signal.cn0"},
             {"diag.antenna_group", "signal.cn0"},
             {"signal.band_drop", "signal.band"},
             {"diag.interference", "signal.band"},
             {"signal.sys_missing", "signal.sys"},
             {"diag.constellation", "signal.sys"},
             {"flux.caster_auth", "flux.caster_refused"},
             {"flux.caster_mount", "flux.caster_refused"},
             {"flux.caster_mount_taken", "flux.caster_refused"},
             {"flux.caster_unreachable", "flux.caster"},
             {"flux.dns", "flux.caster"},
             {"diag.casters", "flux.caster"},
             {"diag.internet", "flux.internet"},
             {"flux.receiver_silent", "flux.receiver"},
             {"flux.input_down", "flux.receiver"},
             {"flux.input_flapping", "flux.receiver"},
             {"diag.receiver_down", "flux.receiver"},
             {"diag.receiver_silent", "flux.receiver"},
             {"diag.receiver_flapping", "flux.receiver"},
             {"flux.latency", "flux.latency"},
             {"diag.latency", "flux.latency"},
             {"materiel.undervoltage", "materiel.power"},
             {"materiel.undervoltage_past", "materiel.power"},
             {"materiel.throttled", "materiel.power"},
             {"diag.power", "materiel.power"},
             {"materiel.temp_rising", "materiel.temp"},
             {"diag.heat", "materiel.temp"},
             {"materiel.disk_forecast", "materiel.disk"},
             {"diag.disk", "materiel.disk"},
             {"position.autonomous_offset", "position"},
             {"position.receiver_offset", "position"},
             {"position.fix_changed", "position"},
             {"position.hub_moved", "position"},
             {"diag.position", "position"}};
    const char *fam = head;
    for (size_t k = 0; k < sizeof T / sizeof T[0]; k++)
        if (!strcmp(T[k].h, head)) fam = T[k].fam;
    ge_ds_cat(d, fam);
    if (colon && (!strcmp(fam, "signal.sys") || !strcmp(fam, "signal.band"))) {
        ge_ds_ch(d, ':');
        ge_ds_cat(d, colon + 1);
    }
}

bool st_ag_notified(const char *c)
{
    static const char *const N[] = {"flux.caster_auth", "flux.caster_mount", "flux.caster_mount_taken",
                                    "diag.clock",       "diag.position",     "diag.power_past",
                                    "diag.receiver_down", "diag.receiver_silent", "diag.cpu",
                                    "diag.records"};
    for (size_t k = 0; k < sizeof N / sizeof N[0]; k++)
        if (!strcmp(N[k], c)) return false;
    /* Place des enregistrements, contrôle de position, réglages refusés, mises à jour suspendues : la
     * surveillance les envoie déjà. */
    return strncmp(c, "place.", 6) != 0 && strncmp(c, "pilier.", 7) != 0 && strcmp(c, "config.refusee") != 0 && strcmp(c, "maj.suspendue") != 0;
}

const char *st_ag_band_name(const char *b)
{
    return !strcmp(b, "1") ? "L1/E1/B1" : !strcmp(b, "2") ? "L2/B1-2" : !strcmp(b, "5") ? "L5/E5a"
           : !strcmp(b, "6") ? "E6/B3/L6" : !strcmp(b, "7") ? "E5b/B2b" : !strcmp(b, "8") ? "E5ab" : "autre bande";
}

const char *st_ag_sys_name(const char *s)
{
    return !strcmp(s, "G") ? "GPS" : !strcmp(s, "R") ? "GLONASS" : !strcmp(s, "E") ? "Galileo"
           : !strcmp(s, "C") ? "BeiDou" : !strcmp(s, "J") ? "QZSS" : !strcmp(s, "S") ? "SBAS"
           : !strcmp(s, "I") ? "NavIC" : "constellation inconnue";
}

/* Conversions saturantes de Rust (`as`). */
static int64_t f2i(double v)
{
    if (isnan(v)) return 0;
    if (v >= 9223372036854775807.0) return INT64_MAX;
    if (v <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)v;
}

static size_t f2u(double v)
{
    if (isnan(v) || v <= 0) return 0;
    if (v >= 18446744073709551615.0) return SIZE_MAX;
    return (size_t)v;
}

void st_ag_sidereal(int64_t t_ms, int64_t *day, size_t *slot)
{
    double s = (double)t_ms / 1000.0;
    double d = floor(s / ST_AG_SIDEREAL_DAY_S);
    double frac = s - d * ST_AG_SIDEREAL_DAY_S;
    size_t k = f2u(floor((frac / ST_AG_SIDEREAL_DAY_S) * (double)ST_AG_SLOTS));
    *day = f2i(d);
    *slot = k < ST_AG_SLOTS - 1 ? k : ST_AG_SLOTS - 1;
}

/* ---- SlotBank ---------------------------------------------------------------------------- */
static void bank_commit(st_ag_bank *b)
{
    if (!b->has_cur) return;
    b->has_cur = false;
    size_t k = b->cur_k;
    if (b->cur_n < 10 || k >= b->n_slots) return;
    double x = b->cur_sum / (double)b->cur_n;
    st_ag_slot *s = &b->slots[k];
    if (s->days == 0) {
        *s = (st_ag_slot){1, x, 0.0};
        return;
    }
    uint32_t dd = s->days + 1 < 7 ? s->days + 1 : 7;
    double a = 1.0 / (double)dd;
    double dl = x - s->mean;
    s->mean += a * dl;
    s->var = (1.0 - a) * (s->var + a * dl * dl);
    if (s->days != UINT32_MAX) s->days++;
}

bool st_ag_bank_push(st_ag_bank *b, int64_t t_ms, double x)
{
    if (b->n_slots != ST_AG_SLOTS) {
        st_ag_slot *v = calloc(ST_AG_SLOTS, sizeof *v);
        if (!v) return false;
        free(b->slots);
        b->slots = v;
        b->n_slots = ST_AG_SLOTS;
    }
    int64_t day;
    size_t k;
    st_ag_sidereal(t_ms, &day, &k);
    if (b->has_cur && b->cur_k == k && b->cur_day == day) {
        b->cur_sum += x;
        b->cur_n++;
    } else {
        bank_commit(b);
        b->has_cur = true;
        b->cur_k = k;
        b->cur_day = day;
        b->cur_sum = x;
        b->cur_n = 1;
    }
    return true;
}

bool st_ag_bank_expected(const st_ag_bank *b, int64_t t_ms, st_ag_slot *out)
{
    int64_t day;
    size_t k;
    st_ag_sidereal(t_ms, &day, &k);
    if (k >= b->n_slots || b->slots[k].days < ST_AG_SLOT_READY_DAYS) return false;
    *out = b->slots[k];
    return true;
}

double st_ag_bank_ready_ratio(const st_ag_bank *b)
{
    if (!b->n_slots) return 0.0;
    size_t r = 0;
    for (size_t k = 0; k < b->n_slots; k++) r += b->slots[k].days >= ST_AG_SLOT_READY_DAYS;
    return (double)r / (double)b->n_slots;
}

/* ---- Window ------------------------------------------------------------------------------ */
void st_ag_window_free(st_ag_window *w)
{
    free(w->t);
    free(w->x);
    *w = (st_ag_window){0};
}

#define WT(w, i) ((w)->t[((w)->head + (i)) % (w)->cap])
#define WX(w, i) ((w)->x[((w)->head + (i)) % (w)->cap])

bool st_ag_window_push(st_ag_window *w, int64_t t, double x, int64_t keep_ms)
{
    if (w->n == w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 64;
        int64_t *nt = malloc(nc * sizeof *nt);
        double *nx = malloc(nc * sizeof *nx);
        if (!nt || !nx) {
            free(nt);
            free(nx);
            return false;
        }
        for (size_t k = 0; k < w->n; k++) {
            nt[k] = WT(w, k);
            nx[k] = WX(w, k);
        }
        free(w->t);
        free(w->x);
        w->t = nt;
        w->x = nx;
        w->head = 0;
        w->cap = nc;
    }
    w->t[(w->head + w->n) % w->cap] = t;
    w->x[(w->head + w->n) % w->cap] = x;
    w->n++;
    int64_t lim = t - keep_ms;
    while (w->n && WT(w, 0) < lim) {
        w->head = (w->head + 1) % w->cap;
        w->n--;
    }
    return true;
}

/* Valeurs de [a, b) dans l'ordre ; tableau alloué. */
static double *between(const st_ag_window *w, int64_t a, int64_t b, size_t *n)
{
    double *v = malloc((w->n + 1) * sizeof *v);
    size_t k = 0;
    for (size_t i = 0; v && i < w->n; i++)
        if (WT(w, i) >= a && WT(w, i) < b) v[k++] = WX(w, i);
    *n = k;
    return v;
}

/* `iter().sum::<f64>()` : pli depuis −0. */
static double sum(const double *v, size_t n)
{
    double s = -0.0;
    for (size_t k = 0; k < n; k++) s += v[k];
    return s;
}

bool st_ag_window_mean(const st_ag_window *w, int64_t a, int64_t b, size_t min_n, double *out)
{
    size_t n;
    double *v = between(w, a, b, &n);
    bool ok = v && n >= min_n;
    if (ok) *out = sum(v, n) / (double)n;
    free(v);
    return ok;
}

bool st_ag_window_median(const st_ag_window *w, int64_t a, int64_t b, size_t min_n, double *out)
{
    size_t n;
    double *v = between(w, a, b, &n);
    /* n = 0 avec min_n = 0 : Rust panique (indice 0 d'un vecteur vide) ; ici « aucune » */
    bool ok = v && n >= min_n && n > 0;
    if (ok) {
        /* tri stable par `partial_cmp` (NaN : égal) */
        for (size_t i = 1; i < n; i++)
            for (size_t j = i; j > 0 && v[j] < v[j - 1]; j--) {
                double t = v[j];
                v[j] = v[j - 1];
                v[j - 1] = t;
            }
        *out = v[n / 2];
    }
    free(v);
    return ok;
}

bool st_ag_window_slope(const st_ag_window *w, int64_t a, int64_t b, size_t min_n, double *kout, double *r2out)
{
    size_t n = 0;
    double *px = calloc(w->n + 1, sizeof *px), *py = calloc(w->n + 1, sizeof *py);
    bool ok = px && py;
    for (size_t i = 0; ok && i < w->n; i++)
        if (WT(w, i) >= a && WT(w, i) < b) {
            px[n] = (double)WT(w, i) / 3600000.0;
            py[n] = WX(w, i);
            n++;
        }
    if (ok && n >= min_n) {
        double nn = (double)n;
        double mx = sum(px, n) / nn, my = sum(py, n) / nn;
        double sxx = -0.0, sxy = -0.0, syy = -0.0;
        for (size_t i = 0; i < n; i++) sxx += (px[i] - mx) * (px[i] - mx); /* powi(2) */
        for (size_t i = 0; i < n; i++) sxy += (px[i] - mx) * (py[i] - my);
        for (size_t i = 0; i < n; i++) syy += (py[i] - my) * (py[i] - my);
        if (sxx <= 0.0) {
            ok = false;
        } else {
            *kout = sxy / sxx;
            *r2out = syy > 0.0 ? (sxy * sxy) / (sxx * syy) : 1.0;
        }
    } else {
        ok = false;
    }
    free(px);
    free(py);
    return ok;
}

int64_t st_ag_window_span(const st_ag_window *w)
{
    return w->n ? WT(w, w->n - 1) - WT(w, 0) : 0;
}

/* ---- Tables par clé (triées) ------------------------------------------------------------- */
typedef struct {
    char *key;
    st_ag_window w;
    int64_t i;
    char *s;
    int64_t *dq;
    size_t dqn, dqcap;
    char **set;
    size_t nset;
    double od;
    int64_t ot;
} ent;

typedef struct {
    ent *v;
    size_t n, cap;
} emap;

static void ent_free(ent *e)
{
    free(e->key);
    st_ag_window_free(&e->w);
    free(e->s);
    free(e->dq);
    for (size_t k = 0; k < e->nset; k++) free(e->set[k]);
    free(e->set);
    *e = (ent){0};
}

static void emap_free(emap *m)
{
    for (size_t k = 0; k < m->n; k++) ent_free(&m->v[k]);
    free(m->v);
    *m = (emap){0};
}

static size_t emap_pos(const emap *m, const char *key, bool *found)
{
    size_t lo = 0, hi = m->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = strcmp(m->v[mid].key, key);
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

static ent *emap_get(const emap *m, const char *key)
{
    bool f;
    size_t p = emap_pos(m, key, &f);
    return f ? &m->v[p] : nullptr;
}

/* Entrée créée au besoin (`entry().or_default()`) ; *created dit si elle vient d'être créée. */
static ent *emap_entry(emap *m, const char *key, bool *created)
{
    bool f;
    size_t p = emap_pos(m, key, &f);
    if (created) *created = !f;
    if (f) return &m->v[p];
    if (m->n == m->cap) {
        size_t nc = m->cap ? m->cap * 2 : 16;
        ent *nv = realloc(m->v, nc * sizeof *nv);
        if (!nv) return nullptr;
        m->v = nv;
        m->cap = nc;
    }
    char *k = st_strdup(key);
    if (!k) return nullptr;
    memmove(&m->v[p + 1], &m->v[p], (m->n - p) * sizeof *m->v);
    m->v[p] = (ent){.key = k};
    m->n++;
    return &m->v[p];
}

static void emap_remove(emap *m, const char *key)
{
    bool f;
    size_t p = emap_pos(m, key, &f);
    if (!f) return;
    ent_free(&m->v[p]);
    memmove(&m->v[p], &m->v[p + 1], (m->n - p - 1) * sizeof *m->v);
    m->n--;
}

/* ---- Constats, diagnostics : libération et JSON ------------------------------------------ */
void st_ag_findings_free(st_ag_finding *f, size_t n)
{
    for (size_t k = 0; f && k < n; k++) {
        free(f[k].class_);
        free(f[k].chain);
        free(f[k].text);
    }
    free(f);
}

static void diag_free(st_ag_diag *d)
{
    free(d->key);
    free(d->class_);
    free(d->family);
    free(d->title);
    free(d->cause);
    free(d->agents);
    for (size_t k = 0; k < d->n_chains; k++) free(d->chains[k]);
    free(d->chains);
    for (size_t k = 0; k < d->n_evidence; k++) free(d->evidence[k]);
    free(d->evidence);
    for (size_t k = 0; k < d->n_actions; k++) free(d->actions[k]);
    free(d->actions);
    free(d->fleet);
    free(d->since_utc);
    *d = (st_ag_diag){0};
}

void st_ag_diags_free(st_ag_diag *d, size_t n)
{
    for (size_t k = 0; d && k < n; k++) diag_free(&d[k]);
    free(d);
}

static bool diag_clone(st_ag_diag *dst, const st_ag_diag *s)
{
    *dst = *s;
    dst->key = st_strdup(s->key);
    dst->class_ = st_strdup(s->class_);
    dst->family = st_strdup(s->family);
    dst->title = st_strdup(s->title);
    dst->cause = st_strdup(s->cause);
    dst->agents = malloc((s->n_agents + 1) * sizeof *dst->agents);
    dst->chains = calloc(s->n_chains + 1, sizeof *dst->chains);
    dst->evidence = calloc(s->n_evidence + 1, sizeof *dst->evidence);
    dst->actions = calloc(s->n_actions + 1, sizeof *dst->actions);
    dst->fleet = s->fleet ? st_strdup(s->fleet) : nullptr;
    dst->since_utc = s->since_utc ? st_strdup(s->since_utc) : nullptr;
    bool ok = dst->key && dst->class_ && dst->family && dst->title && dst->cause && dst->agents && dst->chains &&
              dst->evidence && dst->actions && (!s->fleet || dst->fleet) && (!s->since_utc || dst->since_utc);
    if (dst->agents) memcpy(dst->agents, s->agents, s->n_agents * sizeof *dst->agents);
    for (size_t k = 0; ok && k < s->n_chains; k++) ok = (dst->chains[k] = st_strdup(s->chains[k])) != nullptr;
    for (size_t k = 0; ok && k < s->n_evidence; k++) ok = (dst->evidence[k] = st_strdup(s->evidence[k])) != nullptr;
    for (size_t k = 0; ok && k < s->n_actions; k++) ok = (dst->actions[k] = st_strdup(s->actions[k])) != nullptr;
    return ok;
}

static sj *strs(char *const *v, size_t n)
{
    sj *a = sj_arr();
    for (size_t k = 0; a && k < n; k++)
        if (!sj_push(a, sj_str(v[k]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

sj *st_ag_finding_json(const st_ag_finding *f)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "agent", sj_str(f->agent)) && sj_set(o, "class", sj_str(f->class_)) &&
        sj_set(o, "chain", f->chain ? sj_str(f->chain) : sj_null()) && sj_set(o, "level", sj_str(f->level)) &&
        sj_set(o, "text", sj_str(f->text)))
        return o;
    sj_free(o);
    return nullptr;
}

sj *st_ag_diag_json(const st_ag_diag *d)
{
    sj *o = sj_obj(), *ag = sj_arr();
    bool ok = o && ag;
    for (size_t k = 0; ok && k < d->n_agents; k++) ok = sj_push(ag, sj_str(d->agents[k]));
    ok = ok && sj_set(o, "key", sj_str(d->key)) && sj_set(o, "class", sj_str(d->class_)) &&
         sj_set(o, "family", sj_str(d->family)) && sj_set(o, "title", sj_str(d->title)) &&
         sj_set(o, "cause", sj_str(d->cause)) && sj_set(o, "level", sj_str(d->level)) &&
         sj_set(o, "confidence", sj_f64(d->confidence)) && sj_set(o, "agents", ag) && (ag = nullptr, true) &&
         sj_set(o, "chains", strs(d->chains, d->n_chains)) && sj_set(o, "evidence", strs(d->evidence, d->n_evidence)) &&
         sj_set(o, "actions", strs(d->actions, d->n_actions)) && sj_set(o, "scope", sj_str(d->scope)) &&
         sj_set(o, "fleet", d->fleet ? sj_str(d->fleet) : sj_null()) &&
         sj_set(o, "since_utc", d->since_utc ? sj_str(d->since_utc) : sj_null());
    sj_free(ag);
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

/* ---- Coordinateur ------------------------------------------------------------------------ */
typedef struct {
    st_ag_diag *v;
    size_t n, cap;
    bool ok;
} dvec;

static void dpush(dvec *dv, st_ag_diag d)
{
    if (!dv->ok) {
        diag_free(&d);
        return;
    }
    if (dv->n == dv->cap) {
        size_t nc = dv->cap ? dv->cap * 2 : 8;
        st_ag_diag *nv = realloc(dv->v, nc * sizeof *nv);
        if (!nv) {
            dv->ok = false;
            diag_free(&d);
            return;
        }
        dv->v = nv;
        dv->cap = nc;
    }
    dv->v[dv->n++] = d;
}

static int cmp_cstr(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

/* `texts` d'un constat. */
static char *text_of(const st_ag_finding *x)
{
    return x->chain ? fmt("[%s] %s : %s", x->agent, x->chain, x->text) : fmt("[%s] %s", x->agent, x->text);
}

/* `diag(class, chains, level, confidence, title, cause, agents, evidence, actions)`. Les
 * chaînes title et cause sont prises. Indices des constats (agents triés, sans doublon). */
static st_ag_diag mk(const char *class_, const char *const *chains, size_t nc, const char *level, double conf,
                     char *title, char *cause, const st_ag_finding *f, const size_t *ix, size_t nix,
                     const char *const *actions, size_t na)
{
    st_ag_diag d = {0};
    d.class_ = st_strdup(class_);
    ge_ds fam = {0}, key = {0};
    st_ag_family_of(&fam, class_);
    d.family = st_ds_take(&fam);
    ge_ds_cat(&key, class_);
    if (nc) {
        ge_ds_ch(&key, '@');
        for (size_t k = 0; k < nc; k++) {
            if (k) ge_ds_ch(&key, ',');
            ge_ds_cat(&key, chains[k]);
        }
    }
    d.key = st_ds_take(&key);
    d.title = title;
    d.cause = cause;
    d.level = level;
    d.confidence = conf;
    d.agents = malloc((nix + 1) * sizeof *d.agents);
    for (size_t k = 0; d.agents && k < nix; k++) d.agents[k] = f[ix[k]].agent;
    if (d.agents) {
        qsort(d.agents, nix, sizeof *d.agents, cmp_cstr);
        size_t w = 0;
        for (size_t k = 0; k < nix; k++)
            if (!w || strcmp(d.agents[w - 1], d.agents[k])) d.agents[w++] = d.agents[k];
        d.n_agents = w;
    }
    d.chains = calloc(nc + 1, sizeof *d.chains);
    for (size_t k = 0; d.chains && k < nc; k++) d.chains[d.n_chains++] = st_strdup(chains[k]);
    d.evidence = calloc(nix + 1, sizeof *d.evidence);
    for (size_t k = 0; d.evidence && k < nix; k++) d.evidence[d.n_evidence++] = text_of(&f[ix[k]]);
    d.actions = calloc(na + 1, sizeof *d.actions);
    for (size_t k = 0; d.actions && k < na; k++) d.actions[d.n_actions++] = st_strdup(actions[k]);
    d.scope = "inconnu";
    return d;
}

#define NA(a) (sizeof(a) / sizeof(a)[0])

static bool streq(const char *a, const char *b) { return a && b && !strcmp(a, b); }

static bool sset_has(char **v, size_t n, const char *s)
{
    for (size_t k = 0; k < n; k++)
        if (!strcmp(v[k], s)) return true;
    return false;
}

/* Ensemble trié sans doublon (BTreeSet<String>). */
static void sset_add(char ***v, size_t *n, const char *s)
{
    size_t p = 0;
    while (p < *n && strcmp((*v)[p], s) < 0) p++;
    if (p < *n && !strcmp((*v)[p], s)) return;
    char **nv = realloc(*v, (*n + 1) * sizeof *nv);
    if (!nv) return;
    *v = nv;
    memmove(&nv[p + 1], &nv[p], (*n - p) * sizeof *nv);
    nv[p] = st_strdup(s);
    (*n)++;
}

static void sset_free(char **v, size_t n)
{
    for (size_t k = 0; k < n; k++) free(v[k]);
    free(v);
}

bool st_ag_coordinate(const st_ag_obs *o, const st_ag_finding *f, size_t nf, st_ag_diag **out, size_t *nout)
{
    bool *used = calloc(nf + 1, 1);
    size_t *ix = malloc((nf + 1) * sizeof *ix);
    dvec dv = {.ok = used && ix};
    if (!dv.ok) {
        free(used);
        free(ix);
        return false;
    }
    size_t ni;
#define PICK(cond)                                                                                                     \
    do {                                                                                                               \
        ni = 0;                                                                                                        \
        for (size_t _i = 0; _i < nf; _i++) {                                                                           \
            const st_ag_finding *x = &f[_i];                                                                           \
            if (cond) ix[ni++] = _i;                                                                                   \
        }                                                                                                              \
    } while (0)
    const char *nochain[1] = {nullptr};
    /* 1. Alimentation */
    PICK(!strcmp(x->class_, "materiel.undervoltage"));
    if (ni) {
        size_t np = ni;
        size_t *all = malloc((nf + 1) * sizeof *all);
        memcpy(all, ix, np * sizeof *ix);
        PICK(!strcmp(x->class_, "flux.input_flapping") || !strcmp(x->class_, "flux.receiver_silent") ||
             !strcmp(x->class_, "flux.input_down"));
        bool rx = ni > 0;
        memcpy(all + np, ix, ni * sizeof *ix);
        size_t na = np + ni;
        static const char *const A[] = {
            "Brancher une alimentation officielle (5,1 V 3 A pour un Pi 4, 5 V 5 A pour un Pi 5) et un câble court",
            "Alimenter le récepteur à part (hub USB alimenté) s'il tire sur le port du Pi"};
        dpush(&dv, mk("diag.power", nochain, 0, "critical", rx ? 0.9 : 0.75, st_strdup("Alimentation insuffisante"),
                      st_strdup(rx ? "la sous-tension explique les décrochages du récepteur (alimenté par le port USB)"
                                   : "la tension d'alimentation du micro-ordinateur passe sous le seuil"),
                      f, all, na, A, NA(A)));
        for (size_t k = 0; k < na; k++) used[all[k]] = true;
        free(all);
    }
    /* 2. Accès internet */
    PICK(!strcmp(x->class_, "flux.caster_unreachable") || !strcmp(x->class_, "flux.dns"));
    if (ni) {
        size_t nnet = ni;
        size_t *net = malloc((nf + 1) * sizeof *net);
        memcpy(net, ix, nnet * sizeof *ix);
        char **hosts = nullptr, **down = nullptr;
        size_t nh = 0, nd = 0;
        for (size_t c = 0; c < o->n_chains; c++)
            for (size_t j = 0; j < o->chains[c].n_outputs; j++) {
                const st_ag_out *s = &o->chains[c].outputs[j];
                if (!strcmp(s->kind, "ntrip") && strcmp(s->state, "disabled") && s->host) sset_add(&hosts, &nh, s->host);
                if (!strcmp(s->kind, "ntrip") && strcmp(s->state, "connected") && strcmp(s->state, "waiting_data") &&
                    strcmp(s->state, "disabled") && s->host)
                    sset_add(&down, &nd, s->host);
            }
        bool all_down = nh && nh == nd;
        for (size_t k = 0; all_down && k < nh; k++) all_down = !strcmp(hosts[k], down[k]);
        bool hub_down = o->hub.configured && o->hub.has_linked && !o->hub.linked;
        bool hub_up = o->hub.configured && o->hub.has_linked && o->hub.linked;
        if (all_down && (nh >= 2 || hub_down)) {
            ge_ds h = {0};
            for (size_t k = 0; k < nh; k++) {
                if (k) ge_ds_cat(&h, ", ");
                ge_ds_cat(&h, hosts[k]);
            }
            static const char *const A[] = {"Vérifier la box, le câble réseau ou le Wi-Fi de la station",
                                            "Les enregistrements locaux continuent : rien ne sera perdu"};
            dpush(&dv, mk("diag.internet", nochain, 0, "critical", hub_down ? 0.9 : 0.75,
                          st_strdup("Accès internet de la station coupé"),
                          fmt("aucun caster ne répond (%s)%s", h.s ? h.s : "", hub_down ? ", le hub non plus" : ""), f,
                          net, nnet, A, NA(A)));
            ge_ds_free(&h);
            for (size_t k = 0; k < nnet; k++) used[net[k]] = true;
        } else {
            static const char *const A[] = {"Vérifier l'adresse et le port du caster (Réglages)",
                                            "Le caster peut être en panne : consulter son exploitant"};
            for (size_t k = 0; k < nnet; k++) {
                const st_ag_finding *x = &f[net[k]];
                const char *ch[1] = {x->chain};
                dpush(&dv, mk("diag.casters", ch, x->chain ? 1 : 0, "warning", hub_up ? 0.8 : 0.6,
                              st_strdup("Caster injoignable"),
                              all_down && !hub_up ? st_strdup(x->text) :
                              fmt("%s ; l'accès internet de la station fonctionne%s", x->text,
                                  hub_up ? " (le hub répond)" : " (d'autres sorties sont reliées)"),
                              f, &net[k], 1, A, NA(A)));
                used[net[k]] = true;
            }
        }
        sset_free(hosts, nh);
        sset_free(down, nd);
        free(net);
    }
    /* 3. Refus des casters */
    PICK(!strcmp(x->class_, "flux.caster_auth") || !strcmp(x->class_, "flux.caster_mount") ||
         !strcmp(x->class_, "flux.caster_mount_taken"));
    for (size_t k = 0; k < ni; k++) {
        const st_ag_finding *x = &f[ix[k]];
        static const char *const A1[] = {"Corriger l'utilisateur ou le mot de passe du caster (Réglages)",
                                         "Vérifier que le compte est actif chez l'exploitant du caster"};
        static const char *const A2[] = {"Corriger le nom du point de montage (Réglages ; la casse compte)",
                                         "Déclarer le point de montage chez l'exploitant du caster"};
        static const char *const A3[] = {
            "Arrêter l'autre source (ancien RTKBase, autre Pi) ou choisir un autre point de montage",
            "Le contrôle de doublon du hub peut confirmer"};
        bool auth = !strcmp(x->class_, "flux.caster_auth"), mount = !strcmp(x->class_, "flux.caster_mount");
        const char *title = auth ? "Identifiants refusés par le caster"
                            : mount ? "Point de montage inconnu du caster"
                                    : "Point de montage déjà alimenté par une autre source";
        const char *ch[1] = {x->chain};
        dpush(&dv, mk(x->class_, ch, x->chain ? 1 : 0, "critical", 0.95, st_strdup(title), st_strdup(x->text), f,
                      &ix[k], 1, auth ? A1 : mount ? A2 : A3, 2));
        used[ix[k]] = true;
    }
    /* 4. Récepteur */
    static const char *const RC[3] = {"flux.input_down", "flux.receiver_silent", "flux.input_flapping"};
    for (int c = 0; c < 3; c++) {
        PICK(!strcmp(x->class_, RC[c]));
        for (size_t k = 0; k < ni; k++) {
            if (used[ix[k]]) continue;
            const st_ag_finding *x = &f[ix[k]];
            static const char *const A0[] = {"Vérifier le câble USB/série et l'alimentation du récepteur",
                                             "Maintenance > Écouter pour voir ce qu'il émet"};
            static const char *const A1[] = {"Maintenance > Écouter, puis Configurer pour remettre les messages",
                                             "Débrancher et rebrancher le récepteur s'il est figé"};
            static const char *const A2[] = {"Changer le câble USB (court, blindé) ou le port",
                                             "Vérifier qu'aucun autre programme n'ouvre le même port (ancien str2str)"};
            static const char *const DC[3] = {"diag.receiver_down", "diag.receiver_silent", "diag.receiver_flapping"};
            static const char *const TT[3] = {"Récepteur injoignable", "Récepteur relié mais muet",
                                              "Récepteur qui décroche"};
            static const char *const CA[3] = {
                "la station n'arrive plus à ouvrir l'entrée (port série, USB ou adresse TCP)",
                "l'entrée est ouverte mais aucune trame n'arrive : vitesse série, messages désactivés ou récepteur figé",
                "reconnexions répétées : câble USB, connecteur, alimentation du récepteur ou port partagé"};
            const char *ch[1] = {x->chain};
            dpush(&dv, mk(DC[c], ch, x->chain ? 1 : 0, x->level, 0.7, st_strdup(TT[c]), st_strdup(CA[c]), f, &ix[k], 1,
                          c == 0 ? A0 : c == 1 ? A1 : A2, 2));
            used[ix[k]] = true;
        }
    }
    /* 5. Signal */
    PICK(!strcmp(x->class_, "signal.cn0_low") || !strcmp(x->class_, "signal.cn0_drop"));
    if (ni) {
        size_t ncn = ni;
        size_t *cn = malloc((nf + 1) * sizeof *cn);
        memcpy(cn, ix, ncn * sizeof *ix);
        char **hit = nullptr, **done = nullptr;
        size_t nhit = 0, ndone = 0;
        for (size_t k = 0; k < ncn; k++)
            if (f[cn[k]].chain) sset_add(&hit, &nhit, f[cn[k]].chain);
        /* groupes (BTreeMap) : membres dans l'ordre des chaînes */
        char **groups = nullptr;
        size_t ng = 0;
        for (size_t c = 0; c < o->n_chains; c++)
            if (!o->chains[c].suspended && o->chains[c].group) sset_add(&groups, &ng, o->chains[c].group);
        for (size_t g = 0; g < ng; g++) {
            const char **mem = calloc(o->n_chains + 1, sizeof *mem);
            size_t nm = 0;
            for (size_t c = 0; mem && c < o->n_chains; c++)
                if (!o->chains[c].suspended && streq(o->chains[c].group, groups[g])) mem[nm++] = o->chains[c].id;
            if (nm < 2) {
                free(mem);
                continue;
            }
            size_t n_hit = 0;
            for (size_t m = 0; m < nm; m++) n_hit += sset_has(hit, nhit, mem[m]);
            if (n_hit == nm) {
                size_t *gi = malloc((ncn + 1) * sizeof *gi), ngi = 0;
                for (size_t k = 0; gi && k < ncn; k++) {
                    const char *ch = f[cn[k]].chain;
                    bool in = false;
                    for (size_t m = 0; ch && m < nm; m++) in |= !strcmp(mem[m], ch);
                    if (in) gi[ngi++] = cn[k];
                }
                static const char *const A[] = {"Inspecter l'antenne (neige, eau, choc) et serrer les connecteurs",
                                                "Vérifier le répartiteur et son alimentation (préampli)"};
                dpush(&dv, mk("diag.antenna_group", mem, nm, "warning", 0.85,
                              fmt("Antenne ou câble commun du groupe %s", groups[g]),
                              st_strdup("toutes les chaînes branchées sur cette antenne perdent du signal en même "
                                        "temps : antenne, câble d'antenne, répartiteur ou neige/eau sur l'antenne"),
                              f, gi, ngi, A, NA(A)));
                free(gi);
                for (size_t m = 0; m < nm; m++) sset_add(&done, &ndone, mem[m]);
            } else if (n_hit > 0) {
                for (size_t m = 0; m < nm; m++) {
                    if (!sset_has(hit, nhit, mem[m])) continue;
                    size_t *gi = malloc((ncn + 1) * sizeof *gi), ngi = 0;
                    for (size_t k = 0; gi && k < ncn; k++)
                        if (streq(f[cn[k]].chain, mem[m])) gi[ngi++] = cn[k];
                    static const char *const A[] = {"Changer le câble entre le répartiteur et ce récepteur",
                                                    "Vérifier le connecteur d'antenne du récepteur"};
                    const char *ch[1] = {mem[m]};
                    dpush(&dv, mk("diag.receiver_rf", ch, 1, "warning", 0.8,
                                  fmt("Câble ou entrée antenne du récepteur %s", mem[m]),
                                  st_strdup("les autres récepteurs du même groupe d'antenne gardent leur signal : la "
                                            "perte est après le répartiteur"),
                                  f, gi, ngi, A, NA(A)));
                    free(gi);
                    sset_add(&done, &ndone, mem[m]);
                }
            }
            free(mem);
        }
        for (size_t k = 0; k < ncn; k++) {
            const st_ag_finding *x = &f[cn[k]];
            if (x->chain && sset_has(done, ndone, x->chain)) {
                used[cn[k]] = true;
                continue;
            }
            static const char *const A[] = {"Inspecter l'antenne et son câble",
                                            "Comparer avec les autres bases du réseau (hub) : une baisse commune vient "
                                            "de l'ionosphère"};
            const char *ch[1] = {x->chain};
            dpush(&dv, mk("diag.antenna", ch, x->chain ? 1 : 0, x->level, 0.65,
                          st_strdup("Signal affaibli sur toutes les bandes"),
                          st_strdup("antenne, câble d'antenne ou connecteur (eau), neige sur l'antenne, ou nouvelle "
                                    "obstruction proche"),
                          f, &cn[k], 1, A, NA(A)));
        }
        for (size_t k = 0; k < ncn; k++) used[cn[k]] = true;
        sset_free(hit, nhit);
        sset_free(done, ndone);
        sset_free(groups, ng);
        free(cn);
    }
    PICK(!strncmp(x->class_, "signal.band_drop:", 17));
    for (size_t k = 0; k < ni; k++) {
        const st_ag_finding *x = &f[ix[k]];
        const char *b = strrchr(x->class_, ':') + 1;
        static const char *const A[] = {
            "Chercher un nouvel émetteur proche (antennes radio, LTE, radar) et éloigner l'antenne",
            "Une antenne avec filtre (SAW) protège des émetteurs voisins"};
        char *c = fmt("diag.interference:%s", b);
        const char *ch[1] = {x->chain};
        dpush(&dv, mk(c, ch, x->chain ? 1 : 0, "warning", 0.6, fmt("Brouillage probable sur %s", st_ag_band_name(b)),
                      st_strdup("une seule bande perd du signal : émetteur proche sur cette fréquence (radio, "
                                "répéteur, radar), préampli ou filtre de l'antenne"),
                      f, &ix[k], 1, A, NA(A)));
        free(c);
        used[ix[k]] = true;
    }
    PICK(!strncmp(x->class_, "signal.sys_missing:", 19));
    for (size_t k = 0; k < ni; k++) {
        const st_ag_finding *x = &f[ix[k]];
        const char *s = strrchr(x->class_, ':') + 1;
        static const char *const A[] = {
            "Maintenance > Configurer : vérifier que la constellation et ses messages MSM sont activés",
            "Si d'autres bases la perdent aussi, c'est la constellation : rien à faire"};
        char *c = fmt("diag.constellation:%s", s);
        const char *ch[1] = {x->chain};
        dpush(&dv, mk(c, ch, x->chain ? 1 : 0, "warning", 0.7, fmt("%s absent du flux", st_ag_sys_name(s)),
                      st_strdup("signaux désactivés dans le récepteur (configuration, mise à jour du firmware) ou "
                                "constellation indisponible"),
                      f, &ix[k], 1, A, NA(A)));
        free(c);
        used[ix[k]] = true;
    }
    PICK(!strcmp(x->class_, "signal.sats_low") || !strcmp(x->class_, "signal.sats_drop"));
    for (size_t k = 0; k < ni; k++) {
        const st_ag_finding *x = &f[ix[k]];
        static const char *const A[] = {"Regarder la vue du ciel : un secteur vide indique une obstruction",
                                        "Vérifier le masque d'élévation du récepteur (10° conseillés)"};
        const char *ch[1] = {x->chain};
        dpush(&dv, mk("diag.sky", ch, x->chain ? 1 : 0, "warning", 0.5, st_strdup("Moins de satellites que d'habitude"),
                      st_strdup("nouvelle obstruction (bâtiment, arbre, échafaudage), masque d'élévation changé dans le "
                                "récepteur, ou constellation réduite"),
                      f, &ix[k], 1, A, NA(A)));
        used[ix[k]] = true;
    }
    /* 6. Le reste */
    static const struct {
        const char *from, *class_, *title, *cause;
        double conf;
        const char *a[2];
        size_t na;
    } R[] = {
        {"materiel.temp_rising", "diag.heat", "Surchauffe prévue", "la température monte régulièrement", 0.7,
         {"Aérer le boîtier, l'ombrer ou ajouter un dissipateur ou un ventilateur"}, 1},
        {"materiel.disk_forecast", "diag.disk", "Disque bientôt plein",
         "les enregistrements remplissent le disque plus vite qu'ils ne sont purgés", 0.8,
         {"Réduire la durée de conservation des enregistrements (Réglages)",
          "Envoyer les RINEX vers un dépôt (envoi) et garder moins de jours en local"},
         2},
        {"materiel.memory_growth", "diag.memory", "Mémoire de la station en hausse continue", "possible fuite de mémoire",
         0.5,
         {"Télécharger le rapport de diagnostic (Diagnostics) pour le signaler",
          "Redémarrer la station si la mémoire devient critique"},
         2},
        {"materiel.cpu", "diag.cpu", "Processeur saturé", "trop de traitements pour ce micro-ordinateur", 0.6,
         {"Désactiver les sorties inutiles ou espacer les enregistrements",
          "Regarder Système › Machine : quel processus consomme"},
         2},
        {"materiel.clock", "diag.clock", "Horloge non synchronisée", "NTP n'a pas synchronisé l'horloge", 0.8,
         {"Vérifier l'accès au port UDP 123 ou le service systemd-timesyncd"}, 1},
        {"materiel.throttled", "diag.power", "Processeur bridé", "température ou alimentation", 0.6,
         {"Voir Système › Machine : température et alimentation"}, 1},
        {"materiel.undervoltage_past", "diag.power_past", "Sous-tension passée",
         "une baisse de tension a eu lieu depuis le démarrage", 0.6,
         {"Surveiller ; si elle revient, changer l'alimentation"}, 1},
        {"flux.latency", "diag.latency", "Latence du flux en hausse",
         "processeur chargé, débit série trop faible pour les messages demandés, ou réseau", 0.55,
         {"Augmenter la vitesse série du récepteur (Réglages > vitesse)", "Réduire les messages ou la cadence"}, 2},
        {"flux.unplugged_long", "diag.unplugged", "Récepteur débranché depuis longtemps",
         "le récepteur de cette chaîne n'est plus branché ; sa chaîne l'attend toujours", 0.6,
         {"Le rebrancher : la chaîne reprend seule",
          "S'il n'est plus là, retirer la chaîne (Réglages, Périphériques USB)"},
         2},
        {"flux.local_output", "diag.local_output", "Sortie locale en erreur", "port occupé, périphérique absent ou droits",
         0.6, {"Vérifier le port ou le périphérique (Réglages)"}, 1},
        {"position.autonomous_offset", "diag.position_autonomous", "Écart de position autonome",
         "coordonnée déclarée à vérifier ou biais des observations de code", 0.6,
         {"Vérifier le repère et la coordonnée déclarée", "Confirmer par une mesure indépendante avant toute correction"},
         2},
        {"position.receiver_offset", "diag.position", "Position du récepteur différente de la position déclarée",
         "récepteur reconfiguré, coordonnée déclarée erronée ou antenne déplacée", 0.8,
         {"Comparer avec le contrôle de position du hub",
          "Maintenance : remettre la position de la station dans le récepteur, ou corriger la coordonnée déclarée"},
         2},
        {"position.ecart", "pilier.ecart", "La position mesurée s'écarte de la position déclarée", "", 0.9,
         {"Vérifier la fixation de l'antenne, puis la position déclarée"}, 1},
        {"position.saut", "pilier.saut", "L'antenne a bougé d'un coup", "", 0.95,
         {"La diffusion continue avec la position déclarée", "Vérifier la fixation de l'antenne, puis la position déclarée"}, 2},
        {"materiel.config", "config.refusee", "Réglages refusés", "", 1.0, {"Voir l'encadré en haut de la page"}, 1},
        {"materiel.maj", "maj.suspendue", "Mises à jour suspendues", "", 1.0, {}, 0},
        {"position.fix_changed", "diag.fix_changed", "Position fixe du récepteur changée",
         "quelqu'un a reprogrammé le récepteur, ou un relevé vient de se terminer", 0.6,
         {"S'assurer que ce changement était voulu"}, 1},
        {"archives.push_failed", "diag.push", "Envoi des enregistrements en échec",
         "dépôt rclone injoignable ou identifiants refusés", 0.7,
         {"Vérifier le dépôt avec « sudo -u rtkc -H rclone lsd nom: » sur la station", "Les fichiers restent en local jusqu'à leur purge"},
         2},
        {"archives.silent", "place.muet", "Disque des enregistrements : il ne répond plus",
         "la diffusion continue et les mesures attendent en mémoire ; si le disque tarde trop, les plus récentes seront perdues", 0.95,
         {"Vérifier le disque et son câble", "Voir Système › Disques et données"}, 2},
        {"archives.write_error", "diag.records", "Enregistrement arrêté", "dossier absent, disque plein ou droits", 0.8,
         {"Vérifier le disque et les droits du dossier d'enregistrement"}, 1},
    };
    /* Place des enregistrements (propre au C). La clé ne change pas avec l'état : un seul constat, qui se met à jour. La page
     * traduit ces titres d'après la classe (coquille.js). */
    PICK(!strcmp(x->class_, "archives.place"));
    for (size_t k = 0; k < ni && o->place; k++) {
        const st_place_etat *e = o->place;
        const bool pause = e->niveau == ST_PLACE_EN_PAUSE, efface = e->choix == ST_PLACE_EFFACER;
        const char *cl = e->niveau == ST_PLACE_ABSENT ? "place.absent" : pause ? "place.pause" : e->niveau == ST_PLACE_REMPLI ? "place.rempli"
                         : e->niveau == ST_PLACE_EFFACE ? "place.efface" : efface ? "place.bientot_efface" : "place.bientot_pause";
        const char *titre = e->niveau == ST_PLACE_ABSENT ? "Enregistrements en pause : disque absent"
                            : pause ? "Enregistrements en pause : disque presque plein"
                            : e->niveau == ST_PLACE_REMPLI ? "Disque des enregistrements rempli"
                            : e->niveau == ST_PLACE_EFFACE ? "Jours les plus anciens effacés"
                            : efface ? "Jours les plus anciens bientôt effacés" : "Enregistrements bientôt en pause";
        static const char *const A[] = {"Voir Système › Disques et données"};
        st_ag_diag d = mk(cl, nochain, 0, f[ix[k]].level, 0.95, st_strdup(titre), st_strdup(f[ix[k]].text), f, &ix[k], 1, A, NA(A));
        free(d.key);
        free(d.family);
        d.key = st_strdup("place");
        d.family = st_strdup("place");
        dpush(&dv, d);
        used[ix[k]] = true;
    }
    for (size_t i = 0; i < nf; i++) {
        if (used[i]) continue;
        const st_ag_finding *x = &f[i];
        const char *cl = "diag.other", *title = "Constat", *cause = "";
        double conf = 0.4;
        const char *const *act = nullptr;
        size_t na = 0;
        for (size_t k = 0; k < NA(R); k++)
            if (!strcmp(R[k].from, x->class_)) {
                cl = R[k].class_;
                title = R[k].title;
                cause = R[k].cause;
                conf = R[k].conf;
                act = R[k].a;
                na = R[k].na;
            }
        const char *ch[1] = {x->chain};
        dpush(&dv, mk(cl, ch, x->chain ? 1 : 0, x->level, conf, st_strdup(title), st_strdup(cause[0] ? cause : x->text),
                      f, &i, 1, act, na));
        used[i] = true;
    }
#undef PICK
    for(size_t j=0;j<sj_len(o->hub.notices);j++){
        const sj *n=sj_at(o->hub.notices,j);
        const char *kind=st_avis_str(n,"kind"),*chain=st_avis_str(n,"chain"),*hub=st_avis_str(n,"hub");
        const char *lev=st_avis_str(n,"level");
        if(!strcmp(kind,"message")||!strcmp(kind,"advice")||!strcmp(kind,"settled")||!strcmp(lev,"unknown")||!strcmp(lev,"info"))continue;
        bool q=!strcmp(kind,"quarantine"),c=!strcmp(kind,"corrected");
        const char *cl=q?"hub.quarantine":c?"position.hub_corrected":"position.hub_offset";
        const char *title=q?"Base en quarantaine":c?"Écart avec la référence du hub":
            !strcmp(kind,"moved")?"L’antenne semble avoir bougé":!strcmp(kind,"ppp")?"Écart vu par le PPP":"Écart à surveiller";
        st_ag_diag d=mk(cl,&chain,1,!strcmp(lev,"critical")?"critical":"warning",0.85,fmt("%s · %s",title,chain),
            st_strdup(hub),nullptr,nullptr,0,nullptr,0);
        free(d.key);d.key=fmt("%s@%s:%s",cl,chain,hub);dpush(&dv,d);
    }
    if(o->hub.important){
        st_ag_diag d=mk("maj.importante",nullptr,0,"critical",1.0,fmt("Version %s : mise à jour importante",o->hub.important),
            st_strdup("Consulter Système, Mises à jour"),nullptr,nullptr,0,nullptr,0);
        free(d.key);d.key=fmt("maj.importante@%s",o->hub.important);dpush(&dv,d);
    }
    /* 7. Contexte du réseau */
    const st_ag_fleet *fc = o->hub.fleet;
    for (size_t k = 0; fc && dv.ok && k < dv.n; k++) {
        st_ag_diag *d = &dv.v[k];
        const st_ag_fleet_event *e = nullptr;
        for (size_t j = 0; j < fc->n_events && !e; j++)
            if (!strcmp(fc->events[j].family, d->family)) e = &fc->events[j];
        if (e && e->count >= 2) {
            d->scope = "commun";
            uint32_t others = e->count > (uint32_t)e->includes_you ? e->count - (uint32_t)e->includes_you : 0;
            free(d->fleet);
            d->fleet = fmt("vu aussi sur %U autre(s) base(s) du réseau sur %U : %s", (unsigned long long)others,
                           (unsigned long long)e->total,
                           e->cause[0] ? e->cause : "cause probablement extérieure à la station");
            const char *fam = d->family;
            if (!strcmp(fam, "signal.cn0") || !strcmp(fam, "signal.sats") || !strcmp(fam, "signal.band") ||
                !strcmp(fam, "flux.caster") || !strcmp(fam, "flux.caster_refused") || !strncmp(fam, "signal.sys", 10)) {
                if (strcmp(d->level, "critical") || strcmp(fam, "flux.caster_refused")) d->level = "info";
                d->confidence = round(d->confidence * 0.8 * 100.0) / 100.0;
                char **na2 = realloc(d->actions, (d->n_actions + 2) * sizeof *na2);
                if (na2) {
                    d->actions = na2;
                    memmove(&na2[1], &na2[0], d->n_actions * sizeof *na2);
                    na2[0] = st_strdup("Cause commune à plusieurs bases : rien à faire sur cette station");
                    d->n_actions++;
                }
            }
        } else if (fc->reporting >= 3) {
            d->scope = "local";
            free(d->fleet);
            d->fleet = fmt("propre à cette station (%U bases suivies par le hub n'ont rien de tel)",
                           (unsigned long long)(fc->reporting - 1));
        }
    }
    free(used);
    free(ix);
    if (!dv.ok) {
        st_ag_diags_free(dv.v, dv.n);
        return false;
    }
    *out = dv.v;
    *nout = dv.n;
    return true;
}

/* ---- Moteur ------------------------------------------------------------------------------ */
typedef struct {
    char *key;
    uint32_t seen, missing;
    bool raised;
    int64_t since_ms;
    bool has_last;
    st_ag_diag last;
    uint64_t mark; /* pas où la clé était présente */
} hyst;

struct st_ag_engine {
    st_ag_learned learned;
    emap shortw, sloww, slow_last, first_bad, drops, last_input, absent_since, known_sys, last_offset;
    hyst *h;
    size_t nh, caph;
    sj *events;
    uint64_t steps;
    bool ok;
};

st_ag_engine *st_ag_engine_new(st_ag_learned *learned)
{
    st_ag_engine *e = calloc(1, sizeof *e);
    if (!e) return nullptr;
    if (learned) {
        e->learned = *learned;
        *learned = (st_ag_learned){0};
    }
    e->events = sj_arr();
    if (!e->events) {
        st_ag_engine_free(e);
        return nullptr;
    }
    e->ok = true;
    return e;
}

void st_ag_engine_free(st_ag_engine *e)
{
    if (!e) return;
    st_ag_learned_free(&e->learned);
    emap *m[] = {&e->shortw, &e->sloww, &e->slow_last, &e->first_bad, &e->drops,
                 &e->last_input, &e->absent_since, &e->known_sys, &e->last_offset};
    for (size_t k = 0; k < sizeof m / sizeof m[0]; k++) emap_free(m[k]);
    for (size_t k = 0; k < e->nh; k++) {
        free(e->h[k].key);
        if (e->h[k].has_last) diag_free(&e->h[k].last);
    }
    free(e->h);
    sj_free(e->events);
    free(e);
}

st_ag_learned *st_ag_engine_learned(st_ag_engine *e) { return &e->learned; }
uint64_t st_ag_engine_steps(const st_ag_engine *e) { return e->steps; }
const sj *st_ag_engine_events(const st_ag_engine *e) { return e->events; }

static void eshort(st_ag_engine *e, const char *key, int64_t t, double x)
{
    ent *en = emap_entry(&e->shortw, key, nullptr);
    if (!en || !st_ag_window_push(&en->w, t, x, SHORT_KEEP_MS)) e->ok = false;
}

static void eslow(st_ag_engine *e, const char *key, int64_t t, double x)
{
    ent *l = emap_get(&e->slow_last, key);
    int64_t last = l ? l->i : INT64_MIN / 2;
    if ((int64_t)((uint64_t)t - (uint64_t)last) >= SLOW_EVERY_MS) {
        ent *ln = emap_entry(&e->slow_last, key, nullptr);
        if (ln) ln->i = t;
        ent *en = emap_entry(&e->sloww, key, nullptr);
        if (!en || !st_ag_window_push(&en->w, t, x, SLOW_KEEP_MS)) e->ok = false;
    }
}

static st_ag_bank *bank_entry(st_ag_learned *l, const char *key)
{
    size_t p = 0;
    while (p < l->n && strcmp(l->keys[p], key) < 0) p++;
    if (p < l->n && !strcmp(l->keys[p], key)) return &l->banks[p];
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 16;
        char **nk = realloc(l->keys, nc * sizeof *nk);
        if (!nk) return nullptr;
        l->keys = nk;
        st_ag_bank *nb = realloc(l->banks, nc * sizeof *nb);
        if (!nb) return nullptr;
        l->banks = nb;
        l->cap = nc;
    }
    char *k = st_strdup(key);
    if (!k) return nullptr;
    memmove(&l->keys[p + 1], &l->keys[p], (l->n - p) * sizeof *l->keys);
    memmove(&l->banks[p + 1], &l->banks[p], (l->n - p) * sizeof *l->banks);
    l->keys[p] = k;
    l->banks[p] = (st_ag_bank){0};
    l->n++;
    return &l->banks[p];
}

static const st_ag_bank *bank_get(const st_ag_learned *l, const char *key)
{
    for (size_t k = 0; k < l->n; k++)
        if (!strcmp(l->keys[k], key)) return &l->banks[k];
    return nullptr;
}

static void elearn(st_ag_engine *e, const char *key, int64_t t, double x)
{
    st_ag_bank *b = bank_entry(&e->learned, key);
    if (!b || !st_ag_bank_push(b, t, x)) e->ok = false;
}

static bool eexpected(const st_ag_engine *e, const char *key, int64_t t, double *exp, double *sd, bool *learned)
{
    const st_ag_bank *b = bank_get(&e->learned, key);
    st_ag_slot s;
    if (b && st_ag_bank_expected(b, t, &s)) {
        *exp = s.mean;
        *sd = sqrt(s.var);
        *learned = true;
        return true;
    }
    const ent *w = emap_get(&e->shortw, key);
    if (w && st_ag_window_median(&w->w, t - 130 * 60000, t - 10 * 60000, 120, exp)) {
        *sd = 0.0;
        *learned = false;
        return true;
    }
    return false;
}

static bool erecent(const st_ag_engine *e, const char *key, int64_t t, int64_t min, double *out)
{
    const ent *w = emap_get(&e->shortw, key);
    int64_t mn = min * 2 - 1;
    return w && st_ag_window_mean(&w->w, t - min * 60000, t + 1, (size_t)(mn > 1 ? mn : 1), out);
}

typedef struct {
    st_ag_finding *v;
    size_t n, cap;
    bool ok;
} fvec;

/* Constat (texte pris). */
static void fpush(fvec *fv, const char *agent, char *class_, const char *chain, const char *level, char *text)
{
    if (fv->ok && fv->n == fv->cap) {
        size_t nc = fv->cap ? fv->cap * 2 : 8;
        st_ag_finding *nv = realloc(fv->v, nc * sizeof *nv);
        if (nv) {
            fv->v = nv;
            fv->cap = nc;
        } else {
            fv->ok = false;
        }
    }
    char *ch = chain ? st_strdup(chain) : nullptr;
    if (!fv->ok || !class_ || !text || (chain && !ch)) {
        fv->ok = false;
        free(class_);
        free(text);
        free(ch);
        return;
    }
    fv->v[fv->n++] = (st_ag_finding){agent, class_, ch, level, text};
}

static double kv_get(const st_ag_kv *v, size_t n, const char *k, bool *has)
{
    for (size_t i = 0; i < n; i++)
        if (!strcmp(v[i].key, k)) {
            if (has) *has = true;
            return v[i].v;
        }
    if (has) *has = false;
    return 0.0;
}

static void agent_signal(st_ag_engine *e, const st_ag_obs *o, fvec *out)
{
    int64_t t = o->t_ms;
    for (size_t c = 0; c < o->n_chains; c++) {
        const st_ag_chain *ch = &o->chains[c];
        if (ch->suspended || !streq(ch->input_state, "receiving")) continue;
        const char *id = ch->id;
        uint64_t total = 0;
        for (size_t k = 0; k < ch->n_sats; k++) total += (uint64_t)ch->sats[k].v;
        if (!total) continue;
        char *k_sats = fmt("%s|sats", id);
        eshort(e, k_sats, t, (double)total);
        elearn(e, k_sats, t, (double)total);
        ent *kn = emap_entry(&e->known_sys, id, nullptr);
        if (!kn) {
            e->ok = false;
            free(k_sats);
            return;
        }
        for (size_t k = 0; k < ch->n_sats; k++) sset_add(&kn->set, &kn->nset, ch->sats[k].key);
        for (size_t k = 0; k < kn->nset; k++) {
            char *key = fmt("%s|sats:%s", id, kn->set[k]);
            eshort(e, key, t, kv_get(ch->sats, ch->n_sats, kn->set[k], nullptr));
            free(key);
        }
        if (ch->n_cn0) {
            double s = -0.0;
            for (size_t k = 0; k < ch->n_cn0; k++) s += ch->cn0[k].v;
            double all = s / (double)ch->n_cn0;
            char *key = fmt("%s|cn0", id);
            eshort(e, key, t, all);
            elearn(e, key, t, all);
            free(key);
            for (size_t k = 0; k < ch->n_cn0; k++) {
                key = fmt("%s|cn0:%s", id, ch->cn0[k].key);
                eshort(e, key, t, ch->cn0[k].v);
                elearn(e, key, t, ch->cn0[k].v);
                free(key);
            }
        }
        double now, exp, sd;
        bool learned;
        if (erecent(e, k_sats, t, 10, &now) && eexpected(e, k_sats, t, &exp, &sd, &learned)) {
            double drop = exp - now;
            bool low = learned ? drop >= fmax(3.0 * fmax(sd, 1.0), 0.2 * exp) && drop >= 3.0
                               : drop >= 0.35 * exp && drop >= 4.0;
            if (low)
                fpush(out, "signal", st_strdup(learned ? "signal.sats_low" : "signal.sats_drop"), id, "warning",
                      learned ? fmt("%.0f satellites au lieu de %.0f d'habitude sous ce ciel (même heure sidérale les "
                                    "jours précédents)",
                                    now, exp)
                              : fmt("%.0f satellites sur les 10 dernières minutes contre %.0f les deux heures d'avant",
                                    now, exp));
        }
        free(k_sats);
        /* C/N0 par bande */
        size_t nd = 0;
        const char **db = malloc((ch->n_cn0 + 1) * sizeof *db);
        double *dd = malloc((ch->n_cn0 + 1) * sizeof *dd);
        bool *dl = malloc(ch->n_cn0 + 1);
        if (!db || !dd || !dl) {
            free(db);
            free(dd);
            free(dl);
            e->ok = false;
            return;
        }
        for (size_t k = 0; k < ch->n_cn0; k++) {
            char *key = fmt("%s|cn0:%s", id, ch->cn0[k].key);
            if (erecent(e, key, t, 10, &now) && eexpected(e, key, t, &exp, &sd, &learned)) {
                double noise = learned ? fmax(3.0 * sd - 4.0, 0.0) : 0.0;
                db[nd] = ch->cn0[k].key;
                dd[nd] = exp - now - noise;
                dl[nd] = learned;
                nd++;
            }
            free(key);
        }
        if (nd) {
            bool all_drop = true, all_learned = true;
            for (size_t k = 0; k < nd; k++) {
                all_drop &= dd[k] >= 4.0;
                all_learned &= dl[k];
            }
            double mean = sum(dd, nd) / (double)nd;
            if (all_drop) {
                ge_ds l = {0};
                for (size_t k = 0; k < nd; k++) {
                    if (k) ge_ds_cat(&l, ", ");
                    ge_ds_cat(&l, st_ag_band_name(db[k]));
                    ge_ds_cat(&l, " −");
                    fx(&l, dd[k], 1);
                }
                fpush(out, "signal", st_strdup(all_learned ? "signal.cn0_low" : "signal.cn0_drop"), id,
                      mean >= 8.0 ? "critical" : "warning",
                      fmt("C/N0 en baisse de %.1f dB-Hz sur toutes les bandes (%s)", mean, l.s ? l.s : ""));
                ge_ds_free(&l);
            } else if (nd >= 2) {
                for (size_t k = 0; k < nd; k++) {
                    double others = -1.7976931348623157e308;
                    for (size_t j = 0; j < nd; j++)
                        if (strcmp(db[j], db[k])) others = fmax(others, dd[j]);
                    if (dd[k] >= 6.0 && others < 2.0)
                        fpush(out, "signal", fmt("signal.band_drop:%s", db[k]), id, "warning",
                              fmt("C/N0 en baisse de %.1f dB-Hz sur la seule bande %s (les autres tiennent)", dd[k],
                                  st_ag_band_name(db[k])));
                }
            }
        }
        free(db);
        free(dd);
        free(dl);
        /* Constellation disparue */
        for (size_t k = 0; kn && k < kn->nset; k++) {
            char *key = fmt("%s|sats:%s", id, kn->set[k]);
            const ent *w = emap_get(&e->shortw, key);
            free(key);
            if (!w) continue;
            size_t nb, nr;
            double *before = between(&w->w, t - 130 * 60000, t - 10 * 60000, &nb);
            double *recent = between(&w->w, t - 5 * 60000, t + 1, &nr);
            if (before && recent && nb >= 120 && nr >= 9) {
                size_t ge3 = 0;
                for (size_t j = 0; j < nb; j++) ge3 += before[j] >= 3.0;
                bool zero = true;
                for (size_t j = 0; j < nr; j++) zero &= recent[j] == 0.0;
                if ((double)ge3 >= 0.8 * (double)nb && zero)
                    fpush(out, "signal", fmt("signal.sys_missing:%s", kn->set[k]), id, "warning",
                          fmt("%s absent du flux depuis 5 min (présent les deux heures d'avant)",
                              st_ag_sys_name(kn->set[k])));
            }
            free(before);
            free(recent);
        }
    }
}

static int64_t first_bad_since(st_ag_engine *e, const char *key, int64_t t)
{
    bool created;
    ent *en = emap_entry(&e->first_bad, key, &created);
    if (!en) {
        e->ok = false;
        return t;
    }
    if (created) en->i = t;
    return en->i;
}

static void agent_flux(st_ag_engine *e, const st_ag_obs *o, fvec *out)
{
    int64_t t = o->t_ms;
    for (size_t c = 0; c < o->n_chains; c++) {
        const st_ag_chain *ch = &o->chains[c];
        if (ch->suspended) continue;
        const char *id = ch->id;
        if (streq(ch->input_state, "absent")) {
            char *pre = fmt("%s|", id);
            size_t pl = strlen(pre);
            for (size_t k = 0; k < e->first_bad.n;)
                if (!strncmp(e->first_bad.v[k].key, pre, pl))
                    emap_remove(&e->first_bad, e->first_bad.v[k].key);
                else
                    k++;
            free(pre);
            ent *li = emap_entry(&e->last_input, id, nullptr);
            if (li) {
                free(li->s);
                li->s = st_strdup("absent");
            }
            bool created;
            ent *as = emap_entry(&e->absent_since, id, &created);
            if (as && created) as->i = t;
            int64_t since = as ? as->i : t;
            if (t - since >= ABSENT_LONG_MS)
                fpush(out, "flux", st_strdup("flux.unplugged_long"), id, "info",
                      fmt("récepteur débranché depuis %I h", (long long)((t - since) / 3600000)));
            continue;
        }
        emap_remove(&e->absent_since, id);
        const char *st = ch->input_state ? ch->input_state : "";
        char *kd = fmt("%s|input_down", id);
        if (!strcmp(st, "connecting") || !strcmp(st, "error")) {
            int64_t since = first_bad_since(e, kd, t);
            if (t - since >= 60000)
                fpush(out, "flux", st_strdup("flux.input_down"), id, "critical",
                      fmt("récepteur injoignable depuis %I s", (long long)((t - since) / 1000)));
        } else {
            emap_remove(&e->first_bad, kd);
        }
        free(kd);
        bool silent = !strcmp(st, "silent") || (!strcmp(st, "receiving") && ch->has_age && ch->last_frame_age_s > 15.0);
        char *ks = fmt("%s|silent", id);
        if (silent) {
            int64_t since = first_bad_since(e, ks, t);
            if (t - since >= 30000) {
                char *age = ch->has_age ? fmt(" (dernière trame il y a %.0f s)", ch->last_frame_age_s) : st_strdup("");
                fpush(out, "flux", st_strdup("flux.receiver_silent"), id, "warning",
                      fmt("récepteur relié mais muet%s", age ? age : ""));
                free(age);
            }
        } else {
            emap_remove(&e->first_bad, ks);
        }
        free(ks);
        /* Décrochages */
        ent *li = emap_entry(&e->last_input, id, nullptr);
        char *prev = li ? li->s : nullptr;
        if (li) li->s = st_strdup(st);
        ent *q = emap_entry(&e->drops, id, nullptr);
        if (!li || !q) {
            free(prev);
            e->ok = false;
            return;
        }
        if (streq(prev, "receiving") && strcmp(st, "receiving") && strcmp(st, "maintenance") && strcmp(st, "disabled") &&
            st[0]) {
            if (q->dqn == q->dqcap) {
                size_t nc = q->dqcap ? q->dqcap * 2 : 8;
                int64_t *nv = realloc(q->dq, nc * sizeof *nv);
                if (nv) {
                    q->dq = nv;
                    q->dqcap = nc;
                }
            }
            if (q->dqn < q->dqcap) q->dq[q->dqn++] = t;
        }
        free(prev);
        size_t drop = 0;
        while (drop < q->dqn && q->dq[drop] < t - 3600000) drop++;
        if (drop) memmove(q->dq, q->dq + drop, (q->dqn - drop) * sizeof *q->dq);
        q->dqn -= drop;
        if (q->dqn >= 6)
            fpush(out, "flux", st_strdup("flux.input_flapping"), id, "warning",
                  fmt("%U coupures du récepteur dans l'heure", (unsigned long long)q->dqn));
        /* Latence */
        if (ch->has_latency) {
            char *k = fmt("%s|lat", id);
            eshort(e, k, t, (double)ch->latency_ms);
            const ent *w = emap_get(&e->shortw, k);
            double n, b;
            if (w && st_ag_window_median(&w->w, t - 5 * 60000, t + 1, 9, &n) &&
                st_ag_window_median(&w->w, t - 130 * 60000, t - 10 * 60000, 120, &b) && n > 1500.0 &&
                n > 2.5 * fmax(b, 100.0))
                fpush(out, "flux", st_strdup("flux.latency"), id, "warning",
                      fmt("latence du flux %.0f ms contre %.0f ms d'habitude", n, b));
            free(k);
        }
        /* Sorties */
        for (size_t i = 0; i < ch->n_outputs; i++) {
            const st_ag_out *s = &ch->outputs[i];
            char *key = fmt("%s|out%U", id, (unsigned long long)i);
            bool bad;
            if (!strcmp(s->kind, "ntrip"))
                bad = strcmp(s->state, "connected") && strcmp(s->state, "waiting_data") && strcmp(s->state, "disabled");
            else if (!strcmp(s->kind, "rinex") || !strcmp(s->kind, "file"))
                bad = false;
            else
                bad = !strcmp(s->state, "error");
            if (!bad) {
                emap_remove(&e->first_bad, key);
                free(key);
                continue;
            }
            int64_t since = first_bad_since(e, key, t);
            free(key);
            int64_t dur = (t - since) / 1000;
            const char *host = s->host ? s->host : s->label;
            const char *err = s->last_error ? s->last_error : "";
            ge_ds el = {0};
            st_str_lower_full(&el, err, strlen(err));
            const char *cl = nullptr, *level = "warning";
            char *text = nullptr;
            if (!strcmp(s->state, "auth_refused")) {
                bool isolated=false;
                for(size_t j2=0;j2<sj_len(o->hub.notices);j2++){
                    const sj *no=sj_at(o->hub.notices,j2);
                    if(strcmp(st_avis_str(no,"kind"),"quarantine")||strcmp(st_avis_str(no,"chain"),id))continue;
                    const char *u=strstr(st_avis_str(no,"hub"),"://");
                    const char *mp=st_avis_str(no,"mountpoint");
                    const char *path=s->label?strrchr(s->label,'/'):nullptr;
                    if(!u||!s->host||!*mp||!path||strcmp(path+1,mp))continue;
                    u+=3;size_t len=strcspn(u,":/");
                    if(len&&len==strlen(s->host)&&!memcmp(u,s->host,len))isolated=true;
                }
                if(isolated){ge_ds_free(&el);continue;}
                cl = "flux.caster_auth";
                level = "critical";
                text = fmt("le caster %s refuse les identifiants", host);
            } else if (!strcmp(s->state, "not_found")) {
                cl = "flux.caster_mount";
                level = "critical";
                text = fmt("le caster %s ne connaît pas ce point de montage", host);
            } else if (!strcmp(s->state, "conflict")) {
                cl = "flux.caster_mount_taken";
                level = "critical";
                text = fmt("le point de montage est déjà alimenté sur %s (autre source)", host);
            } else if (strcmp(s->kind, "ntrip")) {
                cl = "flux.local_output";
                text = fmt("sortie %s en erreur : %s", s->label, err);
            } else if (dur < 90) {
                ge_ds_free(&el);
                continue;
            } else if (strstr(el.s ? el.s : "", "dns") || strstr(el.s ? el.s : "", "resolve") ||
                       strstr(el.s ? el.s : "", "lookup") || strstr(el.s ? el.s : "", "résolution") ||
                       strstr(el.s ? el.s : "", "name or service")) {
                cl = "flux.dns";
                text = fmt("nom du caster %s introuvable (DNS) depuis %I s", host, (long long)dur);
            } else {
                cl = "flux.caster_unreachable";
                ge_ds tail = {0};
                if (err[0]) {
                    ge_ds_cat(&tail, " (");
                    ge_ds_sv(&tail, ge_sv_take_chars(ge_sv_cstr(err), 80));
                    ge_ds_ch(&tail, ')');
                }
                text = fmt("caster %s injoignable depuis %I s%s", host, (long long)dur, tail.s ? tail.s : "");
                ge_ds_free(&tail);
            }
            ge_ds_free(&el);
            fpush(out, "flux", st_strdup(cl), id, level, text);
        }
    }
}

static void agent_materiel(st_ag_engine *e, const st_ag_obs *o, fvec *out)
{
    int64_t t = o->t_ms;
    const st_ag_host *h = &o->host;
    if (h->has_temp) {
        eshort(e, "host|temp", t, (double)h->temp_c);
        const ent *w = emap_get(&e->shortw, "host|temp");
        double k, r2;
        if (w && st_ag_window_slope(&w->w, t - 30 * 60000, t + 1, 40, &k, &r2)) {
            double per_min = k / 60.0, temp = (double)h->temp_c;
            if (temp >= 55.0 && temp < 80.0 && per_min >= 0.1) {
                double eta = (80.0 - temp) / per_min;
                if (eta <= 60.0)
                    fpush(out, "materiel", st_strdup("materiel.temp_rising"), nullptr, "warning",
                          fmt("processeur à %.0f °C, +%.1f °C par 10 min : 80 °C (bridage) dans %.0f min environ", temp,
                              per_min * 10.0, eta));
            }
        }
    }
    for (size_t k = 0; k < h->n_power; k++) {
        const char *p = h->power[k];
        if (!strcmp(p, "under_voltage"))
            fpush(out, "materiel", st_strdup("materiel.undervoltage"), nullptr, "critical",
                  st_strdup("sous-tension en ce moment"));
        else if (!strcmp(p, "under_voltage_occurred"))
            fpush(out, "materiel", st_strdup("materiel.undervoltage_past"), nullptr, "info",
                  st_strdup("une sous-tension a eu lieu depuis le démarrage"));
        else if (!strcmp(p, "throttled"))
            fpush(out, "materiel", st_strdup("materiel.throttled"), nullptr, "warning",
                  st_strdup("processeur bridé en ce moment"));
    }
    if (h->has_disk) {
        eslow(e, "host|disk", t, (double)h->disk_used_pct);
        const ent *w = emap_get(&e->sloww, "host|disk");
        double k, r2;
        if (w && st_ag_window_span(&w->w) >= 2 * 3600000 &&
            st_ag_window_slope(&w->w, t - SLOW_KEEP_MS, t + 1, 20, &k, &r2)) {
            double d = (double)h->disk_used_pct;
            if (k > 0.05 && d < 95.0) {
                double eta_h = (95.0 - d) / k;
                if (eta_h <= 72.0)
                    fpush(out, "materiel", st_strdup("materiel.disk_forecast"), nullptr,
                          eta_h <= 12.0 ? "critical" : "warning",
                          fmt("disque à %.0f %%, +%.1f %% par jour : 95 %% dans %.0f h environ", d, k * 24.0, eta_h));
            }
        }
    }
    if (h->has_rss) {
        eslow(e, "host|rss", t, (double)h->rss_mb);
        const ent *w = emap_get(&e->sloww, "host|rss");
        double k, r2;
        if (w && st_ag_window_span(&w->w) >= 6 * 3600000 &&
            st_ag_window_slope(&w->w, t - SLOW_KEEP_MS, t + 1, 60, &k, &r2)) {
            double grown = k * (double)st_ag_window_span(&w->w) / 3600000.0;
            if (k > 2.0 && r2 >= 0.8 && grown >= 30.0)
                fpush(out, "materiel", st_strdup("materiel.memory_growth"), nullptr, k > 10.0 ? "warning" : "info",
                      fmt("mémoire de la station en hausse régulière : +%.1f Mo/h (%.0f Mo)", k, (double)h->rss_mb));
        }
    }
    if (h->has_cpu) {
        eshort(e, "host|cpu", t, (double)h->cpu_pct);
        double m;
        if (erecent(e, "host|cpu", t, 10, &m) && m >= 90.0)
            fpush(out, "materiel", st_strdup("materiel.cpu"), nullptr, "warning",
                  st_strdup("processeur occupé à plus de 90 % depuis 10 min"));
    }
    if (h->has_clock && !h->clock_synced)
        fpush(out, "materiel", st_strdup("materiel.clock"), nullptr, "warning",
              st_strdup("horloge non synchronisée (NTP)"));
}

static void agent_position(st_ag_engine *e, const st_ag_obs *o, fvec *out)
{
    int64_t t = o->t_ms;
    if (o->maj) fpush(out, "materiel", st_strdup("materiel.maj"), nullptr, "critical", st_strdup(o->maj));
    if (o->config) fpush(out, "materiel", st_strdup("materiel.config"), nullptr, o->config_niveau, st_strdup(o->config));
    for (size_t c = 0; c < o->n_chains; c++) {
        const st_ag_chain *ch = &o->chains[c];
        if (ch->suspended || streq(ch->input_state, "absent")) continue;
        if (ch->has_auto) {
            int64_t dt;
            if (ckd_sub(&dt, t, ch->autonomous.last_solution_ms))
                dt = ch->autonomous.last_solution_ms > 0 ? INT64_MIN : INT64_MAX;
            if (dt >= 0 && dt <= 60000 && st_auto_view_warning(&ch->autonomous))
                fpush(out, "position", st_strdup("position.autonomous_offset"), ch->id, "warning",
                      fmt("écart autonome médian E/N/H : %.2f/%.2f/%.2f m (%U solutions)", ch->autonomous.median_enu_m[0],
                          ch->autonomous.median_enu_m[1], ch->autonomous.median_enu_m[2],
                          (unsigned long long)ch->autonomous.n_solutions));
        }
        if (ch->ecart) {
            const bool saut = ch->ecart == 2;
            fpush(out, "position", st_strdup(saut ? "position.saut" : "position.ecart"), ch->id, saut ? "critical" : "warning",
                  fmt("écart de %U mm à plat et %U mm en hauteur, mesuré depuis %s",
                      (unsigned long long)round(hypot(ch->ecart_enu[0], ch->ecart_enu[1]) * 1000),
                      (unsigned long long)round(fabs(ch->ecart_enu[2]) * 1000), ch->ecart_ref ? ch->ecart_ref : "?"));
        }
        if (!ch->has_offset) continue;
        double d = ch->receiver_offset_m;
        if (d > POSITION_OFFSET_M)
            fpush(out, "position", st_strdup("position.receiver_offset"), ch->id, "warning",
                  fmt("position fixe du récepteur à %.2f m de la position déclarée", d));
        ent *lo = emap_get(&e->last_offset, ch->id);
        if (lo) {
            if (fabs(lo->od - d) > 0.05) {
                lo->od = d;
                lo->ot = t;
            }
        } else {
            lo = emap_entry(&e->last_offset, ch->id, nullptr);
            if (lo) {
                lo->od = d;
                lo->ot = INT64_MIN / 2;
            }
        }
        if (lo && t - lo->ot < 10 * 60000)
            fpush(out, "position", st_strdup("position.fix_changed"), ch->id, "info",
                  st_strdup("la position fixe programmée dans le récepteur vient de changer"));
    }

}

static void agent_records(const st_ag_obs *o, fvec *out)
{
    /* Place des enregistrements (propre au C) : un seul constat pour toutes les sorties, avertissement compris. */
    bool grave;
    char *place = o->place ? st_place_alerte(o->place, &grave) : nullptr;
    if (place) fpush(out, "archives", st_strdup("archives.place"), nullptr, grave ? "critical" : "warning", place);
    for (size_t c = 0; c < o->n_chains; c++) {
        const st_ag_chain *ch = &o->chains[c];
        if (ch->suspended || streq(ch->input_state, "absent")) continue;
        for (size_t k = 0; k < ch->n_outputs; k++) {
            const st_ag_out *s = &ch->outputs[k];
            if (strcmp(s->kind, "rinex") && strcmp(s->kind, "file")) continue;
            const char *err = s->last_error ? s->last_error : "";
            if (!strncmp(err, "envoi", 5)) {
                ge_ds t = {0};
                ge_ds_sv(&t, ge_sv_take_chars(ge_sv_cstr(err), 160));
                fpush(out, "archives", st_strdup("archives.push_failed"), ch->id, "warning",
                      fmt("%s : %s", s->label, t.s ? t.s : ""));
                ge_ds_free(&t);
            } else if (o->place && !strncmp(err, ST_PLACE_MOTIF, strlen(ST_PLACE_MOTIF))) {
                /* En pause : dit par le constat de la place. */
            } else if (!strcmp(err, ST_PLACE_MUET)) {
                fpush(out, "archives", st_strdup("archives.silent"), ch->id, "critical", fmt("%s : %s", s->label, err));
            } else if (!strcmp(s->state, "error")) {
                char *tail = err[0] ? fmt(" (%s)", err) : st_strdup("");
                fpush(out, "archives", st_strdup("archives.write_error"), ch->id, "critical",
                      fmt("%s : écriture impossible%s", s->label, tail ? tail : ""));
                free(tail);
            }
        }
    }
}

static char *utc_of(int64_t ms)
{
    ge_ds d = {0};
    if (!sd_date(&d, ms, SD_RFC3339_SECS)) return nullptr;
    return st_ds_take(&d);
}

static sj *event(const char *at, const char *ev, const st_ag_diag *d, const char *key)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "at_utc", at ? sj_str(at) : sj_null()) && sj_set(o, "event", sj_str(ev)) &&
        sj_set(o, "key", sj_str(key)) && sj_set(o, "class", sj_str(d->class_)) && sj_set(o, "level", sj_str(d->level)) &&
        sj_set(o, "title", sj_str(d->title)) && sj_set(o, "scope", sj_str(d->scope)))
        return o;
    sj_free(o);
    return nullptr;
}

static hyst *hyst_entry(st_ag_engine *e, const char *key)
{
    size_t p = 0;
    while (p < e->nh && strcmp(e->h[p].key, key) < 0) p++;
    if (p < e->nh && !strcmp(e->h[p].key, key)) return &e->h[p];
    if (e->nh == e->caph) {
        size_t nc = e->caph ? e->caph * 2 : 16;
        hyst *nv = realloc(e->h, nc * sizeof *nv);
        if (!nv) return nullptr;
        e->h = nv;
        e->caph = nc;
    }
    char *k = st_strdup(key);
    if (!k) return nullptr;
    memmove(&e->h[p + 1], &e->h[p], (e->nh - p) * sizeof *e->h);
    e->h[p] = (hyst){.key = k};
    e->nh++;
    return &e->h[p];
}

static int cmp_active(const st_ag_diag *a, const st_ag_diag *b)
{
    int la = level_rank(a->level), lb = level_rank(b->level);
    if (la != lb) return lb > la ? 1 : -1;
    if (b->confidence < a->confidence) return -1;
    if (b->confidence > a->confidence) return 1;
    return 0;
}

/* Un diagnostic annoncé pour une chaîne qui ne diffuse plus rien : rien ne prouve qu'il est réglé. */
static bool chaine_muette(const st_ag_obs *o, const hyst *h)
{
    if (!h->raised || !h->has_last || !st_ag_notified(h->last.class_)) return false;
    for (size_t k = 0; k < h->last.n_chains; k++)
        for (size_t c = 0; c < o->n_chains; c++)
            if (o->chains[c].muette && !strcmp(o->chains[c].id, h->last.chains[k])) return true;
    return false;
}

static bool hysteresis(st_ag_engine *e, const st_ag_obs *o, int64_t t, st_ag_diag *diags, size_t nd, st_ag_step *out)
{
    char *at = utc_of(t);
    sj *events = sj_arr();
    bool ok = events != nullptr;
    for (size_t i = 0; ok && i < nd; i++) {
        st_ag_diag *d = &diags[i];
        hyst *h = hyst_entry(e, d->key);
        if (!h) {
            ok = false;
            break;
        }
        h->missing = 0;
        h->seen++;
        h->mark = e->steps;
        if (h->seen == 1) h->since_ms = t;
        const char *was = h->has_last ? h->last.level : nullptr;
        free(d->since_utc);
        d->since_utc = utc_of(h->since_ms);
        if (!h->raised && h->seen >= RAISE_AFTER) {
            h->raised = true;
            ok = sj_push(events, event(at, "raised", d, d->key));
        } else if (h->raised && was && strcmp(was, d->level)) {
            ok = sj_push(events, event(at, "changed", d, d->key));
        }
        if (h->has_last) diag_free(&h->last);
        h->last = *d;
        h->has_last = true;
        *d = (st_ag_diag){0};
    }
    /* clés absentes de ce pas */
    for (size_t k = 0; ok && k < e->nh;) {
        hyst *h = &e->h[k];
        if (h->mark == e->steps || sj_get(o->hub.unknown, h->key) || chaine_muette(o, h)) {
            k++;
            continue;
        }
        h->missing++;
        h->seen = 0;
        if (h->missing >= RESOLVE_AFTER || !h->raised) {
            if (h->raised && h->has_last) ok = sj_push(events, event(at, "resolved", &h->last, h->key));
            free(h->key);
            if (h->has_last) diag_free(&h->last);
            memmove(&e->h[k], &e->h[k + 1], (e->nh - k - 1) * sizeof *e->h);
            e->nh--;
            continue;
        }
        k++;
    }
    free(at);
    size_t na = 0;
    st_ag_diag *active = calloc(e->nh + 1, sizeof *active);
    ok = ok && active;
    for (size_t k = 0; ok && k < e->nh; k++)
        if (e->h[k].raised && e->h[k].has_last) ok = diag_clone(&active[na++], &e->h[k].last);
    if (ok)
        for (size_t i = 1; i < na; i++)
            for (size_t j = i; j > 0 && cmp_active(&active[j - 1], &active[j]) > 0; j--) {
                st_ag_diag x = active[j];
                active[j] = active[j - 1];
                active[j - 1] = x;
            }
    out->active = active;
    out->n_active = na;
    out->events = events;
    return ok;
}

void st_ag_step_free(st_ag_step *s)
{
    st_ag_findings_free(s->findings, s->n_findings);
    st_ag_diags_free(s->active, s->n_active);
    sj_free(s->events);
    *s = (st_ag_step){0};
}

bool st_ag_engine_step(st_ag_engine *e, const st_ag_obs *o, st_ag_step *out)
{
    *out = (st_ag_step){0};
    e->steps++;
    fvec f = {.ok = true};
    agent_signal(e, o, &f);
    agent_flux(e, o, &f);
    agent_materiel(e, o, &f);
    agent_position(e, o, &f);
    agent_records(o, &f);
    st_ag_diag *d = nullptr;
    size_t nd = 0;
    bool ok = f.ok && e->ok && st_ag_coordinate(o, f.v, f.n, &d, &nd);
    if (ok) ok = hysteresis(e, o, o->t_ms, d, nd, out);
    st_ag_diags_free(d, nd);
    out->findings = f.v;
    out->n_findings = f.n;
    for (size_t k = 0; ok && out->events && k < sj_len(out->events); k++) {
        if (sj_len(e->events) >= EVENTS_MAX) {
            /* pop_front */
            sj *v = e->events->a.v[0];
            memmove(&e->events->a.v[0], &e->events->a.v[1], (e->events->a.n - 1) * sizeof(sj *));
            e->events->a.n--;
            sj_free(v);
        }
        ok = sj_push(e->events, sj_clone(sj_at(out->events, k)));
    }
    if (!ok) st_ag_step_free(out);
    return ok;
}

sj *st_ag_engine_learning(const st_ag_engine *e)
{
    sj *o = sj_obj();
    for (size_t k = 0; o && k < e->learned.n; k++) {
        const char *key = e->learned.keys[k];
        size_t kl = strlen(key);
        if (kl < 5 || strcmp(key + kl - 5, "|sats")) continue;
        const st_ag_bank *b = &e->learned.banks[k];
        uint32_t days = 0;
        for (size_t j = 0; j < b->n_slots; j++)
            if (b->slots[j].days > days) days = b->slots[j].days;
        sj *v = sj_obj();
        bool ok = v && sj_set(v, "ready_ratio", sj_f64(round(st_ag_bank_ready_ratio(b) * 1000.0) / 1000.0)) &&
                  sj_set(v, "days_max", sj_u64(days)) && sj_set(v, "ready_after_days", sj_u64(ST_AG_SLOT_READY_DAYS)) &&
                  sj_setn(o, key, kl - 5, v);
        if (!ok) {
            sj_free(v);
            sj_free(o);
            return nullptr;
        }
    }
    return o;
}

/* ---- Learned (serde) --------------------------------------------------------------------- */
void st_ag_learned_free(st_ag_learned *l)
{
    for (size_t k = 0; k < l->n; k++) {
        free(l->keys[k]);
        free(l->banks[k].slots);
    }
    free(l->keys);
    free(l->banks);
    free(l->saved_utc);
    *l = (st_ag_learned){0};
}

static bool as_u32(const sj *v, uint32_t *out)
{
    uint64_t u;
    if (!v || v->kind != SJ_U64 || !sj_as_u64(v, &u) || u > UINT32_MAX) return false;
    *out = (uint32_t)u;
    return true;
}

static bool as_f64n(const sj *v, double *out)
{
    if (!v) return false;
    if (v->kind == SJ_F64) {
        *out = v->f;
        return true;
    }
    if (v->kind == SJ_U64) {
        *out = (double)v->u;
        return true;
    }
    if (v->kind == SJ_I64) {
        *out = (double)v->i;
        return true;
    }
    return false;
}

/* Champ d'une structure serde lue d'un objet (clé unique, sinon refus) ou d'un tableau (rang k ;
 * absent : *v = nullptr). Faux : refus (champ en double). */
static bool field(const sj *o, const char *name, size_t k, const sj **v)
{
    if (o->kind == SJ_ARR) {
        *v = k < sj_len(o) ? sj_at(o, k) : nullptr;
        return true;
    }
    if (sj_count_key(o, name) > 1) return false;
    *v = sj_get(o, name);
    return true;
}

/* `SlotStat` (objet ou tableau de trois, tous requis). */
static bool parse_slot(const sj *s, st_ag_slot *x)
{
    const sj *d, *m, *va;
    if (!s || (s->kind != SJ_OBJ && !(s->kind == SJ_ARR && sj_len(s) == 3))) return false;
    return field(s, "days", 0, &d) && field(s, "mean", 1, &m) && field(s, "var", 2, &va) && as_u32(d, &x->days) &&
           as_f64n(m, &x->mean) && as_f64n(va, &x->var);
}

/* `SlotBank` : `slots` requis, `cur` facultatif (tableau : un ou deux éléments). */
static bool parse_bank(const sj *v, st_ag_bank *b)
{
    *b = (st_ag_bank){0};
    if (!v || (v->kind != SJ_OBJ && !(v->kind == SJ_ARR && sj_len(v) >= 1 && sj_len(v) <= 2))) return false;
    const sj *slots, *cur;
    if (!field(v, "slots", 0, &slots) || !field(v, "cur", 1, &cur)) return false;
    if (!slots || slots->kind != SJ_ARR) return false;
    if (sj_len(slots)) {
        b->slots = calloc(sj_len(slots), sizeof *b->slots);
        if (!b->slots) return false;
    }
    for (size_t k = 0; k < sj_len(slots); k++) {
        st_ag_slot x;
        if (!parse_slot(sj_at(slots, k), &x)) {
            free(b->slots);
            *b = (st_ag_bank){0};
            return false;
        }
        b->slots[b->n_slots++] = x;
    }
    if (cur && !sj_is_null(cur)) {
        uint64_t k, n;
        int64_t day;
        double sum;
        const sj *a0 = sj_at(cur, 0), *a1 = sj_at(cur, 1), *a3 = sj_at(cur, 3);
        bool ok = cur->kind == SJ_ARR && sj_len(cur) == 4 && a0 && a0->kind == SJ_U64 && sj_as_u64(a0, &k) && a1 &&
                  (a1->kind == SJ_U64 || a1->kind == SJ_I64) && sj_as_i64(a1, &day) && as_f64n(sj_at(cur, 2), &sum) &&
                  a3 && a3->kind == SJ_U64 && sj_as_u64(a3, &n) && n <= UINT32_MAX;
        if (!ok) {
            free(b->slots);
            *b = (st_ag_bank){0};
            return false;
        }
        b->has_cur = true;
        b->cur_k = (size_t)k;
        b->cur_day = day;
        b->cur_sum = sum;
        b->cur_n = (uint32_t)n;
    }
    return true;
}

bool st_ag_learned_parse(const char *s, size_t n, st_ag_learned *l)
{
    *l = (st_ag_learned){0};
    sj *v = sj_parse_multi(s, n);
    const sj *ver = nullptr, *banks = nullptr, *su = nullptr;
    /* objet, ou tableau de trois au plus (champs `default` : absents permis) */
    bool ok = v && (v->kind == SJ_OBJ || (v->kind == SJ_ARR && sj_len(v) <= 3)) && field(v, "version", 0, &ver) &&
              field(v, "banks", 1, &banks) && field(v, "saved_utc", 2, &su);
    if (ok && ver) ok = as_u32(ver, &l->version);
    if (ok && banks) {
        ok = banks->kind == SJ_OBJ;
        for (size_t k = 0; ok && k < banks->o.n; k++) {
            st_ag_bank b;
            ok = parse_bank(banks->o.m[k].v, &b);
            if (!ok) break;
            char *key = st_strndup(banks->o.m[k].k, banks->o.m[k].kn);
            st_ag_bank *dst = key ? bank_entry(l, key) : nullptr;
            free(key);
            if (!dst) {
                free(b.slots);
                ok = false;
                break;
            }
            free(dst->slots);
            *dst = b;
        }
    }
    if (ok && su && !sj_is_null(su)) {
        const char *p;
        size_t pn;
        ok = sj_as_str(su, &p, &pn);
        if (ok) l->saved_utc = st_strndup(p, pn);
        if (!l->saved_utc) ok = false;
    }
    sj_free(v);
    if (!ok) st_ag_learned_free(l);
    return ok;
}

static void jf64(ge_ds *d, double x)
{
    sj *v = sj_f64(x);
    if (v) sj_write(d, v);
    sj_free(v);
}

void st_ag_learned_json(ge_ds *d, const st_ag_learned *l)
{
    st_ds_printf(d, "{\"version\":%u,\"banks\":{", l->version);
    for (size_t k = 0; k < l->n; k++) {
        if (k) ge_ds_ch(d, ',');
        sj *key = sj_str(l->keys[k]);
        if (key) sj_write(d, key);
        sj_free(key);
        ge_ds_cat(d, ":{\"slots\":[");
        const st_ag_bank *b = &l->banks[k];
        for (size_t j = 0; j < b->n_slots; j++) {
            st_ds_printf(d, "%s{\"days\":%u,\"mean\":", j ? "," : "", b->slots[j].days);
            jf64(d, b->slots[j].mean);
            ge_ds_cat(d, ",\"var\":");
            jf64(d, b->slots[j].var);
            ge_ds_ch(d, '}');
        }
        ge_ds_cat(d, "],\"cur\":");
        if (b->has_cur) {
            st_ds_printf(d, "[%zu,%lld,", b->cur_k, (long long)b->cur_day);
            jf64(d, b->cur_sum);
            st_ds_printf(d, ",%u]", b->cur_n);
        } else {
            ge_ds_cat(d, "null");
        }
        ge_ds_ch(d, '}');
    }
    ge_ds_cat(d, "},\"saved_utc\":");
    if (l->saved_utc) {
        sj *v = sj_str(l->saved_utc);
        if (v) sj_write(d, v);
        sj_free(v);
    } else {
        ge_ds_cat(d, "null");
    }
    ge_ds_ch(d, '}');
}

void st_ag_learned_load(const char *path, st_ag_learned *l)
{
    size_t n;
    char *s = sd_read_utf8(path, 64u << 20, &n);
    if (!s || !st_ag_learned_parse(s, n, l)) *l = (st_ag_learned){0};
    free(s);
}

void st_ag_learned_save(const char *path, st_ag_learned *l)
{
    l->version = 1;
    free(l->saved_utc);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    l->saved_utc = utc_of((int64_t)ts.tv_sec * 1000);
    ge_ds j = {0}, tmp = {0};
    st_ag_learned_json(&j, l);
    /* `path.with_extension("json.tmp")` */
    const char *dot = strrchr(path, '.'), *slash = strrchr(path, '/');
    if (dot && (!slash || dot > slash + 1))
        ge_ds_catn(&tmp, path, (size_t)(dot - path));
    else
        ge_ds_cat(&tmp, path);
    ge_ds_cat(&tmp, ".json.tmp");
    FILE *f = fopen(tmp.s, "wb");
    bool ok = f && fwrite(j.s, 1, j.len, f) == j.len;
    if (f && fclose(f) != 0) ok = false;
    if (ok) (void)rename(tmp.s, path);
    ge_ds_free(&j);
    ge_ds_free(&tmp);
}

/* ---- Rapport ----------------------------------------------------------------------------- */
void st_ag_report_free(st_ag_report *r)
{
    st_ag_diags_free(r->active, r->n_active);
    st_ag_findings_free(r->findings, r->n_findings);
    sj_free(r->events);
    sj_free(r->learning);
    sj_free(r->fleet);
    *r = (st_ag_report){0};
}

sj *st_ag_fleet_json(const st_ag_fleet *f)
{
    sj *o = sj_obj(), *ev = sj_arr();
    bool ok = o && ev && sj_set(o, "reporting", sj_u64(f->reporting));
    for (size_t k = 0; ok && k < f->n_events; k++) {
        const st_ag_fleet_event *e = &f->events[k];
        sj *x = sj_obj();
        ok = x && sj_set(x, "family", sj_str(e->family)) && sj_set(x, "count", sj_u64(e->count)) &&
             sj_set(x, "total", sj_u64(e->total)) && sj_set(x, "label", sj_str(e->label)) &&
             sj_set(x, "cause", sj_str(e->cause)) && sj_set(x, "since_utc", e->since_utc ? sj_str(e->since_utc) : sj_null()) &&
             sj_set(x, "includes_you", sj_bool(e->includes_you)) && sj_push(ev, x);
        if (!ok) sj_free(x);
    }
    if (ok && sj_set(o, "events", ev)) return o;
    sj_free(ev);
    sj_free(o);
    return nullptr;
}

/* ---- `FleetContext` lu comme serde (from_value) ------------------------------------------ */
static bool de_u32(const sj *v, uint32_t *out)
{
    if (!v || v->kind != SJ_U64 || v->u > UINT32_MAX) return false;
    *out = (uint32_t)v->u;
    return true;
}

static bool de_str(const sj *v, const char **out)
{
    if (!v || v->kind != SJ_STR || memchr(v->s.p, 0, v->s.n)) return false;
    char *d = st_strndup(v->s.p, v->s.n);
    *out = d;
    return d != nullptr;
}

static void event_clear(st_ag_fleet_event *e)
{
    free((char *)e->family);
    free((char *)e->label);
    free((char *)e->cause);
    free((char *)e->since_utc);
    *e = (st_ag_fleet_event){0};
}

/* Champ k de `FleetEvent` (ordre de la structure). */
static bool event_field(st_ag_fleet_event *e, int k, const sj *v)
{
    switch (k) {
    case 0: return de_str(v, &e->family);
    case 1: return de_u32(v, &e->count);
    case 2: return de_u32(v, &e->total);
    case 3: return de_str(v, &e->label);
    case 4: return de_str(v, &e->cause);
    case 5: return v->kind == SJ_NULL || de_str(v, &e->since_utc);
    default:
        if (v->kind != SJ_BOOL) return false;
        e->includes_you = v->b;
        return true;
    }
}

static bool event_parse(const sj *v, st_ag_fleet_event *e)
{
    static const char *const names[] = {"family", "count", "total", "label", "cause", "since_utc", "includes_you"};
    bool seen[7] = {0}, ok = true;
    *e = (st_ag_fleet_event){0};
    if (v->kind == SJ_OBJ) {
        for (size_t m = 0; ok && m < v->o.n; m++)
            for (int k = 0; k < 7; k++)
                if (v->o.m[m].kn == strlen(names[k]) && !memcmp(v->o.m[m].k, names[k], v->o.m[m].kn)) {
                    ok = event_field(e, k, v->o.m[m].v);
                    seen[k] = true;
                    break;
                }
    } else if (v->kind == SJ_ARR) {
        ok = v->a.n <= 7;
        for (size_t m = 0; ok && m < v->a.n; m++) {
            ok = event_field(e, (int)m, v->a.v[m]);
            seen[m] = true;
        }
    } else {
        ok = false;
    }
    /* family, count, total : obligatoires ; label, cause : "" par défaut. */
    ok = ok && seen[0] && seen[1] && seen[2];
    if (ok && !e->label) ok = (e->label = st_strdup("")) != nullptr;
    if (ok && !e->cause) ok = (e->cause = st_strdup("")) != nullptr;
    if (!ok) event_clear(e);
    return ok;
}

void st_ag_fleet_clear(st_ag_fleet *f)
{
    st_ag_fleet_event *ev = (st_ag_fleet_event *)f->events;
    for (size_t k = 0; k < f->n_events; k++) event_clear(&ev[k]);
    free(ev);
    *f = (st_ag_fleet){0};
}

static bool fleet_events(const sj *v, st_ag_fleet *f)
{
    if (v->kind != SJ_ARR) return false;
    st_ag_fleet_event *ev = v->a.n ? calloc(v->a.n, sizeof *ev) : nullptr;
    if (v->a.n && !ev) return false;
    f->events = ev;
    for (size_t k = 0; k < v->a.n; k++) {
        if (!event_parse(v->a.v[k], &ev[k])) return false;
        f->n_events++;
    }
    return true;
}

bool st_ag_fleet_parse(const sj *v, st_ag_fleet *out)
{
    *out = (st_ag_fleet){0};
    bool ok = v != nullptr;
    if (ok && v->kind == SJ_OBJ) {
        /* Clés triées et uniques (Value) ; champs inconnus ignorés. */
        for (size_t m = 0; ok && m < v->o.n; m++) {
            const sj_member *x = &v->o.m[m];
            if (x->kn == 9 && !memcmp(x->k, "reporting", 9))
                ok = de_u32(x->v, &out->reporting);
            else if (x->kn == 6 && !memcmp(x->k, "events", 6))
                ok = fleet_events(x->v, out);
        }
    } else if (ok && v->kind == SJ_ARR) {
        ok = v->a.n <= 2 && (v->a.n < 1 || de_u32(v->a.v[0], &out->reporting)) &&
             (v->a.n < 2 || fleet_events(v->a.v[1], out));
    } else {
        ok = false;
    }
    if (!ok) st_ag_fleet_clear(out);
    return ok;
}

static double best_ratio(const sj *learning)
{
    double best = 0.0;
    if (!learning || learning->kind != SJ_OBJ) return 0.0;
    for (size_t k = 0; k < learning->o.n; k++) {
        double r;
        if (sj_as_f64(sj_get(learning->o.m[k].v, "ready_ratio"), &r)) best = fmax(best, r);
    }
    return best;
}

sj *st_ag_report_json(const st_ag_report *r)
{
    static const char *const A[6][3] = {
        {"signal", "Signal", "satellites et C/N0 par bande, comparés au même ciel les jours précédents"},
        {"flux", "Flux", "récepteur, latence, casters et sorties locales"},
        {"materiel", "Matériel", "température et prévision, alimentation, disque, mémoire, horloge"},
        {"position", "Position", "position fixe du récepteur et contrôle de position du hub"},
        {"archives", "Enregistrements", "RINEX et RTCM en écriture, envois"},
        {"coordinateur", "Coordinateur", "rapproche les constats, cause la plus probable, contexte du réseau"}};
    sj *agents = sj_arr();
    bool ok = agents != nullptr;
    for (int a = 0; ok && a < 6; a++) {
        bool coord = !strcmp(A[a][0], "coordinateur");
        size_t n = 0;
        const char *worst = nullptr;
        if (coord) {
            n = r->n_active;
            for (size_t k = 0; k < r->n_active; k++)
                if (!worst || level_rank(r->active[k].level) >= level_rank(worst)) worst = r->active[k].level;
        } else {
            for (size_t k = 0; k < r->n_findings; k++)
                if (!strcmp(r->findings[k].agent, A[a][0])) {
                    n++;
                    if (!worst || level_rank(r->findings[k].level) >= level_rank(worst)) worst = r->findings[k].level;
                }
        }
        char *note;
        if (!strcmp(A[a][0], "signal")) {
            double best = best_ratio(r->learning);
            note = best >= 0.99 ? st_strdup("ciel appris sur tout le jour sidéral")
                                : fmt("ciel appris sur %.0f %% du jour sidéral (complet après 3 jours) ; ruptures "
                                      "brusques suivies dès maintenant",
                                      best * 100.0);
        } else if (coord) {
            if (r->fleet)
                note = fmt("contexte du réseau : %U base(s) suivie(s), %U événement(s) commun(s)",
                           (unsigned long long)sj_get(r->fleet, "reporting")->u,
                           (unsigned long long)sj_len(sj_get(r->fleet, "events")));
            else
                note = st_strdup(r->hub_configured ? "contexte du réseau pas encore rendu par le hub"
                                                   : "sans hub : diagnostics locaux seulement");
        } else {
            note = st_strdup("");
        }
        const char *state = !worst ? "ok" : !strcmp(worst, "critical") ? "alert" : !strcmp(worst, "warning") ? "watch" : "info";
        sj *o = sj_obj();
        ok = note && o && sj_set(o, "id", sj_str(A[a][0])) && sj_set(o, "name", sj_str(A[a][1])) &&
             sj_set(o, "role", sj_str(A[a][2])) && sj_set(o, "findings", sj_u64(n)) && sj_set(o, "state", sj_str(state)) &&
             sj_set(o, "note", sj_str(note)) && sj_push(agents, o);
        if (!ok) sj_free(o);
        free(note);
    }
    sj *diags = sj_arr(), *findings = sj_arr(), *events = sj_arr();
    ok = ok && diags && findings && events;
    for (size_t k = 0; ok && k < r->n_active; k++) ok = sj_push(diags, st_ag_diag_json(&r->active[k]));
    for (size_t k = 0; ok && k < r->n_findings; k++) ok = sj_push(findings, st_ag_finding_json(&r->findings[k]));
    size_t ne = r->events ? sj_len(r->events) : 0;
    for (size_t k = 0; ok && k < ne && k < 100; k++) ok = sj_push(events, sj_clone(sj_at(r->events, ne - 1 - k)));
    char *at = utc_of(r->at_ms);
    sj *o = sj_obj();
    ok = ok && o && sj_set(o, "running", sj_bool(r->running)) && sj_set(o, "step_s", sj_u64(ST_AG_STEP_S)) &&
         sj_set(o, "at_utc", at ? sj_str(at) : sj_null()) && sj_set(o, "steps", sj_u64(r->steps)) &&
         sj_set(o, "agents", agents) && (agents = nullptr, sj_set(o, "diagnoses", diags)) &&
         (diags = nullptr, sj_set(o, "findings", findings)) && (findings = nullptr, sj_set(o, "events", events)) &&
         (events = nullptr, sj_set(o, "learning", r->learning ? sj_clone(r->learning) : sj_null())) &&
         sj_set(o, "fleet", r->fleet ? sj_clone(r->fleet) : sj_null()) && sj_set(o, "external_ai", sj_bool(false));
    free(at);
    sj_free(agents);
    sj_free(diags);
    sj_free(findings);
    sj_free(events);
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

sj *st_ag_telemetry_summary(const st_ag_report *r)
{
    if (!r->steps) return nullptr;
    sj *d = sj_arr();
    bool ok = d != nullptr;
    for (size_t k = 0; ok && k < r->n_active && k < 20; k++) {
        const st_ag_diag *x = &r->active[k];
        sj *o = sj_obj(), *ag = sj_arr();
        ok = o && ag;
        for (size_t j = 0; ok && j < x->n_agents; j++) ok = sj_push(ag, sj_str(x->agents[j]));
        ok = ok && sj_set(o, "class", sj_str(x->class_)) && sj_set(o, "family", sj_str(x->family)) &&
             sj_set(o, "level", sj_str(x->level)) && sj_set(o, "confidence", sj_f64(x->confidence)) &&
             sj_set(o, "agents", ag) && (ag = nullptr, sj_set(o, "since_utc", x->since_utc ? sj_str(x->since_utc) : sj_null())) &&
             sj_push(d, o);
        if (!ok) sj_free(o);
        sj_free(ag);
    }
    sj *o = sj_obj();
    bool has_l = r->learning && r->learning->kind == SJ_OBJ;
    ok = ok && o && sj_set(o, "v", sj_u64(1)) && sj_set(o, "steps", sj_u64(r->steps)) && sj_set(o, "diagnoses", d) &&
         (d = nullptr, sj_set(o, "learning_ratio", has_l ? sj_f64(best_ratio(r->learning)) : sj_null()));
    sj_free(d);
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

/* ---- observation.rs ---------------------------------------------------------------------- */
bool st_ag_cn0_by_band(const st_sat_view *sky, size_t n, st_ag_kv **out, size_t *nout)
{
    typedef struct {
        char b[8];
        double s;
        uint32_t c;
    } acc_t;
    acc_t acc[64];
    size_t na = 0;
    for (size_t i = 0; i < n; i++) {
        const st_sat_view *s = &sky[i];
        if (s->has_el && s->el < 15.0) continue;
        /* meilleur signal du satellite par bande (BTreeMap) */
        acc_t best[64];
        size_t nb = 0;
        for (size_t j = 0; j < s->n_cnr; j++) {
            ge_sv first = ge_sv_take_chars(ge_sv_cstr(s->cnr[j].sig), 1);
            char b[8] = {0};
            memcpy(b, first.p, first.n < 7 ? first.n : 7);
            size_t p = 0;
            while (p < nb && strcmp(best[p].b, b)) p++;
            if (p == nb && nb < 64) {
                memcpy(best[nb].b, b, sizeof b);
                best[nb].s = -1.7976931348623157e308;
                nb++;
            }
            if (p < nb && s->cnr[j].cnr > best[p].s) best[p].s = s->cnr[j].cnr;
        }
        for (size_t j = 0; j < nb; j++) {
            if (!(best[j].s > 0.0)) continue;
            size_t p = 0;
            while (p < na && strcmp(acc[p].b, best[j].b)) p++;
            if (p == na && na < 64) {
                memcpy(acc[na].b, best[j].b, sizeof acc[na].b);
                acc[na].s = 0.0;
                acc[na].c = 0;
                na++;
            }
            if (p < na) {
                acc[p].s += best[j].s;
                acc[p].c++;
            }
        }
    }
    /* triés par bande, au moins 3 satellites */
    for (size_t i = 1; i < na; i++)
        for (size_t j = i; j > 0 && strcmp(acc[j - 1].b, acc[j].b) > 0; j--) {
            acc_t t = acc[j];
            acc[j] = acc[j - 1];
            acc[j - 1] = t;
        }
    st_ag_kv *v = calloc(na + 1, sizeof *v);
    size_t k = 0;
    if (!v) return false;
    for (size_t i = 0; i < na; i++) {
        if (acc[i].c < 3) continue;
        char *key = st_strdup(acc[i].b);
        if (!key) break;
        v[k].key = key;
        v[k].v = round(acc[i].s / (double)acc[i].c * 10.0) / 10.0;
        k++;
    }
    *out = v;
    *nout = k;
    return true;
}

const char *st_ag_out_kind_host(const char *label, char **host)
{
    *host = nullptr;
    if (!strncmp(label, "ntrip", 5)) {
        /* dernier mot ; avant le premier « / » ; partie avant le dernier « : » */
        ge_ws_iter it = ge_ws(ge_sv_cstr(label));
        ge_sv w, last = {nullptr, 0};
        bool any = false;
        while (ge_ws_next(&it, &w)) {
            last = w;
            any = true;
        }
        if (any) {
            const char *sl = memchr(last.p, '/', last.n);
            size_t hp = sl ? (size_t)(sl - last.p) : last.n;
            size_t c = hp;
            while (c > 0 && last.p[c - 1] != ':') c--;
            if (c > 0) *host = st_strndup(last.p, c - 1);
        }
        return "ntrip";
    }
    if (!strncmp(label, "rinex", 5)) return "rinex";
    if (!strncmp(label, "fichiers", 8)) return "file";
    if (!strncmp(label, "serveur tcp", 11)) return "tcp_server";
    if (!strncmp(label, "caster local", 12)) return "ntrip_caster";
    if (!strncmp(label, "série", strlen("série"))) return "serial";
    return "other";
}

/* ---- Tâche ------------------------------------------------------------------------------- */
static st_ag_report REPORT;

const st_ag_report *st_agents_report(void) { return &REPORT; }

struct st_ag_task {
    struct event_base *base;
    struct event *timer;
    st_ag_engine *eng;
    char *file;
    st_ag_collect_fn collect;
    st_ag_release_fn release;
    void *ctx;
    struct timespec last_save;
    uint64_t step_s;
    bool started;
};

static int64_t wall_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void tick(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_ag_task *t = arg;
    if (!t->started) {
        /* `interval` : premier pas tout de suite après l'attente, puis tous les `step` */
        t->started = true;
        struct timeval tv = {(time_t)t->step_s, 0};
        event_free(t->timer);
        t->timer = event_new(t->base, -1, EV_PERSIST, tick, t);
        if (!t->timer || event_add(t->timer, &tv)) return;
    }
    st_ag_obs o = {0};
    void *scratch = nullptr;
    if (!t->collect(t->ctx, wall_ms(), &o, &scratch)) {
        /* relevé incomplet (mémoire épuisée) : rendu tel quel, pas de pas */
        if (t->release) t->release(t->ctx, scratch);
        return;
    }
    st_ag_step s;
    bool ok = st_ag_engine_step(t->eng, &o, &s);
    if (ok) {
        for (size_t k = 0; k < sj_len(s.events); k++) {
            const sj *e = sj_at(s.events, k);
            const char *level = "info", *ev = "raised", *title = "", *scope = "", *key = "", *cl = "";
            size_t n;
            (void)sj_as_str(sj_get(e, "level"), &level, &n);
            (void)sj_as_str(sj_get(e, "event"), &ev, &n);
            (void)sj_as_str(sj_get(e, "title"), &title, &n);
            (void)sj_as_str(sj_get(e, "scope"), &scope, &n);
            (void)sj_as_str(sj_get(e, "key"), &key, &n);
            (void)sj_as_str(sj_get(e, "class"), &cl, &n);
            char *msg = !strcmp(ev, "resolved")
                            ? fmt("agents : résolu — %s", title)
                            : fmt("agents : %s%s", title, !strcmp(scope, "commun") ? " (commun à plusieurs bases)" : "");
            st_log("info", "station_core::agents", "[agents] %s %s : %s", ev, key, title);
            if (st_ag_notified(cl)) {
                char *k2 = fmt("agents:%s", key);
                st_notify_suivre(!strcmp(ev, "resolved") ? "resolved" : ev, k2 ? k2 : "", level, msg ? msg : "");
                free(k2);
            }
            free(msg);
        }
        bool hubc = REPORT.hub_configured; /* fixé au départ de la tâche */
        st_ag_report_free(&REPORT);
        REPORT.running = true;
        REPORT.hub_configured = hubc;
        REPORT.at_ms = o.t_ms;
        REPORT.active = s.active;
        REPORT.n_active = s.n_active;
        REPORT.findings = s.findings;
        REPORT.n_findings = s.n_findings;
        REPORT.events = sj_clone(st_ag_engine_events(t->eng));
        REPORT.learning = st_ag_engine_learning(t->eng);
        REPORT.fleet = o.hub.fleet ? st_ag_fleet_json(o.hub.fleet) : nullptr;
        REPORT.steps = st_ag_engine_steps(t->eng);
        sj_free(s.events);
    }
    if (t->release) t->release(t->ctx, scratch);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec - t->last_save.tv_sec >= 600) {
        st_ag_learned_save(t->file, st_ag_engine_learned(t->eng));
        t->last_save = now;
    }
}

st_ag_task *st_agents_start(struct event_base *base, const char *state_dir, bool hub_configured,
                            st_ag_collect_fn collect, st_ag_release_fn release, void *ctx)
{
    st_ag_task *t = calloc(1, sizeof *t);
    if (!t) return nullptr;
    t->base = base;
    t->collect = collect;
    t->release = release;
    t->ctx = ctx;
    ge_ds f = {0};
    sd_join(&f, state_dir, ST_AG_LEARNED_FILE);
    t->file = st_ds_take(&f);
    st_ag_learned l;
    st_ag_learned_load(t->file ? t->file : "", &l);
    size_t nbanks = l.n;
    t->eng = st_ag_engine_new(&l);
    if (!t->file || !t->eng) {
        st_ag_learned_free(&l);
        st_agents_stop(t);
        return nullptr;
    }
    st_ag_report_free(&REPORT);
    REPORT.running = true;
    REPORT.hub_configured = hub_configured;
    st_log("info", "station_core::agents", "agents de la station : %zu indicateur(s) du ciel déjà appris", nbanks);
    /* STATION_AGENTS_STEP_S (1 à 300), défaut 30 */
    uint64_t step = ST_AG_STEP_S, v;
    const char *e = getenv("STATION_AGENTS_STEP_S");
    if (e && ge_utf8_valid(e, strlen(e)) && ge_parse_uint(ge_sv_cstr(e), UINT64_MAX, &v))
        step = v < 1 ? 1 : v > 300 ? 300 : v;
    t->step_s = step;
    clock_gettime(CLOCK_MONOTONIC, &t->last_save);
    t->timer = evtimer_new(base, tick, t);
    struct timeval tv = {(time_t)(step < 12 ? step : 12), 0};
    if (!t->timer || evtimer_add(t->timer, &tv)) {
        st_agents_stop(t);
        return nullptr;
    }
    return t;
}

void st_agents_stop(st_ag_task *t)
{
    if (!t) return;
    if (t->timer) event_free(t->timer);
    st_ag_engine_free(t->eng);
    free(t->file);
    free(t);
    st_ag_report_free(&REPORT);
}
