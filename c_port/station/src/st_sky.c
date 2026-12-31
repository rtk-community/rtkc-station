/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/sky.rs (voir st_sky.h). */
#include "station/st_sky.h"

#include <math.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_msm.h"
#include "gnss_codec/gc_sat.h"
#include "gnss_codec/gc_station.h"
#include "gnss_engine/ge_spp.h"
#include "gnss_engine/ge_time.h"

static bool geo_of(const double p[3], double out[3], ge_geodetic *g)
{
    if (!(p[0] != 0.0 || p[1] != 0.0 || p[2] != 0.0)) return false;
    memcpy(out, p, 3 * sizeof *p);
    *g = ge_geodetic_from_ecef(p);
    return true;
}

static void entry_free(st_sky_entry *e)
{
    free(e->cnr);
    free(e->sigs);
    e->cnr = nullptr;
    e->sigs = nullptr;
}

void st_sky_new(st_sky *s, const double *declared_ecef)
{
    memset(s, 0, sizeof *s);
    ge_feeder_new(&s->feeder);
    if (declared_ecef) s->has_declared = geo_of(declared_ecef, s->declared, &s->declared_g);
    st_auto_window_init(&s->autonomous);
}

void st_sky_free(st_sky *s)
{
    ge_feeder_free(&s->feeder);
    for (size_t k = 0; k < s->n_sats; k++) entry_free(&s->sats[k]);
    free(s->sats);
    free(s->view_buf);
    memset(s, 0, sizeof *s);
}

void st_sky_reset_source(st_sky *s)
{
    bool has = s->has_declared;
    double d[3];
    memcpy(d, s->declared, sizeof d);
    st_sky_free(s);
    st_sky_new(s, has ? d : nullptr);
}

bool st_sky_begin_source(st_sky *s, size_t input, uint64_t connection)
{
    if (s->has_session && s->session_input == input && s->session_conn == connection) return false;
    st_sky_reset_source(s);
    s->has_session = true;
    s->session_input = input;
    s->session_conn = connection;
    return true;
}

static void observe_autonomous(st_sky *s, const ge_epoch_obs *e, int64_t now_ms)
{
    double epoch = ge_epoch_to_unix_utc(e->t, nullptr);
    double age = (double)now_ms / 1000. - epoch;
    if (isfinite(epoch) && age >= 0.0 && age <= 5.0 && (!s->has_last_epoch || epoch > s->last_epoch)) {
        s->has_last_epoch = true;
        s->last_epoch = epoch;
        if (s->has_declared && st_auto_window_due(&s->autonomous, now_ms)) {
            ge_spp_solution sol;
            if (ge_spp_solve(e, &s->feeder.nav, s->declared, &sol) == GC_OK) {
                double d[3] = {sol.pos[0] - s->declared[0], sol.pos[1] - s->declared[1],
                               sol.pos[2] - s->declared[2]};
                double enu[3];
                ge_geodetic_to_enu(&s->declared_g, d, enu);
                st_auto_window_push(&s->autonomous, now_ms, enu);
            }
        }
    }
}

static double rem_euclid(double x, double m)
{
    double r = fmod(x, m);
    return r < 0.0 ? r + fabs(m) : r;
}

static bool insert_sat(st_sky *s, const ge_sat_obs *so, const double *pos, const ge_geodetic *g, ge_epoch t_tx,
                       int64_t now_ms)
{
    st_sky_entry e;
    memset(&e, 0, sizeof e);
    e.sat = so->sat;
    gc_sat_format(so->sat, e.sat_s, sizeof e.sat_s);
    snprintf(e.sys_s, sizeof e.sys_s, "%s", gc_constellation_code(so->sat.sys));
    e.t = now_ms;
    /* BTreeMap<String, f64> : signaux triés, le dernier d'une même clé l'emporte */
    e.cnr = malloc((so->n_signals + 1) * sizeof *e.cnr);
    e.sigs = malloc((so->n_signals + 1) * sizeof *e.sigs);
    if (!e.cnr || !e.sigs) {
        entry_free(&e);
        return false;
    }
    for (size_t k = 0; k < so->n_signals; k++) {
        const ge_obs_signal *sg = &so->signals[k];
        if (!sg->has_cnr || !(sg->cnr > 0.0)) continue;
        char key[12];
        gc_signal_format(sg->sig, key, sizeof key);
        double v = round(sg->cnr * 10.0) / 10.0;
        size_t at = 0;
        while (at < e.n_cnr && strcmp(e.sigs[at], key) < 0) at++;
        if (at < e.n_cnr && strcmp(e.sigs[at], key) == 0) {
            e.cnr[at].cnr = v;
            continue;
        }
        memmove(e.sigs + at + 1, e.sigs + at, (e.n_cnr - at) * sizeof *e.sigs);
        memmove(e.cnr + at + 1, e.cnr + at, (e.n_cnr - at) * sizeof *e.cnr);
        memcpy(e.sigs[at], key, sizeof key);
        e.cnr[at].cnr = v;
        e.n_cnr++;
    }
    for (size_t k = 0; k < e.n_cnr; k++) e.cnr[k].sig = e.sigs[k];
    if (pos) {
        const ge_ephemeris *eph = ge_nav_store_select(&s->feeder.nav, so->sat, t_tx);
        if (eph) {
            ge_sat_state st = ge_eph_state(eph, t_tx);
            double az, el;
            ge_azimuth_elevation(g, pos, st.pos, &az, &el);
            e.has_az = e.has_el = true;
            e.az = round(rem_euclid(gc_to_degrees(az), 360.0) * 10.0) / 10.0;
            e.el = round(gc_to_degrees(el) * 10.0) / 10.0;
        }
    }
    /* HashMap::insert : remplace l'entrée du même satellite */
    for (size_t k = 0; k < s->n_sats; k++)
        if (s->sats[k].sat.sys == so->sat.sys && s->sats[k].sat.prn == so->sat.prn) {
            entry_free(&s->sats[k]);
            s->sats[k] = e;
            return true;
        }
    if (s->n_sats == s->cap_sats) {
        size_t nc = s->cap_sats ? s->cap_sats * 2 : 32;
        st_sky_entry *nv = realloc(s->sats, nc * sizeof *nv);
        if (!nv) {
            entry_free(&e);
            return false;
        }
        s->sats = nv;
        s->cap_sats = nc;
    }
    s->sats[s->n_sats++] = e;
    return true;
}

