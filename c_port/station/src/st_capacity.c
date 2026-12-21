/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/capacity.rs (voir st_capacity.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_capacity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../engine/src/ge_json.h"
#include "st_util.h"

static const char RECO[] = "Orange Pi Zero 3 ou Raspberry Pi 4 (2 Go ou plus) conseillé pour "
                           "plusieurs récepteurs ou le mode base SSR";

void st_cap_inputs_free(st_cap_inputs *m)
{
    free(m->model);
    free(m->arch);
    m->model = m->arch = nullptr;
}

bool st_cap_inputs_copy(st_cap_inputs *dst, const st_cap_inputs *src)
{
    *dst = *src;
    dst->model = src->model ? st_strdup(src->model) : nullptr;
    dst->arch = st_strdup(src->arch ? src->arch : "");
    if ((src->model && !dst->model) || !dst->arch) {
        st_cap_inputs_free(dst);
        return false;
    }
    return true;
}

void st_cap_verdict_free(st_cap_verdict *v)
{
    free(v->title);
    for (size_t k = 0; k < v->n_reasons; k++) free(v->reasons[k]);
    free(v->reasons);
    st_cap_inputs_free(&v->machine);
    memset(v, 0, sizeof *v);
}

static int rank(const char *l) { return !strcmp(l, "critical") ? 2 : !strcmp(l, "warning") ? 1 : 0; }

static bool raise(st_cap_verdict *v, const char *l, ge_ds *why)
{
    if (rank(l) > rank(v->level)) v->level = l;
    if (why->oom) return false;
    char **r = realloc(v->reasons, (v->n_reasons + 1) * sizeof *r);
    if (!r) return false;
    v->reasons = r;
    r[v->n_reasons++] = st_ds_take(why);
    return r[v->n_reasons - 1] != nullptr;
}

bool st_cap_evaluate(const st_cap_inputs *m, st_cap_verdict *out)
{
    memset(out, 0, sizeof *out);
    out->level = "ok";
    bool ok = true;
    bool multi = m->receivers > 1 || m->ssr;
    const char *need = m->ssr ? "le mode base SSR" : "plusieurs récepteurs";
    out->ssr_allowed = !m->has_mem_total || m->mem_total_mb >= ST_MULTI_MIN_MB;
    if (m->has_mem_total) {
        uint64_t t = m->mem_total_mb;
        ge_ds d = {0};
        if (multi && t < ST_MULTI_MIN_MB) {
            st_ds_printf(&d, "%llu Mo de mémoire pour %s : il en faut %u au moins",
                         (unsigned long long)t, need, ST_MULTI_MIN_MB);
            ok &= raise(out, "critical", &d);
        } else if (t < ST_SIMPLE_TOLERATED_MB) {
            st_ds_printf(&d, "%llu Mo de mémoire : il en faut %u au moins (%u tolérés)",
                         (unsigned long long)t, ST_SIMPLE_MIN_MB, ST_SIMPLE_TOLERATED_MB);
            ok &= raise(out, "critical", &d);
        } else if (t < ST_SIMPLE_MIN_MB) {
            st_ds_printf(&d, "%llu Mo de mémoire : toléré, %u Mo conseillés", (unsigned long long)t,
                         ST_SIMPLE_MIN_MB);
            ok &= raise(out, "warning", &d);
        }
        ge_ds_free(&d);
        if (m->has_mem_available) {
            uint64_t a = m->mem_available_mb;
            double pct = (double)a * 100.0 / (double)(t > 1 ? t : 1);
            ge_ds e = {0};
            if (pct < ST_AVAIL_CRIT_PCT) {
                st_ds_printf(&e, "mémoire presque épuisée : %llu Mo libres sur %llu",
                             (unsigned long long)a, (unsigned long long)t);
                ok &= raise(out, "critical", &e);
            } else if (pct < ST_AVAIL_WARN_PCT) {
                st_ds_printf(&e, "mémoire libre faible : %llu Mo sur %llu", (unsigned long long)a,
                             (unsigned long long)t);
                ok &= raise(out, "warning", &e);
            }
            ge_ds_free(&e);
        }
    }
    if (m->has_load1) {
        size_t cores = m->cores > 1 ? m->cores : 1;
        double per = m->load1 / (double)cores;
        if (per > ST_LOAD_PER_CORE_WARN) {
            ge_ds d = {0};
            ge_ds_cat(&d, "processeur saturé : charge ");
            ge_ds_fixed(&d, m->load1, 0, 1);
            st_ds_printf(&d, " pour %zu cœur(s)", cores);
            ok &= raise(out, "warning", &d);
            ge_ds_free(&d);
        }
    }
    if (m->has_max_latency && m->max_latency_ms > ST_LATENCY_WARN_MS) {
        ge_ds d = {0};
        ge_ds_cat(&d, "retard de traitement des époques : ");
        ge_ds_fixed(&d, (double)m->max_latency_ms / 1000.0, 0, 1);
        ge_ds_cat(&d, " s");
        ok &= raise(out, "warning", &d);
        ge_ds_free(&d);
    }
    if (m->lagged_frames > 0) {
        ge_ds d = {0};
        st_ds_printf(&d, "%llu trame(s) perdue(s) : une sortie ne suit pas",
                     (unsigned long long)m->lagged_frames);
        ok &= raise(out, "warning", &d);
        ge_ds_free(&d);
    }
    ge_ds t = {0};
    if (!strcmp(out->level, "ok")) {
        ge_ds_cat(&t, "La machine suffit");
    } else {
        ge_ds_cat(&t, "Machine trop juste");
        if (m->model) {
            ge_ds_cat(&t, " (");
            ge_ds_cat(&t, m->model);
            ge_ds_ch(&t, ')');
        }
    }
    out->title = st_ds_take(&t);
    out->has_recommendation = strcmp(out->level, "ok") != 0 || !out->ssr_allowed;
    ok &= out->title != nullptr;
    ok &= st_cap_inputs_copy(&out->machine, m);
    if (!ok) st_cap_verdict_free(out);
    return ok;
}

static void opt_u(ge_ds *d, bool has, uint64_t v)
{
    if (has)
        ge_ds_uint(d, v, 0, false);
    else
        ge_ds_cat(d, "null");
}

void st_cap_verdict_json(ge_ds *d, const st_cap_verdict *v)
{
    const st_cap_inputs *m = &v->machine;
    ge_ds_ch(d, '{');
    ge_json_key(d, "level", true);
    ge_json_str(d, v->level, strlen(v->level));
    ge_json_key(d, "title", false);
    ge_json_str(d, v->title, strlen(v->title));
    ge_json_key(d, "reasons", false);
    ge_ds_ch(d, '[');
    for (size_t k = 0; k < v->n_reasons; k++) {
        if (k) ge_ds_ch(d, ',');
        ge_json_str(d, v->reasons[k], strlen(v->reasons[k]));
    }
    ge_ds_ch(d, ']');
    ge_json_key(d, "recommendation", false);
    if (v->has_recommendation)
        ge_json_str(d, RECO, strlen(RECO));
    else
        ge_ds_cat(d, "null");
    ge_json_key(d, "ssr_allowed", false);
    ge_ds_cat(d, v->ssr_allowed ? "true" : "false");
    ge_json_key(d, "machine", false);
    ge_ds_ch(d, '{');
    ge_json_key(d, "model", true);
    if (m->model)
        ge_json_str(d, m->model, strlen(m->model));
    else
        ge_ds_cat(d, "null");
    ge_json_key(d, "arch", false);
    ge_json_str(d, m->arch, strlen(m->arch));
    ge_json_key(d, "cores", false);
    ge_ds_uint(d, m->cores, 0, false);
    ge_json_key(d, "mem_total_mb", false);
    opt_u(d, m->has_mem_total, m->mem_total_mb);
    ge_json_key(d, "mem_available_mb", false);
    opt_u(d, m->has_mem_available, m->mem_available_mb);
    ge_json_key(d, "load1", false);
    if (m->has_load1)
        ge_json_f64(d, m->load1);
    else
        ge_ds_cat(d, "null");
    ge_json_key(d, "receivers", false);
    ge_ds_uint(d, m->receivers, 0, false);
    ge_json_key(d, "ssr", false);
    ge_ds_cat(d, m->ssr ? "true" : "false");
    ge_json_key(d, "max_latency_ms", false);
    if (m->has_max_latency)
        ge_ds_int(d, m->max_latency_ms, 0, false);
    else
        ge_ds_cat(d, "null");
    ge_json_key(d, "lagged_frames", false);
    ge_ds_uint(d, m->lagged_frames, 0, false);
    ge_ds_ch(d, '}');
    ge_ds_ch(d, '}');
}

bool st_cap_meminfo(const char *key, const char *text, size_t n, uint64_t *out_mb)
{
    size_t kl = strlen(key);
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        if (l.n < kl || memcmp(l.p, key, kl) != 0) continue;
        ge_sv v = ge_sv_trim(ge_sv_of(l.p + kl, l.n - kl));
        while (v.n >= 2 && v.p[v.n - 2] == 'k' && v.p[v.n - 1] == 'B') v.n -= 2;
        v = ge_sv_trim(v);
        uint64_t kb;
        if (!ge_parse_uint(v, UINT64_MAX, &kb)) return false;
        *out_mb = kb / 1024;
        return true;
    }
    return false;
}

