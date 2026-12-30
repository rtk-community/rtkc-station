/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de agents.rs, agents/coordinate.rs et agents/observation.rs (voir
 * oracle-station-diag/src/m_agents.rs). Les observations du moteur arrivent en JSON. */
#include "sd_th.h"

#include <math.h>

#include "station/st_agents.h"
#include "../src/sd_util.h"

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

/* ---- Écarts voulus du moteur avec le Rust --------------------------------------------------
 * 1. Sortie seule inaccessible (st_agents.c, « Accès internet ») : une seule adresse de caster, coupée,
 *    et un hub qui ne dit rien. Le Rust donne le constat brut (« Constat », diag.other) ; le C nomme le
 *    caster injoignable, avec le texte du constat seul : il ne dit pas qu'Internet marche.
 * 2. Verdict « moved » du hub : le Rust en fait un constat (position.hub_moved) et un diagnostic
 *    (diag.position_hub) ; le C passe par les avis du hub (st_hub_avis.h), vérifiés à part, et n'en
 *    fait plus rien ici.
 * À chaque pas, les diagnostics du Rust sont refaits avec ces deux seules différences, puis suivis par
 * une copie de l'hystérésis : c'est cette réponse, entière, qui est comparée à l'oracle (ou à ses
 * sommes figées). La réponse de production est contrôlée à côté : mêmes diagnostics que ceux du C
 * quand une autre sortie est reliée, sans la phrase sur Internet, et même suivi. */
#define CASTER_INTERNET " ; l'accès internet de la station fonctionne (d'autres sorties sont reliées)"
#define HUB_BOUGE "le contrôle de position du hub conclut à une antenne déplacée"

enum { MOTEUR_CAS = 48 }; /* cas sd_ag_engine du corpus entier */
static struct {
    unsigned cas, cas_sortie, cas_hub;
    unsigned long long pas_sortie, pas_hub;
} ecarts_moteur;

typedef struct {
    char *key;
    uint32_t seen, missing;
    bool raised, vu;
    int64_t since_ms;
    st_ag_diag last;
} suivi;

typedef struct {
    suivi *v; /* triés par clé */
    size_t n;
    st_ag_diag *active; /* copies de surface de v[].last */
    size_t n_active;
    sj *events; /* 200 au plus */
} suivis;

static void diag_libre(st_ag_diag *d)
{
    st_ag_diag *p = malloc(sizeof *p);
    if (!p) abort();
    *p = *d;
    st_ag_diags_free(p, 1);
    *d = (st_ag_diag){0};
}

static void suivis_libre(suivis *s)
{
    for (size_t k = 0; k < s->n; k++) {
        free(s->v[k].key);
        diag_libre(&s->v[k].last);
    }
    free(s->v);
    free(s->active);
    sj_free(s->events);
}

static void texte(char **p, const char *s)
{
    free(*p);
    *p = st_strdup(s);
}

static char *date_de(int64_t ms)
{
    ge_ds d = {0};
    if (!sd_date(&d, ms, SD_RFC3339_SECS)) return nullptr;
    return st_ds_take(&d);
}

static bool evenement(sj *ev, const char *at, const char *quoi, const st_ag_diag *d)
{
    sj *o = sj_obj();
    return sj_push(ev, o) && sj_set(o, "at_utc", at ? sj_str(at) : sj_null()) && sj_set(o, "event", sj_str(quoi)) &&
           sj_set(o, "key", sj_str(d->key)) && sj_set(o, "class", sj_str(d->class_)) &&
           sj_set(o, "level", sj_str(d->level)) && sj_set(o, "title", sj_str(d->title)) &&
           sj_set(o, "scope", sj_str(d->scope));
}

static int rang(const char *l) { return !strcmp(l, "critical") ? 3 : !strcmp(l, "warning") ? 2 : !strcmp(l, "info"); }

