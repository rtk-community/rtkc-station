/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/state.rs, autonomous.rs, crosscheck.rs (voir st_state.h). */
#include "station/st_state.h"
#include "station/st_place.h"
#include "station/st_config.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../engine/src/ge_json.h"
#include "gnss_codec/gc_rs.h"
#include "st_util.h"

#define PERIOD_MS 30000
#define WINDOW_MS 3600000

static int64_t sat_sub(int64_t a, int64_t b)
{
    int64_t r;
    if (ckd_sub(&r, a, b)) return b < 0 ? INT64_MAX : INT64_MIN;
    return r;
}

/* f64::total_cmp */
static int total_cmp(double a, double b)
{
    int64_t x, y;
    memcpy(&x, &a, 8);
    memcpy(&y, &b, 8);
    x ^= (int64_t)((uint64_t)(x >> 63) >> 1);
    y ^= (int64_t)((uint64_t)(y >> 63) >> 1);
    return x < y ? -1 : x > y ? 1 : 0;
}
static int cmp_total(const void *a, const void *b) { return total_cmp(*(const double *)a, *(const double *)b); }

/* ---- autonomous.rs ----------------------------------------------------------------------- */
bool st_auto_view_warning(const st_auto_view *v)
{
    return v->n_solutions >= 60 &&
           (hypot(v->median_enu_m[0], v->median_enu_m[1]) > 5. || fabs(v->median_enu_m[2]) > 10.);
}

void st_auto_window_init(st_auto_window *w) { memset(w, 0, sizeof *w); }

static size_t slot(const st_auto_window *w, size_t k) { return (w->head + k) % ST_AUTO_MAX; }

static void pop_front(st_auto_window *w)
{
    w->head = (w->head + 1) % ST_AUTO_MAX;
    w->n--;
}

static void advance(st_auto_window *w, int64_t now)
{
    if (w->has_last_now && now < w->last_now) {
        w->n = 0;
        w->head = 0;
        w->has_last_attempt = false;
    }
    w->has_last_now = true;
    w->last_now = now;
    while (w->n && sat_sub(now, w->t[slot(w, 0)]) >= WINDOW_MS) pop_front(w);
}

bool st_auto_window_due(st_auto_window *w, int64_t now)
{
    advance(w, now);
    if (w->has_last_attempt && sat_sub(now, w->last_attempt) < PERIOD_MS) return false;
    w->has_last_attempt = true;
    w->last_attempt = now;
    return true;
}

void st_auto_window_push(st_auto_window *w, int64_t now, const double enu[3])
{
    if (!w->has_last_attempt || w->last_attempt != now || !isfinite(enu[0]) || !isfinite(enu[1]) ||
        !isfinite(enu[2]) || (w->n && w->t[slot(w, w->n - 1)] >= now))
        return;
    if (w->n == ST_AUTO_MAX) pop_front(w); /* push_back puis retrait au-delà de 120 */
    size_t s = slot(w, w->n);
    w->t[s] = now;
    memcpy(w->enu[s], enu, sizeof w->enu[s]);
    w->n++;
}

bool st_auto_window_view(st_auto_window *w, int64_t now, st_auto_view *out)
{
    advance(w, now);
    if (!w->n) return false;
    int64_t last = w->t[slot(w, w->n - 1)];
    if (sat_sub(now, last) > 2 * PERIOD_MS) return false;
    size_t n = w->n;
    double v[ST_AUTO_MAX];
    for (int axis = 0; axis < 3; axis++) {
        for (size_t k = 0; k < n; k++) v[k] = w->enu[slot(w, k)][axis];
        qsort(v, n, sizeof v[0], cmp_total);
        out->median_enu_m[axis] = n % 2 == 0 ? v[n / 2 - 1] / 2. + v[n / 2] / 2. : v[n / 2];
    }
    out->n_solutions = n;
    out->last_solution_ms = last;
    return true;
}

