/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/capacity.rs : la machine suffit-elle ? `evaluate`, `meminfo`, la
 * partie pure de `current` (récepteurs actifs, latence, pertes lus dans l'état) et le JSON du
 * verdict (serde). La lecture de /proc (`machine`) est portée ; le cache de `cached` (10 s) aussi. */
#ifndef ST_CAPACITY_H
#define ST_CAPACITY_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_json.h"

#define ST_SIMPLE_MIN_MB 512u
#define ST_SIMPLE_TOLERATED_MB 256u
#define ST_MULTI_MIN_MB 2048u
#define ST_AVAIL_WARN_PCT 10.0
#define ST_AVAIL_CRIT_PCT 5.0
#define ST_LOAD_PER_CORE_WARN 1.5
#define ST_LATENCY_WARN_MS 2000

typedef struct {
    bool has_model;
    char *model; /* possédé (UTF-8) */
    char *arch;  /* possédé */
    size_t cores;
    bool has_mem_total, has_mem_available, has_load1, has_max_latency;
    uint64_t mem_total_mb, mem_available_mb;
    double load1;
    size_t receivers;
    bool ssr;
    int64_t max_latency_ms;
    uint64_t lagged_frames;
} st_cap_inputs;

typedef struct {
    const char *level; /* "ok", "warning", "critical" */
    char *title;
    char **reasons;
    size_t n_reasons;
    bool has_recommendation;
    bool ssr_allowed;
    st_cap_inputs machine; /* copie */
} st_cap_verdict;

void st_cap_inputs_free(st_cap_inputs *m);
[[nodiscard]] bool st_cap_inputs_copy(st_cap_inputs *dst, const st_cap_inputs *src);
[[nodiscard]] bool st_cap_evaluate(const st_cap_inputs *m, st_cap_verdict *out);
void st_cap_verdict_free(st_cap_verdict *v);
/* `serde_json::to_string(&Verdict)`. */
void st_cap_verdict_json(ge_ds *d, const st_cap_verdict *v);
/* `meminfo(key, text)` en Mio (faux pour None). */
bool st_cap_meminfo(const char *key, const char *text, size_t n, uint64_t *out_mb);
/* `current` avec la machine donnée (copiée) : le reste vient de l'état `snapshot`. */
[[nodiscard]] bool st_cap_current_with(const st_cap_inputs *machine, const sj *snapshot, bool ssr,
                                       st_cap_verdict *out);
/* `machine()` : lecture de /proc/meminfo, /proc/device-tree/model, /proc/loadavg. */
[[nodiscard]] bool st_cap_machine(st_cap_inputs *out);

#endif
