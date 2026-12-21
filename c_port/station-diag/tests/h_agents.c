/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de agents.rs, agents/coordinate.rs et agents/observation.rs (voir
 * oracle-station-diag/src/m_agents.rs). Les observations du moteur arrivent en JSON. */
#include "sd_th.h"

#include <math.h>

#include "station/st_agents.h"

static bool h_family(tr_t *in, sb_t *out)
{
    const char *c = th_str(in);
    ge_ds d = {0};
    st_ag_family_of(&d, c);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    sb_b(out, st_ag_notified(c));
    return true;
}

static bool h_noms(tr_t *in, sb_t *out)
{
    const char *b = th_str(in);
    sb_xs(out, st_ag_band_name(b));
    sb_xs(out, st_ag_sys_name(b));
    return true;
}

static bool h_sidereal(tr_t *in, sb_t *out)
{
    int64_t t = tr_i(in), d;
    size_t s;
    st_ag_sidereal(t, &d, &s);
    sb_i(out, d);
    sb_u(out, s);
    return true;
}

static void bank_free(st_ag_bank *b) { free(b->slots); }

static bool h_bank(tr_t *in, sb_t *out)
{
    st_ag_bank b = {0};
    uint64_t n = tr_u(in);
    int64_t t = 0;
    bool ok = true;
    for (uint64_t k = 0; k < n; k++) {
        t = tr_i(in);
        double x = tr_f(in);
        if (ok) ok = st_ag_bank_push(&b, t, x);
    }
    if (!ok) {
        bank_free(&b);
        return false;
    }
    sb_u(out, b.n_slots);
    for (size_t k = 0; k < b.n_slots; k++) {
        sb_u(out, b.slots[k].days);
        sb_f(out, b.slots[k].mean);
        sb_f(out, b.slots[k].var);
    }
    if (b.has_cur) {
        sb_u(out, b.cur_k);
        sb_i(out, b.cur_day);
        sb_f(out, b.cur_sum);
        sb_u(out, b.cur_n);
    } else {
        sb_none(out);
    }
    int64_t te = tr_i(in);
    st_ag_slot s;
    if (st_ag_bank_expected(&b, te, &s)) {
        sb_u(out, s.days);
        sb_f(out, s.mean);
        sb_f(out, s.var);
    } else {
        sb_none(out);
    }
    sb_f(out, st_ag_bank_ready_ratio(&b));
    bank_free(&b);
    return true;
}

static bool h_window(tr_t *in, sb_t *out)
{
    st_ag_window w = {0};
    uint64_t n = tr_u(in);
    int64_t keep = tr_i(in), t = 1'790'000'000'000;
    bool ok = true;
    for (uint64_t k = 0; k < n; k++) {
        t = tr_i(in);
        double x = tr_f(in);
        if (ok) ok = st_ag_window_push(&w, t, x, keep);
    }
    for (int q = 0; ok && q < 4; q++) {
        int64_t a = tr_i(in), b = tr_i(in);
        size_t m = (size_t)tr_u(in);
        double v, k, r2;
        bool h = st_ag_window_mean(&w, a, b, m, &v);
        sb_of(out, h, v);
        h = st_ag_window_median(&w, a, b, m, &v);
        sb_of(out, h, v);
        if (st_ag_window_slope(&w, a, b, m, &k, &r2)) {
            sb_f(out, k);
            sb_f(out, r2);
        } else {
            sb_none(out);
        }
    }
    sb_i(out, st_ag_window_span(&w));
    st_ag_window_free(&w);
    return ok;
}

static bool h_cn0(tr_t *in, sb_t *out)
{
    uint64_t n = tr_u(in);
    st_sat_view *sky = case_alloc((n + 1) * sizeof *sky);
    for (uint64_t k = 0; k < n; k++) {
        st_sat_view *s = &sky[k];
        *s = (st_sat_view){.sat = "G01", .sys = "G"};
        if (!tr_none(in)) {
            s->has_el = true;
            s->el = tr_f(in);
        }
        uint64_t m = tr_u(in);
        st_cnr *c = case_alloc((m + 1) * sizeof *c);
        for (uint64_t j = 0; j < m; j++) {
            c[j].sig = th_str(in);
            c[j].cnr = tr_f(in);
        }
        s->cnr = c;
        s->n_cnr = m;
    }
    st_ag_kv *r = nullptr;
    size_t nr = 0;
    if (!st_ag_cn0_by_band(sky, n, &r, &nr)) return false;
    sb_u(out, nr);
    for (size_t k = 0; k < nr; k++) {
        sb_xs(out, r[k].key);
        sb_f(out, r[k].v);
        free((char *)r[k].key);
    }
    free(r);
    return true;
}

