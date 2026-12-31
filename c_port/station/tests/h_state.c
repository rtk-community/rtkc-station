/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : state.rs (JSON, unplugged, overall_health, note_switch), autonomous.rs,
 * crosscheck.rs. Les chaînes de l'oracle arrivent en JSON (serde) et sont relues ici en structures
 * C (mémoire du cas). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "gnss_codec/gc_rs.h"
#include "station/st_json.h"
#include "station/st_state.h"
#include "st_th.h"
#include "st_th_state.h"
#include "../src/st_util.h"

static const char *s_of(const sj *v)
{
    const char *p;
    size_t n;
    if (!sj_as_str(v, &p, &n)) return nullptr;
    char *c = case_alloc(n + 1);
    memcpy(c, p, n);
    c[n] = 0;
    return c;
}
static uint64_t u_of(const sj *v)
{
    uint64_t u = 0;
    (void)sj_as_u64(v, &u);
    return u;
}
static bool oi(const sj *v, int64_t *out) { return sj_as_i64(v, out); }
static bool of(const sj *v, double *out) { return sj_as_f64(v, out); }
static bool b_of(const sj *v)
{
    bool b = false;
    (void)sj_as_bool(v, &b);
    return b;
}

void th_sky_of(const sj *a, const st_sat_view **out, size_t *n)
{
    *n = sj_len(a);
    st_sat_view *v = case_alloc((*n + 1) * sizeof *v);
    for (size_t k = 0; k < *n; k++) {
        const sj *s = sj_at(a, k);
        v[k].sat = s_of(sj_get(s, "sat"));
        v[k].sys = s_of(sj_get(s, "sys"));
        v[k].has_az = of(sj_get(s, "az"), &v[k].az);
        v[k].has_el = of(sj_get(s, "el"), &v[k].el);
        const sj *c = sj_get(s, "cnr");
        v[k].n_cnr = sj_len(c);
        st_cnr *cn = case_alloc((v[k].n_cnr + 1) * sizeof *cn);
        for (size_t j = 0; j < v[k].n_cnr; j++) {
            char *key = case_alloc(c->o.m[j].kn + 1);
            memcpy(key, c->o.m[j].k, c->o.m[j].kn + 1);
            cn[j].sig = key;
            (void)of(c->o.m[j].v, &cn[j].cnr);
        }
        v[k].cnr = cn;
    }
    *out = v;
}

static ge_antenna_state ant_of(const char *s)
{
    if (!s) return GE_ANT_UNKNOWN;
    if (!strcmp(s, "ok")) return GE_ANT_OK;
    if (!strcmp(s, "short")) return GE_ANT_SHORT;
    if (!strcmp(s, "open")) return GE_ANT_OPEN;
    if (!strcmp(s, "no_current")) return GE_ANT_NO_CURRENT;
    return GE_ANT_UNKNOWN;
}

