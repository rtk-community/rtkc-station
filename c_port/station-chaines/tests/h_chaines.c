/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : moteur des chaînes, partie sans réseau (voir oracle-station-chaines/src/m_route.rs et
 * m_sink.rs) : boucle `route`, `Completer`, caster local, `Sink`. */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "route_replay.h"
#include "station/st_hotplug.h"
#include "station/st_lcaster.h"
#include "station/st_route.h"
#include "../../station/src/st_util.h"

static void out_frames(sb_t *out, const st_frames *f, size_t from)
{
    sb_u(out, f->n - from);
    for (size_t i = from; i < f->n; i++) sb_x(out, f->v[i].p, f->v[i].n);
}

/* Trame RTCM complète extraite de `raw` (comme `Framer::next_frame`). */
static bool frame_of(const uint8_t *raw, size_t n, gc_frame *f)
{
    gc_framer fr;
    gc_framer_init(&fr);
    bool ok = gc_framer_push(&fr, raw, n) == GC_OK && gc_framer_next_frame(&fr, f) == GC_OK;
    gc_framer_free(&fr);
    return ok;
}

typedef struct {
    st_frames emitted, raw;
} sink_t;

static void on_emit(void *arg, const uint8_t *f, size_t n) { (void)st_frames_push(&((sink_t *)arg)->emitted, f, n); }
static void on_raw(void *arg, const uint8_t *f, size_t n) { (void)st_frames_push(&((sink_t *)arg)->raw, f, n); }

/* Un événement rejoué : fin de sa sortie, et situation où l'écart voulu sur les secours joue. */
typedef struct {
    size_t fin;
    bool ecart;
} evt_t;

/* L'entrée `i` est lue directement et n'est pas la première entrée de récepteur : secours direct. */
static bool secours_direct(const st_pipeline *p, size_t i)
{
    if (i >= p->n_inputs || p->inputs[i].kind == ST_IN_CHAIN) return false;
    for (size_t k = 0; k < i; k++)
        if (st_input_role_of(&p->inputs[k]) == ST_ROLE_RECEIVER) return true;
    return false;
}

