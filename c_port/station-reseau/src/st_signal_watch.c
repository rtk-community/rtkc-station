/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_signal_watch.h"
#include "station/st_vigie.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int compare(const void *pa, const void *pb)
{
    double a = *(const double *)pa, b = *(const double *)pb;
    return (a > b) - (a < b);
}

/* Même observable que le bilan des récepteurs : meilleur L1 positif de chaque
 * satellite à au moins 15° ou d'élévation inconnue, médiane supérieure. */
static double observe(const st_pipeline_status *p)
{
    double values[512];
    if (p->n_sky > sizeof values / sizeof *values) return 0;
    size_t n = 0;
    for (size_t j = 0; j < p->n_sky; ++j) {
        const st_sat_view *sat = &p->sky[j];
        if (sat->has_el && !(sat->el >= 15)) continue;
        double best = 0;
        for (size_t k = 0; k < sat->n_cnr; ++k) {
            const st_cnr *s = &sat->cnr[k];
            if (s->sig && s->sig[0] == '1' && s->cnr > best && s->cnr < 100) best = s->cnr;
        }
        if (best > 0) values[n++] = best;
    }
    if (n < 4) return 0;
    qsort(values, n, sizeof *values, compare);
    return values[n / 2];
}

static double median(double *v, size_t n)
{
    qsort(v, n, sizeof *v, compare);
    return (v[(n - 1) / 2] + v[n / 2]) / 2;
}

static void finish(st_signal_watch *w)
{
    w->at_ms = w->bucket * ST_VIGIE_BUCKET_MS + ST_VIGIE_BUCKET_MS;
    w->reference = w->threshold = 0;
    w->cn0 = w->count >= ST_VIGIE_MIN_SAMPLES ? w->sum / (double)w->count : 0;
    w->count = 0;
    w->sum = 0;
    if (w->cn0 && w->n >= ST_SIGNAL_MIN) {
        /* Référence apprise avant le point testé. Trois écarts robustes, avec un
         * plancher en dB pour les séries peu dispersées. Ne pas apprendre la panne. */
        double v[ST_SIGNAL_WINDOWS];
        memcpy(v, w->history, w->n * sizeof *v);
        w->reference = median(v, w->n);
        for (size_t i = 0; i < w->n; ++i) v[i] = fabs(v[i] - w->reference);
        w->threshold = fmax(4.0, 3 * 1.4826 * median(v, w->n));
        double drop = w->reference - w->cn0;
        if (drop >= w->threshold) {
            if (w->lows < 3) ++w->lows;
            if (drop >= 2 * w->threshold) {
                if (w->severe < 3) ++w->severe;
            } else w->severe = 0;
            return;
        }
    }
    w->lows = w->severe = 0;
    if (w->cn0) {
        w->history[w->next] = w->cn0;
        w->next = (w->next + 1) % ST_SIGNAL_WINDOWS;
        if (w->n < ST_SIGNAL_WINDOWS) ++w->n;
    }
}

void st_signal_tick(st_signal_watch *w, const st_pipeline_status *p, int64_t now_ms)
{
    if (!p->has_active_input || p->active_input >= p->n_inputs || now_ms <= 0) {
        *w = (st_signal_watch){0};
        return;
    }
    const st_input_status *in = &p->inputs[p->active_input];
    int64_t bucket = now_ms / ST_VIGIE_BUCKET_MS;
    if (!w->started || w->input != p->active_input || now_ms < w->last_ms ||
        now_ms - w->last_ms > 3 * ST_VIGIE_STEP_MS) {
        *w = (st_signal_watch){.started = true, .input = p->active_input, .bucket = bucket};
    } else if (bucket != w->bucket) {
        finish(w);
        w->bucket = bucket;
    } else if (now_ms - w->last_ms < ST_VIGIE_STEP_MS / 2) return;
    w->last_ms = now_ms;
    if (!in->state || strcmp(in->state, "receiving") || !in->has_last_frame_ms ||
        in->last_frame_ms > now_ms || in->last_frame_ms < now_ms - ST_VIGIE_STEP_MS) return;
    double m = observe(p);
    if (m > 0) {
        ++w->count;
        w->sum += m;
    }
}

static sj *measure(double v) { return v ? sj_f64(round(v * 10) / 10) : sj_null(); }

sj *st_signal_report(const st_signal_watch *w, bool enabled)
{
    sj *o = sj_obj();
    if (!o) return nullptr;
    if (!enabled || !w || !w->started) {
        if (sj_set(o, "state", sj_str(enabled ? "unknown" : "off"))) return o;
    } else {
        const char *state = !w->at_ms ? (w->count ? "learning" : "unknown") : !w->cn0 ? "unknown" :
            !w->reference ? "learning" : w->severe >= 3 ? "major" : w->lows >= 3 ? "minor" :
            w->lows ? "watch" : "stable";
        if (sj_set(o, "state", sj_str(state)) && sj_set(o, "input", sj_u64(w->input)) &&
            sj_set(o, "samples", sj_u64(w->n)) && sj_set(o, "at_ms", sj_i64(w->at_ms)) &&
            sj_set(o, "cn0", measure(w->cn0)) && sj_set(o, "reference", measure(w->reference)) &&
            sj_set(o, "threshold", measure(w->threshold))) return o;
    }
    sj_free(o);
    return nullptr;
}
