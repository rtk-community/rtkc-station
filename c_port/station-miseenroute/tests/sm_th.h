/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Aides du banc des points 4 et 5 de la tranche 2 (mise en route, maintenance, mises à jour). */
#ifndef SM_TH_H
#define SM_TH_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_json.h"
#include "../src/sm_util.h"
#include "../../station/src/st_util.h"
#include "../../station/tests/st_th.h"

/* `rm -rf dir` (liens non suivis). */
static inline void sm_th_rm_rf(const char *dir) { sm_rm_rf(dir); }

/* JSON compact en jeton `x…`. */
static inline void sm_json(sb_t *out, const sj *v)
{
    ge_ds d = {0};
    if (v) sj_write(&d, v);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
}

#endif