/* Un pas de `Engine::hysteresis` (levé après 2 pas, résolu après 3 absences). Prend `d`. */
static bool suivre(suivis *s, int64_t t, st_ag_diag *d, size_t nd, sj *ev)
{
    char *at = date_de(t);
    bool ok = at && ev;
    for (size_t k = 0; k < s->n; k++) s->v[k].vu = false;
    for (size_t i = 0; ok && i < nd; i++) {
        size_t p = 0;
        while (p < s->n && strcmp(s->v[p].key, d[i].key) < 0) p++;
        if (p == s->n || strcmp(s->v[p].key, d[i].key)) {
            suivi *v = realloc(s->v, (s->n + 1) * sizeof *v);
            if (!v) abort();
            s->v = v;
            memmove(&v[p + 1], &v[p], (s->n - p) * sizeof *v);
            v[p] = (suivi){.key = st_strdup(d[i].key)};
            s->n++;
        }
        suivi *h = &s->v[p];
        h->vu = true;
        h->missing = 0;
        if (++h->seen == 1) h->since_ms = t;
        free(d[i].since_utc);
        d[i].since_utc = date_de(h->since_ms);
        if (!h->raised && h->seen >= 2) {
            h->raised = true;
            ok = evenement(ev, at, "raised", &d[i]);
        } else if (h->raised && h->last.level && strcmp(h->last.level, d[i].level)) {
            ok = evenement(ev, at, "changed", &d[i]);
        }
        diag_libre(&h->last);
        h->last = d[i];
        d[i] = (st_ag_diag){0};
    }
    st_ag_diags_free(d, nd);
    for (size_t k = 0; ok && k < s->n;) {
        suivi *h = &s->v[k];
        if (!h->vu) {
            h->seen = 0;
            if (++h->missing >= 3 || !h->raised) {
                if (h->raised) ok = evenement(ev, at, "resolved", &h->last);
                free(h->key);
                diag_libre(&h->last);
                memmove(h, h + 1, (s->n - k - 1) * sizeof *h);
                s->n--;
                continue;
            }
        }
        k++;
    }
    free(at);
    free(s->active);
    s->active = calloc(s->n + 1, sizeof *s->active);
    if (!s->active) abort();
    s->n_active = 0;
    for (size_t k = 0; k < s->n; k++) {
        if (!s->v[k].raised) continue;
        const st_ag_diag x = s->v[k].last;
        size_t p = s->n_active++;
        for (; p; p--) {
            const st_ag_diag *y = &s->active[p - 1];
            int a = rang(y->level), b = rang(x.level);
            if (a > b || (a == b && y->confidence >= x.confidence)) break;
            s->active[p] = *y;
        }
        s->active[p] = x;
    }
    if (!s->events) s->events = sj_arr();
    for (size_t k = 0; ok && k < sj_len(ev); k++) {
        if (sj_len(s->events) >= 200) {
            sj_free(s->events->a.v[0]);
            memmove(&s->events->a.v[0], &s->events->a.v[1], --s->events->a.n * sizeof(sj *));
        }
        ok = sj_push(s->events, sj_clone(sj_at(ev, k)));
    }
    return ok;
}

static bool meme_json(const sj *a, const sj *b)
{
    ge_ds x = {0}, y = {0};
    sj_write(&x, a);
    sj_write(&y, b);
    bool r = x.s && y.s && x.len == y.len && !memcmp(x.s, y.s, x.len);
    ge_ds_free(&x);
    ge_ds_free(&y);
    return r;
}

static bool memes_diags(const st_ag_diag *a, size_t na, const st_ag_diag *b, size_t nb)
{
    bool r = na == nb;
    for (size_t k = 0; r && k < na; k++) {
        sj *x = st_ag_diag_json(&a[k]), *y = st_ag_diag_json(&b[k]);
        r = x && y && meme_json(x, y);
        sj_free(x);
        sj_free(y);
    }
    return r;
}

/* Une seule adresse de caster, coupée, et un hub absent ou dont la liaison n'est pas connue. */
static bool sortie_seule_coupee(const st_ag_obs *o)
{
    const char *seule = nullptr;
    bool coupee = false;
    for (size_t c = 0; c < o->n_chains; c++)
        for (size_t j = 0; j < o->chains[c].n_outputs; j++) {
            const st_ag_out *s = &o->chains[c].outputs[j];
            if (strcmp(s->kind, "ntrip") || !strcmp(s->state, "disabled") || !s->host) continue;
            if (seule && strcmp(seule, s->host)) return false;
            seule = s->host;
            coupee |= strcmp(s->state, "connected") && strcmp(s->state, "waiting_data");
        }
    return coupee && !(o->hub.configured && o->hub.has_linked);
}

