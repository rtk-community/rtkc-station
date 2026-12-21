/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : lecteur TOML (`toml::from_str::<toml::Table>`). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_toml.h"
#include "st_th.h"

static void dump(sb_t *out, const st_tv *v)
{
    switch (v->kind) {
    case ST_TV_STR:
        sb_tok(out, "s");
        sb_x(out, v->s, v->sn);
        break;
    case ST_TV_INT: {
        int64_t i = 0;
        (void)st_tv_as_i64(v, &i);
        sb_tok(out, "i");
        sb_i(out, i);
        break;
    }
    case ST_TV_FLOAT:
        sb_tok(out, "fl");
        sb_f(out, v->f);
        break;
    case ST_TV_BOOL:
        sb_tok(out, "b");
        sb_b(out, v->b);
        break;
    case ST_TV_DT:
        sb_tok(out, "d");
        sb_x(out, v->s, v->sn);
        break;
    case ST_TV_ARR:
        sb_tok(out, "a");
        sb_u(out, v->n);
        for (size_t k = 0; k < v->n; k++) dump(out, v->items[k]);
        break;
    case ST_TV_TAB:
        sb_tok(out, "t");
        sb_u(out, v->nk);
        for (size_t k = 0; k < v->nk; k++) {
            sb_x(out, v->kv[k].k, v->kv[k].kn);
            dump(out, v->kv[k].v);
        }
        break;
    }
}

static bool h_toml_parse(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    st_tv *v = st_toml_parse(t, n);
    if (!v || !st_tv_all_i64(v)) {
        sb_tok(out, "E");
    } else {
        dump(out, v);
    }
    st_tv_free(v);
    return true;
}

const handler_t TOML_HANDLERS[] = {
    {"st_toml_parse", h_toml_parse},
    {nullptr, nullptr},
};
