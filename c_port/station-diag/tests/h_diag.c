/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de diag.rs et diag/{kernel,network,host,receiver}.rs (voir
 * oracle-station-diag/src/m_diag.rs). Les entrées structurées arrivent en JSON. */
#include "sd_th.h"

#include <math.h>

#include "station/st_diag.h"
#include "../src/sd_diag_int.h"

static sj *pj(tr_t *in)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    return sj_parse(s, n);
}

static void out_json_free(sb_t *out, sj *v)
{
    sd_json(out, v);
    sj_free(v);
}

static const sj *g(const sj *o, const char *k) { return o && o->kind == SJ_OBJ ? sj_get(o, k) : nullptr; }

static const char *gs(const sj *o, const char *k)
{
    const sj *v = g(o, k);
    if (!v || v->kind != SJ_STR) return nullptr;
    char *s = case_alloc(v->s.n + 1);
    memcpy(s, v->s.p, v->s.n);
    s[v->s.n] = 0;
    return s;
}

static bool gi(const sj *o, const char *k, int64_t *x)
{
    const sj *v = g(o, k);
    return v && !sj_is_null(v) && sj_as_i64(v, x);
}

static bool gu(const sj *o, const char *k, uint64_t *x)
{
    const sj *v = g(o, k);
    return v && !sj_is_null(v) && sj_as_u64(v, x);
}

static bool gf(const sj *o, const char *k, double *x)
{
    const sj *v = g(o, k);
    return v && !sj_is_null(v) && sj_as_f64(v, x);
}

static void line_out(sb_t *out, const st_kline *l)
{
    if (l->has_at)
        sb_i(out, l->at_ms);
    else
        sb_none(out);
    if (l->has_prio)
        sb_u(out, l->prio);
    else
        sb_none(out);
    sb_x(out, l->text, l->text_n);
}

static void line_in(tr_t *in, st_kline *l)
{
    *l = (st_kline){0};
    if (!tr_none(in)) {
        l->has_at = true;
        l->at_ms = tr_i(in);
    }
    if (!tr_none(in)) {
        l->has_prio = true;
        l->prio = (uint8_t)tr_u(in);
    }
    size_t n;
    const char *t = th_bytes(in, &n);
    l->text = case_alloc(n + 1);
    memcpy(l->text, t, n);
    l->text[n] = 0;
    l->text_n = n;
}

/* ---- noyau ------------------------------------------------------------------------------- */
static bool h_kline(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    bool hp = !tr_none(in);
    uint8_t p = hp ? (uint8_t)tr_u(in) : 0;
    st_kcat c = st_kclassify(s, n, hp, p);
    if (c == ST_KC_NONE) {
        sb_none(out);
    } else {
        char *q = sd_fmt("\"%s\"", st_kcat_name(c));
        sb_xs(out, q ? q : "");
        free(q);
        sb_xs(out, st_kcat_label(c));
        sb_xs(out, st_kcat_level(c));
    }
    const char *up;
    size_t un;
    if (st_kusb_port(s, n, &up, &un))
        sb_x(out, up, un);
    else
        sb_none(out);
    ge_ds d = {0};
    st_dg_strip_ansi(&d, s, n);
    sb_xs(out, st_dg_line_level(s, n, hp, p));
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    sb_b(out, st_dg_journal_denied(s, n));
    return true;
}

static bool lines_sum(sb_t *out, st_kline *l, size_t nl)
{
    sb_u(out, nl);
    for (size_t k = 0; k < nl; k++) line_out(out, &l[k]);
    st_kcat_summary *s;
    size_t ns;
    if (!st_ksummarize(l, nl, &s, &ns)) return false;
    out_json_free(out, st_ksum_json(s, ns));
    st_ksum_free(s, ns);
    return true;
}

static bool h_kjournal(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    size_t m = (size_t)tr_u(in);
    st_kline *l;
    size_t nl;
    if (!st_kparse_journal_json(s, n, &l, &nl)) return false;
    bool ok = lines_sum(out, l, nl);
    if (ok) out_json_free(out, st_krelevant(l, nl, m));
    st_klines_free(l, nl);
    return ok;
}