/* Rejoue le cas. `*v` : ses événements (mémoire du cas), `*n_evt` leur nombre. */
static bool jouer_route(tr_t *in, sb_t *out, evt_t **v, size_t *n_evt)
{
    *n_evt = 0;
    size_t tn;
    uint8_t *toml = tr_x(in, &tn);
    if (!toml) return false;
    st_config cfg;
    if (!st_config_parse((const char *)toml, tn, &cfg)) return false;
    st_pipeline_status ps = {.id = cfg.pipelines[0].id};
    const st_pipeline *p = &cfg.pipelines[0];
    double e[3];
    ps.position_declared = p->has_station && st_station_position_ecef(&p->station, e);
    ps.antenna_group = (p->n_inputs && p->inputs[0].kind == ST_IN_CHAIN) || !p->has_station ? nullptr
                                                                                             : p->station.antenna_group;
    int64_t sw[256];
    ps.switch_times_ms = sw;
    sink_t sk = {0};
    st_router *r = st_router_new(&cfg, p, &ps, on_emit, on_raw, &sk);
    bool ok = r != nullptr;
    uint64_t n = ok ? tr_u(in) : 0;
    *v = case_alloc((size_t)(n + 1) * sizeof **v);
    bool suites = false;
    for (uint64_t k = 0; ok && k < n; k++) {
        const char *op;
        size_t ol, source = SIZE_MAX;
        if (!tr_tok(in, &op, &ol) || ol != 1) {
            ok = false;
            break;
        }
        int64_t now = tr_i(in);
        bool autre, active = ps.has_active_input;
        size_t avant = ps.active_input;
        (void)st_router_station(r, &autre);
        /* 1. Le secours d'une autre antenne, ou un secours direct, est actif dans une chaîne qui a un
         *    complément. */
        bool ecart = active && (autre || secours_direct(p, avant)) && st_router_has_complete(r);
        size_t e0 = sk.emitted.n, r0 = sk.raw.n;
        gc_frame f;
        if (op[0] == 'i') {
            size_t idx = source = (size_t)tr_u(in);
            uint64_t conn = tr_u(in);
            size_t rn;
            uint8_t *raw = tr_x(in, &rn);
            if (raw && frame_of(raw, rn, &f)) ok = st_router_input(r, idx, conn, f.raw, f.len, now);
        } else if (op[0] == 'o') {
            size_t rn;
            uint8_t *raw = tr_x(in, &rn);
            if (raw && frame_of(raw, rn, &f)) ok = st_router_other(r, f.raw, f.len, now);
        } else if (op[0] == 'd') {
            ok = st_router_timeout(r, now);
        } else {
            ok = st_router_tick(r, now);
        }
        out_frames(out, &sk.emitted, e0);
        out_frames(out, &sk.raw, r0);
        int64_t d;
        if (st_router_deadline(r, &d))
            sb_i(out, d);
        else
            sb_none(out);
        /* 2. La trame émise vient de rendre son entrée active (sauf la principale au départ : même
         *    position et même identifiant dans les deux comportements). */
        (void)st_router_station(r, &autre);
        if (ps.has_active_input && ps.active_input == source && sk.emitted.n > e0)
            ecart |= active ? avant != source : autre || source > 0;
        /*    Le Rust a noté cette trame dans l'état de l'ancienne entrée : les positions répétées (tic) et
         *    les éphémérides d'une entrée « ephemeris » en dépendent ensuite. */
        else if (suites && (op[0] == 't' || (source < p->n_inputs &&
                                             st_input_role_of(&p->inputs[source]) != ST_ROLE_RECEIVER)))
            ecart = true;
        suites |= ecart;
        (*v)[(*n_evt)++] = (evt_t){out->n, ecart};
    }
    if (ok) {
        ge_ds d = {0};
        st_pipeline_json(&d, &ps);
        sb_x(out, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
    }
    st_router_free(r);
    st_frames_free(&sk.emitted);
    st_frames_free(&sk.raw);
    st_config_free(&cfg);
    return ok;
}

static bool pareils(const sb_t *a, size_t da, size_t fa, const sb_t *b, size_t db, size_t fb)
{
    return fa - da == fb - db && (fa == da || memcmp(a->s + da, b->s + db, fa - da) == 0);
}

enum route_pass route_pass;

/* Conserver intégralement les deux comparaisons historiques (oracle Rust,
 * puis écarts C préexistants). Vérifier en plus le chemin courant à chaque
 * événement, y compris les compteurs finaux, avec une seconde implémentation
 * des seules décisions nouvelles. Aucune exclusion selon la trace. */
static bool compare_current(tr_t trace)
{
    tr_t copy = trace;
    sb_t expected = {0}, actual = {0};
    evt_t *a, *b;
    size_t na, nb;
    route_pass = ROUTE_MODEL;
    bool ok = jouer_route(&copy, &expected, &a, &na);
    route_pass = ROUTE_CURRENT;
    ok = ok && jouer_route(&trace, &actual, &b, &nb) && na == nb &&
         pareils(&expected, 0, expected.n, &actual, 0, actual.n);
    for (size_t i = 0; ok && i < na; i++) ok = a[i].fin == b[i].fin;
    free(expected.s);
    free(actual.s);
    return ok;
}

static bool h_route(tr_t *in, sb_t *out)
{
    tr_t copie = *in, trace = *in;
    sb_t prod = {0};
    evt_t *v, *vp;
    size_t n, np, d = out->n, dp = 0;
    if (!jouer_route(in, out, &v, &n)) return false;
    st_mode_herite_set(false);
    route_pass = ROUTE_PREVIOUS;
    bool ok = jouer_route(&copie, &prod, &vp, &np) && n == np;
    bool current_ok = compare_current(trace);
    st_mode_herite_set(true);
    bool ecart = false;
    for (size_t k = 0; ok && k < n; k++) {
        ok = v[k].ecart == vp[k].ecart && (v[k].ecart || pareils(out, d, v[k].fin, &prod, dp, vp[k].fin));
        ecart |= v[k].ecart;
        d = v[k].fin;
        dp = vp[k].fin;
    }
    if (!ok || (!ecart && !pareils(out, d, out->n, &prod, dp, prod.n))) sb_tok(out, "production-differente");
    if (!current_ok) sb_tok(out, "rejeu-c-different");
    free(prod.s);
    return true;
}

static bool h_complete(tr_t *in, sb_t *out)
{
    st_completer c;
    st_completer_init(&c);
    uint32_t seen[16];
    size_t ns = 0;
    uint64_t n = tr_u(in);
    bool ok = true;
    for (uint64_t k = 0; ok && k < n; k++) {
        const char *op;
        size_t ol;
        if (!tr_tok(in, &op, &ol)) {
            ok = false;
            break;
        }
        int64_t now = tr_i(in);
        st_frames fs = {0};
        gc_frame f;
        if (op[0] == 'm' || op[0] == 'a') {
            size_t rn;
            uint8_t *raw = tr_x(in, &rn);
            if (raw && frame_of(raw, rn, &f)) {
                if (op[0] == 'm') {
                    ok = st_completer_own(&c, f.raw, f.len, now, &fs);
                } else {
                    size_t off, pn;
                    gc_frame_payload(f.raw, f.len, &off, &pn);
                    gc_msm_header h;
                    if (gc_decode_msm_header(f.raw + off, pn, &h) == GC_OK) {
                        int32_t ch = st_complete_constellation_of(h.msg_type);
                        bool have = false;
                        for (size_t i = 0; i < ns; i++) have |= seen[i] == (uint32_t)ch;
                        if (ch && !have && ns < 16) seen[ns++] = (uint32_t)ch;
                    }
                    ok = st_completer_other(&c, f.raw, f.len, now, &fs);
                }
            }
        } else {
            ok = st_completer_on_timeout(&c, now, &fs);
        }
        out_frames(out, &fs, 0);
        st_frames_free(&fs);
        int64_t d;
        if (st_completer_deadline(&c, &d))
            sb_i(out, d);
        else
            sb_none(out);
        sb_u(out, c.added);
        uint32_t miss[16];
        size_t nm = st_completer_missing(&c, now, seen, ns, miss);
        char m[17];
        for (size_t i = 0; i < nm; i++) m[i] = (char)miss[i];
        sb_x(out, m, nm);
    }
    st_completer_free(&c);
    return ok;
}

static char *str_of(tr_t *in)
{
    if (tr_none(in)) return nullptr;
    size_t n;
    uint8_t *p = tr_x(in, &n);
    char *s = case_alloc(n + 1);
    if (p && n) memcpy(s, p, n);
    s[n] = 0;
    return s;
}

static bool h_lcaster(tr_t *in, sb_t *out)
{
    size_t hn;
    uint8_t *head = tr_x(in, &hn);
    if (!head) return false;
    st_lc_request rq;
    if (st_lc_parse_request((const char *)head, hn, &rq)) {
        sb_x(out, rq.path, rq.path_len);
        sb_b(out, rq.v2);
        if (rq.authorization)
            sb_x(out, rq.authorization, rq.authorization_len);
        else
            sb_none(out);
        st_lc_request_free(&rq);
    } else {
        sb_none(out);
    }
    st_lc_settings s = {0};
    if (!tr_none(in)) {
        s.user = str_of(in);
        s.password = str_of(in);
    }
    const char *hdr = str_of(in);
    sb_b(out, st_lc_authorized(&s, hdr));
    s.name = str_of(in);
    s.mountpoint = str_of(in);
    if (!tr_none(in)) {
        s.has_approx = true;
        s.lat = tr_f(in);
        s.lon = tr_f(in);
    }
    bool v2 = tr_b(in);
    ge_ds d = {0};
    st_lc_sourcetable_response(&d, &s, v2);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    return true;
}

static bool h_sink(tr_t *in, sb_t *out)
{
    st_sink s;
    st_sink_init(&s, 0);
    st_input_status st = {.state = "connecting"};
    uint64_t n = tr_u(in);
    bool ok = true;
    for (uint64_t k = 0; ok && k < n; k++) {
        int64_t now = tr_i(in);
        size_t pn;
        uint8_t *p = tr_x(in, &pn);
        if (!p) {
            ok = false;
            break;
        }
        bool had = st.has_rx_health;
        st.has_rx_health = false;
        st_frames fs = {0};
        ok = st_sink_push(&s, p, pn, now, &st, &fs);
        out_frames(out, &fs, 0);
        st_frames_free(&fs);
        static uint64_t health;
        if (k == 0) health = 0;
        if (st.has_rx_health) health++;
        st.has_rx_health = st.has_rx_health || had;
        sb_u(out, st.bytes);
        sb_u(out, st.frames);
        sb_u(out, st.crc_errors);
        sb_u(out, st.discarded_bytes);
        sb_b(out, st.ubx);
        sb_b(out, st.sbf);
        sb_b(out, st.antenna_seen_ok);
        sb_u(out, health);
    }
    st_sink_free(&s);
    return ok;
}

static bool h_hotplug(tr_t *in, sb_t *out)
{
    const char *label = str_of(in);
    const char *target = str_of(in);
    uint64_t n = tr_u(in);
    char **ex = case_alloc((n + 1) * sizeof *ex);
    for (uint64_t k = 0; k < n; k++) ex[k] = (char *)str_of(in);
    size_t bn;
    uint8_t *b = tr_x(in, &bn);
    if (!label || !b) return false;
    ge_ds d = {0};
    st_hotplug_device_key(&d, label);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    const char *m = st_hotplug_model_hint(label);
    if (m)
        sb_xs(out, m);
    else
        sb_none(out);
    sb_b(out, st_hotplug_native_usb(label, target));
    st_hotplug_chain_id(&d, label, ex, (size_t)n);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    st_sniff s;
    if (!st_sniff_buf(b, bn, &s)) return false;
    sb_u(out, s.rtcm_frames);
    sb_u(out, s.nmea_sentences);
    sb_u(out, s.ubx_frames);
    sb_u(out, s.ubx_rawx);
    sb_u(out, s.sbf_blocks);
    sb_u(out, s.sbf_meas);
    sb_b(out, s.has_observations);
    bool usable;
    const char *f = st_hotplug_classify(&s, &usable);
    if (f)
        sb_xs(out, f);
    else
        sb_none(out);
    sb_b(out, usable);
    return true;
}

const handler_t CHAINES_HANDLERS[] = {
    {"sc_hotplug", h_hotplug},
    {"sc_route", h_route},
    {"sc_complete", h_complete},
    {"sc_lcaster", h_lcaster},
    {"sc_sink", h_sink},
    {nullptr, nullptr},
};
