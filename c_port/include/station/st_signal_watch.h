/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_SIGNAL_WATCH_H
#define ST_SIGNAL_WATCH_H

#include "station/st_json.h"
#include "station/st_state.h"

/* Repère propre à l'entrée active, en mémoire seulement. Aucune modification du flux. */
enum { ST_SIGNAL_WINDOWS = 72, ST_SIGNAL_MIN = 12 };
typedef struct {
    double history[ST_SIGNAL_WINDOWS], sum, cn0, reference, threshold;
    size_t input, n, next, count, lows, severe;
    int64_t bucket, last_ms, at_ms;
    bool started;
} st_signal_watch;

void st_signal_tick(st_signal_watch *w, const st_pipeline_status *p, int64_t now_ms);
[[nodiscard]] sj *st_signal_report(const st_signal_watch *w, bool enabled);

#endif