static bool h_kdmesg(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    st_kline *l;
    size_t nl;
    if (!st_kparse_dmesg(s, n, &l, &nl)) return false;
    bool ok = lines_sum(out, l, nl);
    st_klines_free(l, nl);
    return ok;
}

/* ---- texte ------------------------------------------------------------------------------- */
static bool h_dur(tr_t *in, sb_t *out)
{
    int64_t s = tr_i(in), ms = tr_i(in);
    ge_ds a = {0}, b = {0};
    st_dg_dur(&a, s);
    st_dg_utc(&b, ms);
    sb_x(out, a.s ? a.s : "", a.len);
    sb_x(out, b.s ? b.s : "", b.len);
    ge_ds_free(&a);
    ge_ds_free(&b);
    return true;
}

static bool h_text(tr_t *in, sb_t *out)
{
    sj *v = pj(in), *c = pj(in);
    ge_ds a = {0}, b = {0};
    st_dg_lines_text(&a, v);
    st_dg_checks_text(&b, "Titre é", c);
    sb_x(out, a.s ? a.s : "", a.len);
    sb_x(out, b.s ? b.s : "", b.len);
    ge_ds_free(&a);
    ge_ds_free(&b);
    sj_free(v);
    sj_free(c);
    return true;
}

/* ---- réseau ------------------------------------------------------------------------------ */
static bool h_net(tr_t *in, sb_t *out)
{
    size_t rn, r6n, wn, rcn;
    const char *r = th_bytes(in, &rn);
    const char *r6 = th_bytes(in, &r6n);
    const char *wl = th_bytes(in, &wn);
    const char *w = th_str(in);
    const char *rc = th_bytes(in, &rcn);
    const char *u = th_str(in);
    char *a, *b;
    if (st_dg_route_v4(r, rn, &a, &b)) {
        sb_xs(out, a);
        sb_xs(out, b);
        free(a);
        free(b);
    } else {
        sb_none(out);
    }
    if (st_dg_route_v6(r6, r6n, &a)) {
        sb_xs(out, a);
        free(a);
    } else {
        sb_none(out);
    }
    double q;
    bool hq = st_dg_parse_wireless(wl, wn, w, &q);
    sb_of(out, hq, q);
    char **ns;
    size_t nn;
    if (!st_dg_nameservers(rc, rcn, &ns, &nn)) return false;
    sb_u(out, nn);
    for (size_t k = 0; k < nn; k++) sb_xs(out, ns[k]);
    sd_sv_free(ns, nn);
    uint16_t p;
    if (st_dg_host_port(u, &a, &p)) {
        sb_xs(out, a);
        sb_u(out, p);
        free(a);
    } else {
        sb_none(out);
    }
    return true;
}