/* ---- state.rs ---------------------------------------------------------------------------- */
static bool eq(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }

void st_pipeline_note_switch(st_pipeline_status *p, int64_t now)
{
    p->switches++;
    size_t k = 0;
    for (size_t i = 0; i < p->n_switch_times; i++)
        if (sat_sub(now, p->switch_times_ms[i]) < ST_SWITCH_WINDOW_MS) p->switch_times_ms[k++] = p->switch_times_ms[i];
    p->n_switch_times = k;
    p->switch_times_ms[p->n_switch_times++] = now;
    if (p->n_switch_times > 200) {
        memmove(p->switch_times_ms, p->switch_times_ms + 1, (p->n_switch_times - 1) * sizeof(int64_t));
        p->n_switch_times--;
    }
}

size_t st_pipeline_switches_last_hour(const st_pipeline_status *p, int64_t now)
{
    size_t c = 0;
    for (size_t i = 0; i < p->n_switch_times; i++)
        if (sat_sub(now, p->switch_times_ms[i]) < ST_SWITCH_WINDOW_MS) c++;
    return c;
}

bool st_unplugged(const st_pipeline_status *p)
{
    bool any = false, all = true;
    for (size_t i = 0; i < p->n_inputs; i++) {
        const char *s = p->inputs[i].state;
        any |= eq(s, "absent");
        all &= eq(s, "absent") || eq(s, "disabled");
    }
    return any && all;
}

static int hrank(const char *l) { return eq(l, "error") ? 2 : eq(l, "warn") ? 1 : 0; }

static void hraise(st_health *w, const char *level, ge_ds *why)
{
    if (hrank(level) > hrank(w->level)) {
        free(w->why);
        w->level = level;
        w->why = st_ds_take(why);
    } else {
        ge_ds_free(why);
    }
}