static bool h_outkind(tr_t *in, sb_t *out)
{
    const char *l = th_str(in);
    char *h = nullptr;
    sb_xs(out, st_ag_out_kind_host(l, &h));
    if (h)
        sb_xs(out, h);
    else
        sb_none(out);
    free(h);
    return true;
}

static bool h_learned(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    st_ag_learned l;
    if (!st_ag_learned_parse(s, n, &l)) l = (st_ag_learned){0};
    ge_ds d = {0};
    st_ag_learned_json(&d, &l);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    st_ag_learned_free(&l);
    return true;
}

/* ---- Observation JSON -> st_ag_obs (mémoire du cas) -------------------------------------- */
static const char *jstr(const sj *v)
{
    const char *p;
    size_t n;
    if (!v || !sj_as_str(v, &p, &n)) return nullptr;
    char *s = case_alloc(n + 1);
    memcpy(s, p, n);
    s[n] = 0;
    return s;
}

static bool jf(const sj *v, double *x) { return v && !sj_is_null(v) && sj_as_f64(v, x); }

static st_ag_kv *jkv(const sj *a, size_t *n)
{
    *n = sj_len(a);
    st_ag_kv *v = case_alloc((*n + 1) * sizeof *v);
    for (size_t k = 0; k < *n; k++) {
        const sj *p = sj_at(a, k);
        v[k].key = jstr(sj_at(p, 0));
        (void)sj_as_f64(sj_at(p, 1), &v[k].v);
    }
    return v;
}

static bool obs_of(const sj *j, st_ag_obs *o, const st_ag_fleet *fleet)
{
    *o = (st_ag_obs){0};
    if (!sj_as_i64(sj_get(j, "t"), &o->t_ms)) return false;
    const sj *h = sj_get(j, "host");
    double x;
    if ((o->host.has_temp = jf(sj_get(h, "temp"), &x))) o->host.temp_c = (float)x;
    if ((o->host.has_disk = jf(sj_get(h, "disk"), &x))) o->host.disk_used_pct = (float)x;
    if ((o->host.has_cpu = jf(sj_get(h, "cpu"), &x))) o->host.cpu_pct = (float)x;
    if ((o->host.has_rss = jf(sj_get(h, "rss"), &x))) o->host.rss_mb = (float)x;
    const sj *c = sj_get(h, "clock");
    if ((o->host.has_clock = c && !sj_is_null(c))) (void)sj_as_bool(c, &o->host.clock_synced);
    const sj *pw = sj_get(h, "power");
    o->host.n_power = sj_len(pw);
    const char **pv = case_alloc((o->host.n_power + 1) * sizeof *pv);
    for (size_t k = 0; k < o->host.n_power; k++) pv[k] = jstr(sj_at(pw, k));
    o->host.power = pv;
    const sj *ch = sj_get(j, "chains");
    o->n_chains = sj_len(ch);
    st_ag_chain *cs = case_alloc((o->n_chains + 1) * sizeof *cs);
    for (size_t k = 0; k < o->n_chains; k++) {
        const sj *a = sj_at(ch, k);
        st_ag_chain *q = &cs[k];
        *q = (st_ag_chain){0};
        q->id = jstr(sj_get(a, "id"));
        q->group = jstr(sj_get(a, "group"));
        (void)sj_as_bool(sj_get(a, "suspended"), &q->suspended);
        q->input_state = jstr(sj_get(a, "input_state"));
        (void)sj_as_u64(sj_get(a, "input_connections"), &q->input_connections);
        q->has_age = jf(sj_get(a, "age"), &q->last_frame_age_s);
        q->sats = jkv(sj_get(a, "sats"), &q->n_sats);
        q->cn0 = jkv(sj_get(a, "cn0"), &q->n_cn0);
        const sj *l = sj_get(a, "latency");
        if ((q->has_latency = l && !sj_is_null(l))) (void)sj_as_i64(l, &q->latency_ms);
        q->has_offset = jf(sj_get(a, "offset"), &q->receiver_offset_m);
        const sj *au = sj_get(a, "auto");
        if ((q->has_auto = au && !sj_is_null(au))) {
            const sj *m = sj_get(au, "m");
            for (size_t i = 0; i < 3; i++) (void)sj_as_f64(sj_at(m, i), &q->autonomous.median_enu_m[i]);
            uint64_t ns = 0;
            (void)sj_as_u64(sj_get(au, "n"), &ns);
            q->autonomous.n_solutions = (size_t)ns;
            (void)sj_as_i64(sj_get(au, "last"), &q->autonomous.last_solution_ms);
        }
        const sj *os = sj_get(a, "outputs");
        q->n_outputs = sj_len(os);
        st_ag_out *ov = case_alloc((q->n_outputs + 1) * sizeof *ov);
        for (size_t i = 0; i < q->n_outputs; i++) {
            const sj *s = sj_at(os, i);
            ov[i] = (st_ag_out){.kind = jstr(sj_get(s, "kind")),
                                .label = jstr(sj_get(s, "label")),
                                .host = jstr(sj_get(s, "host")),
                                .state = jstr(sj_get(s, "state")),
                                .last_error = jstr(sj_get(s, "last_error"))};
        }
        q->outputs = ov;
    }
    o->chains = cs;
    const sj *hub = sj_get(j, "hub");
    (void)sj_as_bool(sj_get(hub, "configured"), &o->hub.configured);
    const sj *lk = sj_get(hub, "linked");
    if ((o->hub.has_linked = lk && !sj_is_null(lk))) (void)sj_as_bool(lk, &o->hub.linked);
    o->hub.fleet = fleet;
    o->hub.position_verdict = jstr(sj_get(hub, "verdict"));
    return true;
}