static bool h_netchecks(tr_t *in, sb_t *out)
{
    sj *v = pj(in);
    if (!v) return false;
    st_dg_facts f = {0};
    const sj *ifs = g(v, "ifaces");
    f.n_ifaces = sj_len(ifs);
    st_dg_iface *fi = case_alloc((f.n_ifaces + 1) * sizeof *fi);
    for (size_t k = 0; k < f.n_ifaces; k++) {
        const sj *x = sj_at(ifs, k);
        st_dg_iface *i = &fi[k];
        *i = (st_dg_iface){.name = (char *)gs(x, "name"), .state = (char *)gs(x, "state")};
        const sj *c = g(x, "carrier");
        if ((i->has_carrier = c && !sj_is_null(c))) (void)sj_as_bool(c, &i->carrier);
        (void)sj_as_bool(g(x, "wireless"), &i->wireless);
        const sj *ad = g(x, "addresses");
        i->n_addresses = sj_len(ad);
        i->addresses = case_alloc((i->n_addresses + 1) * sizeof *i->addresses);
        for (size_t j = 0; j < i->n_addresses; j++) {
            const sj *s = sj_at(ad, j);
            i->addresses[j] = case_alloc(s->s.n + 1);
            memcpy(i->addresses[j], s->s.p, s->s.n + 1);
        }
        i->has_speed = gi(x, "speed_mbps", &i->speed_mbps);
        i->has_wifi = gf(x, "wifi_quality", &i->wifi_quality);
    }
    f.ifaces = fi;
    const sj *r4 = g(v, "route4");
    if (r4 && r4->kind == SJ_ARR) {
        const sj *a = sj_at(r4, 0), *b = sj_at(r4, 1);
        char *x = case_alloc(a->s.n + 1), *y = case_alloc(b->s.n + 1);
        memcpy(x, a->s.p, a->s.n + 1);
        memcpy(y, b->s.p, b->s.n + 1);
        f.route4_iface = x;
        f.route4_gw = y;
    }
    f.route6 = gs(v, "route6");
    const sj *dns = g(v, "dns");
    f.n_dns = sj_len(dns);
    char **dv = case_alloc((f.n_dns + 1) * sizeof *dv);
    for (size_t k = 0; k < f.n_dns; k++) {
        const sj *s = sj_at(dns, k);
        dv[k] = case_alloc(s->s.n + 1);
        memcpy(dv[k], s->s.p, s->s.n + 1);
    }
    f.dns = dv;
    const sj *pr = g(v, "probes");
    f.n_probes = sj_len(pr);
    st_dg_probe *pv = case_alloc((f.n_probes + 1) * sizeof *pv);
    for (size_t k = 0; k < f.n_probes; k++) {
        const sj *x = sj_at(pr, k);
        uint64_t port = 0;
        (void)gu(x, "port", &port);
        pv[k] = (st_dg_probe){.name = (char *)gs(x, "name"),
                              .host = (char *)gs(x, "host"),
                              .port = (uint16_t)port,
                              .dns_error = (char *)gs(x, "dns_error"),
                              .tcp_error = (char *)gs(x, "tcp_error")};
        pv[k].has_dns = gu(x, "dns_ms", &pv[k].dns_ms);
        pv[k].has_tcp = gu(x, "tcp_ms", &pv[k].tcp_ms);
        (void)gi(x, "at_ms", &pv[k].at_ms);
    }
    f.probes = pv;
    const sj *it = g(v, "internet");
    if ((f.has_internet = it && !sj_is_null(it))) (void)sj_as_bool(it, &f.internet);
    const sj *os = g(v, "outputs");
    f.n_outputs = sj_len(os);
    st_dg_outview *ov = case_alloc((f.n_outputs + 1) * sizeof *ov);
    for (size_t k = 0; k < f.n_outputs; k++) {
        const sj *x = sj_at(os, k);
        uint64_t port = 0;
        (void)gu(x, "port", &port);
        ov[k] = (st_dg_outview){.chain = (char *)gs(x, "chain"),
                                .name = (char *)gs(x, "name"),
                                .host = (char *)gs(x, "host"),
                                .port = (uint16_t)port,
                                .state = gs(x, "state"),
                                .last_error = (char *)gs(x, "last_error")};
        (void)gu(x, "sessions", &ov[k].sessions);
        ov[k].has_bps = gf(x, "bps", &ov[k].bps);
    }
    f.outputs = ov;
    const sj *cl = g(v, "clock");
    const sj *c0 = sj_at(cl, 0), *c1 = sj_at(cl, 1);
    if ((f.has_synced = c0 && !sj_is_null(c0))) (void)sj_as_bool(c0, &f.synced);
    if ((f.has_maxerror = c1 && !sj_is_null(c1))) (void)sj_as_i64(c1, &f.maxerror);
    f.daemon = gs(v, "daemon");
    st_dg_check *c;
    size_t n;
    bool ok = st_dg_net_checks(&f, &c, &n);
    if (ok) {
        out_json_free(out, st_dg_checks_json(c, n));
        st_dg_checks_free(c, n);
    }
    sj_free(v);
    return ok;
}

