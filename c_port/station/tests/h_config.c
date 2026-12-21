/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : config.rs (Config::parse, JSON serde, méthodes pures). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_config.h"
#include "st_th.h"

static void out_ds(sb_t *out, ge_ds *d)
{
    sb_x(out, d->s ? d->s : "", d->len);
    ge_ds_free(d);
}

static bool h_config_parse(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    st_config c;
    if (!st_config_parse(t, n, &c)) {
        sb_tok(out, "E");
        sb_xs(out, "station.toml invalide");
        return true;
    }
    ge_ds d = {0};
    st_config_json(&d, &c);
    out_ds(out, &d);
    ge_ds tg = {0};
    st_config_tagline(&tg, &c);
    out_ds(out, &tg);
    for (size_t p = 0; p < c.n_pipelines; p++) {
        const st_pipeline *pl = &c.pipelines[p];
        for (size_t k = 0; k < pl->n_inputs; k++) {
            ge_ds l = {0};
            st_input_label(&l, &pl->inputs[k]);
            out_ds(out, &l);
            sb_b(out, st_input_role_of(&pl->inputs[k]) == ST_ROLE_EPHEMERIS);
        }
        for (size_t k = 0; k < pl->n_outputs; k++) {
            const st_output *o = &pl->outputs[k];
            ge_ds l = {0};
            st_output_label(&l, o);
            out_ds(out, &l);
            sb_tok(out, st_output_kind_name(o));
            sb_b(out, st_output_enabled(o));
            bool ntrip = o->kind == ST_OUT_NTRIP;
            sb_tok(out, ntrip && o->antenna == ST_ANT_NULL ? "null" : "declared");
            if (ntrip && o->name)
                sb_xs(out, o->name);
            else
                sb_none(out);
        }
        if (pl->has_station) {
            double e[3];
            if (st_station_position_ecef(&pl->station, e))
                for (int z = 0; z < 3; z++) sb_fc(out, e[z]);
            else
                sb_none(out);
            sb_b(out, st_station_declares_hardware(&pl->station));
        } else {
            sb_none(out);
        }
        static const uint16_t T[5] = {0, 1005, 1077, 1230, 65535};
        for (int z = 0; z < 5; z++) sb_b(out, st_filter_passes(pl->drop_types, pl->n_drop, pl->keep_types, pl->n_keep, T[z]));
    }
    const char *dirs[64];
    size_t nd = st_config_file_output_dirs(&c, dirs, 64);
    for (size_t k = 0; k < nd && k < 64; k++) sb_xs(out, dirs[k]);
    st_config_free(&c);
    return true;
}

const handler_t CONFIG_HANDLERS[] = {
    {"st_config_parse", h_config_parse},
    {nullptr, nullptr},
};