static bool active_pipe(const sj *p)
{
    const sj *in = sj_get(p, "inputs");
    if (!in || in->kind != SJ_ARR) return false;
    for (size_t k = 0; k < in->a.n; k++) {
        const char *s;
        size_t sn;
        if (!sj_as_str(sj_get(in->a.v[k], "state"), &s, &sn)) return true;
        if (!(sn == 6 && !memcmp(s, "absent", 6)) && !(sn == 8 && !memcmp(s, "disabled", 8)))
            return true;
    }
    return false;
}

bool st_cap_current_with(const st_cap_inputs *machine, const sj *snapshot, bool ssr,
                         st_cap_verdict *out)
{
    st_cap_inputs m = *machine;
    const sj *pipes = sj_get(snapshot, "pipelines");
    size_t np = pipes && pipes->kind == SJ_ARR ? pipes->a.n : 0;
    m.receivers = 0;
    m.ssr = ssr;
    m.has_max_latency = false;
    m.lagged_frames = 0;
    for (size_t k = 0; k < np; k++) {
        const sj *p = pipes->a.v[k];
        if (!active_pipe(p)) continue;
        m.receivers++;
        int64_t lat;
        if (sj_as_i64(sj_get(sj_get(p, "obs"), "latency_ms"), &lat) &&
            (!m.has_max_latency || lat > m.max_latency_ms)) {
            m.has_max_latency = true;
            m.max_latency_ms = lat;
        }
        const sj *outs = sj_get(p, "outputs");
        for (size_t j = 0; outs && outs->kind == SJ_ARR && j < outs->a.n; j++) {
            uint64_t lf;
            /* Iterator::sum de u64 : débordement = panique en mode débogage, repli en version
             * optimisée (station livrée en --release). */
            if (sj_as_u64(sj_get(outs->a.v[j], "lagged_frames"), &lf)) m.lagged_frames += lf;
        }
    }
    return st_cap_evaluate(&m, out);
}