/* ---- machine ----------------------------------------------------------------------------- */
static bool h_mount(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    size_t nd = (size_t)tr_u(in);
    char **d = case_alloc((nd + 1) * sizeof *d);
    for (size_t k = 0; k < nd; k++) d[k] = th_str(in);
    st_dg_mount *m;
    size_t nm;
    if (!st_dg_parse_mountinfo(s, n, &m, &nm)) return false;
    sb_u(out, nm);
    for (size_t k = 0; k < nm; k++) {
        sb_xs(out, m[k].dev);
        sb_xs(out, m[k].mount);
        sb_xs(out, m[k].fstype);
        sb_xs(out, m[k].source);
        sb_b(out, m[k].rw_here);
        sb_b(out, m[k].rw_super);
    }
    size_t *ro, nro;
    bool ok = st_dg_readonly_disks(m, nm, d, nd, &ro, &nro);
    if (ok) {
        sb_u(out, nro);
        for (size_t k = 0; k < nro; k++) sb_xs(out, m[ro[k]].mount);
        free(ro);
    }
    st_dg_mounts_free(m, nm);
    return ok;
}

static bool h_power(tr_t *in, sb_t *out)
{
    sj *v = pj(in);
    bool pi = tr_b(in);
    int64_t now = tr_i(in);
    if (!v) return false;
    st_dg_power p = {0};
    uint64_t th;
    if ((p.has_throttled = gu(v, "throttled", &th))) p.throttled = (uint32_t)th;
    const sj *fl = g(v, "flags");
    for (size_t k = 0; k < sj_len(fl) && k < 8; k++) {
        const sj *s = sj_at(fl, k);
        char *c = case_alloc(s->s.n + 1);
        memcpy(c, s->s.p, s->s.n + 1);
        p.flags[p.n_flags++] = c;
    }
    const sj *al = g(v, "rpi_volt_alarm");
    if ((p.has_alarm = al && !sj_is_null(al))) (void)sj_as_bool(al, &p.alarm);
    uint64_t ku;
    if ((p.has_kuv = gu(v, "kernel_undervoltage", &ku))) p.kernel_undervoltage = (size_t)ku;
    p.has_klast = gi(v, "kernel_last_ms", &p.kernel_last_ms);
    st_dg_check c;
    bool ok = st_dg_power_check(&p, pi, now, &c);
    if (ok) {
        out_json_free(out, st_dg_check_json(&c));
        st_dg_check_free(&c);
    }
    sj_free(v);
    return ok;
}

static sj *boots_json(const st_dg_boot *b, size_t n)
{
    sj *a = sj_arr();
    for (size_t k = 0; a && k < n; k++) (void)sj_push(a, st_dg_boot_json(&b[k]));
    return a;
}

static bool h_boots(tr_t *in, sb_t *out)
{
    size_t bn, tn;
    const char *bj = th_bytes(in, &bn);
    const char *tail = th_bytes(in, &tn);
    const char *id = th_str(in);
    int64_t now = tr_i(in);
    bool hu = !tr_none(in);
    uint64_t up = hu ? tr_u(in) : 0;
    st_dg_boot *b;
    size_t nb;
    if (!st_dg_boots_parse(bj, bn, &b, &nb)) return false;
    sb_xs(out, st_dg_boot_end(tail, tn));
    bool fresh;
    bool ok = st_dg_note_boot(&b, &nb, id, now - 1000, now, &fresh);
    if (ok) {
        sb_b(out, fresh);
        out_json_free(out, boots_json(b, nb));
        st_dg_check c;
        ok = st_dg_boots_check(b, nb, hu, up, now, &c);
        if (ok) {
            out_json_free(out, st_dg_check_json(&c));
            st_dg_check_free(&c);
        }
    }
    st_dg_boots_free(b, nb);
    return ok;
}

static bool h_bootparse(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    st_dg_boot *b;
    size_t nb;
    if (st_dg_boots_parse(s, n, &b, &nb)) {
        out_json_free(out, boots_json(b, nb));
        st_dg_boots_free(b, nb);
    } else {
        sb_none(out);
    }
    return true;
}

static bool h_frlabel(tr_t *in, sb_t *out)
{
    sb_xs(out, st_dg_fr_label(th_str(in)));
    return true;
}

