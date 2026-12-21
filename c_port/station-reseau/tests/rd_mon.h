/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Lecture des états de surveillance du corpus (écrits par m_monitor.rs : w_host, w_pipes,
 * w_alerts). Tout est alloué par case_alloc (libéré à la fin du cas), sauf les alertes. */
#ifndef RD_MON_H
#define RD_MON_H

#include <stdlib.h>

#include "gc_test/harness.h"
#include "station/st_monitor.h"
#include "../../station/src/st_util.h"
#include "../../station/tests/st_th.h"

static inline char *rd_ostr(tr_t *in) { return tr_none(in) ? nullptr : th_str(in); }
static inline st_of32 rd_of32(tr_t *in)
{
    if (tr_none(in)) return (st_of32){false, 0.0f};
    return (st_of32){true, (float)tr_f(in)};
}

static inline void rd_host(tr_t *in, st_mon_host *h)
{
    *h = (st_mon_host){0};
    h->hostname = th_str(in);
    h->model = th_str(in);
    h->kernel = th_str(in);
    h->cpus = (size_t)tr_u(in);
    h->cpu_pct = rd_of32(in);
    for (int i = 0; i < 3; i++) h->load[i] = (float)tr_f(in);
    h->cpu_freq_mhz = rd_of32(in);
    h->temp_c = rd_of32(in);
    h->mem_total_mb = rd_of32(in);
    h->mem_used_pct = rd_of32(in);
    h->swap_used_pct = rd_of32(in);
    h->disk_path = th_str(in);
    h->disk_total_gb = rd_of32(in);
    h->disk_used_pct = rd_of32(in);
    h->has_uptime_s = !tr_none(in);
    if (h->has_uptime_s) h->uptime_s = tr_u(in);
    size_t n = (size_t)tr_u(in);
    st_mon_netif *net = case_alloc((n + 1) * sizeof *net);
    for (size_t i = 0; i < n; i++) {
        net[i].name = th_str(in);
        net[i].rx_bps = (float)tr_f(in);
        net[i].tx_bps = (float)tr_f(in);
        net[i].rx_bytes = tr_u(in);
        net[i].tx_bytes = tr_u(in);
    }
    h->net = net;
    h->n_net = n;
    h->has_throttled = !tr_none(in);
    if (h->has_throttled) h->throttled = (uint32_t)tr_u(in);
    n = (size_t)tr_u(in);
    const char **pw = case_alloc((n + 1) * sizeof *pw);
    for (size_t i = 0; i < n; i++) pw[i] = th_str(in);
    h->power = pw;
    h->n_power = n;
    h->power_measured = tr_b(in);
    h->has_clock_synced = !tr_none(in);
    if (h->has_clock_synced) h->clock_synced = tr_b(in);
    h->station_rss_mb = rd_of32(in);
}

static inline void rd_pipe(tr_t *in, st_mon_pipe *p)
{
    *p = (st_mon_pipe){0};
    p->id = th_str(in);
    p->suspended = tr_b(in);
    p->unplugged = tr_b(in);
    p->has_active_input = !tr_none(in);
    if (p->has_active_input) p->active_input = (size_t)tr_u(in);
    p->input_label = rd_ostr(in);
    p->input_state = rd_ostr(in);
    p->in_bps = (float)tr_f(in);
    p->in_fps = (float)tr_f(in);
    p->last_frame_age_s = rd_of32(in);
    p->crc_errors_step = tr_u(in);
    p->satellites = (size_t)tr_u(in);
    p->has_latency_ms = !tr_none(in);
    if (p->has_latency_ms) p->latency_ms = tr_i(in);
    p->has_receiver_offset_m = !tr_none(in);
    if (p->has_receiver_offset_m) p->receiver_offset_m = tr_f(in);
    p->has_rx_health = !tr_none(in);
    if (p->has_rx_health) {
        ge_rx_health *h = &p->rx_health;
        *h = (ge_rx_health){0};
        h->antenna = (ge_antenna_state)tr_u(in);
        h->has_temperature = !tr_none(in);
        if (h->has_temperature) h->temperature_c = tr_f(in);
        h->has_cpu_load = !tr_none(in);
        if (h->has_cpu_load) h->cpu_load_pct = (uint8_t)tr_u(in);
        h->cpu_overload = tr_b(in);
        h->has_jamming = !tr_none(in);
        if (h->has_jamming) h->jamming = (uint8_t)tr_u(in);
        h->has_uptime = !tr_none(in);
        if (h->has_uptime) h->uptime_s = (uint32_t)tr_u(in);
    }
    p->antenna_seen_ok = tr_b(in);
    size_t n = (size_t)tr_u(in);
    st_mon_out *o = case_alloc((n + 1) * sizeof *o);
    for (size_t j = 0; j < n; j++) {
        o[j].kind = th_str(in);
        o[j].label = th_str(in);
        o[j].name = rd_ostr(in);
        o[j].state = th_str(in);
        o[j].bps = (float)tr_f(in);
        o[j].bytes = tr_u(in);
        o[j].reconnects_step = tr_u(in);
        o[j].connected_for_s = rd_of32(in);
        o[j].last_error = rd_ostr(in);
    }
    p->outputs = o;
    p->n_outputs = n;
}

static inline st_mon_pipe *rd_pipes(tr_t *in, size_t *n)
{
    *n = (size_t)tr_u(in);
    st_mon_pipe *p = case_alloc((*n + 1) * sizeof *p);
    for (size_t i = 0; i < *n; i++) rd_pipe(in, &p[i]);
    return p;
}

/* Alertes possédées (st_mon_alerts_free). */
static inline void rd_alerts(tr_t *in, st_mon_alerts *a)
{
    *a = (st_mon_alerts){0};
    size_t n = (size_t)tr_u(in);
    a->v = calloc(n + 1, sizeof *a->v);
    a->cap = a->v ? n + 1 : 0;
    for (size_t i = 0; i < n && a->v; i++) {
        a->v[i].key = st_strdup(th_str(in));
        a->v[i].level = st_strdup(th_str(in));
        a->v[i].message = st_strdup(th_str(in));
        a->v[i].since_ms = tr_i(in);
        a->n++;
    }
}

static inline void wr_alerts(sb_t *out, const st_mon_alerts *a)
{
    sb_u(out, a->n);
    for (size_t i = 0; i < a->n; i++) {
        sb_xs(out, a->v[i].key);
        sb_xs(out, a->v[i].level);
        sb_xs(out, a->v[i].message);
        sb_i(out, a->v[i].since_ms);
    }
}

static inline void sb_ds(sb_t *out, ge_ds *d)
{
    sb_x(out, d->s ? d->s : "", d->len);
    ge_ds_free(d);
}

static inline void sb_json(sb_t *out, const sj *v)
{
    ge_ds d = {0};
    sj_write(&d, v);
    sb_ds(out, &d);
}

#endif
