/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : Secret::load, tls_ca, Config::load. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_config.h"
#include "st_th.h"

static char base[256];

static void put(const char *rel, const char *b, size_t n)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", base, rel);
    FILE *f = fopen(p, "wb");
    if (f) {
        if (n) fwrite(b, 1, n, f);
        fclose(f);
    }
}

static void prepare(void)
{
    if (base[0]) return;
    snprintf(base, sizeof base, "/tmp/essai-0/station-c-secret-%ld", (long)getpid());
    char p[512];
    mkdir("/tmp/essai-0", 0700);
    mkdir(base, 0755);
    snprintf(p, sizeof p, "%s/secrets", base);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/secrets/dossier", base);
    mkdir(p, 0755);
    put("secrets/pw", "mot-de-passe\r\n\n", 15);
    put("secrets/vide", "", 0);
    put("secrets/bin", "\xff\xfe", 2);
    const char *st = "[[pipeline]]\nid = \"a\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"x\"\n";
    put("station.toml", st, strlen(st));
    put("mauvais.toml", "x = = 1", 7);
}

/* Chemin de l'entrée : un chemin absolu de l'oracle est ramené à notre dossier. */
static char *localise(char *f)
{
    if (f[0] != '/') return (char *)f;
    const char *s = strstr(f, "/tmp/essai-0/station-oracle-secret-");
    if (!s) return (char *)f;
    const char *rest = strchr(s + strlen("/tmp/essai-0/station-oracle-secret-"), '/');
    char *o = case_alloc(strlen(base) + strlen(rest ? rest : "") + 1);
    strcpy(o, base);
    strcat(o, rest ? rest : "");
    return o;
}

static void out_err(sb_t *out, ge_ds *e)
{
    /* chemin du dossier remplacé par « @ » */
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    size_t bl = strlen(base);
    for (size_t i = 0; i < e->len;) {
        if (i + bl <= e->len && memcmp(e->s + i, base, bl) == 0) {
            ge_ds_ch(&d, '@');
            i += bl;
        } else {
            ge_ds_ch(&d, e->s[i++]);
        }
    }
    sb_tok(out, "E");
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
}

static bool h_secret(tr_t *in, sb_t *out)
{
    prepare();
    char *f = tr_none(in) ? nullptr : localise(th_str(in));
    char *e = tr_none(in) ? nullptr : th_str(in);
    st_secret s = {f, e};
    ge_ds v = {0}, er = {0};
    int r = st_secret_load(&s, base, &v, &er);
    if (r == 1)
        sb_x(out, v.s, v.len);
    else if (r == 0)
        sb_none(out);
    else
        out_err(out, &er);
    st_secret_free(&v);
    ge_ds_free(&er);
    ge_ds c = {0}, er2 = {0};
    r = st_tls_ca(base, f, &c, &er2);
    if (r == 1)
        sb_x(out, c.s, c.len);
    else if (r == 0)
        sb_none(out);
    else
        out_err(out, &er2);
    ge_ds_free(&c);
    ge_ds_free(&er2);
    char p[1024];
    if (f && f[0] == '/')
        snprintf(p, sizeof p, "%s", f);
    else
        snprintf(p, sizeof p, "%s/%s", base, f ? f : "absent");
    st_config cfg;
    ge_ds er3 = {0};
    if (st_config_load(p, &cfg, &er3) == 0) {
        ge_ds j = {0};
        st_config_json(&j, &cfg);
        sb_x(out, j.s, j.len);
        ge_ds_free(&j);
        st_config_free(&cfg);
    } else {
        out_err(out, &er3);
    }
    ge_ds_free(&er3);
    return true;
}

const handler_t SECRET_HANDLERS[] = {
    {"st_secret", h_secret},
    {nullptr, nullptr},
};