static bool h_storage(tr_t *in, sb_t *out)
{
    const char *root = th_str(in);
    sj *inv = pj(in);
    size_t nd = (size_t)tr_u(in);
    st_dg_datapath *d = case_alloc((nd + 1) * sizeof *d);
    for (size_t k = 0; k < nd; k++) {
        const char *l = th_str(in);
        static const char *const LB[] = {"configuration", "state", "recordings", "archives"};
        d[k].label = l;
        for (int j = 0; j < 4; j++)
            if (!strcmp(l, LB[j])) d[k].label = LB[j];
        d[k].path = th_str(in);
        d[k].relative = tr_b(in);
        d[k].abs = th_str(in);
    }
    size_t nl = (size_t)tr_u(in);
    st_kline *l = case_alloc((nl + 1) * sizeof *l);
    for (size_t k = 0; k < nl; k++) line_in(in, &l[k]);
    st_dg_usb *u;
    size_t nu;
    if (!st_dg_usb_devices(root, &u, &nu)) {
        sj_free(inv);
        return false;
    }
    sj *uj = sj_arr();
    for (size_t k = 0; k < nu; k++) (void)sj_push(uj, st_dg_usb_json(&u[k]));
    out_json_free(out, uj);
    const char *mi = "1 0 8:1 / /mnt/ssd ro,relatime - ext4 /dev/sda1 rw\n2 0 8:2 / /srv/data rw - ext4 /dev/sdb1 ro\n3 0 "
                     "179:2 / / rw - ext4 /dev/mmcblk0p2 rw";
    st_dg_mount *m = nullptr;
    size_t nm = 0;
    st_kcat_summary *ks = nullptr;
    size_t nks = 0;
    bool ok = st_dg_parse_mountinfo(mi, strlen(mi), &m, &nm) && st_ksummarize(l, nl, &ks, &nks);
    st_dg_check *c = nullptr;
    size_t nc = 0;
    sj *disks = nullptr;
    if (ok) ok = st_dg_storage_checks(inv, m, nm, u, nu, d, nd, root, ks, nks, &c, &nc, &disks);
    if (ok) {
        /* Écart voulu : le C ne renvoie plus à un outil de déplacement qui n'est pas installé ; tout le reste est comparé. */
        for (size_t i = 0; i < nc; i++)
            for (size_t k = 0; k < c[i].n_check; k++)
                if (!strcmp(c[i].check[k], "Ajouter le montage dans /etc/fstab (avec nofail)")) {
                    free(c[i].check[k]);
                    c[i].check[k] = strdup("Ajouter le montage dans /etc/fstab (avec nofail) ou utiliser Déplacement SSD");
                }
        out_json_free(out, st_dg_checks_json(c, nc));
        out_json_free(out, disks);
        st_dg_checks_free(c, nc);
    }
    st_dg_mounts_free(m, nm);
    st_ksum_free(ks, nks);
    st_dg_usbs_free(u, nu);
    sj_free(inv);
    return ok;
}

/* ---- récepteur --------------------------------------------------------------------------- */
static const char *intern_state(const char *s)
{
    static const char *const S[] = {"receiving", "connecting", "silent", "error", "absent", "disabled", "maintenance"};
    for (int k = 0; k < 7; k++)
        if (s && !strcmp(s, S[k])) return S[k];
    return s ? s : "";
}