static bool caster_coupe(const st_ag_finding *x)
{
    return !strcmp(x->class_, "flux.caster_unreachable") || !strcmp(x->class_, "flux.dns");
}

/* Écart 1 : les diagnostics de production `d` sont ceux du C quand une autre sortie est reliée, dont
 * chaque « Caster injoignable » perd la phrase sur Internet, et rien d'autre. */
static bool sortie_seule_juste(const st_ag_obs *o, const st_ag_finding *f, size_t nf, const st_ag_diag *d, size_t nd)
{
    const st_ag_out reliee = {.kind = "ntrip", .label = "autre", .host = "autre.invalid", .state = "connected"};
    st_ag_chain *c = case_alloc((o->n_chains + 1) * sizeof *c);
    memcpy(c, o->chains, o->n_chains * sizeof *c);
    c[o->n_chains] = (st_ag_chain){.id = "autre", .input_state = "receiving", .outputs = &reliee, .n_outputs = 1};
    st_ag_obs o2 = *o;
    o2.chains = c;
    o2.n_chains++;
    st_ag_diag *q = nullptr;
    size_t nq = 0, casters = 0, vus = 0;
    bool ok = st_ag_coordinate(&o2, f, nf, &q, &nq);
    for (size_t k = 0; ok && k < nq; k++) {
        if (strcmp(q[k].class_, "diag.casters")) continue;
        size_t n = strlen(q[k].cause), m = strlen(CASTER_INTERNET);
        ok = n > m && !strcmp(q[k].cause + n - m, CASTER_INTERNET);
        if (ok) q[k].cause[n - m] = 0;
        casters++;
    }
    for (size_t k = 0; k < nf; k++) vus += caster_coupe(&f[k]);
    ok = ok && casters == vus && memes_diags(q, nq, d, nd);
    st_ag_diags_free(q, nq);
    return ok;
}

/* Constats et diagnostics du Rust pour ce pas, refaits à partir des constats du C (`*fr` : mémoire du
 * cas, textes empruntés). */
static bool diags_du_rust(const st_ag_obs *o, const st_ag_finding *f, size_t nf, bool seule, bool bouge,
                          st_ag_finding **fr, size_t *nfr, st_ag_diag **d, size_t *nd)
{
    static char classe[] = "position.hub_moved", dit[] = HUB_BOUGE, reste[] = "rust.reste";
    st_ag_finding *r = case_alloc((nf + 1) * sizeof *r), *g = case_alloc((nf + 1) * sizeof *g);
    size_t n = 0;
    bool mis = !bouge;
    for (size_t k = 0; k <= nf; k++) {
        /* après les constats de la position, avant ceux des enregistrements */
        if (!mis && (k == nf || !strcmp(f[k].agent, "archives"))) {
            r[n++] = (st_ag_finding){"position", classe, nullptr, "critical", dit};
            mis = true;
        }
        if (k < nf) r[n++] = f[k];
    }
    memcpy(g, r, n * sizeof *g);
    /* écart 1 : le Rust laisse ces constats au reste (« Constat »), à leur rang */
    for (size_t k = 0; k < n; k++)
        if (seule && caster_coupe(&g[k])) g[k].class_ = reste;
    *fr = r;
    *nfr = n;
    if (!st_ag_coordinate(o, g, n, d, nd)) return false;
    /* écart 2 : la ligne que le C n'a plus dans sa table */
    size_t faits = 0;
    for (size_t k = 0; bouge && k < *nd; k++) {
        st_ag_diag *x = &(*d)[k];
        if (strcmp(x->class_, "diag.other") || strcmp(x->cause, HUB_BOUGE)) continue;
        texte(&x->class_, "diag.position_hub");
        texte(&x->family, "diag.position_hub");
        texte(&x->key, "diag.position_hub");
        texte(&x->title, "Antenne déplacée selon le hub");
        texte(&x->cause, "le hub mesure un écart soutenu à la position de référence");
        x->confidence = 0.85;
        char **a = realloc(x->actions, 2 * sizeof *a);
        if (!a || x->n_actions) return false;
        a[0] = st_strdup("Vérifier le support de l'antenne");
        a[1] = st_strdup("Ne rien corriger sans le rapport du hub : il propose la nouvelle coordonnée");
        x->actions = a;
        x->n_actions = 2;
        faits++;
    }
    /* écart 3 : le conseil sur le dépôt donne la commande avec le compte du service ; l'ancienne est
     * refusée, puis remise pour comparer le reste au Rust */
    for (size_t k = 0; k < *nd; k++) {
        st_ag_diag *x = &(*d)[k];
        if (strcmp(x->class_, "diag.push")) continue;
        if (x->n_actions < 1 ||
            strcmp(x->actions[0], "Vérifier le dépôt avec « sudo -u rtkc -H rclone lsd nom: » sur la station"))
            return false;
        texte(&x->actions[0], "Vérifier le dépôt avec « rclone lsd » sur la station");
    }
    return faits == bouge;
}