bool st_overall_health(const st_pipeline_status *pipes, size_t n, int64_t now, st_health *out)
{
    out->level = "ok";
    out->why = st_strdup("tout fonctionne");
    size_t active = 0;
    ge_ds waiting = {0};
    size_t nwait = 0;
    for (size_t k = 0; k < n; k++) {
        const st_pipeline_status *p = &pipes[k];
        bool all_disabled = p->n_inputs > 0;
        for (size_t i = 0; i < p->n_inputs; i++) all_disabled &= eq(p->inputs[i].state, "disabled");
        if (all_disabled) continue;
        if (st_unplugged(p)) {
            if (nwait++) ge_ds_cat(&waiting, ", ");
            ge_ds_cat(&waiting, p->id);
            continue;
        }
        active++;
        bool maint = false;
        for (size_t i = 0; i < p->n_inputs; i++) maint |= eq(p->inputs[i].state, "maintenance");
        ge_ds d = {0};
        if (maint) {
            st_ds_printf(&d, "%s : récepteur en maintenance", p->id);
            hraise(out, "warn", &d);
            continue;
        }
        bool live = false;
        if (p->has_active_input && p->active_input < p->n_inputs) {
            const st_input_status *in = &p->inputs[p->active_input];
            int64_t age;
            if (in->has_last_frame_ms && !ckd_sub(&age, now, in->last_frame_ms)) live = age >= 0 && age < 5000;
        }
        if (!live) {
            st_ds_printf(&d, "%s : aucune donnée du récepteur", p->id);
            hraise(out, "error", &d);
            continue;
        }
        if (!(p->has_active_input && p->active_input == 0)) {
            st_ds_printf(&d, "%s : entrée de secours en service", p->id);
            hraise(out, "warn", &d);
        }
        for (size_t j = 0; j < p->n_outputs; j++) {
            const st_output_status *o = &p->outputs[j];
            const char *s = o->state ? o->state : "";
            ge_ds e = {0};
            if (eq(s, "connected") || eq(s, "listening") || eq(s, "writing") || eq(s, "disabled")) continue;
            if (eq(s, "error") && (eq(o->kind, "file") || eq(o->kind, "rinex"))) {
                /* Le bilan est public. Ne pas y copier le chemin ni une erreur système quelconque. */
                const char *motif = o->last_error;
                if (!eq(motif, ST_PLACE_MOTIF_PLEIN) && !eq(motif, ST_PLACE_MOTIF_ABSENT))
                    motif = "écriture de l'enregistrement interrompue";
                st_ds_printf(&e, "%s : %s", p->id, motif);
                hraise(out, "warn", &e);
            } else if (eq(s, "auth_refused")) {
                st_ds_printf(&e, "%s : mot de passe refusé par %s", p->id, o->label);
                hraise(out, "error", &e);
            } else if (eq(s, "not_found")) {
                st_ds_printf(&e, "%s : point de montage inconnu ou en quarantaine (%s)", p->id, o->label);
                hraise(out, "error", &e);
            } else if (eq(s, "conflict") && o->conflict_hint) {
                st_ds_printf(&e, "%s : une autre machine alimente sans doute ce point de montage (%s)", p->id,
                             o->label);
                hraise(out, "error", &e);
            } else if (o->sessions && eq(o->kind, "ntrip") && (eq(s, "retry") || eq(s, "connecting"))) {
                st_ds_printf(&e, "%s : liaison interrompue avec %s. Vérifiez le réseau et le serveur.", p->id,
                             o->label);
                hraise(out, "warn", &e);
            } else {
                st_ds_printf(&e, "%s : %s pas encore relié", p->id, o->label);
                hraise(out, "warn", &e);
            }
        }
    }
    ge_ds d = {0};
    if (active == 0 && nwait) {
        ge_ds_catn(&waiting, "", 0);
        st_ds_printf(&d, "aucun récepteur branché (%s en attente) : branchez-en un, il est reconnu tout seul",
                     waiting.s);
        hraise(out, "warn", &d);
    }
    if (active == 0 && !nwait) {
        ge_ds_cat(&d, !n && !st_mode_herite() ? "aucun récepteur : branchez-en un"
                                           : "aucune chaîne active : les chaînes sont suspendues ou absentes");
        hraise(out, "warn", &d);
    }
    ge_ds_free(&waiting);
    if (!out->why) return false;
    return true;
}

/* ---- JSON -------------------------------------------------------------------------------- */
static void js(ge_ds *d, const char *s)
{
    if (s)
        ge_json_str(d, s, strlen(s));
    else
        ge_ds_cat(d, "null");
}
static void ji(ge_ds *d, bool has, int64_t v)
{
    if (has)
        ge_ds_int(d, v, 0, false);
    else
        ge_ds_cat(d, "null");
}
static void ju(ge_ds *d, uint64_t v) { ge_ds_uint(d, v, 0, false); }
static void jb(ge_ds *d, bool b) { ge_ds_cat(d, b ? "true" : "false"); }
static void jf(ge_ds *d, bool has, double v)
{
    if (has)
        ge_json_f64(d, v);
    else
        ge_ds_cat(d, "null");
}
#define K(name, first) ge_json_key(d, name, first)

void st_sat_view_json(ge_ds *d, const st_sat_view *s)
{
    ge_ds_ch(d, '{');
    K("sat", true);
    js(d, s->sat);
    K("sys", false);
    js(d, s->sys);
    K("az", false);
    jf(d, s->has_az, s->az);
    K("el", false);
    jf(d, s->has_el, s->el);
    K("cnr", false);
    ge_ds_ch(d, '{');
    for (size_t k = 0; k < s->n_cnr; k++) {
        K(s->cnr[k].sig, k == 0);
        ge_json_f64(d, s->cnr[k].cnr);
    }
    ge_ds_cat(d, "}}");
}

