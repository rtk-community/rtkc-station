/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de l'écriture de la configuration et de l'assistant sans réseau (voir
 * oracle-station-cli/src/m_cli.rs). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_cli.h"
#include "../../station/src/st_util.h"

static char *xstr(tr_t *in)
{
    size_t n = 0;
    uint8_t *p = tr_x(in, &n);
    char *s = malloc(n + 1);
    if (!s) return nullptr;
    if (n) memcpy(s, p, n);
    s[n] = 0;
    return s;
}

static void pretty(sb_t *out, const st_config *c)
{
    ge_ds d = {0};
    if (st_config_toml_pretty(c, &d))
        sb_x(out, d.s ? d.s : "", d.len);
    else
        sb_tok(out, "M");
    ge_ds_free(&d);
}

static bool h_toml(tr_t *in, sb_t *out)
{
    size_t n = 0;
    uint8_t *t = tr_x(in, &n);
    st_config c;
    if (!st_config_parse((const char *)t, n, &c)) {
        sb_tok(out, "E");
        return true;
    }
    pretty(out, &c);
    st_config_free(&c);
    return true;
}

static char *opt(tr_t *in) { return tr_b(in) ? xstr(in) : nullptr; }

static void read_req(tr_t *in, st_save_req *r)
{
    *r = (st_save_req){0};
    r->name = xstr(in);
    r->update_signing_key = opt(in);
    r->input.tcp = tr_b(in);
    if (r->input.tcp) {
        r->input.address = xstr(in);
    } else {
        r->input.device = xstr(in);
        r->input.has_baud = tr_b(in);
        if (r->input.has_baud) r->input.baud = (uint32_t)tr_u(in);
    }
    r->has_position = tr_b(in);
    if (r->has_position) {
        r->lat = tr_f(in);
        r->lon = tr_f(in);
        r->h = tr_f(in);
    }
    r->has_station_id = tr_b(in);
    if (r->has_station_id) r->station_id = (uint16_t)tr_u(in);
    r->antenna = opt(in);
    r->frame = opt(in);
    r->origin = opt(in);
    r->caster.host = xstr(in);
    r->caster.port = (uint16_t)tr_u(in);
    r->caster.mountpoint = xstr(in);
    r->caster.user = opt(in);
    r->caster.password = xstr(in);
    r->caster.version = (uint8_t)tr_u(in);
    r->caster.tls = tr_b(in);
}

static bool h_build(tr_t *in, sb_t *out)
{
    st_save_req r;
    read_req(in, &r);
    st_config c;
    ge_ds e = {0};
    if (st_setup_build_config(&r, &c, &e)) {
        pretty(out, &c);
        st_config_free(&c);
    } else {
        sb_tok(out, "E");
        sb_x(out, e.s ? e.s : "", e.len);
    }
    ge_ds_free(&e);
    st_save_req_free(&r);
    return true;
}

static char g_dir[128];

static bool h_add(tr_t *in, sb_t *out)
{
    size_t tn = 0;
    uint8_t *t = tr_x(in, &tn);
    bool master = tr_b(in);
    st_save_req r;
    read_req(in, &r);
    if (!g_dir[0]) {
        snprintf(g_dir, sizeof g_dir, "/tmp/essai-0/scl-c-%ld", (long)getpid());
        mkdir("/tmp/essai-0", 0700);
        mkdir(g_dir, 0700);
    }
    char path[192], bak[224];
    snprintf(path, sizeof path, "%s/station.toml", g_dir);
    snprintf(bak, sizeof bak, "%s/station.toml.avant-ajout", g_dir);
    st_config nc;
    ge_ds e = {0};
    if (!st_setup_build_config(&r, &nc, &e)) {
        sb_tok(out, "B");
    } else {
        unlink(bak);
        FILE *f = fopen(path, "wb");
        if (f) {
            fwrite(t, 1, tn, f);
            fclose(f);
        }
        st_config full;
        char *id = nullptr;
        ge_ds_free(&e);
        if (st_setup_add_receiver(path, &nc, master ? ST_MODE_PRO : ST_MODE_SIMPLE, &full, &id, &e) == 0) {
            sb_xs(out, id);
            pretty(out, &full);
            size_t bn = 0;
            char *b = st_read_small(bak, 1 << 24, &bn);
            sb_b(out, b && bn == tn && !memcmp(b, t, tn));
            free(b);
            st_config_free(&full);
            free(id);
        } else {
            struct stat sb;
            sb_tok(out, "E");
            sb_x(out, e.s ? e.s : "", e.len);
            sb_b(out, stat(bak, &sb) == 0);
        }
        st_config_free(&nc);
    }
    ge_ds_free(&e);
    st_save_req_free(&r);
    return true;
}

const handler_t CLI_HANDLERS[] = {
    {"scl_toml", h_toml},
    {"scl_build", h_build},
    {"scl_add", h_add},
    {nullptr, nullptr},
};