static bool pipe_of(const sj *v, st_pipeline_status *p)
{
    *p = (st_pipeline_status){0};
    p->id = gs(v, "id");
    uint64_t a;
    if ((p->has_active_input = gu(v, "active", &a))) p->active_input = (size_t)a;
    const sj *ins = g(v, "inputs");
    p->n_inputs = sj_len(ins);
    st_input_status *iv = case_alloc((p->n_inputs + 1) * sizeof *iv);
    for (size_t k = 0; k < p->n_inputs; k++) {
        const sj *x = sj_at(ins, k);
        st_input_status *i = &iv[k];
        *i = (st_input_status){.label = gs(x, "label"), .state = intern_state(gs(x, "state"))};
        (void)gu(x, "bytes", &i->bytes);
        (void)gu(x, "frames", &i->frames);
        (void)gu(x, "crc", &i->crc_errors);
        (void)gu(x, "disc", &i->discarded_bytes);
        i->has_last_frame_ms = gi(x, "last", &i->last_frame_ms);
        (void)gu(x, "conn", &i->connections);
        i->last_error = gs(x, "err");
        const sj *h = g(x, "health");
        if (h && !sj_is_null(h)) {
            i->has_rx_health = true;
            const char *an = gs(h, "ant");
            i->rx_health.antenna = !strcmp(an, "Ok")          ? GE_ANT_OK
                                   : !strcmp(an, "Short")     ? GE_ANT_SHORT
                                   : !strcmp(an, "Open")      ? GE_ANT_OPEN
                                   : !strcmp(an, "NoCurrent") ? GE_ANT_NO_CURRENT
                                                              : GE_ANT_UNKNOWN;
            i->rx_health.has_temperature = gf(h, "temp", &i->rx_health.temperature_c);
            uint64_t u;
            if ((i->rx_health.has_uptime = gu(h, "up", &u))) i->rx_health.uptime_s = (uint32_t)u;
        }
        i->has_rx_health_ms = gi(x, "health_ms", &i->rx_health_ms);
        (void)sj_as_bool(g(x, "seen_ok"), &i->antenna_seen_ok);
    }
    p->inputs = iv;
    p->obs.has_latency_ms = gi(v, "lat", &p->obs.latency_ms);
    const sj *sats = g(v, "sats");
    p->obs.n_satellites = sats ? sats->o.n : 0;
    st_count_entry *se = case_alloc((p->obs.n_satellites + 1) * sizeof *se);
    for (size_t k = 0; k < p->obs.n_satellites; k++) {
        char *key = case_alloc(sats->o.m[k].kn + 1);
        memcpy(key, sats->o.m[k].k, sats->o.m[k].kn + 1);
        uint64_t n = 0;
        (void)sj_as_u64(sats->o.m[k].v, &n);
        se[k] = (st_count_entry){key, (size_t)n};
    }
    p->obs.satellites = se;
    const char *ps = gs(v, "pos");
    p->obs.position_source = ps && !strcmp(ps, "declared")   ? "declared"
                             : ps && !strcmp(ps, "injected") ? "injected"
                             : ps && !strcmp(ps, "receiver") ? "receiver"
                                                             : nullptr;
    const sj *ty = g(v, "types");
    p->n_types = sj_len(ty);
    st_type_stat *tv = case_alloc((p->n_types + 1) * sizeof *tv);
    for (size_t k = 0; k < p->n_types; k++) {
        uint64_t t = 0;
        int64_t l = 0;
        (void)sj_as_u64(sj_at(sj_at(ty, k), 0), &t);
        (void)sj_as_i64(sj_at(sj_at(ty, k), 1), &l);
        tv[k] = (st_type_stat){(uint16_t)t, 1, l};
    }
    p->types = tv;
    const sj *sky = g(v, "sky");
    p->n_sky = sj_len(sky);
    st_sat_view *sv = case_alloc((p->n_sky + 1) * sizeof *sv);
    for (size_t k = 0; k < p->n_sky; k++) {
        const sj *x = sj_at(sky, k);
        sv[k] = (st_sat_view){.sat = "G01", .sys = "G"};
        sv[k].has_el = gf(x, "el", &sv[k].el);
        const sj *cn = g(x, "cnr");
        sv[k].n_cnr = sj_len(cn);
        st_cnr *cv = case_alloc((sv[k].n_cnr + 1) * sizeof *cv);
        for (size_t j = 0; j < sv[k].n_cnr; j++) {
            const sj *e = sj_at(cn, j);
            const sj *s = sj_at(e, 0);
            char *sig = case_alloc(s->s.n + 1);
            memcpy(sig, s->s.p, s->s.n + 1);
            cv[j].sig = sig;
            (void)sj_as_f64(sj_at(e, 1), &cv[j].cnr);
        }
        sv[k].cnr = cv;
    }
    p->sky = sv;
    return p->id != nullptr;
}