static const char *ant_name(ge_antenna_state a)
{
    switch (a) {
    case GE_ANT_OK: return "ok";
    case GE_ANT_SHORT: return "short";
    case GE_ANT_OPEN: return "open";
    case GE_ANT_NO_CURRENT: return "no_current";
    default: return "unknown";
    }
}

static void input_json(ge_ds *d, const st_input_status *i)
{
    ge_ds_ch(d, '{');
    K("label", true);
    js(d, i->label);
    K("state", false);
    js(d, i->state);
    K("bytes", false);
    ju(d, i->bytes);
    K("frames", false);
    ju(d, i->frames);
    K("crc_errors", false);
    ju(d, i->crc_errors);
    K("discarded_bytes", false);
    ju(d, i->discarded_bytes);
    K("last_frame_ms", false);
    ji(d, i->has_last_frame_ms, i->last_frame_ms);
    K("state_since_ms", false);
    ji(d, i->has_state_since_ms, i->state_since_ms);
    K("connections", false);
    ju(d, i->connections);
    K("last_error", false);
    js(d, i->last_error);
    K("ubx", false);
    jb(d, i->ubx);
    K("sbf", false);
    jb(d, i->sbf);
    K("rx_health", false);
    if (i->has_rx_health) {
        const ge_rx_health *h = &i->rx_health;
        ge_ds_ch(d, '{');
        K("antenna", true);
        js(d, ant_name(h->antenna));
        K("temperature_c", false);
        jf(d, h->has_temperature, h->temperature_c);
        K("cpu_load_pct", false);
        ji(d, h->has_cpu_load, h->cpu_load_pct);
        K("cpu_overload", false);
        jb(d, h->cpu_overload);
        K("jamming", false);
        ji(d, h->has_jamming, h->jamming);
        K("uptime_s", false);
        ji(d, h->has_uptime, h->uptime_s);
        ge_ds_ch(d, '}');
    } else {
        ge_ds_cat(d, "null");
    }
    K("rx_health_ms", false);
    ji(d, i->has_rx_health_ms, i->rx_health_ms);
    K("antenna_seen_ok", false);
    jb(d, i->antenna_seen_ok);
    ge_ds_ch(d, '}');
}

static void output_json(ge_ds *d, const st_output_status *o)
{
    ge_ds_ch(d, '{');
    K("label", true);
    js(d, o->label);
    K("kind", false);
    js(d, o->kind);
    K("name", false);
    js(d, o->name);
    K("antenna", false);
    js(d, o->antenna);
    K("state", false);
    js(d, o->state);
    K("connected_since_ms", false);
    ji(d, o->has_connected_since_ms, o->connected_since_ms);
    K("bytes_sent", false);
    ju(d, o->bytes_sent);
    K("frames_sent", false);
    ju(d, o->frames_sent);
    K("sessions", false);
    ju(d, o->sessions);
    K("next_retry_ms", false);
    ji(d, o->has_next_retry_ms, o->next_retry_ms);
    K("last_error", false);
    js(d, o->last_error);
    K("conflict_hint", false);
    jb(d, o->conflict_hint);
    K("lagged_frames", false);
    ju(d, o->lagged_frames);
    K("clients", false);
    ju(d, o->clients);
    ge_ds_ch(d, '}');
}