void c_agents_ecarts(void);
void c_agents_ecarts(void)
{
    /* Corpus entier : 48 cas, dont 4 et 11 avec un écart voulu. Un passage qui n'en joue qu'une partie le
     * déclare : SD_AGENTS_CAS=<cas sd_ag_engine attendus> (valgrind : diag.mk ; aucun corpus : --c-seul,
     * essai_mesure_fixe.py). Le nombre déclaré est exigé lui aussi. */
    unsigned attendus = MOTEUR_CAS;
    const char *declare = getenv("SD_AGENTS_CAS");
    if (declare) {
        char *fin = nullptr;
        unsigned long v = strtoul(declare, &fin, 10);
        bool lu = *declare >= '0' && *declare <= '9' && !*fin;
        C_CHECK(lu, "moteur : SD_AGENTS_CAS illisible");
        if (lu && v < MOTEUR_CAS) attendus = (unsigned)v;
    }
    C_CHECK(ecarts_moteur.cas == attendus, "moteur : nombre de cas joués");
    if (attendus == MOTEUR_CAS)
        C_CHECK(ecarts_moteur.cas_sortie == 4 && ecarts_moteur.cas_hub == 11, "moteur : compte des écarts voulus");
    else
        printf("moteur des agents : passage partiel déclaré, %u cas sur %d (compte des écarts voulus non contrôlé)\n",
               attendus, MOTEUR_CAS);
    printf("moteur des agents, écarts voulus contrôlés : sortie seule inaccessible, %u cas (%llu pas) ; verdict du hub, "
           "%u cas (%llu pas) ; %u cas joués\n",
           ecarts_moteur.cas_sortie, ecarts_moteur.pas_sortie, ecarts_moteur.cas_hub, ecarts_moteur.pas_hub,
           ecarts_moteur.cas);
}

/* Place des enregistrements : un constat pour la cloche et l'Accueil, avant l'effacement et pendant la pause, RTCM brut et
 * RINEX ensemble. */