static bool h_rx(tr_t *in, sb_t *out)
{
    uint64_t steps = tr_u(in);
    st_dg_track *t = st_dg_track_new();
    if (!t) return false;
    bool ok = true;
    for (uint64_t k = 0; ok && k < steps; k++) {
        sj *pv = pj(in);
        int64_t now = tr_i(in);
        bool eval = tr_b(in);
        st_pipeline_status p;
        ok = pv && pipe_of(pv, &p) && st_dg_track_observe(t, &p, now);
        if (ok && eval) {
            sj *agents = pj(in), *usb = pj(in);
            size_t nl = (size_t)tr_u(in);
            st_kline *l = case_alloc((nl + 1) * sizeof *l);
            for (size_t j = 0; j < nl; j++) line_in(in, &l[j]);
            sj *jj = pj(in);
            size_t nj = sj_len(jj);
            st_dg_event *ev = case_alloc((nj + 1) * sizeof *ev);
            for (size_t j = 0; j < nj; j++) {
                const sj *e = sj_at(jj, j);
                (void)gi(e, "at_ms", &ev[j].at_ms);
                ev[j].kind = "clock_jump";
                ev[j].text = (char *)gs(e, "text");
            }
            st_dg_usblink ul = {0};
            bool hu = usb && !sj_is_null(usb);
            if (hu) {
                ul.port = (char *)gs(usb, "port");
                ul.product = (char *)gs(usb, "product");
                uint64_t s;
                if ((ul.has_speed = gu(usb, "speed_mbps", &s))) ul.speed_mbps = (uint32_t)s;
            }
            st_dg_check *c;
            size_t nc;
            ok = st_dg_rx_evaluate(&p, t, now, agents, hu ? &ul : nullptr, l, nl, ev, nj, &c, &nc);
            if (ok) {
                out_json_free(out, st_dg_checks_json(c, nc));
                st_dg_checks_free(c, nc);
                size_t ne;
                const st_dg_event *te = st_dg_track_events(t, &ne);
                if (k == steps - 1) {
                    sj *a = sj_arr();
                    for (size_t j = 0; j < ne; j++) (void)sj_push(a, st_dg_event_json(&te[j]));
                    out_json_free(out, a);
                } else {
                    sb_u(out, ne);
                }
                int64_t rs;
                if (st_dg_track_receiving_since(t, &rs))
                    sb_i(out, rs);
                else
                    sb_none(out);
            }
            sj_free(agents);
            sj_free(usb);
            sj_free(jj);
        }
        sj_free(pv);
    }
    st_dg_track_free(t);
    return ok;
}

static bool h_serial(tr_t *in, sb_t *out)
{
    const char *p;
    size_t n;
    if (st_dg_serial_device(th_str(in), &p, &n))
        sb_x(out, p, n);
    else
        sb_none(out);
    return true;
}

static bool h_msm(tr_t *in, sb_t *out)
{
    uint16_t t = (uint16_t)tr_u(in);
    char a = st_dg_msm_sys(t), b = st_dg_eph_sys(t);
    sb_x(out, &a, a ? 1 : 0);
    sb_x(out, &b, b ? 1 : 0);
    return true;
}

const handler_t DIAG_HANDLERS[] = {
    {"sd_dg_kline", h_kline},         {"sd_dg_kjournal", h_kjournal}, {"sd_dg_kdmesg", h_kdmesg},
    {"sd_dg_dur", h_dur},             {"sd_dg_text", h_text},         {"sd_dg_net", h_net},
    {"sd_dg_netchecks", h_netchecks}, {"sd_dg_mount", h_mount},       {"sd_dg_power", h_power},
    {"sd_dg_boots", h_boots},         {"sd_dg_bootparse", h_bootparse}, {"sd_dg_frlabel", h_frlabel},
    {"sd_dg_storage", h_storage},     {"sd_dg_rx", h_rx},             {"sd_dg_serial", h_serial},
    {"sd_dg_msm", h_msm},             {nullptr, nullptr},
};
