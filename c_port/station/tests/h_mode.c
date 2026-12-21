/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : mode.rs. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_mode.h"
#include "st_th.h"

static void put(const char *p, const char *s, size_t n)
{
    FILE *f = fopen(p, "wb");
    if (!f) return;
    if (n) fwrite(s, 1, n, f);
    fclose(f);
}

static bool h_load(tr_t *in, sb_t *out)
{
    static unsigned seq;
    size_t n;
    const char *t = th_bytes(in, &n);
    bool absent = tr_b(in);
    char *pre = tr_none(in) ? nullptr : th_str(in);
    bool master = tr_b(in);
    char base[256], p[512];
    mkdir("/tmp/essai-0", 0700);
    snprintf(base, sizeof base, "/tmp/essai-0/station-c-mode-%ld-%u", (long)getpid(), seq++);
    mkdir(base, 0755);
    if (pre) {
        snprintf(p, sizeof p, "%s/mode-transition", base);
        mkdir(p, 0755);
        snprintf(p, sizeof p, "%s/mode-transition/legacy-edition", base);
        put(p, pre, strlen(pre));
    }
    snprintf(p, sizeof p, "%s/station.toml", base);
    if (!absent) put(p, t, n);
    st_config c;
    ge_ds e = {0};
    st_valid v = st_mode_load(p, base, master ? ST_MODE_PRO : ST_MODE_SIMPLE, &c, &e);
    bool ok = v != ST_VALID_TRANCHE2;
    if (v == ST_VALID_OK) {
        ge_ds d = {0};
        st_config_json(&d, &c);
        sb_x(out, d.s, d.len);
        ge_ds_free(&d);
        st_config_free(&c);
    } else {
        sb_tok(out, "E");
        sb_x(out, e.s, e.len);
    }
    ge_ds_free(&e);
    snprintf(p, sizeof p, "%s/mode-transition/legacy-edition", base);
    FILE *f = fopen(p, "rb");
    char buf[256];
    size_t r = f ? fread(buf, 1, sizeof buf, f) : 0;
    if (f) fclose(f);
    sb_x(out, buf, r);
    unlink(p);
    snprintf(p, sizeof p, "%s/mode-transition", base);
    rmdir(p);
    snprintf(p, sizeof p, "%s/station.toml", base);
    unlink(p);
    rmdir(base);
    return ok;
}

const handler_t MODE_HANDLERS[] = {
    {"st_mode_load", h_load},
    {nullptr, nullptr},
};
