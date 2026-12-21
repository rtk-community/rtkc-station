/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Banc de parité de l'appairage (lot A, tranche 2) : voir oracle-station-appairage/src/m_pairing.rs. */
#include <stdlib.h>
#include <string.h>

#include "../../station/tests/st_th.h"
#include "station/st_appairage.h"
#include "station/st_uiauth.h"
#include "../../station/src/st_util.h"

static void sb_d(sb_t *out, const ge_ds *d) { sb_x(out, d->s ? d->s : "", d->len); }

static void sb_j(sb_t *out, const sj *v)
{
    ge_ds d = {0};
    sj_write(&d, v);
    sb_d(out, &d);
    ge_ds_free(&d);
}

static bool h_code(tr_t *in, sb_t *out)
{
    size_t n[4];
    const char *s[4];
    for (int i = 0; i < 4; i++) s[i] = th_bytes(in, &n[i]);
    char code[10];
    const char *e = nullptr;
    if (st_pair_code(s[0], n[0], s[1], n[1], s[2], n[2], s[3], n[3], code, &e)) {
        sb_u(out, 1);
        sb_xs(out, code);
    } else {
        sb_u(out, 0);
        sb_xs(out, e);
    }
    return true;
}

static bool h_pub(tr_t *in, sb_t *out)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    uint8_t k[32];
    if (st_pair_parse_pub(s, n, k)) {
        sb_u(out, 1);
        sb_x(out, k, 32);
    } else {
        sb_u(out, 0);
    }
    return true;
}

static bool h_sign(tr_t *in, sb_t *out)
{
    size_t sn, bn;
    const uint8_t *seed = (const uint8_t *)th_bytes(in, &sn);
    char *method = th_str(in), *path = th_str(in);
    int64_t t = tr_i(in);
    const char *body = th_bytes(in, &bn);
    if (sn != 32) return false;
    st_pair_key k;
    memcpy(k.seed, seed, 32);
    ge_ds pub = {0}, msg = {0}, sig = {0};
    bool ok = st_pair_key_public(&k, &pub) && st_pair_sign(&k, method, path, t, body, bn, &msg, &sig);
    st_pair_key_clear(&k);
    sb_d(out, &pub);
    sb_d(out, &sig);
    sb_d(out, &msg);
    ge_ds_free(&pub);
    ge_ds_free(&msg);
    ge_ds_free(&sig);
    return ok;
}

static bool h_verify(tr_t *in, sb_t *out)
{
    size_t kn, bn, tn = 0, svn = 0;
    const uint8_t *k = (const uint8_t *)th_bytes(in, &kn);
    char *method = th_str(in), *path = th_str(in);
    const char *body = th_bytes(in, &bn);
    const char *tv = tr_none(in) ? nullptr : th_bytes(in, &tn);
    const char *sv = tr_none(in) ? nullptr : th_bytes(in, &svn);
    int64_t now = tr_i(in);
    const char *e = st_pair_verify(k, kn, method, path, body, bn, tv, tn, sv, svn, now);
    if (!e) {
        sb_u(out, 1);
    } else {
        sb_u(out, 0);
        sb_xs(out, e);
    }
    return true;
}

static sj *parse_in(tr_t *in)
{
    size_t n;
    const char *s = th_bytes(in, &n);
    return sj_parse(s, n);
}

static bool h_decision(tr_t *in, sb_t *out)
{
    sj *v = parse_in(in);
    if (!v) return false;
    sj *d = st_pair_decision(v);
    sb_j(out, d);
    sj_free(d);
    sj_free(v);
    return true;
}

static bool h_poll(tr_t *in, sb_t *out)
{
    sj *v = parse_in(in);
    char *code = th_str(in), *ca = th_str(in), *origin = th_str(in);
    if (!v) return false;
    char *state;
    sj *meta;
    bool has;
    st_pair_binding b;
    const char *e = nullptr;
    int r = st_pair_poll_reply(v, code, ca, origin, &state, &meta, &has, &b, &e);
    sj_free(v);
    if (r == -2) return false;
    if (r < 0) {
        sb_u(out, 0);
        sb_xs(out, e);
        return true;
    }
    sb_u(out, 1);
    sb_xs(out, state);
    sb_j(out, meta);
    if (!has) {
        sb_none(out);
    } else {
        sb_xs(out, b.url);
        sb_xs(out, b.mountpoint);
        sb_xs(out, b.token);
        sb_xs(out, b.ca_pem);
        sb_xs(out, b.update_signing_key);
        sb_u(out, b.caster_port);
        sb_u(out, b.n_bases);
        for (size_t i = 0; i < b.n_bases; i++) {
            const st_pair_base *l = &b.bases[i];
            if (l->pipeline) sb_xs(out, l->pipeline);
            else sb_none(out);
            sb_xs(out, l->mountpoint);
            sb_xs(out, l->token);
            if (l->source_user) {
                sb_xs(out, l->source_user);
                sb_xs(out, l->source_password);
            } else {
                sb_none(out);
            }
        }
    }
    free(state);
    sj_free(meta);
    st_pair_binding_free(&b);
    return true;
}

static bool h_explain(tr_t *in, sb_t *out)
{
    char *all = th_str(in);
    const char *code;
    ge_ds m = {0};
    bool retry;
    st_pair_explain(all, &code, &m, &retry);
    sb_xs(out, code);
    sb_d(out, &m);
    sb_b(out, retry);
    ge_ds_free(&m);
    return true;
}