bool st_cap_machine(st_cap_inputs *out)
{
    memset(out, 0, sizeof *out);
    size_t n = 0;
    char *mem = st_read_small("/proc/meminfo", 1 << 20, &n);
    size_t l = 0;
    char *model = st_read_small("/proc/device-tree/model", 1 << 16, &l);
    if (model && ge_utf8_valid(model, l)) { /* read_to_string : UTF-8 exigé */
        while (l && model[l - 1] == 0) l--; /* trim_end_matches('\0') */
        ge_sv t = ge_sv_trim(ge_sv_of(model, l));
        if (t.n) out->model = st_strndup(t.p, t.n);
    }
    free(model);
    out->has_model = out->model != nullptr;
#if defined(__aarch64__)
    out->arch = st_strdup("aarch64");
#elif defined(__arm__)
    out->arch = st_strdup("arm");
#elif defined(__x86_64__)
    out->arch = st_strdup("x86_64");
#else
    out->arch = st_strdup("");
#endif
    long c = sysconf(_SC_NPROCESSORS_ONLN);
    out->cores = c > 0 ? (size_t)c : 1;
    if (mem) {
        out->has_mem_total = st_cap_meminfo("MemTotal:", mem, n, &out->mem_total_mb);
        out->has_mem_available = st_cap_meminfo("MemAvailable:", mem, n, &out->mem_available_mb);
        free(mem);
    }
    char *la = st_read_small("/proc/loadavg", 4096, nullptr);
    if (la) {
        ge_ws_iter it = ge_ws(ge_sv_cstr(la));
        ge_sv tok;
        if (ge_ws_next(&it, &tok)) out->has_load1 = ge_parse_f64(tok, &out->load1);
        free(la);
    }
    return out->arch != nullptr;
}
