/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : snmp.rs (partie pure). */
#include <stdlib.h>
#include <string.h>

#include "rd_mon.h"
#include "station/st_snmp.h"

static void wr_oid(sb_t *out, const uint32_t *a, size_t n)
{
    sb_u(out, n);
    for (size_t i = 0; i < n; i++) sb_u(out, a[i]);
}

static void wr_vbs(sb_t *out, const st_snmp_vb *v, size_t n)
{
    sb_u(out, n);
    for (size_t i = 0; i < n; i++) {
        wr_oid(out, v[i].oid.a, v[i].oid.n);
        ge_ds d = {0};
        st_snmp_encode_value(&d, &v[i].v);
        sb_ds(out, &d);
    }
}

static bool h_oid(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    st_oid o;
    ge_ds e = {0};
    if (st_snmp_parse_oid(s, n, &o, &e)) {
        sb_u(out, 1);
        wr_oid(out, o.a, o.n);
        st_oid_free(&o);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&e);
    return true;
}

static bool h_validate(tr_t *in, sb_t *out)
{
    st_snmp_config c = {0};
    c.listen = th_str(in);
    c.community_file = tr_b(in) ? "secrets/snmp" : nullptr;
    c.community_env = tr_b(in) ? "SNMP_COMMUNITY" : nullptr;
    c.root_oid = th_str(in);
    c.max_rate = (uint32_t)tr_u(in);
    ge_ds e = {0};
    if (st_snmp_config_validate(&c, &e)) {
        sb_u(out, 1);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&e);
    return true;
}

static bool h_decresp(tr_t *in, sb_t *out)
{
    size_t n;
    const uint8_t *p = (const uint8_t *)th_bytes(in, &n);
    int64_t s, ix;
    st_snmp_vb *v;
    size_t nv;
    if (st_snmp_decode_response(p, n, &s, &ix, &v, &nv)) {
        sb_u(out, 1);
        sb_i(out, s);
        sb_i(out, ix);
        wr_vbs(out, v, nv);
        st_snmp_vbs_free(v, nv);
    } else {
        sb_u(out, 0);
    }
    return true;
}

typedef struct {
    st_snmp_vb *objs;
    size_t n;
    uint32_t *root;
    size_t nroot;
} objs_t;

static bool rd_objects(tr_t *in, objs_t *o)
{
    o->nroot = (size_t)tr_u(in);
    o->root = case_alloc((o->nroot + 1) * sizeof *o->root);
    for (size_t i = 0; i < o->nroot; i++) o->root[i] = (uint32_t)tr_u(in);
    bool has_host = tr_b(in);
    st_mon_host h;
    if (has_host) rd_host(in, &h);
    size_t np;
    st_mon_pipe *ps = rd_pipes(in, &np);
    st_mon_alerts act;
    rd_alerts(in, &act);
    char *version = th_str(in), *edition = th_str(in);
    uint32_t ticks = (uint32_t)tr_u(in);
    bool ok = st_snmp_objects(o->root, o->nroot, has_host ? &h : nullptr, ps, np, &act, version, edition, ticks,
                              &o->objs, &o->n);
    st_mon_alerts_free(&act);
    return ok;
}

static bool h_objects(tr_t *in, sb_t *out)
{
    objs_t o;
    if (!rd_objects(in, &o)) return false;
    wr_vbs(out, o.objs, o.n);
    st_snmp_vbs_free(o.objs, o.n);
    return true;
}

static bool h_answer(tr_t *in, sb_t *out)
{
    objs_t o;
    if (!rd_objects(in, &o)) return false;
    size_t n;
    const uint8_t *p = (const uint8_t *)th_bytes(in, &n);
    st_snmp_request r;
    if (!st_snmp_decode_request(p, n, &r)) {
        sb_u(out, 0);
    } else {
        sb_u(out, 1);
        sb_i(out, r.version);
        sb_x(out, r.community, r.community_n);
        sb_u(out, r.pdu);
        sb_i(out, r.request_id);
        sb_i(out, r.a);
        sb_i(out, r.b);
        sb_u(out, r.n_oids);
        for (size_t i = 0; i < r.n_oids; i++) wr_oid(out, r.oids[i].a, r.oids[i].n);
        ge_ds a = {0};
        if (st_snmp_answer(&r, o.objs, o.n, &a))
            sb_ds(out, &a);
        else
            sb_none(out);
        /* Aller-retour : la requête réencodée se relit à l'identique (contrôle propre au C). */
        ge_ds e = {0};
        st_snmp_encode_request(&e, r.version, r.community, r.community_n, r.pdu, r.request_id, r.a, r.b, r.oids,
                               r.n_oids);
        st_snmp_request r2;
        bool same = st_snmp_decode_request((const uint8_t *)e.s, e.len, &r2);
        C_CHECK(same && r2.n_oids == r.n_oids && r2.request_id == r.request_id, "encode_request puis decode_request");
        if (same) st_snmp_request_free(&r2);
        ge_ds_free(&e);
        st_snmp_request_free(&r);
    }
    st_snmp_vbs_free(o.objs, o.n);
    return true;
}

const handler_t SNMP_HANDLERS[] = {
    {"st_snmp_oid", h_oid},
    {"st_snmp_validate", h_validate},
    {"st_snmp_decresp", h_decresp},
    {"st_snmp_objects", h_objects},
    {"st_snmp_answer", h_answer},
    {nullptr, nullptr},
};
