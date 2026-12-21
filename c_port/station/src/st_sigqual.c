/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/sigqual.rs (voir st_sigqual.h). */
#include "station/st_sigqual.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_geo.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_codec/gc_station.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_time.h"
#include "../../engine/src/ge_text.h"

int64_t st_sigqual_window_ms(const char *env)
{
    int64_t s;
    if (!env || !ge_parse_int(ge_sv_cstr(env), INT64_MIN, INT64_MAX, &s)) return ST_SIGQUAL_WINDOW_MS;
    if (s < 10) s = 10;
    return gc_wrap_mul(s, 1000);
}

void st_sigqual_init(st_sigqual *s, const double *ecef, int64_t started_ms)
{
    memset(s, 0, sizeof *s);
    ge_feeder_new(&s->feeder);
    ge_signal_qc_init(&s->qc);
    s->started = started_ms;
    if (ecef) {
        s->has_pos = true;
        memcpy(s->pos, ecef, sizeof s->pos);
    }
}

void st_sigqual_free(st_sigqual *s)
{
    ge_feeder_free(&s->feeder);
    ge_signal_qc_free(&s->qc);
    for (size_t k = 0; k < s->n; k++) ge_sigqc_window_free(&s->win[(s->head + k) % ST_SIGQUAL_KEEP].w);
    memset(s, 0, sizeof *s);
}

bool st_sigqual_frame(st_sigqual *s, const uint8_t *raw, size_t n, int64_t now_ms)
{
    if (!s->has_pos) {
        size_t off, pl;
        gc_frame_payload(raw, n, &off, &pl);
        gc_station_position sp;
        if (gc_decode_1005(raw + off, pl, &sp) == GC_OK && sqrt(sp.x * sp.x + sp.y * sp.y + sp.z * sp.z) > 1.0e6) {
            s->has_pos = true;
            s->pos[0] = sp.x;
            s->pos[1] = sp.y;
            s->pos[2] = sp.z;
        }
    }
    ge_epoch_obs *eps = nullptr;
    size_t ne = 0;
    int rc = ge_feeder_push(&s->feeder, raw, n, ge_epoch_from_unix_utc((double)now_ms / 1000.0, nullptr), &eps, &ne);
    bool ok = rc != GC_ERR_NOMEM;
    for (size_t k = 0; k < ne; k++) {
        if (ok) {
            s->has_last_epoch = true;
            s->last_epoch = eps[k].t;
            ok = ge_signal_qc_push(&s->qc, &eps[k]) == GC_OK;
        }
        ge_epoch_obs_free(&eps[k]);
    }
    free(eps);
    return ok;
}

typedef struct {
    const st_sigqual *s;
    ge_geodetic geo;
} elev_ctx;

static bool elevation(gc_sat sat, void *vctx, double *out)
{
    const elev_ctx *c = vctx;
    const ge_ephemeris *e = ge_nav_store_select(&c->s->feeder.nav, sat, c->s->last_epoch);
    if (!e) return false;
    ge_sat_state st = ge_eph_state(e, c->s->last_epoch);
    double az, el;
    ge_azimuth_elevation(&c->geo, c->s->pos, st.pos, &az, &el);
    *out = gc_to_degrees(el);
    return true;
}

bool st_sigqual_tick(st_sigqual *s, int64_t now_ms, int64_t window_ms)
{
    if (gc_wrap_sub(now_ms, s->started) < window_ms) return true;
    s->started = now_ms;
    if (!s->has_pos || !s->has_last_epoch) {
        ge_signal_qc_free(&s->qc);
        ge_signal_qc_init(&s->qc);
        return true;
    }
    elev_ctx c = {s, ge_geodetic_from_ecef(s->pos)};
    ge_sigqc_window w;
    int rc = ge_signal_qc_close(&s->qc, elevation, &c, &w);
    ge_signal_qc_free(&s->qc);
    ge_signal_qc_init(&s->qc);
    if (rc != GC_OK) return false;
    if (w.epochs == 0) {
        ge_sigqc_window_free(&w);
        return true;
    }
    if (s->n == ST_SIGQUAL_KEEP) {
        ge_sigqc_window_free(&s->win[s->head].w);
        s->head = (s->head + 1) % ST_SIGQUAL_KEEP;
        s->n--;
    }
    s->win[(s->head + s->n) % ST_SIGQUAL_KEEP] = (st_sigqual_closed){now_ms, w};
    s->n++;
    return true;
}

static sj *entries(const ge_sigqc_entry *e, size_t n)
{
    sj *o = sj_obj();
    for (size_t k = 0; o && k < n; k++)
        if (!sj_set(o, e[k].key, sj_f64(e[k].value))) {
            sj_free(o);
            return nullptr;
        }
    return o;
}

sj *st_sigqc_window_json(const ge_sigqc_window *w)
{
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "mp_rms_m", entries(w->mp_rms_m, w->n_mp_rms_m)) &&
              sj_set(o, "mp_rms_sys_m", entries(w->mp_rms_sys_m, w->n_mp_rms_sys_m)) &&
              sj_set(o, "slips_per_1000", w->has_slips_per_1000 ? sj_f64(w->slips_per_1000) : sj_null()) &&
              sj_set(o, "slips", sj_u64(w->slips)) && sj_set(o, "phases", sj_u64(w->phases)) &&
              sj_set(o, "completeness", w->has_completeness ? sj_f64(w->completeness) : sj_null()) &&
              sj_set(o, "epochs", sj_u64(w->epochs)) && sj_set(o, "observed", sj_u64(w->observed)) &&
              sj_set(o, "expected", sj_u64(w->expected)) &&
              sj_set(o, "igs_ok", w->has_igs_ok ? sj_bool(w->igs_ok) : sj_null());
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

sj *st_sigqual_of(const st_sigqual *s, int64_t since_ms)
{
    size_t sel = 0, ok = 0, judged = 0;
    const st_sigqual_closed *last = nullptr;
    for (size_t k = 0; k < s->n; k++) {
        const st_sigqual_closed *c = &s->win[(s->head + k) % ST_SIGQUAL_KEEP];
        if (c->at_ms < since_ms) continue;
        sel++;
        last = c;
        if (c->w.has_igs_ok) {
            judged++;
            if (c->w.igs_ok) ok++;
        }
    }
    if (!last) return sj_null();
    sj *o = sj_obj();
    bool good = o && sj_set(o, "at_ms", sj_i64(last->at_ms)) && sj_set(o, "last", st_sigqc_window_json(&last->w)) &&
                sj_set(o, "windows", sj_u64(sel)) && sj_set(o, "igs_ok_windows", sj_u64(ok)) &&
                sj_set(o, "judged_windows", sj_u64(judged));
    if (!good) {
        sj_free(o);
        return nullptr;
    }
    return o;
}
