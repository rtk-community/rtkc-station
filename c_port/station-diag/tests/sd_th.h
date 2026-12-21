/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Aides du banc du point 6 de la tranche 2 (pilier, system, backup, agents, diag). */
#ifndef SD_TH_H
#define SD_TH_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_json.h"
#include "../../station/src/st_util.h"
#include "../../station/tests/st_th.h"

/* JSON compact (serde_json::to_string) en jeton `x…`. */
static inline void sd_json(sb_t *out, const sj *v)
{
    ge_ds d = {0};
    if (v) sj_write(&d, v);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
}

/* Option<chaîne> : `~` ou `x…` (nullptr si absente). */
static inline const char *sd_opt_str(tr_t *in)
{
    if (tr_none(in)) return nullptr;
    return th_str(in);
}

#endif
