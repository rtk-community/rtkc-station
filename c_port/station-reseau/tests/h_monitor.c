/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : monitor.rs (partie pure). */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "rd_mon.h"

static bool h_stat(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    uint64_t b, t;
    size_t c;
    if (st_mon_parse_stat(s, n, &b, &t, &c)) {
        sb_u(out, 1);
        sb_u(out, b);
        sb_u(out, t);
        sb_u(out, c);
    } else {
        sb_u(out, 0);
    }
    return true;
}

static bool h_meminfo(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    st_of32 v[3];
    st_mon_parse_meminfo(s, n, v);
    for (int i = 0; i < 3; i++) sb_of(out, v[i].has, (double)v[i].v);
    return true;
}

static bool h_netdev(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    st_mon_netdev *v;
    size_t nv;
    if (!st_mon_parse_net_dev(s, n, &v, &nv)) return false;
    sb_u(out, nv);
    for (size_t i = 0; i < nv; i++) {
        sb_xs(out, v[i].name);
        sb_u(out, v[i].rx);
        sb_u(out, v[i].tx);
    }
    st_mon_netdev_free(v, nv);
    return true;
}

static bool h_throttled(tr_t *in, sb_t *out)
{
    const char *v[8];
    size_t n = st_mon_decode_throttled((uint32_t)tr_u(in), v);
    sb_u(out, n);
    for (size_t i = 0; i < n; i++) sb_xs(out, v[i]);
    return true;
}

static size_t reconnections;
static void count_reconnections(void)
{
    fprintf(stderr, "Reconnexions déjà signalées, contrôlées séparément : %zu sorties\n",reconnections);
}

/* Le Rust clôt l'alerte au début de la tentative. Vérifier la condition
 * supplémentaire du C, puis comparer toutes les autres et leurs effets. */
static bool compare_reconnections(const st_mon_pipe *ps,size_t np,const st_mon_alerts *act,
                                  st_mon_cond *c,size_t *nc)
{
    for(size_t p=0;p<np;p++) for(size_t j=0;j<ps[p].n_outputs;j++){
        const st_mon_out *o=&ps[p].outputs[j];
        if(ps[p].suspended || ps[p].unplugged ||
           (ps[p].input_state && !strcmp(ps[p].input_state,"maintenance")) ||
           !o->state || strcmp(o->state,"connecting")) continue;
        ge_ds key={0};
        st_ds_printf(&key,"output:%s:%zu",ps[p].id,j);
        const char *level=nullptr;
        for(size_t i=0;!key.oom && i<act->n;i++) if(!strcmp(act->v[i].key,key.s)){
            level=!strcmp(act->v[i].level,"critical")?"critical":"warning";
            break;
        }
        if (key.oom || !level) {
            bool failed = key.oom;
            ge_ds_free(&key);
            if (failed) return false;
            continue;
        }
        ge_ds msg = {0};
        st_ds_printf(&msg, "%s : liaison coupée, reconnexion en cours", o->name ? o->name : o->label);
        /* Le générateur peut attribuer le même identifiant à deux chaînes.
         * Seule la condition exacte de la tentative est supplémentaire. */
        size_t k = 0;
        while (k < *nc && (msg.oom || strcmp(c[k].key, key.s) ||
               strcmp(c[k].level, level) || strcmp(c[k].message, msg.s))) ++k;
        ge_ds_free(&key);
        ge_ds_free(&msg);
        if (k == *nc) return false;
        if(!reconnections && atexit(count_reconnections)) return false;
        reconnections++;
        free(c[k].key);
        free(c[k].message);
        (*nc)--;
        memmove(c+k,c+k+1,(*nc-k)*sizeof *c);
    }
    return true;
}