void th_pipe_of(const sj *j, st_pipeline_status *p)
{
    memset(p, 0, sizeof *p);
    p->id = s_of(sj_get(j, "id"));
    p->position_declared = b_of(sj_get(j, "position_declared"));
    uint64_t ai;
    p->has_active_input = sj_as_u64(sj_get(j, "active_input"), &ai);
    p->active_input = (size_t)ai;
    const sj *ins = sj_get(j, "inputs");
    p->n_inputs = sj_len(ins);
    st_input_status *in = case_alloc((p->n_inputs + 1) * sizeof *in);
    for (size_t k = 0; k < p->n_inputs; k++) {
        const sj *x = sj_at(ins, k);
        st_input_status *i = &in[k];
        memset(i, 0, sizeof *i);
        i->label = s_of(sj_get(x, "label"));
        i->state = s_of(sj_get(x, "state"));
        i->bytes = u_of(sj_get(x, "bytes"));
        i->frames = u_of(sj_get(x, "frames"));
        i->crc_errors = u_of(sj_get(x, "crc_errors"));
        i->discarded_bytes = u_of(sj_get(x, "discarded_bytes"));
        i->has_last_frame_ms = oi(sj_get(x, "last_frame_ms"), &i->last_frame_ms);
        i->has_state_since_ms = oi(sj_get(x, "state_since_ms"), &i->state_since_ms);
        i->connections = u_of(sj_get(x, "connections"));
        i->last_error = s_of(sj_get(x, "last_error"));
        i->ubx = b_of(sj_get(x, "ubx"));
        i->sbf = b_of(sj_get(x, "sbf"));
        const sj *h = sj_get(x, "rx_health");
        if (h && h->kind == SJ_OBJ) {
            i->has_rx_health = true;
            ge_rx_health *r = &i->rx_health;
            r->antenna = ant_of(s_of(sj_get(h, "antenna")));
            r->has_temperature = of(sj_get(h, "temperature_c"), &r->temperature_c);
            uint64_t u;
            r->has_cpu_load = sj_as_u64(sj_get(h, "cpu_load_pct"), &u);
            r->cpu_load_pct = (uint8_t)u;
            r->cpu_overload = b_of(sj_get(h, "cpu_overload"));
            r->has_jamming = sj_as_u64(sj_get(h, "jamming"), &u);
            r->jamming = (uint8_t)u;
            r->has_uptime = sj_as_u64(sj_get(h, "uptime_s"), &u);
            r->uptime_s = (uint32_t)u;
        }
        i->has_rx_health_ms = oi(sj_get(x, "rx_health_ms"), &i->rx_health_ms);
        i->antenna_seen_ok = b_of(sj_get(x, "antenna_seen_ok"));
    }
    p->inputs = in;
    const sj *outs = sj_get(j, "outputs");
    p->n_outputs = sj_len(outs);
    st_output_status *ou = case_alloc((p->n_outputs + 1) * sizeof *ou);
    for (size_t k = 0; k < p->n_outputs; k++) {
        const sj *x = sj_at(outs, k);
        st_output_status *o = &ou[k];
        memset(o, 0, sizeof *o);
        o->label = s_of(sj_get(x, "label"));
        o->kind = s_of(sj_get(x, "kind"));
        o->name = s_of(sj_get(x, "name"));
        o->antenna = s_of(sj_get(x, "antenna"));
        o->state = s_of(sj_get(x, "state"));
        o->has_connected_since_ms = oi(sj_get(x, "connected_since_ms"), &o->connected_since_ms);
        o->bytes_sent = u_of(sj_get(x, "bytes_sent"));
        o->frames_sent = u_of(sj_get(x, "frames_sent"));
        o->sessions = u_of(sj_get(x, "sessions"));
        o->has_next_retry_ms = oi(sj_get(x, "next_retry_ms"), &o->next_retry_ms);
        o->last_error = s_of(sj_get(x, "last_error"));
        o->conflict_hint = b_of(sj_get(x, "conflict_hint"));
        o->lagged_frames = u_of(sj_get(x, "lagged_frames"));
        o->clients = (size_t)u_of(sj_get(x, "clients"));
    }
    p->outputs = ou;
    p->frames_out = u_of(sj_get(j, "frames_out"));
    p->filtered = u_of(sj_get(j, "filtered"));
    p->rewritten = u_of(sj_get(j, "rewritten"));
    p->injected = u_of(sj_get(j, "injected"));
    p->standby_frames = u_of(sj_get(j, "standby_frames"));
    p->switches = u_of(sj_get(j, "switches"));
    const sj *ty = sj_get(j, "types");
    p->n_types = sj_len(ty);
    st_type_stat *ts = case_alloc((p->n_types + 1) * sizeof *ts);
    for (size_t k = 0; k < p->n_types; k++) {
        ts[k].type = (uint16_t)strtoul(ty->o.m[k].k, nullptr, 10);
        ts[k].count = u_of(sj_get(ty->o.m[k].v, "count"));
        (void)oi(sj_get(ty->o.m[k].v, "last_ms"), &ts[k].last_ms);
    }
    /* BTreeMap<u16> : ordre numérique (les clés JSON sont triées comme des chaînes) */
    for (size_t a = 1; a < p->n_types; a++)
        for (size_t b = a; b > 0 && ts[b - 1].type > ts[b].type; b--) {
            st_type_stat t = ts[b];
            ts[b] = ts[b - 1];
            ts[b - 1] = t;
        }
    p->types = ts;
    const sj *o = sj_get(j, "obs");
    const sj *sat = sj_get(o, "satellites");
    p->obs.n_satellites = sj_len(sat);
    st_count_entry *ce = case_alloc((p->obs.n_satellites + 1) * sizeof *ce);
    for (size_t k = 0; k < p->obs.n_satellites; k++) {
        char *key = case_alloc(sat->o.m[k].kn + 1);
        memcpy(key, sat->o.m[k].k, sat->o.m[k].kn + 1);
        ce[k].key = key;
        ce[k].n = (size_t)u_of(sat->o.m[k].v);
    }
    p->obs.satellites = ce;
    const sj *bd = sj_get(o, "bands");
    p->obs.n_bands = sj_len(bd);
    st_bands_entry *be = case_alloc((p->obs.n_bands + 1) * sizeof *be);
    for (size_t k = 0; k < p->obs.n_bands; k++) {
        char *key = case_alloc(bd->o.m[k].kn + 1);
        memcpy(key, bd->o.m[k].k, bd->o.m[k].kn + 1);
        be[k].key = key;
        be[k].n = sj_len(bd->o.m[k].v);
        const char **bs = case_alloc((be[k].n + 1) * sizeof *bs);
        for (size_t z = 0; z < be[k].n; z++) bs[z] = s_of(sj_at(bd->o.m[k].v, z));
        be[k].bands = bs;
    }
    p->obs.bands = be;
    p->obs.has_latency_ms = oi(sj_get(o, "latency_ms"), &p->obs.latency_ms);
    uint64_t sid;
    p->obs.has_station_id = sj_as_u64(sj_get(o, "station_id"), &sid);
    p->obs.station_id = (uint16_t)sid;
    p->obs.position_source = s_of(sj_get(o, "position_source"));
    p->obs.has_receiver_offset_m = of(sj_get(o, "receiver_offset_m"), &p->obs.receiver_offset_m);
    p->obs.hardware_declared = b_of(sj_get(o, "hardware_declared"));
    th_sky_of(sj_get(j, "sky"), &p->sky, &p->n_sky);
    p->sky_position = s_of(sj_get(j, "sky_position"));
    const sj *a = sj_get(j, "autonomous_position");
    if (a && a->kind == SJ_OBJ) {
        p->has_autonomous = true;
        for (size_t k = 0; k < 3; k++) (void)of(sj_at(sj_get(a, "median_enu_m"), k), &p->autonomous_position.median_enu_m[k]);
        p->autonomous_position.n_solutions = (size_t)u_of(sj_get(a, "n_solutions"));
        (void)oi(sj_get(a, "last_solution_ms"), &p->autonomous_position.last_solution_ms);
    }
    p->antenna_group = s_of(sj_get(j, "antenna_group"));
    const sj *c = sj_get(j, "complete");
    if (c && c->kind == SJ_OBJ) {
        p->has_complete = true;
        const sj *fr = sj_get(c, "from");
        p->complete.n_from = sj_len(fr);
        const char **fv = case_alloc((p->complete.n_from + 1) * sizeof *fv);
        for (size_t k = 0; k < p->complete.n_from; k++) fv[k] = s_of(sj_at(fr, k));
        p->complete.from = fv;
        const sj *mi = sj_get(c, "missing");
        p->complete.n_missing = sj_len(mi);
        uint32_t *mv = case_alloc((p->complete.n_missing + 1) * sizeof *mv);
        for (size_t k = 0; k < p->complete.n_missing; k++) {
            const char *s = s_of(sj_at(mi, k));
            if (!s || !gc_utf8_decode((const uint8_t *)s, strlen(s), &mv[k])) mv[k] = '?';
        }
        p->complete.missing = mv;
        p->complete.added = u_of(sj_get(c, "added"));
    }
}