static bool h_fp(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    st_config cfg;
    if (!st_config_parse(t, n, &cfg)) {
        sb_u(out, 0);
        return true;
    }
    char fp[65];
    bool ok = st_config_fingerprint(&cfg, fp);
    sb_u(out, 1);
    sb_xs(out, fp);
    for (size_t i = 0; i < cfg.n_pipelines; i++) {
        ge_ds d = {0};
        st_pair_proposed_mountpoint(&d, &cfg.pipelines[i]);
        sb_d(out, &d);
        ge_ds_free(&d);
    }
    st_config_free(&cfg);
    return ok;
}

static bool h_extra(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    size_t k = (size_t)tr_u(in);
    char **ids = case_alloc((k + 1) * sizeof *ids);
    for (size_t i = 0; i < k; i++) ids[i] = th_str(in);
    st_config cfg;
    if (!st_config_parse(t, n, &cfg)) return false;
    sj *v = st_pair_request_extra(&cfg, ids, k);
    st_config_free(&cfg);
    if (!v) return false;
    sb_j(out, v);
    sj_free(v);
    return true;
}

static bool h_paired(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    bool master = tr_b(in), replace = tr_b(in);
    char *expected = th_str(in), *url = th_str(in);
    uint16_t port = (uint16_t)tr_u(in);
    size_t np = (size_t)tr_u(in);
    char **flow = case_alloc((np + 1) * sizeof *flow);
    for (size_t i = 0; i < np; i++) flow[i] = th_str(in);
    size_t nb = (size_t)tr_u(in);
    st_pair_base *bases = case_alloc((nb + 1) * sizeof *bases);
    for (size_t i = 0; i < nb; i++) {
        bases[i].pipeline = tr_none(in) ? nullptr : th_str(in);
        bases[i].mountpoint = th_str(in);
        bases[i].token = th_str(in);
        bool src = tr_b(in);
        bases[i].source_user = src ? (char *)"u" : nullptr;
        bases[i].source_password = src ? (char *)"p" : nullptr;
    }
    st_pair_binding b = {url, (char *)"M", (char *)"st1.0.s", (char *)"CA", (char *)"ed25519:K", bases, nb, port};
    st_config cfg;
    if (!st_config_parse(t, n, &cfg)) return false;
    st_hub_paired p;
    int r = st_pair_paired_change(&cfg, master ? ST_MODE_PRO : ST_MODE_SIMPLE, flow, np, replace, expected, &b, &p);
    st_config_free(&cfg);
    if (r < 0) return false;
    if (r == 0) {
        sb_u(out, 0);
        return true;
    }
    sb_u(out, 1);
    sb_xs(out, p.pipeline);
    sb_xs(out, p.url);
    sb_xs(out, p.token);
    sb_xs(out, p.ca_pem);
    sb_xs(out, p.signing_key);
    sb_b(out, p.replace);
    sb_xs(out, p.expected_config);
    sb_u(out, p.n_more);
    for (size_t i = 0; i < p.n_more; i++) {
        sb_xs(out, p.more_id[i]);
        sb_xs(out, p.more_token[i]);
    }
    sb_u(out, p.n_casters);
    for (size_t i = 0; i < p.n_casters; i++) {
        const st_hub_caster *c = &p.casters[i];
        sb_xs(out, c->pipeline);
        sb_xs(out, c->host);
        sb_u(out, c->port);
        sb_xs(out, c->mountpoint);
        sb_xs(out, c->user);
        sb_xs(out, c->password);
    }
    st_hub_paired_free(&p);
    return true;
}

static bool h_invitation(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    st_invitation i;
    int r = st_invitation_parse(t, n, &i);
    if (r < 0) return false;
    if (r > 0) {
        sb_u(out, 0);
        return true;
    }
    sb_u(out, 1);
    sb_b(out, st_enroll_identifier(i.id) && st_enroll_identifier(i.station_id) && st_enroll_identifier(i.pipeline));
    uint8_t *d = nullptr;
    size_t dn = 0;
    ge_ds e = {0};
    bool dec = st_b64_decode(i.secret, strlen(i.secret), &d, &dn, &e) == 0;
    ge_ds_free(&e);
    free(d);
    sb_ob(out, dec, dn == 32);
    char h[65];
    bool ok = st_invitation_hash(&i, h);
    sb_xs(out, h);
    st_invitation_free(&i);
    return ok;
}

static bool h_claim(tr_t *in, sb_t *out)
{
    sj *r = parse_in(in);
    st_invitation i = {0};
    i.id = th_str(in);
    i.station_id = th_str(in);
    i.mountpoint = th_str(in);
    i.ca_pem = th_str(in);
    if (!r) return false;
    sj *b;
    const char *e = st_enroll_claim_check(r, &i, &b);
    sj_free(r);
    if (e) {
        sb_u(out, 0);
        sb_xs(out, e);
    } else {
        sb_u(out, 1);
        sb_j(out, b);
        sj_free(b);
    }
    return true;
}

const handler_t APPAIRAGE_HANDLERS[] = {
    {"sa_code", h_code},         {"sa_pub", h_pub},         {"sa_sign", h_sign},
    {"sa_verify", h_verify},     {"sa_decision", h_decision}, {"sa_poll", h_poll},
    {"sa_explain", h_explain},   {"sa_fingerprint", h_fp},  {"sa_extra", h_extra},
    {"sa_paired", h_paired},     {"sa_invitation", h_invitation}, {"sa_claim", h_claim},
    {nullptr, nullptr},
};