static bool h_cond(tr_t *in, sb_t *out)
{
    st_mon_host h;
    rd_host(in, &h);
    size_t np;
    st_mon_pipe *ps = rd_pipes(in, &np);
    st_mon_alerts act;
    rd_alerts(in, &act);
    int64_t now = tr_i(in);
    st_mon_cond *c;
    size_t nc;
    if (!st_mon_conditions(&h, ps, np, &act, nullptr, 0, &c, &nc)) {
        st_mon_alerts_free(&act);
        return false;
    }
    if(!compare_reconnections(ps,np,&act,c,&nc)){
        st_mon_conds_free(c,nc);
        st_mon_alerts_free(&act);
        return false;
    }
    /* Écart voulu : disque à 97 % et plus, texte propre au C (st_monitor.c) ; tout le reste est comparé. */
    for (size_t i = 0; i < nc; i++) {
        static const char C[] = " % : libérez de la place";
        char *q = !strcmp(c[i].key, "disk") ? strstr(c[i].message, C) : nullptr;
        if (!q || strncmp(c[i].message, "disque rempli à ", sizeof "disque rempli à " - 1)) continue;
        char m[128];
        snprintf(m, sizeof m, "disque plein à %.*s %% : enregistrements et journaux vont échouer",
                 (int)(q - c[i].message - (ptrdiff_t)(sizeof "disque rempli à " - 1)), c[i].message + sizeof "disque rempli à " - 1);
        free(c[i].message);
        c[i].message = strdup(m);
    }
    sb_u(out, nc);
    for (size_t i = 0; i < nc; i++) {
        sb_xs(out, c[i].key);
        sb_xs(out, c[i].level);
        sb_xs(out, c[i].message);
    }
    sj *ev = sj_arr();
    bool ok = st_mon_update_alerts(&act, c, nc, now, ev);
    sb_json(out, ev);
    sj_free(ev);
    wr_alerts(out, &act);
    sj *o = sj_obj();
    ok = ok && sj_set(o, "host", st_mon_host_json(&h));
    sj *pa = sj_arr();
    for (size_t i = 0; ok && i < np; i++) ok = sj_push(pa, st_mon_pipe_json(&ps[i]));
    if (ok)
        ok = sj_set(o, "pipelines", pa) && sj_set(o, "alerts", st_mon_alerts_json(&act));
    else
        sj_free(pa);
    sb_json(out, o);
    sj_free(o);
    st_mon_alerts_free(&act);
    return ok;
}

static bool h_hist(tr_t *in, sb_t *out)
{
    size_t n = (size_t)tr_u(in);
    st_mon_sample *s = case_alloc((n + 1) * sizeof *s);
    const st_mon_sample **pts = case_alloc((n + 1) * sizeof *pts);
    for (size_t i = 0; i < n; i++) {
        s[i].t = tr_i(in);
        s[i].cpu = rd_of32(in);
        s[i].temp = rd_of32(in);
        s[i].mem = rd_of32(in);
        s[i].disk = rd_of32(in);
        s[i].load1 = (float)tr_f(in);
        s[i].rx_bps = (float)tr_f(in);
        s[i].tx_bps = (float)tr_f(in);
        size_t np = (size_t)tr_u(in);
        st_mon_pipe_sample *p = case_alloc((np + 1) * sizeof *p);
        for (size_t k = 0; k < np; k++) {
            p[k].in_bps = (float)tr_f(in);
            p[k].sats = (uint16_t)tr_u(in);
            p[k].has_latency_ms = !tr_none(in);
            if (p[k].has_latency_ms) p[k].latency_ms = (int32_t)tr_i(in);
            size_t nb = (size_t)tr_u(in);
            float *b = case_alloc((nb + 1) * sizeof *b);
            for (size_t j = 0; j < nb; j++) b[j] = (float)tr_f(in);
            p[k].out_bps = b;
            p[k].n_out_bps = nb;
            size_t no = (size_t)tr_u(in);
            bool *ok = case_alloc((no + 1) * sizeof *ok);
            for (size_t j = 0; j < no; j++) ok[j] = tr_b(in);
            p[k].out_ok = ok;
            p[k].n_out_ok = no;
        }
        s[i].pipes = p;
        s[i].n_pipes = np;
        pts[i] = &s[i];
    }
    size_t nl = (size_t)tr_u(in);
    st_mon_layout *l = case_alloc((nl + 1) * sizeof *l);
    for (size_t k = 0; k < nl; k++) {
        l[k].id = th_str(in);
        l[k].n_outs = (size_t)tr_u(in);
        const char **o = case_alloc((l[k].n_outs + 1) * sizeof *o);
        for (size_t j = 0; j < l[k].n_outs; j++) o[j] = th_str(in);
        l[k].outs = o;
    }
    size_t maxp = (size_t)tr_u(in);
    sj *h = st_mon_history_of(pts, n, l, nl, maxp);
    if (!h) return false;
    sb_json(out, h);
    sj_free(h);
    return true;
}

const handler_t MONITOR_HANDLERS[] = {
    {"st_mon_stat", h_stat},
    {"st_mon_meminfo", h_meminfo},
    {"st_mon_netdev", h_netdev},
    {"st_mon_throttled", h_throttled},
    {"st_mon_cond", h_cond},
    {"st_mon_hist", h_hist},
    {nullptr, nullptr},
};
