/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/pilier.rs. Voir st_pilier.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_pilier.h"

#include <math.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_station.h"
#include "gnss_engine/ge_baseline.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_motion.h"
#include "gnss_engine/ge_stream.h"
#include "gnss_engine/ge_time.h"
#include "../../station/src/st_util.h"

int64_t st_pilier_window_of(const char *env)
{
    int64_t v = 600;
    if (env) {
        int64_t x;
        if (ge_parse_int(ge_sv_cstr(env), INT64_MIN, INT64_MAX, &x)) v = x;
    }
    if (v < 10) v = 10;
    /* `* 1000` replié (overflow-checks désactivé en version optimisée). */
    return (int64_t)((uint64_t)v * 1000u);
}

int64_t st_pilier_window_ms(void) { return st_pilier_window_of(getenv("STATION_PILIER_WINDOW_S")); }

/* ---- État partagé ------------------------------------------------------------------------ */
typedef struct {
    char *id;
    char *reference;
    ge_track track;
    sj *last; /* nullptr : None */
    char *note;
} entry_t;

struct st_pilier {
    entry_t *e;
    size_t n, cap;
};

st_pilier *st_pilier_new(void) { return calloc(1, sizeof(st_pilier)); }

static void entry_free(entry_t *e)
{
    free(e->id);
    free(e->reference);
    ge_track_free(&e->track);
    sj_free(e->last);
    free(e->note);
}

void st_pilier_free(st_pilier *p)
{
    if (!p) return;
    for (size_t k = 0; k < p->n; k++) entry_free(&p->e[k]);
    free(p->e);
    free(p);
}

static entry_t *find(const st_pilier *p, const char *id)
{
    for (size_t k = 0; k < p->n; k++)
        if (strcmp(p->e[k].id, id) == 0) return &p->e[k];
    return nullptr;
}

ge_track *st_pilier_track(st_pilier *p, const char *id)
{
    entry_t *e = find(p, id);
    return e ? &e->track : nullptr;
}

static int cmp_entry(const void *a, const void *b)
{
    const entry_t *x = *(entry_t *const *)a, *y = *(entry_t *const *)b;
    return strcmp(x->id, y->id);
}