void c_agents_place(void);
void c_agents_place(void)
{
    static const st_ag_out outs[] = {{.kind = "file", .label = "fichiers r", .state = "error", .last_error = ST_PLACE_MOTIF_PLEIN},
                                     {.kind = "rinex", .label = "rinex r", .state = "error", .last_error = ST_PLACE_MOTIF_PLEIN}};
    static const st_ag_chain chaine = {.id = "base", .input_state = "receiving", .outputs = outs, .n_outputs = 2};
    static const struct {
        st_place_niveau niveau;
        st_place_choix choix;
        const char *classe, *niveau_dit, *titre;
    } C[] = {{ST_PLACE_PROCHE, ST_PLACE_EFFACER, "place.bientot_efface", "warning", "Jours les plus anciens bientôt effacés"},
             {ST_PLACE_PROCHE, ST_PLACE_PAUSER, "place.bientot_pause", "warning", "Enregistrements bientôt en pause"},
             {ST_PLACE_EN_PAUSE, ST_PLACE_PAUSER, "place.pause", "critical", "Enregistrements en pause : disque presque plein"},
             {ST_PLACE_ABSENT, ST_PLACE_PAUSER, "place.absent", "critical", "Enregistrements en pause : disque absent"},
             {ST_PLACE_EFFACE, ST_PLACE_EFFACER, "place.efface", "warning", "Jours les plus anciens effacés"},
             {ST_PLACE_REMPLI, ST_PLACE_EFFACER, "place.rempli", "warning", "Disque des enregistrements rempli"}};
    st_ag_learned l = {0};
    st_ag_engine *e = st_ag_engine_new(&l);
    C_CHECK(e, "place : moteur");
    if (!e) return;
    for (size_t k = 0; k < sizeof C / sizeof *C; k++) {
        st_place_etat p = {.connu = true, .niveau = C[k].niveau, .choix = C[k].choix, .seuil = 95, .absent = "/mnt/usb"};
        st_ag_step s = {0};
        for (int i = 0; i < 2; i++) {
            st_ag_step_free(&s);
            st_ag_obs o = {.t_ms = 1796000000000LL + (int64_t)(2 * k + (size_t)i) * 30000, .chains = &chaine, .n_chains = 1, .place = &p};
            C_CHECK(st_ag_engine_step(e, &o, &s), "place : pas");
        }
        size_t n = 0;
        const st_ag_diag *d = nullptr;
        for (size_t i = 0; i < s.n_active; i++) {
            if (!strncmp(s.active[i].class_, "place.", 6)) d = &s.active[i];
            n += !strcmp(s.active[i].family, "place") || !strcmp(s.active[i].class_, "diag.records");
        }
        C_CHECK(n == 1 && d && !strcmp(d->class_, C[k].classe) && !strcmp(d->level, C[k].niveau_dit) && !strcmp(d->title, C[k].titre) &&
                    d->n_actions == 1 && !st_ag_notified(d->class_),
                "place : un seul constat, son titre et son niveau");
        st_ag_step_free(&s);
    }
    /* Disque qui ne répond plus : son propre constat, pas « Enregistrement arrêté ». */
    static const st_ag_out m[] = {{.kind = "rinex", .label = "rinex r", .state = "error", .last_error = ST_PLACE_MUET}};
    static const st_ag_chain muette = {.id = "base", .input_state = "receiving", .outputs = m, .n_outputs = 1};
    st_ag_step s = {0};
    for (int i = 0; i < 2; i++) {
        st_ag_step_free(&s);
        st_ag_obs o = {.t_ms = 1796000900000LL + (int64_t)i * 30000, .chains = &muette, .n_chains = 1};
        C_CHECK(st_ag_engine_step(e, &o, &s), "disque muet : pas");
    }
    bool vu = false, arrete = false;
    for (size_t i = 0; i < s.n_active; i++) {
        vu |= !strcmp(s.active[i].class_, "place.muet") && !strcmp(s.active[i].level, "critical");
        arrete |= !strcmp(s.active[i].class_, "diag.records");
    }
    C_CHECK(vu && !arrete && !st_ag_notified("place.muet"), "disque muet : dit une fois, comme tel");
    st_ag_step_free(&s);
    st_ag_engine_free(e);
}

/* Contrôle de position et réglages refusés : dits à la cloche avec leur niveau, disparus quand tout est rentré dans l'ordre,
 * et pas envoyés une seconde fois. */