void st_pipeline_json(ge_ds *d, const st_pipeline_status *p)
{
    ge_ds_ch(d, '{');
    K("id", true);
    js(d, p->id);
    K("position_declared", false);
    jb(d, p->position_declared);
    K("active_input", false);
    ji(d, p->has_active_input, (int64_t)p->active_input);
    K("inputs", false);
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < p->n_inputs; k++) {
        if (k) ge_ds_ch(d, ',');
        input_json(d, &p->inputs[k]);
    }
    ge_ds_ch(d, ']');
    K("outputs", false);
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < p->n_outputs; k++) {
        if (k) ge_ds_ch(d, ',');
        output_json(d, &p->outputs[k]);
    }
    ge_ds_ch(d, ']');
    K("frames_out", false);
    ju(d, p->frames_out);
    K("filtered", false);
    ju(d, p->filtered);
    K("rewritten", false);
    ju(d, p->rewritten);
    K("injected", false);
    ju(d, p->injected);
    K("standby_frames", false);
    ju(d, p->standby_frames);
    K("switches", false);
    ju(d, p->switches);
    K("types", false);
    ge_ds_ch(d, '{');
    for (size_t k = 0; k < p->n_types; k++) {
        if (k) ge_ds_ch(d, ',');
        ge_ds_ch(d, '"');
        ju(d, p->types[k].type);
        ge_ds_cat(d, "\":{\"count\":");
        ju(d, p->types[k].count);
        ge_ds_cat(d, ",\"last_ms\":");
        ge_ds_int(d, p->types[k].last_ms, 0, false);
        ge_ds_ch(d, '}');
    }
    ge_ds_ch(d, '}');
    const st_obs_summary *o = &p->obs;
    K("obs", false);
    ge_ds_ch(d, '{');
    K("satellites", true);
    ge_ds_ch(d, '{');
    for (size_t k = 0; k < o->n_satellites; k++) {
        K(o->satellites[k].key, k == 0);
        ju(d, o->satellites[k].n);
    }
    ge_ds_ch(d, '}');
    K("bands", false);
    ge_ds_ch(d, '{');
    for (size_t k = 0; k < o->n_bands; k++) {
        K(o->bands[k].key, k == 0);
        ge_ds_ch(d, '[');
        for (size_t j = 0; j < o->bands[k].n; j++) {
            if (j) ge_ds_ch(d, ',');
            js(d, o->bands[k].bands[j]);
        }
        ge_ds_ch(d, ']');
    }
    ge_ds_ch(d, '}');
    K("latency_ms", false);
    ji(d, o->has_latency_ms, o->latency_ms);
    K("station_id", false);
    ji(d, o->has_station_id, o->station_id);
    K("position_source", false);
    js(d, o->position_source);
    K("receiver_offset_m", false);
    jf(d, o->has_receiver_offset_m, o->receiver_offset_m);
    K("hardware_declared", false);
    jb(d, o->hardware_declared);
    ge_ds_ch(d, '}');
    K("sky", false);
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < p->n_sky; k++) {
        if (k) ge_ds_ch(d, ',');
        st_sat_view_json(d, &p->sky[k]);
    }
    ge_ds_ch(d, ']');
    K("sky_position", false);
    js(d, p->sky_position);
    K("autonomous_position", false);
    if (p->has_autonomous) {
        const st_auto_view *a = &p->autonomous_position;
        ge_ds_ch(d, '{');
        K("median_enu_m", true);
        ge_ds_ch(d, '[');
        for (int k = 0; k < 3; k++) {
            if (k) ge_ds_ch(d, ',');
            ge_json_f64(d, a->median_enu_m[k]);
        }
        ge_ds_ch(d, ']');
        K("n_solutions", false);
        ju(d, a->n_solutions);
        K("last_solution_ms", false);
        ge_ds_int(d, a->last_solution_ms, 0, false);
        ge_ds_ch(d, '}');
    } else {
        ge_ds_cat(d, "null");
    }
    K("antenna_group", false);
    js(d, p->antenna_group);
    if (p->has_complete) {
        const st_complete_status *c = &p->complete;
        K("complete", false);
        ge_ds_ch(d, '{');
        K("from", true);
        ge_ds_ch(d, '[');
        for (size_t k = 0; k < c->n_from; k++) {
            if (k) ge_ds_ch(d, ',');
            js(d, c->from[k]);
        }
        ge_ds_ch(d, ']');
        K("missing", false);
        ge_ds_ch(d, '[');
        for (size_t k = 0; k < c->n_missing; k++) {
            if (k) ge_ds_ch(d, ',');
            uint8_t b[4];
            size_t l = gc_utf8_encode(c->missing[k], b);
            ge_json_str(d, (const char *)b, l);
        }
        ge_ds_ch(d, ']');
        K("added", false);
        ju(d, c->added);
        ge_ds_ch(d, '}');
    }
    ge_ds_ch(d, '}');
}

