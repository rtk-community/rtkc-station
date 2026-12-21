/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : pipeline.rs (Processor) et output.rs (Shaper). */
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_frame.h"
#include "rd_mon.h"
#include "station/st_pipeline.h"

typedef struct {
    st_shaper s[8];
    size_t n;
} shapers_t;

static void emit(sb_t *out, const shapers_t *sh, const st_out_frame *f)
{
    sb_x(out, f->frame, f->len);
    sb_u(out, f->msg_type);
    for (size_t i = 0; i < sh->n; i++) {
        uint8_t *b;
        size_t bn;
        int r = st_shaper_apply(&sh->s[i], f->frame, f->len, &b, &bn);
        if (r == 1) {
            sb_x(out, b, bn);
            free(b);
        } else {
            sb_none(out);
        }
    }
}

static bool h_proc(tr_t *in, sb_t *out)
{
    size_t tn;
    const char *toml = th_bytes(in, &tn);
    st_config cfg;
    if (!st_config_parse(toml, tn, &cfg)) return false;
    const st_pipeline *pl = &cfg.pipelines[0];
    st_processor *p = st_processor_new(pl->has_station ? &pl->station : nullptr, pl->drop_types, pl->n_drop,
                                       pl->keep_types, pl->n_keep);
    shapers_t sh = {0};
    bool ok = p != nullptr;
    for (size_t j = 0; ok && j < pl->n_outputs && sh.n < 8; j++) {
        const st_output *o = &pl->outputs[j];
        if (o->kind != ST_OUT_NTRIP) continue;
        ok = st_shaper_init(&sh.s[sh.n], o->drop_types, o->n_drop, o->keep_types, o->n_keep, o->antenna == ST_ANT_NULL,
                            pl->has_station ? &pl->station : nullptr);
        if (ok) sh.n++;
    }
    st_proc_status st;
    st_proc_status_init(&st);
    uint64_t n = ok ? tr_u(in) : 0;
    for (uint64_t k = 0; ok && k < n; k++) {
        uint64_t op = tr_u(in);
        int64_t now = tr_i(in);
        if (op <= 6) {
            size_t rn;
            const uint8_t *raw = (const uint8_t *)th_bytes(in, &rn);
            gc_framer fr;
            gc_framer_init(&fr);
            gc_frame f;
            if (gc_framer_push(&fr, raw, rn) == GC_OK && gc_framer_next_frame(&fr, &f) == GC_OK) {
                st_out_frame o;
                int r = st_processor_process(p, f.raw, f.len, now, &st, &o);
                if (r < 0) ok = false;
                sb_u(out, (uint64_t)(r == 1));
                if (r == 1) {
                    emit(out, &sh, &o);
                    free(o.frame);
                }
            } else {
                sb_u(out, 2);
            }
            gc_framer_free(&fr);
        } else if (op <= 8) {
            st_out_frame o[3];
            size_t m = st_processor_tick(p, now, &st, o);
            sb_u(out, m);
            for (size_t j = 0; j < m; j++) {
                emit(out, &sh, &o[j]);
                free(o[j].frame);
            }
        } else {
            st_processor_set_input(p, (size_t)tr_u(in));
            sb_b(out, st_processor_observations_recent(p, now));
        }
    }
    if (ok) {
        const st_obs_summary *o = &st.obs;
        sb_u(out, st.filtered);
        sb_u(out, st.rewritten);
        sb_u(out, st.injected);
        sb_ou(out, o->has_station_id, o->station_id);
        if (o->has_latency_ms)
            sb_i(out, o->latency_ms);
        else
            sb_none(out);
        if (o->position_source)
            sb_xs(out, o->position_source);
        else
            sb_none(out);
        sb_of(out, o->has_receiver_offset_m, o->receiver_offset_m);
        sb_u(out, o->n_satellites);
        for (size_t i = 0; i < o->n_satellites; i++) {
            sb_xs(out, o->satellites[i].key);
            sb_u(out, o->satellites[i].n);
        }
        sb_u(out, o->n_bands);
        for (size_t i = 0; i < o->n_bands; i++) {
            sb_xs(out, o->bands[i].key);
            sb_u(out, o->bands[i].n);
            for (size_t j = 0; j < o->bands[i].n; j++) sb_xs(out, o->bands[i].bands[j]);
        }
    }
    for (size_t i = 0; i < sh.n; i++) st_shaper_free(&sh.s[i]);
    st_processor_free(p);
    st_config_free(&cfg);
    return ok;
}

const handler_t PIPELINE_HANDLERS[] = {
    {"st_pipe_proc", h_proc},
    {nullptr, nullptr},
};