/* Deux phrases du bilan disent le motif au lieu de « pas encore relié » : enregistrement en pause et
 * liaison interrompue. L'ancien texte est refusé, puis remis pour comparer le reste au Rust. */
static bool prior_why(const st_pipeline_status *p, size_t np, st_health *h)
{
    char *kept = nullptr;
    bool stale = false, plain = false;
    for (size_t k = 0; k < np; k++)
        for (size_t j = 0; j < p[k].n_outputs; j++)
        {
            const st_output_status *o = &p[k].outputs[j];
            const char *s = o->state ? o->state : "", *kind = o->kind ? o->kind : "";
            bool paused = !strcmp(s, "error") && (!strcmp(kind, "file") || !strcmp(kind, "rinex"));
            bool lost = o->sessions && !strcmp(kind, "ntrip") && (!strcmp(s, "retry") || !strcmp(s, "connecting"));
            ge_ds old = {0}, now = {0};
            st_ds_printf(&old, "%s : %s pas encore relié", p[k].id, o->label);
            if (paused)
            {
                const char *m = o->last_error ? o->last_error : "";
                if (strcmp(m, "enregistrement en pause : disque presque plein") &&
                    strcmp(m, "enregistrement en pause : disque absent, rien n'est écrit à sa place"))
                    m = "écriture de l'enregistrement interrompue";
                st_ds_printf(&now, "%s : %s", p[k].id, m);
            }
            else if (lost)
                st_ds_printf(&now, "%s : liaison interrompue avec %s. Vérifiez le réseau et le serveur.", p[k].id,
                             o->label);
            if (old.oom || now.oom) return false;
            if (!strcmp(h->why, old.s))
            {
                if (paused || lost) stale = true;
                else plain = true;
            }
            if (!kept && (paused || lost) && !strcmp(h->why, now.s))
                kept = st_ds_take(&old);
            ge_ds_free(&old);
            ge_ds_free(&now);
        }
    if (kept)
    {
        free(h->why);
        h->why = kept;
        return true;
    }
    return !stale || plain;
}