/* ---- crosscheck.rs ----------------------------------------------------------------------- */
static bool visible(const st_sat_view *s) { return !s->has_el || s->el >= ST_MIN_ELEVATION; }

static const st_cnr *cnr_get(const st_sat_view *s, const char *sig)
{
    for (size_t k = 0; k < s->n_cnr; k++)
        if (strcmp(s->cnr[k].sig, sig) == 0) return &s->cnr[k];
    return nullptr;
}

void st_crosscheck_overlap(const st_sat_view *a, size_t na, const st_sat_view *b, size_t nb, size_t *common,
                           size_t *equal)
{
    *common = *equal = 0;
    for (size_t i = 0; i < na; i++) {
        /* BTreeMap construit depuis b : la dernière vue d'un même satellite l'emporte */
        const st_sat_view *sb = nullptr;
        for (size_t j = 0; j < nb; j++)
            if (strcmp(b[j].sat, a[i].sat) == 0) sb = &b[j];
        if (!sb) continue;
        for (size_t k = 0; k < a[i].n_cnr; k++) {
            const st_cnr *vb = cnr_get(sb, a[i].cnr[k].sig);
            if (!vb) continue;
            (*common)++;
            if (round(a[i].cnr[k].cnr * 10.0) == round(vb->cnr * 10.0)) (*equal)++;
        }
    }
}

static bool median(double *v, size_t n, double *out)
{
    if (!n) return false;
    qsort(v, n, sizeof *v, cmp_total);
    *out = n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
    return true;
}

typedef struct {
    st_finding *v;
    size_t n, cap;
    bool oom;
} fvec;