void c_agents_ecart(void);
void c_agents_ecart(void)
{
    static const struct {
        int ecart;
        const char *config, *classe, *niveau, *texte;
    } C[] = {{1, nullptr, "pilier.ecart", "warning", "écart de 18 mm à plat et 4 mm en hauteur, mesuré depuis voisine"},
             {2, nullptr, "pilier.saut", "critical", "écart de 18 mm à plat et 4 mm en hauteur, mesuré depuis voisine"},
             {0, "station.toml est refusé", "config.refusee", "critical", "station.toml est refusé"},
             {0, nullptr, nullptr, nullptr, nullptr}};
    st_ag_learned l = {0};
    st_ag_engine *e = st_ag_engine_new(&l);
    C_CHECK(e, "écart : moteur");
    if (!e) return;
    int64_t t = 1796000000000LL;
    for (size_t k = 0; k < sizeof C / sizeof *C; k++) {
        const st_ag_chain ch = {.id = "base", .input_state = "receiving", .ecart = C[k].ecart, .ecart_enu = {.018, .001, -.004}, .ecart_ref = "voisine"};
        st_ag_step s = {0};
        for (int i = 0; i < 12; i++, t += 30000) {
            st_ag_step_free(&s);
            st_ag_obs o = {.t_ms = t, .chains = &ch, .n_chains = 1, .config = C[k].config, .config_niveau = "critical"};
            C_CHECK(st_ag_engine_step(e, &o, &s), "écart : pas");
        }
        const st_ag_diag *d = nullptr;
        size_t n = 0;
        for (size_t i = 0; i < s.n_active; i++)
            if (!strncmp(s.active[i].class_, "pilier.", 7) || !strcmp(s.active[i].class_, "config.refusee")) d = &s.active[i], n++;
        if (!C[k].classe)
            C_CHECK(!n, "écart : plus rien une fois rentré dans l'ordre");
        else
            C_CHECK(n == 1 && !strcmp(d->class_, C[k].classe) && !strcmp(d->level, C[k].niveau) && !strcmp(d->cause, C[k].texte) &&
                        d->since_utc && d->n_chains == (C[k].ecart ? 1u : 0u) && !st_ag_notified(d->class_),
                    "écart : un seul constat, son niveau et son texte");
        st_ag_step_free(&s);
    }
    st_ag_engine_free(e);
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
    bool hubc = false;
    suivis rust = {0}, prod = {0};
    st_ag_finding *fr = nullptr;
    size_t nfr = 0;
    unsigned long long n_seule = 0, n_bouge = 0;
    const char *faute = nullptr;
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
        if (!ok) break;
        hubc = o.hub.configured;
        bool seule = false, bouge = o.hub.position_verdict && !strcmp(o.hub.position_verdict, "moved");
        for (size_t i = 0; i < last.n_findings; i++) seule |= caster_coupe(&last.findings[i]);
        seule = seule && sortie_seule_coupee(&o);
        n_seule += seule;
        n_bouge += bouge;
        /* production : règle de l'écart, puis même suivi que le moteur */
        st_ag_diag *d = nullptr;
        size_t nd = 0;
        sj *ev = sj_arr();
        ok = st_ag_coordinate(&o, last.findings, last.n_findings, &d, &nd);
        if (ok && seule && !sortie_seule_juste(&o, last.findings, last.n_findings, d, nd) && !faute)
            faute = "sortie seule inaccessible";
        ok = ok && suivre(&prod, o.t_ms, d, nd, ev);
        if (ok && !(memes_diags(prod.active, prod.n_active, last.active, last.n_active) && meme_json(ev, last.events)) &&
            !faute)
            faute = "suivi des diagnostics";
        sj_free(ev);
        /* Rust : mêmes constats, aux deux écarts près */
        st_ag_step r = {.events = sj_arr()};
        d = nullptr;
        nd = 0;
        ok = ok && diags_du_rust(&o, last.findings, last.n_findings, seule, bouge, &fr, &nfr, &d, &nd);
        if (ok)
            ok = suivre(&rust, o.t_ms, d, nd, r.events);
        else
            st_ag_diags_free(d, nd);
        r.findings = fr;
        r.n_findings = nfr;
        r.active = rust.active;
        r.n_active = rust.n_active;
        if (ok && (k % every == every - 1 || sj_len(r.events) > 0 || k == n - 1)) {
            sb_u(out, k);
            ok = step_out(out, &r);
        }
        sj_free(r.events);
    }
    if (ok) {
        if (n && !meme_json(prod.events, st_ag_engine_events(e)) && !faute) faute = "journal des événements";
        sj *lr = st_ag_engine_learning(e);
        sd_json(out, lr);
        ge_ds d = {0};
        st_ag_learned_json(&d, st_ag_engine_learned(e));
        sb_x(out, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        sb_u(out, st_ag_engine_steps(e));
        /* rapport : instant du pas suivant (lu ci-dessous) */
        int64_t at = tr_i(in);
        st_ag_report r = {.at_ms = at,
                          .active = rust.active,
                          .n_active = rust.n_active,
                          .findings = fr,
                          .n_findings = nfr,
                          .events = rust.events,
                          .learning = lr,
                          .fleet = fj,
                          .hub_configured = hubc,
                          .steps = st_ag_engine_steps(e),
                          .running = true};
        report_out(out, &r);
        sj_free(lr);
        ecarts_moteur.cas++;
        ecarts_moteur.cas_sortie += n_seule > 0;
        ecarts_moteur.cas_hub += n_bouge > 0;
        ecarts_moteur.pas_sortie += n_seule;
        ecarts_moteur.pas_hub += n_bouge;
    }
    if (faute) {
        fprintf(stderr, "moteur des agents, production différente de l'attendu : %s\n", faute);
        sb_tok(out, "production-differente");
    }
    sj_free(fj);
    suivis_libre(&rust);
    suivis_libre(&prod);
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
