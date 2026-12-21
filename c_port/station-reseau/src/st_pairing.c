/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/pairing.rs, partie sans réseau (lot A, tranche 2). Voir st_pairing.h. */
#include "station/st_pairing.h"

#include <stdlib.h>
#include <string.h>

#include "station/st_url.h"
#include "../../station/src/st_util.h"

/* `base(u)` : « https://hôte[:port] ». */
static void base_of(const st_url *u, ge_ds *d)
{
    ge_sv h = {"", 0};
    (void)st_url_host_str(u, &h);
    ge_ds_cat(d, "https://");
    ge_ds_sv(d, h);
    if (u->has_port) st_ds_printf(d, ":%u", (unsigned)u->port);
}

bool st_pair_normalize(const char *input, size_t n, ge_ds *out, ge_ds *err)
{
    ge_sv t = ge_sv_trim(ge_sv_of(input, n));
    if (t.n == 0) {
        ge_ds_cat(err, "adresse du hub manquante : l'indiquer, par exemple https://192.0.2.8:8443");
        return false;
    }
    ge_ds full = {0};
    bool has_scheme = false;
    for (size_t i = 0; i + 3 <= t.n && !has_scheme; i++) has_scheme = memcmp(t.p + i, "://", 3) == 0;
    if (!has_scheme) ge_ds_cat(&full, "https://");
    ge_ds_sv(&full, t);
    st_url u;
    st_url_err e = st_url_parse(full.s ? full.s : "", full.len, &u);
    ge_ds_free(&full);
    if (e != ST_URL_OK) {
        ge_ds_cat(err, "adresse « ");
        ge_ds_sv(err, t);
        ge_ds_cat(err, " » illisible : l'écrire comme https://192.0.2.8:8443 (adresse IP ou nom, puis le port)");
        return false;
    }
    bool ok = false;
    ge_sv h, x;
    ge_ds b = {0};
    base_of(&u, &b);
    if (!st_url_host_str(&u, &h) || h.n == 0) {
        ge_ds_cat(err, "adresse « ");
        ge_ds_sv(err, t);
        ge_ds_cat(err, " » sans nom ni adresse IP de hub");
    } else if (!ge_sv_eq(st_url_scheme(&u), "https")) {
        ge_ds_cat(err, "le hub se joint en https:// et non en ");
        ge_ds_sv(err, st_url_scheme(&u));
        ge_ds_cat(err, ":// : essayer ");
        ge_ds_cat(err, b.s ? b.s : "");
    } else if (st_url_username(&u).n || st_url_password(&u, &x)) {
        ge_ds_cat(err, "pas d'identifiant ni de mot de passe dans l'adresse : essayer ");
        ge_ds_cat(err, b.s ? b.s : "");
    } else if (st_url_query(&u, &x) || st_url_fragment(&u, &x) || !ge_sv_eq(st_url_path(&u), "/")) {
        ge_ds_cat(err, "l'adresse s'arrête après le port, sans chemin : essayer ");
        ge_ds_cat(err, b.s ? b.s : "");
    } else {
        ge_ds_cat(out, b.s ? b.s : "");
        ok = true;
    }
    ge_ds_free(&b);
    st_url_free(&u);
    return ok;
}

sj *st_pair_hint(const char *base, const st_config *cfg)
{
    sj *known = sj_arr(), *o = sj_obj();
    if (!known || !o) goto fail;
    for (size_t i = 0; i < cfg->n_hub; i++) {
        const char *url = cfg->hub[i].url ? cfg->hub[i].url : "";
        ge_ds v = {0}, e = {0};
        if (st_pair_normalize(url, strlen(url), &v, &e)) {
            bool dup = false;
            for (size_t k = 0; k < sj_len(known) && !dup; k++) {
                const char *p;
                size_t pn;
                dup = sj_as_str(sj_at(known, k), &p, &pn) && pn == v.len && memcmp(p, v.s, pn) == 0;
            }
            if (!dup && !sj_push(known, sj_strn(v.s ? v.s : "", v.len))) {
                ge_ds_free(&v);
                ge_ds_free(&e);
                goto fail;
            }
        }
        ge_ds_free(&v);
        ge_ds_free(&e);
    }
    ge_ds p = {0};
    ge_ds_cat(&p, base);
    if (p.len && p.s[p.len - 1] != '/') ge_ds_ch(&p, '/');
    ge_ds_cat(&p, ST_PAIR_LAST_HUB);
    size_t n;
    char *t = st_read_small(p.s ? p.s : "", (size_t)1 << 24, &n);
    ge_ds_free(&p);
    sj *last = nullptr;
    if (t && ge_utf8_valid(t, n)) {
        ge_lines l;
        ge_sv line = {"", 0};
        ge_lines_init(&l, t, n);
        (void)ge_lines_next(&l, &line);
        ge_ds v = {0}, e = {0};
        if (st_pair_normalize(line.p, line.n, &v, &e)) last = sj_strn(v.s ? v.s : "", v.len);
        ge_ds_free(&v);
        ge_ds_free(&e);
    }
    free(t);
    if (!last) last = sj_null();
    if (sj_set(o, "known", known) && sj_set(o, "last", last)) return o;
    sj_free(o);
    return nullptr;
fail:
    sj_free(known);
    sj_free(o);
    return nullptr;
}