static st_ag_fleet *fleet_of(const sj *f)
{
    if (!f || sj_is_null(f)) return nullptr;
    st_ag_fleet *r = case_alloc(sizeof *r);
    *r = (st_ag_fleet){0};
    uint64_t u = 0;
    (void)sj_as_u64(sj_get(f, "reporting"), &u);
    r->reporting = (uint32_t)u;
    const sj *ev = sj_get(f, "events");
    r->n_events = sj_len(ev);
    st_ag_fleet_event *e = case_alloc((r->n_events + 1) * sizeof *e);
    for (size_t k = 0; k < r->n_events; k++) {
        const sj *x = sj_at(ev, k);
        e[k] = (st_ag_fleet_event){.family = jstr(sj_get(x, "family")),
                                   .label = jstr(sj_get(x, "label")),
                                   .cause = jstr(sj_get(x, "cause")),
                                   .since_utc = jstr(sj_get(x, "since_utc"))};
        (void)sj_as_u64(sj_get(x, "count"), &u);
        e[k].count = (uint32_t)u;
        (void)sj_as_u64(sj_get(x, "total"), &u);
        e[k].total = (uint32_t)u;
        (void)sj_as_bool(sj_get(x, "includes_you"), &e[k].includes_you);
    }
    r->events = e;
    return r;
}

static bool step_out(sb_t *out, const st_ag_step *s)
{
    sj *o = sj_obj(), *f = sj_arr(), *a = sj_arr();
    bool ok = o && f && a;
    for (size_t k = 0; ok && k < s->n_findings; k++) ok = sj_push(f, st_ag_finding_json(&s->findings[k]));
    for (size_t k = 0; ok && k < s->n_active; k++) ok = sj_push(a, st_ag_diag_json(&s->active[k]));
    ok = ok && sj_set(o, "f", f);
    if (!ok) sj_free(f);
    ok = ok && sj_set(o, "a", a);
    if (!ok) sj_free(a);
    sj *e = s->events ? sj_clone(s->events) : sj_arr();
    ok = ok && e && sj_set(o, "e", e);
    if (ok) sd_json(out, o);
    sj_free(o);
    return ok;
}