static void fpush(fvec *f, const char *group, const char *pipeline, const char *kind, ge_ds *msg)
{
    if (f->n == f->cap) {
        size_t nc = f->cap ? f->cap * 2 : 8;
        st_finding *nv = realloc(f->v, nc * sizeof *nv);
        if (!nv) {
            f->oom = true;
            ge_ds_free(msg);
            return;
        }
        f->v = nv;
        f->cap = nc;
    }
    st_finding x = {"warn", st_strdup(group), st_strdup(pipeline), kind, st_ds_take(msg)};
    if (!x.group || !x.pipeline || !x.message) f->oom = true;
    f->v[f->n++] = x;
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

/* Ensemble trié et dédoublonné de chaînes (tableau fourni). */
static size_t set_of(const char **v, size_t n)
{
    if (!n) return 0;
    qsort(v, n, sizeof *v, cmp_str);
    size_t k = 1;
    for (size_t i = 1; i < n; i++)
        if (strcmp(v[i], v[k - 1]) != 0) v[k++] = v[i];
    return k;
}
static bool set_has(const char *const *v, size_t n, const char *s)
{
    return n && bsearch(&s, v, n, sizeof *v, cmp_str) != nullptr;
}

typedef struct {
    char key[64];
    double *d;
    size_t n, cap;
} band_acc;

static int cmp_band(const void *a, const void *b)
{
    return strcmp(((const band_acc *)a)->key, ((const band_acc *)b)->key);
}

static void group_check(fvec *out, const char *g, const st_pipeline_status **m, size_t nm)
{
    bool *same = calloc(nm, sizeof *same);
    if (!same) {
        out->oom = true;
        return;
    }
    for (size_t i = 0; i < nm; i++)
        for (size_t j = i + 1; j < nm; j++) {
            size_t c, e;
            st_crosscheck_overlap(m[i]->sky, m[i]->n_sky, m[j]->sky, m[j]->n_sky, &c, &e);
            if (c >= ST_SAME_MIN_COMMON && (double)e >= ST_SAME_MIN_EQUAL * (double)c && e == c) {
                same[j] = true;
                ge_ds d = {0};
                st_ds_printf(&d,
                             "%s et %s lisent sans doute le même récepteur (%zu/%zu C/N0 identiques) : "
                             "vérifier le port série de chacune",
                             m[i]->id, m[j]->id, e, c);
                fpush(out, g, m[j]->id, "same_receiver", &d);
            }
        }
    for (size_t k = 0; k < nm; k++) {
        if (same[k]) continue;
        const st_pipeline_status *p = m[k];
        band_acc *bands = nullptr;
        size_t nb = 0, cb = 0;
        double *others = malloc((nm + 1) * sizeof *others);
        if (!others) {
            out->oom = true;
            break;
        }
        for (size_t si = 0; si < p->n_sky; si++) {
            const st_sat_view *s = &p->sky[si];
            if (!visible(s)) continue;
            for (size_t ci = 0; ci < s->n_cnr; ci++) {
                const char *sig = s->cnr[ci].sig;
                size_t no = 0;
                for (size_t o = 0; o < nm; o++) {
                    if (o == k || same[o]) continue;
                    const st_sat_view *x = nullptr;
                    for (size_t z = 0; z < m[o]->n_sky && !x; z++)
                        if (strcmp(m[o]->sky[z].sat, s->sat) == 0) x = &m[o]->sky[z];
                    const st_cnr *c = x ? cnr_get(x, sig) : nullptr;
                    if (c) others[no++] = c->cnr;
                }
                double med;
                if (!median(others, no, &med)) continue;
                char key[64];
                uint32_t cp = '?';
                size_t l = sig[0] ? gc_utf8_decode((const uint8_t *)sig, strlen(sig), &cp) : 0;
                if (!sig[0]) {
                    snprintf(key, sizeof key, "%s?", s->sys);
                } else {
                    snprintf(key, sizeof key, "%s%.*s", s->sys, (int)(l ? l : 1), sig);
                }
                size_t b = 0;
                while (b < nb && strcmp(bands[b].key, key) != 0) b++;
                if (b == nb) {
                    if (nb == cb) {
                        cb = cb ? cb * 2 : 8;
                        band_acc *nbv = realloc(bands, cb * sizeof *nbv);
                        if (!nbv) {
                            out->oom = true;
                            break;
                        }
                        bands = nbv;
                    }
                    memset(&bands[nb], 0, sizeof bands[nb]);
                    memcpy(bands[nb].key, key, sizeof key);
                    nb++;
                }
                band_acc *ba = &bands[b];
                if (ba->n == ba->cap) {
                    ba->cap = ba->cap ? ba->cap * 2 : 8;
                    double *nd = realloc(ba->d, ba->cap * sizeof *nd);
                    if (!nd) {
                        out->oom = true;
                        break;
                    }
                    ba->d = nd;
                }
                ba->d[ba->n++] = s->cnr[ci].cnr - med;
            }
        }
        free(others);
        if (nb) qsort(bands, nb, sizeof *bands, cmp_band);
        for (size_t b = 0; b < nb; b++) {
            double med;
            if (bands[b].n >= ST_WEAK_MIN_SIGNALS && median(bands[b].d, bands[b].n, &med) && med <= -ST_WEAK_DB) {
                ge_ds d = {0};
                st_ds_printf(&d, "%s : C/N0 inférieur de ", p->id);
                ge_ds_fixed(&d, -med, 0, 1);
                st_ds_printf(&d,
                             " dB sur %s aux autres récepteurs de l'antenne « %s » (port du séparateur, "
                             "jarretière, connecteur ?)",
                             bands[b].key, g);
                fpush(out, g, p->id, "weak_band", &d);
            }
            free(bands[b].d);
        }
        free(bands);
    }
    for (size_t k = 0; k < nm && !out->oom; k++) {
        const st_pipeline_status *p = m[k];
        const char **systems = malloc((p->n_sky + 1) * sizeof *systems);
        const char **mine = malloc((p->n_sky + 1) * sizeof *mine);
        size_t total = 0;
        for (size_t o = 0; o < nm; o++)
            if (o != k) total += m[o]->n_sky;
        const char **theirs = malloc((total + 1) * sizeof *theirs);
        if (!systems || !mine || !theirs) {
            free(systems);
            free(mine);
            free(theirs);
            out->oom = true;
            break;
        }
        size_t ns = 0, nmine = 0, nt = 0;
        for (size_t i = 0; i < p->n_sky; i++) {
            systems[ns++] = p->sky[i].sys;
            if (visible(&p->sky[i])) mine[nmine++] = p->sky[i].sat;
        }
        ns = set_of(systems, ns);
        nmine = set_of(mine, nmine);
        for (size_t o = 0; o < nm; o++) {
            if (o == k) continue;
            for (size_t i = 0; i < m[o]->n_sky; i++) {
                const st_sat_view *s = &m[o]->sky[i];
                if (visible(s) && set_has(systems, ns, s->sys)) theirs[nt++] = s->sat;
            }
        }
        nt = set_of(theirs, nt);
        size_t seen = 0;
        for (size_t i = 0; i < nt; i++)
            if (set_has(mine, nmine, theirs[i])) seen++;
        if (nt >= 8 && (double)seen < ST_MISSING_RATIO * (double)nt) {
            ge_ds d = {0};
            st_ds_printf(&d,
                         "%s ne suit que %zu des %zu satellites vus par les autres récepteurs de "
                         "l'antenne « %s »",
                         p->id, seen, nt, g);
            fpush(out, g, p->id, "missing_satellites", &d);
        }
        free(systems);
        free(mine);
        free(theirs);
    }
    free(same);
}

static int cmp_group(const void *a, const void *b)
{
    const st_pipeline_status *x = *(const st_pipeline_status *const *)a, *y = *(const st_pipeline_status *const *)b;
    int c = strcmp(x->antenna_group, y->antenna_group);
    if (c) return c;
    return x < y ? -1 : x > y ? 1 : 0; /* ordre des chaînes dans le groupe */
}

bool st_crosscheck(const st_pipeline_status *pipes, size_t n, st_finding **out, size_t *nout)
{
    fvec f = {0};
    const st_pipeline_status **sel = malloc((n + 1) * sizeof *sel);
    if (!sel) return false;
    size_t ns = 0;
    for (size_t k = 0; k < n; k++)
        if (pipes[k].antenna_group && pipes[k].n_sky) sel[ns++] = &pipes[k];
    qsort(sel, ns, sizeof *sel, cmp_group);
    for (size_t a = 0; a < ns && !f.oom;) {
        size_t b = a;
        while (b < ns && strcmp(sel[b]->antenna_group, sel[a]->antenna_group) == 0) b++;
        if (b - a >= 2) group_check(&f, sel[a]->antenna_group, sel + a, b - a);
        a = b;
    }
    free(sel);
    if (f.oom) {
        st_findings_free(f.v, f.n);
        return false;
    }
    *out = f.v;
    *nout = f.n;
    return true;
}

void st_findings_free(st_finding *f, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        free(f[k].group);
        free(f[k].pipeline);
        free(f[k].message);
    }
    free(f);
}

void st_findings_json(ge_ds *d, const st_finding *f, size_t n)
{
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < n; k++) {
        if (k) ge_ds_ch(d, ',');
        ge_ds_ch(d, '{');
        K("level", true);
        js(d, f[k].level);
        K("group", false);
        js(d, f[k].group);
        K("pipeline", false);
        js(d, f[k].pipeline);
        K("kind", false);
        js(d, f[k].kind);
        K("message", false);
        js(d, f[k].message);
        ge_ds_ch(d, '}');
    }
    ge_ds_ch(d, ']');
}