static bool h_state(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    int64_t now = tr_i(in);
    sj *v = sj_parse(t, n);
    if (!v) return false;
    size_t np = sj_len(v);
    st_pipeline_status *p = case_alloc((np + 1) * sizeof *p);
    for (size_t k = 0; k < np; k++) th_pipe_of(sj_at(v, k), &p[k]);
    for (size_t k = 0; k < np; k++) {
        ge_ds d = {0};
        st_pipeline_json(&d, &p[k]);
        sb_x(out, d.s, d.len);
        ge_ds_free(&d);
        sb_b(out, st_unplugged(&p[k]));
    }
    st_health h;
    if (!st_overall_health(p, np, now, &h)) return false;
    if (!prior_why(p, np, &h)) return false;
    sb_tok(out, h.level);
    sb_x(out, h.why, strlen(h.why));
    free(h.why);
    st_finding *f;
    size_t nf;
    if (!st_crosscheck(p, np, &f, &nf)) return false;
    ge_ds d = {0};
    st_findings_json(&d, f, nf);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    st_findings_free(f, nf);
    sj_free(v);
    return true;
}

static bool h_note_switch(tr_t *in, sb_t *out)
{
    st_pipeline_status p;
    memset(&p, 0, sizeof p);
    int64_t times[260];
    p.switch_times_ms = times;
    p.switches = tr_u(in);
    uint64_t n = tr_u(in);
    for (uint64_t k = 0; k < n; k++) {
        int64_t t = tr_i(in);
        int64_t q = tr_i(in);
        st_pipeline_note_switch(&p, t);
        sb_u(out, p.switches);
        sb_u(out, st_pipeline_switches_last_hour(&p, q));
    }
    return true;
}

static bool h_autonomous(tr_t *in, sb_t *out)
{
    st_auto_window w;
    st_auto_window_init(&w);
    uint64_t n = tr_u(in);
    for (uint64_t k = 0; k < n; k++) {
        uint64_t op = tr_u(in);
        int64_t t = tr_i(in);
        if (op == 0) {
            sb_b(out, st_auto_window_due(&w, t));
        } else if (op == 1) {
            double e[3];
            for (int z = 0; z < 3; z++) e[z] = tr_f(in);
            st_auto_window_push(&w, t, e);
        } else {
            st_auto_view v;
            if (st_auto_window_view(&w, t, &v)) {
                for (int z = 0; z < 3; z++) sb_f(out, v.median_enu_m[z]);
                sb_u(out, v.n_solutions);
                sb_i(out, v.last_solution_ms);
                sb_b(out, st_auto_view_warning(&v));
            } else {
                sb_none(out);
            }
        }
    }
    return true;
}

const handler_t STATE_HANDLERS[] = {
    {"st_state", h_state},
    {"st_note_switch", h_note_switch},
    {"st_autonomous", h_autonomous},
    {nullptr, nullptr},
};