static void report_out(sb_t *out, const st_ag_report *r)
{
    sj *v = st_ag_report_json(r);
    sd_json(out, v);
    sj_free(v);
    v = st_ag_telemetry_summary(r);
    if (v)
        sd_json(out, v);
    else
        sb_none(out);
    sj_free(v);
}

static bool h_engine(tr_t *in, sb_t *out)
{
    size_t ln;
    const char *ls = th_bytes(in, &ln);
    st_ag_learned l;
    if (!st_ag_learned_parse(ls, ln, &l)) return false;
    st_ag_engine *e = st_ag_engine_new(&l);
    if (!e) {
        st_ag_learned_free(&l);
        return false;
    }
    uint64_t n = tr_u(in), every = tr_u(in);
    st_ag_step last = {0};
    st_ag_fleet *fleet = nullptr;
    bool have_fleet = false, ok = true;
    sj *fj = nullptr;
    int64_t t = 0;
    bool hubc = false;
    for (uint64_t k = 0; ok && k < n; k++) {
        size_t jn;
        const char *js = th_bytes(in, &jn);
        sj *j = sj_parse(js, jn);
        if (!j) {
            ok = false;
            break;
        }
        if (!have_fleet) {
            const sj *f = sj_get(sj_get(j, "hub"), "fleet");
            fleet = fleet_of(f);
            fj = f && !sj_is_null(f) ? sj_clone(f) : nullptr;
            have_fleet = true;
        }
        st_ag_obs o;
        ok = obs_of(j, &o, fleet);
        sj_free(j);
        st_ag_step_free(&last);
        if (ok) ok = st_ag_engine_step(e, &o, &last);
        if (ok && (k % every == every - 1 || sj_len(last.events) > 0 || k == n - 1)) {
            sb_u(out, k);
            ok = step_out(out, &last);
        }
        t = o.t_ms + 0;
        hubc = o.hub.configured;
    }
    if (ok) {
        sj *lr = st_ag_engine_learning(e);
        sd_json(out, lr);
        ge_ds d = {0};
        st_ag_learned_json(&d, st_ag_engine_learned(e));
        sb_x(out, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        sb_u(out, st_ag_engine_steps(e));
        /* rapport : instant du pas suivant (lu ci-dessous) */
        int64_t at = tr_i(in);
        (void)t;
        st_ag_report r = {.at_ms = at,
                          .active = last.active,
                          .n_active = last.n_active,
                          .findings = last.findings,
                          .n_findings = last.n_findings,
                          .events = sj_clone(st_ag_engine_events(e)),
                          .learning = lr,
                          .fleet = fj,
                          .hub_configured = hubc,
                          .steps = st_ag_engine_steps(e),
                          .running = true};
        report_out(out, &r);
        sj_free(r.events);
        sj_free(lr);
        fj = nullptr;
        sj_free(r.fleet);
    }
    sj_free(fj);
    st_ag_step_free(&last);
    st_ag_engine_free(e);
    return ok;
}

static bool h_report0(tr_t *in, sb_t *out)
{
    (void)tr_u(in);
    st_ag_report r = {0};
    report_out(out, &r);
    return true;
}

/* `serde_json::from_value::<FleetContext>` d'un texte JSON (contexte du réseau rendu par le hub). */
static bool h_fleet(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    sj *v = sj_parse(s, n);
    st_ag_fleet f;
    if (v && st_ag_fleet_parse(v, &f)) {
        sj *j = st_ag_fleet_json(&f);
        sd_json(out, j);
        sj_free(j);
        st_ag_fleet_clear(&f);
    } else {
        sb_none(out);
    }
    sj_free(v);
    return true;
}

const handler_t AGENTS_HANDLERS[] = {
    {"sd_ag_family", h_family},     {"sd_ag_noms", h_noms},       {"sd_ag_sidereal", h_sidereal},
    {"sd_ag_bank", h_bank},         {"sd_ag_window", h_window},   {"sd_ag_cn0", h_cn0},
    {"sd_ag_outkind", h_outkind},   {"sd_ag_learned", h_learned}, {"sd_ag_engine", h_engine},
    {"sd_ag_report0", h_report0},   {"sd_ag_fleet", h_fleet},     {nullptr, nullptr},
};
