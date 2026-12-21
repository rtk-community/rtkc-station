/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : hub.rs (partie pure). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "rd_mon.h"
#include "station/st_hub.h"

static void out_json(sb_t *out, const sj *v)
{
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    if (v) sj_write(&d, v);
    sb_ds(out, &d);
}

static bool h_url(tr_t *in, sb_t *out)
{
    char *b = th_str(in), *p = th_str(in);
    ge_ds u = {0}, e = {0};
    ge_ds_catn(&u, "", 0);
    if (st_hub_resource_url(b, p, &u, &e)) {
        sb_u(out, 1);
        sb_ds(out, &u);
    } else {
        sb_u(out, 0);
        sb_ds(out, &e);
    }
    ge_ds_free(&u);
    ge_ds_free(&e);
    return true;
}

static bool h_redact(tr_t *in, sb_t *out)
{
    char *tok = th_str(in);
    size_t n;
    char *t = (char *)tr_x(in, &n);
    sj *v = st_hub_exchange_body(t, n, tok);
    out_json(out, v);
    sj_free(v);
    return true;
}

static void rd_err(tr_t *in, st_call_error *e)
{
    *e = (st_call_error){0};
    e->has_http = !tr_none(in);
    if (e->has_http) e->http = (uint16_t)tr_u(in);
    e->code = st_strdup(th_str(in));
    e->message = st_strdup(th_str(in));
    e->retryable = tr_b(in);
    e->has_retry_after = !tr_none(in);
    if (e->has_retry_after) e->retry_after_s = tr_u(in);
}

static bool h_retry(tr_t *in, sb_t *out)
{
    st_call_error e;
    rd_err(in, &e);
    uint32_t att = (uint32_t)tr_u(in);
    double j = tr_f(in);
    char *name = th_str(in);
    uint64_t secs;
    uint32_t ms;
    if (st_hub_retry_delay(&e, att, j, &secs, &ms) > 0) {
        sb_u(out, 1);
        char b[32];
        if (secs)
            snprintf(b, sizeof b, "%llu%03u", (unsigned long long)secs, (unsigned)ms);
        else
            snprintf(b, sizeof b, "%u", (unsigned)ms);
        sb_tok(out, b);
    } else {
        sb_u(out, 0);
    }
    sb_xs(out, st_hub_link_state(&e));
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    st_call_error_text(&d, &e);
    sb_ds(out, &d);
    sj *u = st_hub_optional_unavailable(name, &e);
    if (u)
        out_json(out, u);
    else
        sb_none(out);
    sj_free(u);
    st_call_error_free(&e);
    return true;
}

static bool h_events(tr_t *in, sb_t *out)
{
    size_t n;
    char *t = (char *)tr_x(in, &n);
    int64_t after = tr_i(in);
    sj *v = sj_parse(t, n);
    int64_t next;
    const char *why;
    if (v && st_hub_validate_event_page(v, after, &next, &why) == 0) {
        sb_u(out, 1);
        sb_i(out, next);
    } else {
        sb_u(out, 0);
        sb_xs(out, v ? why : "?");
    }
    st_hub_cursor c = {0};
    if (v && st_hub_resync_cursor(v, &c)) {
        sb_u(out, 1);
        ge_ds d = {0};
        ge_ds_catn(&d, "", 0);
        st_hub_cursor_json(&d, &c);
        sb_ds(out, &d);
    } else {
        sb_u(out, 0);
    }
    st_hub_cursor_free(&c);
    sj_free(v);
    return true;
}

static bool h_cursor(tr_t *in, sb_t *out)
{
    size_t n;
    char *t = (char *)tr_x(in, &n);
    char path[96];
    snprintf(path, sizeof path, "/tmp/essai-0/sr-hub-curseur-%ld.json", (long)getpid());
    mkdir("/tmp/essai-0", 0700); /* machine neuve : le dossier peut manquer */
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    if (n) fwrite(t, 1, n, f);
    fclose(f);
    st_hub_cursor c;
    if (st_hub_load_cursor(path, &c)) {
        sb_u(out, 1);
        ge_ds d = {0};
        ge_ds_catn(&d, "", 0);
        st_hub_cursor_json(&d, &c);
        sb_ds(out, &d);
        st_hub_cursor_free(&c);
    } else {
        sb_u(out, 0);
    }
    unlink(path);
    return true;
}

static bool h_range(tr_t *in, sb_t *out)
{
    char *v = th_str(in);
    uint64_t from = tr_u(in), exp = tr_u(in), len;
    if (st_hub_binary_range_length(v, from, exp, &len)) {
        sb_u(out, 1);
        sb_u(out, len);
    } else {
        sb_u(out, 0);
    }
    return true;
}

static bool h_meta(tr_t *in, sb_t *out)
{
    size_t n;
    char *t = (char *)tr_x(in, &n);
    sj *meta = nullptr;
    if (!tr_none(in)) {
        size_t mn;
        char *m = (char *)tr_x(in, &mn);
        meta = sj_parse(m, mn);
    }
    st_config cfg;
    if (!st_config_parse(t, n, &cfg)) {
        sb_u(out, 0);
        sj_free(meta);
        return true;
    }
    sb_u(out, 1);
    const st_pipeline *p = &cfg.pipelines[0];
    sj *d = st_hub_metadata_doc(p);
    bool ssr = st_hub_ssr_mode(&cfg, p);
    if (d) {
        if (ssr) (void)sj_set(d, "ssr_mode", sj_bool(true));
        out_json(out, d);
        sj *gd = st_hub_gate_metadata(d, meta);
        out_json(out, gd);
        sj_free(gd);
    } else {
        sb_none(out);
    }
    sb_b(out, ssr);
    sj_free(d);
    sj_free(meta);
    st_config_free(&cfg);
    return true;
}

static bool h_gen(tr_t *in, sb_t *out)
{
    sj *v[2] = {nullptr, nullptr};
    for (int k = 0; k < 2; k++)
        if (!tr_none(in)) {
            size_t n;
            char *t = (char *)tr_x(in, &n);
            v[k] = sj_parse(t, n);
        }
    int64_t g;
    if (st_hub_source_generation(v[0], v[1], &g)) {
        sb_u(out, 1);
        sb_i(out, g);
    } else {
        sb_u(out, 0);
    }
    sj_free(v[0]);
    sj_free(v[1]);
    return true;
}

const handler_t HUB_HANDLERS[] = {
    {"st_hub_url", h_url},       {"st_hub_redact", h_redact}, {"st_hub_retry", h_retry}, {"st_hub_events", h_events},
    {"st_hub_cursor", h_cursor}, {"st_hub_range", h_range},   {"st_hub_meta", h_meta},   {"st_hub_gen", h_gen},
    {nullptr, nullptr},
};