static sj *v3(const double v[3])
{
    sj *a = sj_arr();
    for (int k = 0; a && k < 3; k++)
        if (!sj_push(a, sj_f64(v[k]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

/* Entrées triées par identifiant (ordre de `status` ; `conditions` suit aussi cet ordre). */
static entry_t **sorted(const st_pilier *p)
{
    entry_t **v = malloc((p->n + 1) * sizeof *v);
    if (!v) return nullptr;
    for (size_t k = 0; k < p->n; k++) v[k] = &p->e[k];
    qsort(v, p->n, sizeof *v, cmp_entry);
    return v;
}

sj *st_pilier_status(const st_pilier *p, int64_t now, int64_t window_ms)
{
    sj *o = sj_obj(), *chains = sj_arr();
    entry_t **v = sorted(p);
    bool ok = o && chains && v;
    for (size_t k = 0; ok && k < p->n; k++) {
        const entry_t *e = v[k];
        sj *c = sj_obj();
        double m[3];
        bool has_m = ge_track_median(&e->track, m);
        ok = c && sj_set(c, "id", sj_str(e->id)) && sj_set(c, "reference", sj_str(e->reference)) &&
             sj_set(c, "state", sj_str(ge_track_state(&e->track, now))) &&
             sj_set(c, "fixed_pct", sj_f64(ge_track_fixed_pct(&e->track))) &&
             sj_set(c, "median_enu_m", has_m ? v3(m) : sj_null()) &&
             sj_set(c, "jump_enu_m", e->track.has_jump ? v3(e->track.jump) : sj_null()) &&
             sj_set(c, "jump_at_ms", e->track.has_jump_at ? sj_i64(e->track.jump_at) : sj_null()) &&
             sj_set(c, "last", e->last ? sj_clone(e->last) : sj_null()) &&
             sj_set(c, "note", e->note ? sj_str(e->note) : sj_null()) &&
             sj_set(c, "window_s", sj_i64(window_ms / 1000)) && sj_push(chains, c);
        if (!ok) sj_free(c);
    }
    free(v);
    if (ok && sj_set(o, "chains", chains)) return o;
    if (!ok) sj_free(chains);
    sj_free(o);
    return nullptr;
}

/* `fmt_cm` : `format!("{:+.1}", v * 100.0).replace('.', ",")`. */
static void fmt_cm(ge_ds *d, double v)
{
    double x = v * 100.0;
    if (isnan(x)) {
        ge_ds_cat(d, "NaN");
        return;
    }
    if (!signbit(x)) ge_ds_ch(d, '+');
    size_t from = d->len;
    ge_ds_fixed(d, x, 0, 1);
    for (size_t k = from; k < d->len; k++)
        if (d->s[k] == '.') d->s[k] = ',';
}

void st_pilier_conds_free(st_pilier_cond *c, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        free(c[k].key);
        free(c[k].message);
    }
    free(c);
}

int st_pilier_ecart(const st_pilier *p, const char *id, int64_t now, double enu[3], const char **reference)
{
    for (size_t k = 0; k < p->n; k++) {
        const entry_t *e = &p->e[k];
        if (strcmp(e->id, id) != 0) continue;
        const char *st = ge_track_state(&e->track, now);
        const int r = !strcmp(st, "moved") ? 2 : !strcmp(st, "drift") ? 1 : 0;
        *reference = e->reference;
        if (r == 2 && e->track.has_jump) memcpy(enu, e->track.jump, sizeof e->track.jump);
        else if (r == 1) (void)ge_track_median(&e->track, enu);
        return r;
    }
    return 0;
}

bool st_pilier_conditions(const st_pilier *p, int64_t now, int64_t window_ms, st_pilier_cond **out, size_t *n)
{
    *out = nullptr;
    *n = 0;
    entry_t **v = sorted(p);
    st_pilier_cond *c = calloc(p->n + 1, sizeof *c);
    if (!v || !c) {
        free(v);
        free(c);
        return false;
    }
    size_t m = 0;
    bool ok = true;
    for (size_t k = 0; ok && k < p->n; k++) {
        const entry_t *e = v[k];
        const char *st = ge_track_state(&e->track, now);
        bool moved = strcmp(st, "moved") == 0, drift = strcmp(st, "drift") == 0;
        if (!moved && !drift) continue;
        double a[3] = {0, 0, 0};
        if (moved) {
            if (e->track.has_jump) memcpy(a, e->track.jump, sizeof a);
        } else if (!ge_track_median(&e->track, a)) {
            a[0] = a[1] = a[2] = 0.0;
        }
        ge_ds key = {0}, msg = {0};
        st_ds_printf(&key, "pilier:%s", e->id);
        st_ds_printf(&msg, "chaîne %s : %s %s (est ", e->id,
                     moved ? "mouvement brusque de l'antenne mesuré depuis"
                           : "la position mesurée depuis",
                     e->reference);
        if (drift) {
            /* « … depuis {ref} s'écarte de la position déclarée (est … » */
            msg.len -= strlen(" (est ");
            msg.s[msg.len] = 0;
            ge_ds_cat(&msg, " s'écarte de la position déclarée (est ");
        }
        fmt_cm(&msg, a[0]);
        ge_ds_cat(&msg, " cm, nord ");
        fmt_cm(&msg, a[1]);
        ge_ds_cat(&msg, " cm, haut ");
        fmt_cm(&msg, a[2]);
        if (moved)
            ge_ds_cat(&msg, " cm) : vérifier le support");
        else
            st_ds_printf(&msg, " cm, médiane sur %lld min) : antenne déplacée ou coordonnée à corriger",
                         (long long)(window_ms / 60000));
        c[m].key = st_ds_take(&key);
        c[m].message = st_ds_take(&msg);
        c[m].level = moved ? "critical" : "warning";
        ok = c[m].key && c[m].message;
        m++;
    }
    free(v);
    if (!ok) {
        st_pilier_conds_free(c, m);
        return false;
    }
    *out = c;
    *n = m;
    return true;
}

/* ---- Tâche d'une chaîne ------------------------------------------------------------------ */
#define QMAX 10

typedef struct {
    ge_epoch_obs *v;
    size_t n, cap;
} equeue;

struct st_pilier_task {
    st_pilier *p;
    char *id, *reference;
    double expected[3];
    ge_geodetic geo;
    ge_feeder fa, fb;
    ge_nav_store nav;
    bool has_ref_pos;
    double ref_pos[3];
    bool has_bl;
    ge_baseline bl;
    equeue qa, qb;
};

static void q_free(equeue *q)
{
    for (size_t k = 0; k < q->n; k++) ge_epoch_obs_free(&q->v[k]);
    free(q->v);
    *q = (equeue){0};
}

static void q_remove(equeue *q, size_t i)
{
    memmove(&q->v[i], &q->v[i + 1], (q->n - i - 1) * sizeof q->v[0]);
    q->n--;
}

static bool q_push(equeue *q, ge_epoch_obs *e)
{
    if (q->n == q->cap) {
        size_t nc = q->cap ? q->cap * 2 : 16;
        ge_epoch_obs *nv = realloc(q->v, nc * sizeof *nv);
        if (!nv) return false;
        q->v = nv;
        q->cap = nc;
    }
    q->v[q->n++] = *e;
    return true;
}

static void set_note(st_pilier *p, const char *id, char *note /* possédée, nullptr : None */)
{
    entry_t *e = find(p, id);
    if (!e) {
        free(note);
        return;
    }
    free(e->note);
    e->note = note;
}

bool st_pilier_task_new(st_pilier *p, const char *id, const char *reference, const double *expected,
                        const double *reference_pos, int64_t window_ms, st_pilier_task **out)
{
    *out = nullptr;
    if (!expected) return true;
    entry_t ne = {0};
    ne.id = st_strdup(id);
    ne.reference = st_strdup(reference);
    ne.note = st_strdup("en attente des deux flux");
    ge_track_init(&ne.track, window_ms);
    st_pilier_task *t = calloc(1, sizeof *t);
    if (!ne.id || !ne.reference || !ne.note || !t) {
        entry_free(&ne);
        free(t);
        return false;
    }
    t->id = st_strdup(id);
    t->reference = st_strdup(reference);
    if (!t->id || !t->reference) {
        entry_free(&ne);
        free(t->id);
        free(t->reference);
        free(t);
        return false;
    }
    entry_t *e = find(p, id);
    if (e) {
        entry_free(e);
        *e = ne;
    } else {
        if (p->n == p->cap) {
            size_t nc = p->cap ? p->cap * 2 : 4;
            entry_t *nv = realloc(p->e, nc * sizeof *nv);
            if (!nv) {
                entry_free(&ne);
                free(t->id);
                free(t->reference);
                free(t);
                return false;
            }
            p->e = nv;
            p->cap = nc;
        }
        p->e[p->n++] = ne;
    }
    t->p = p;
    memcpy(t->expected, expected, sizeof t->expected);
    t->geo = ge_geodetic_from_ecef(expected);
    ge_feeder_new(&t->fa);
    ge_feeder_new(&t->fb);
    t->fa.keep_fresh = true;
    t->fb.keep_fresh = true;
    ge_nav_store_new(&t->nav);
    if (reference_pos) {
        t->has_ref_pos = true;
        memcpy(t->ref_pos, reference_pos, sizeof t->ref_pos);
    }
    *out = t;
    return true;
}

void st_pilier_task_free(st_pilier_task *t)
{
    if (!t) return;
    free(t->id);
    free(t->reference);
    ge_feeder_free(&t->fa);
    ge_feeder_free(&t->fb);
    ge_nav_store_free(&t->nav);
    if (t->has_bl) ge_baseline_free(&t->bl);
    q_free(&t->qa);
    q_free(&t->qb);
    free(t);
}

/* `fa.push(raw, epoch_now())` puis les éphémérides nouvelles dans `nav`. */
static bool feed(st_pilier_task *t, ge_feeder *f, equeue *q, const uint8_t *raw, size_t n, int64_t now_ms)
{
    ge_epoch_obs *eps = nullptr;
    size_t ne = 0;
    int rc = ge_feeder_push(f, raw, n, ge_epoch_from_unix_utc((double)now_ms / 1000.0, nullptr), &eps, &ne);
    bool ok = rc != GC_ERR_NOMEM;
    for (size_t k = 0; k < ne; k++) {
        if (ok && q_push(q, &eps[k])) continue;
        ok = false;
        ge_epoch_obs_free(&eps[k]);
    }
    free(eps);
    ge_ephemeris *fresh = nullptr;
    size_t nf = 0;
    ge_feeder_take_new_ephemerides(f, &fresh, &nf);
    for (size_t k = 0; k < nf; k++) {
        bool added;
        if (ok && ge_nav_store_insert(&t->nav, &fresh[k], &added) != GC_OK) ok = false;
    }
    free(fresh);
    return ok;
}

static sj *last_json(int64_t t, const ge_ppp_solution *s, const double enu[3])
{
    sj *o = sj_obj();
    if (o && sj_set(o, "at_ms", sj_i64(t)) && sj_set(o, "fixed", sj_bool(s->fixed)) &&
        sj_set(o, "n_sat", sj_u64(s->n_sat)) && sj_set(o, "ratio", sj_f64(s->ratio)) &&
        sj_set(o, "enu_m", v3(enu)) && sj_set(o, "sigma_enu_m", v3(s->sigma_enu)))
        return o;
    sj_free(o);
    return nullptr;
}

/* Une paire appariée (a : référence, r : chaîne), à l'instant `now_ms`. */
static bool pair(st_pilier_task *t, const ge_epoch_obs *a, const ge_epoch_obs *r, int64_t now_ms)
{
    if (!t->has_ref_pos) {
        ge_ds d = {0};
        st_ds_printf(&d, "position de %s inconnue : déclarez-la ou attendez sa 1005", t->reference);
        char *s = st_ds_take(&d);
        if (!s) return false;
        set_note(t->p, t->id, s);
        return true;
    }
    if (!t->has_bl) {
        ge_baseline_config c;
        ge_baseline_config_default(&c);
        c.ppp.mode = (ge_pos_mode){.kind = GE_POS_KINEMATIC, .q = 1e-4};
        if (ge_baseline_new(&t->bl, &c, t->ref_pos) != GC_OK) return false;
        t->has_bl = true;
    }
    ge_ppp_solution s;
    ge_ppp_error err;
    int rc = ge_baseline_process_pair(&t->bl, a, r, &t->nav, &s, &err);
    if (rc == GC_ERR_NOMEM) return false;
    entry_t *e = find(t->p, t->id);
    if (rc == GC_OK) {
        double d[3] = {s.pos[0] - t->expected[0], s.pos[1] - t->expected[1], s.pos[2] - t->expected[2]};
        double enu[3];
        ge_geodetic_to_enu(&t->geo, d, enu);
        bool ok = true;
        if (e) {
            ok = ge_track_push(&e->track, now_ms, s.fixed ? enu : nullptr, nullptr) == GC_OK;
            free(e->note);
            e->note = nullptr;
            sj *l = last_json(now_ms, &s, enu);
            if (l) {
                sj_free(e->last);
                e->last = l;
            } else {
                ok = false;
            }
        }
        ge_ppp_solution_free(&s);
        return ok;
    }
    if (e) {
        if (ge_track_push(&e->track, now_ms, nullptr, nullptr) != GC_OK) return false;
        ge_ds d = {0};
        st_ds_printf(&d, "ligne de base : %s", err.msg);
        char *n = st_ds_take(&d);
        if (!n) return false;
        free(e->note);
        e->note = n;
    }
    return true;
}

bool st_pilier_task_frame(st_pilier_task *t, bool from_reference, const uint8_t *raw, size_t n, int64_t now_ms)
{
    bool ok;
    if (from_reference) {
        if (!t->has_ref_pos) {
            size_t off, pl;
            gc_frame_payload(raw, n, &off, &pl);
            gc_station_position sp;
            if (gc_decode_1005(raw + off, pl, &sp) == GC_OK &&
                sqrt(sp.x * sp.x + sp.y * sp.y + sp.z * sp.z) > 1.0e6) {
                t->has_ref_pos = true;
                t->ref_pos[0] = sp.x;
                t->ref_pos[1] = sp.y;
                t->ref_pos[2] = sp.z;
            }
        }
        ok = feed(t, &t->fa, &t->qa, raw, n, now_ms);
    } else {
        ok = feed(t, &t->fb, &t->qb, raw, n, now_ms);
    }
    while (t->qa.n > QMAX) {
        ge_epoch_obs_free(&t->qa.v[0]);
        q_remove(&t->qa, 0);
    }
    while (t->qb.n > QMAX) {
        ge_epoch_obs_free(&t->qb.v[0]);
        q_remove(&t->qb, 0);
    }
    /* Paires disponibles, dans l'ordre du temps. */
    for (;;) {
        size_t ia = 0, ib = 0;
        bool found = false;
        for (ib = 0; ib < t->qb.n && !found; ib++)
            for (ia = 0; ia < t->qa.n; ia++)
                if (fabs(ge_epoch_diff(t->qa.v[ia].t, t->qb.v[ib].t)) <= 0.05) {
                    found = true;
                    break;
                }
        if (!found) break;
        ib--;
        ge_epoch_obs a = t->qa.v[ia], r = t->qb.v[ib];
        q_remove(&t->qa, ia);
        q_remove(&t->qb, ib);
        for (size_t k = 0; k < t->qa.n;)
            if (ge_epoch_diff(t->qa.v[k].t, r.t) > 0.0) {
                k++;
            } else {
                ge_epoch_obs_free(&t->qa.v[k]);
                q_remove(&t->qa, k);
            }
        for (size_t k = 0; k < t->qb.n;)
            if (ge_epoch_diff(t->qb.v[k].t, r.t) > 0.0) {
                k++;
            } else {
                ge_epoch_obs_free(&t->qb.v[k]);
                q_remove(&t->qb, k);
            }
        if (ok && !pair(t, &a, &r, now_ms)) ok = false;
        ge_epoch_obs_free(&a);
        ge_epoch_obs_free(&r);
    }
    return ok;
}
