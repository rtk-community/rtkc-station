/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de la détection et de la moyenne de position de l'assistant (`setup::sniff`,
 * `Sniff::protocol`, `advice`, boucle de `survey_start` : voir oracle-station-cli/src/m_setup.rs). */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "../src/cli_int.h"

static bool h_sniff(tr_t *in, sb_t *out)
{
    size_t n = 0;
    uint8_t *b = tr_x(in, &n);
    st_sniffx s;
    if (!st_sniffx_buf(b, n, &s)) {
        st_sniffx_free(&s);
        sb_tok(out, "M");
        return true;
    }
    sb_u(out, s.c.bytes);
    sb_u(out, s.c.rtcm_frames);
    sb_u(out, s.n_types);
    for (size_t i = 0; i < s.n_types; i++) sb_u(out, s.types[i]);
    sb_u(out, s.c.nmea_sentences);
    sb_u(out, s.c.ubx_frames);
    sb_u(out, s.c.ubx_rawx);
    sb_u(out, s.c.sbf_blocks);
    sb_u(out, s.c.sbf_meas);
    sb_b(out, s.c.has_observations);
    sb_b(out, s.has_pos);
    if (s.has_pos)
        for (int k = 0; k < 3; k++) sb_fc(out, s.pos[k]);
    sb_xs(out, s.from ? s.from : "~");
    sb_xs(out, st_sniff_protocol(&s.c));
    sb_xs(out, st_sniff_advice(&s.c));
    st_sniffx_free(&s);
    return true;
}

static bool h_survey(tr_t *in, sb_t *out)
{
    size_t n = 0;
    uint8_t *b = tr_x(in, &n);
    size_t nc = (size_t)tr_u(in), at = 0;
    st_survey_feed f;
    if (!st_survey_feed_init(&f)) return false;
    for (size_t i = 0; i < nc; i++) {
        size_t k = (size_t)tr_u(in);
        if (k > n - at) {
            st_survey_feed_free(&f);
            return false;
        }
        st_survey_feed_push(&f, b + at, k);
        at += k;
    }
    sb_xs(out, f.from ? f.from : "~");
    sb_u(out, f.pts.n);
    double llh[3], sd[3];
    bool has = st_accum_result(&f.pts, llh, sd);
    sb_b(out, has);
    if (has) {
        for (int k = 0; k < 3; k++) sb_fc(out, llh[k]);
        for (int k = 0; k < 3; k++) sb_fc(out, sd[k]);
    }
    bool oom = f.oom;
    st_survey_feed_free(&f);
    return !oom;
}

const handler_t SETUP_HANDLERS[] = {
    {"scl_sniff", h_sniff},
    {"scl_survey", h_survey},
    {nullptr, nullptr},
};
