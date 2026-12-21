/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de manualupd.rs (voir oracle-station-majour/src/m_manualupd.rs). */
#include "mj_th.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "station/st_manualupd.h"
#include "station/st_system.h"
#include "station/st_update.h"

static unsigned NUM = 500000;

static bool h_rte(tr_t *in, sb_t *out)
{
    uint64_t mode = tr_u(in), cap0 = tr_u(in), n = tr_u(in);
    uint32_t script[64];
    if (n > 64) return false;
    for (uint64_t i = 0; i < n; i++) script[i] = (uint32_t)tr_u(in);
    uint32_t log[4096];
    size_t k = st_mu_rte_sizes(script, (size_t)n, (size_t)cap0, mode == 2, log, 4096);
    sb_u(out, k);
    for (size_t i = 0; i < k; i++) sb_u(out, log[i]);
    return true;
}

static void sortie(sb_t *out, bool ok, const ge_ds *bin, const ge_ds *err)
{
    sb_b(out, ok);
    if (ok) {
        char h[65];
        st_upd_sha256_hex(bin->s ? bin->s : "", bin->len, h);
        sb_u(out, bin->len);
        sb_xs(out, h);
    } else {
        sb_x(out, err->s ? err->s : "", err->len);
    }
}

static bool h_extract(tr_t *in, sb_t *out)
{
    bool master = tr_b(in);
    uint64_t mode = tr_u(in);
    ge_ds bin = {0}, err = {0};
    bool ok;
    if (mode == 1) {
        uint64_t n = tr_u(in);
        uint8_t *p = calloc(1, (size_t)n);
        if (!p) return false;
        memcpy(p, "\x7f" "ELF", 4);
        ok = st_mu_extract(p, (size_t)n, master, ST_MU_MAX_BYTES, ST_MU_MAX_ARCHIVE, &bin, &err);
        free(p);
    } else {
        size_t n;
        const char *p = th_bytes(in, &n);
        ok = st_mu_extract((const uint8_t *)p, n, master, ST_MU_MAX_BYTES, ST_MU_MAX_ARCHIVE, &bin, &err);
    }
    sortie(out, ok, &bin, &err);
    ge_ds_free(&bin);
    ge_ds_free(&err);
    return true;
}

static bool h_state(tr_t *in, sb_t *out)
{
    size_t sn;
    const char *sc = th_bytes(in, &sn);
    bool master = tr_b(in);
    char root[256], base[300];
    mj_racine(root, sizeof root, NUM++);
    bool ok = mj_scene(root, sc, sn);
    snprintf(base, sizeof base, "%s/base", root);
    if (ok) {
        sj *v = st_mu_state(base, master);
        ge_ds d = {0};
        if (v) sj_write(&d, v);
        sb_x(out, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        sj_free(v);
    }
    sm_rm_rf(root);
    return ok;
}

/* pending.json : date vérifiée puis masquée, réécrit en compact (comme masque_pending). */
static void masque_pending(sb_t *out, const char *base)
{
    char p[400];
    snprintf(p, sizeof p, "%s/bin/pending.json", base);
    ge_ds b = {0}, forme = {0};
    if (sm_read(p, &b) == 0) {
        sj *v = sj_parse(b.s ? b.s : "", b.len);
        const sj *a = v ? sj_get(v, "applied_at_utc") : nullptr;
        const char *s;
        size_t n;
        if (a && sj_as_str(a, &s, &n)) {
            bool okf = n >= 25 && !memcmp(s + n - 6, "+00:00", 6) && s[10] == 'T';
            for (size_t i = 0; okf && i < 19; i++) {
                char c = s[i];
                okf = i == 4 || i == 7 ? c == '-' : i == 10 ? c == 'T' : i == 13 || i == 16 ? c == ':' : c >= '0' && c <= '9';
            }
            if (okf) ge_ds_cat(&forme, "date-ok");
            else {
                ge_ds_cat(&forme, "date-fausse:");
                ge_ds_catn(&forme, s, n);
            }
            (void)sj_set(v, "applied_at_utc", sj_str("<date>"));
            ge_ds w = {0};
            sj_write(&w, v);
            int fd = open(p, O_WRONLY | O_TRUNC);
            if (fd >= 0) {
                if (sm_write_all(fd, w.s, w.len)) {
                }
                close(fd);
            }
            ge_ds_free(&w);
        }
        sj_free(v);
    }
    sb_x(out, forme.s ? forme.s : "", forme.len);
    ge_ds_free(&b);
    ge_ds_free(&forme);
}

static bool h_install(tr_t *in, sb_t *out)
{
    size_t sn, un, shn, kn, rn;
    const char *sc = th_bytes(in, &sn);
    bool master = tr_b(in);
    const char *up = th_bytes(in, &un);
    bool has_sha = tr_b(in);
    const char *sha = th_bytes(in, &shn);
    bool has_key = tr_b(in);
    char *key = th_str(in);
    const char *rel = th_bytes(in, &rn);
    (void)kn;
    sj *release = sj_parse(rel, rn);
    if (!release) return false;
    char root[256], base[300];
    mj_racine(root, sizeof root, NUM++);
    bool ok = mj_scene(root, sc, sn);
    snprintf(base, sizeof base, "%s/base", root);
    if (ok) {
        sj *res = nullptr;
        ge_ds e = {0};
        bool r = st_mu_install_wait(base, master, (const uint8_t *)up, un, has_sha ? sha : nullptr, shn,
                                    has_key ? key : nullptr, release, &res, &e);
        sb_b(out, r);
        ge_ds d = {0};
        if (r) sj_write(&d, res);
        else ge_ds_catn(&d, e.s ? e.s : "", e.len);
        sb_x(out, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        ge_ds_free(&e);
        sj_free(res);
        masque_pending(out, base);
        (void)chmod(base, 0755);
        ge_ds rv = {0};
        mj_releve(&rv, root);
        sb_x(out, rv.s ? rv.s : "", rv.len);
        ge_ds_free(&rv);
    }
    sj_free(release);
    sm_rm_rf(root);
    st_log_clear();
    return ok;
}

const handler_t MANUALUPD_HANDLERS[] = {
    {"smj_mu_rte", h_rte},
    {"smj_mu_extract", h_extract},
    {"smj_mu_state", h_state},
    {"smj_mu_install", h_install},
    {nullptr, nullptr},
};