bool st_sky_push(st_sky *s, const uint8_t *raw, size_t n, int64_t now_ms)
{
    if (s->mixed_station_ids) return true;
    size_t off, pl;
    gc_frame_payload(raw, n, &off, &pl);
    gc_msm_header h;
    if (gc_decode_msm_header(raw + off, pl, &h) == GC_OK) {
        if (s->has_msm_station_id && s->msm_station_id != h.station_id) {
            bool hs = s->has_session;
            size_t si = s->session_input;
            uint64_t sc = s->session_conn;
            st_sky_reset_source(s);
            s->has_session = hs;
            s->session_input = si;
            s->session_conn = sc;
            s->mixed_station_ids = true;
            return true;
        }
        s->has_msm_station_id = true;
        s->msm_station_id = h.station_id;
    }
    uint16_t mt = gc_frame_msg_type(raw, n);
    if (!s->has_declared && (mt == 1005 || mt == 1006)) {
        gc_station_position p;
        if (gc_decode_1005(raw + off, pl, &p) == GC_OK) {
            double e[3] = {p.x, p.y, p.z};
            s->has_receiver = geo_of(e, s->receiver, &s->receiver_g);
        }
    }
    ge_epoch now = ge_epoch_from_unix_utc((double)now_ms / 1000.0, nullptr);
    ge_epoch_obs *eps = nullptr;
    size_t ne = 0;
    int rc = ge_feeder_push(&s->feeder, raw, n, now, &eps, &ne);
    bool ok = rc != GC_ERR_NOMEM;
    for (size_t k = 0; k < ne; k++) {
        const ge_epoch_obs *e = &eps[k];
        if (ok) {
            observe_autonomous(s, e, now_ms);
            const double *pos = s->has_declared ? s->declared : s->has_receiver ? s->receiver : nullptr;
            const ge_geodetic *g = s->has_declared ? &s->declared_g : &s->receiver_g;
            ge_epoch t_tx = ge_epoch_add_secs(e->t, -0.075);
            for (size_t j = 0; j < e->n_sats && ok; j++) ok = insert_sat(s, &e->sats[j], pos, g, t_tx, now_ms);
        }
        ge_epoch_obs_free(&eps[k]);
    }
    free(eps);
    return ok;
}

bool st_sky_autonomous_view(st_sky *s, int64_t now_ms, st_auto_view *out)
{
    return st_auto_window_view(&s->autonomous, now_ms, out);
}

static int cmp_view(const void *a, const void *b)
{
    return strcmp(((const st_sat_view *)a)->sat, ((const st_sat_view *)b)->sat);
}

bool st_sky_view(st_sky *s, int64_t now_ms, const st_sat_view **out, size_t *n)
{
    size_t k = 0;
    for (size_t i = 0; i < s->n_sats; i++) {
        int64_t d;
        /* Après un recul de l’horloge, les mesures datées du futur ne sont plus fiables. */
        bool keep = !ckd_sub(&d, now_ms, s->sats[i].t) && d >= 0 && d < ST_SKY_KEEP_MS;
        if (keep)
            s->sats[k++] = s->sats[i];
        else
            entry_free(&s->sats[i]);
    }
    s->n_sats = k;
    if (k > s->cap_view) {
        st_sat_view *nv = realloc(s->view_buf, k * sizeof *nv);
        if (!nv) return false;
        s->view_buf = nv;
        s->cap_view = k;
    }
    for (size_t i = 0; i < k; i++) {
        const st_sky_entry *e = &s->sats[i];
        s->view_buf[i] = (st_sat_view){e->sat_s, e->sys_s, e->has_az, e->has_el, e->az, e->el, e->cnr, e->n_cnr};
    }
    if (k) qsort(s->view_buf, k, sizeof *s->view_buf, cmp_view);
    *out = s->view_buf;
    *n = k;
    return true;
}

const char *st_sky_position_source(const st_sky *s)
{
    return s->has_declared ? "declared" : s->has_receiver ? "receiver" : nullptr;
}

bool st_sky_mixed_station_ids(const st_sky *s) { return s->mixed_station_ids; }
