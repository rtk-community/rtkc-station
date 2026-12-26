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
static size_t resumed;
static void count_resumed(void)
{
    fprintf(stderr, "Reprises de mise à jour vérifiées séparément : %zu\n", resumed);
}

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
static ge_ds masque_pending(const char *base)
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
    ge_ds_free(&b);
    return forme;
}

static void append_hex(ge_ds *d, const char *bytes, size_t n)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < n; ++i) {
        uint8_t c = (uint8_t)bytes[i];
        ge_ds_ch(d, digits[c >> 4]);
        ge_ds_ch(d, digits[c & 15]);
    }
}

/* Écart volontaire : un seul dossier de version vide, ni courant ni
 * précédent. Le Rust s'arrêtait à mkdir après l'instantané. Ne restituer
 * ce résultat au comparateur qu'après vérification de toute la bascule C. */
static bool reprise(const char *base, const char *sc, size_t sn, const sj *release, bool master,
                    const char *up, size_t un, bool installed, const ge_ds *result,
                    const ge_ds *date, const ge_ds *tree, sb_t *out)
{
    const sj *m = sj_get(release, "manifest");
    const char *version, *hash;
    size_t vn, hn;
    if (!sj_as_str(sj_get(m, "version"), &version, &vn) || vn > 119 || !st_upd_version_name_ok(version, vn) ||
        !sj_as_str(sj_get(m, "sha256"), &hash, &hn) || hn != 64 || strspn(hash, "0123456789abcdef") != hn)
        return false;
    char dir[129], scene[200];
    snprintf(dir, sizeof dir, "%s-%.8s", version, hash);
    int len = snprintf(scene, sizeof scene, "d base 755\nd base/bin 755\nd base/bin/%s 755", dir);
    if (len < 0 || (size_t)len != sn || memcmp(sc, scene, sn)) return false;
    const char *exists = "File exists (os error 17)";
    if (!installed) {
        /* Les anciens refus (signature, --version, etc.) restent comparés
         * tels quels. Un retour à EEXIST doit faire échouer cet essai. */
        C_CHECK(result->s && strcmp(result->s, exists), "reprise de la copie interrompue");
        return false;
    }

    ge_ds bin = {0}, err = {0}, expected = {0}, marker = {0}, files = {0}, old = {0};
    char uploaded[65], actual[65], previous[400];
    st_upd_sha256_hex(up, un, uploaded);
    bool ok = st_mu_extract((const uint8_t *)up, un, master, ST_MU_MAX_BYTES, ST_MU_MAX_ARCHIVE, &bin, &err);
    st_upd_sha256_hex(bin.s ? bin.s : "", bin.len, actual);
    st_ds_printf(&expected, "{\"dir\":\"%s\",\"sha256\":\"%s\",\"uploaded_sha256\":\"%s\",\"version\":\"%s\"}",
                 dir, hash, uploaded, version);
    st_ds_printf(&marker, "{\"applied_at_utc\":\"<date>\",\"attempts\":0,\"confirm_within_s\":300,"
                          "\"origin\":\"manual\",\"sha256\":\"%s\",\"update_id\":0,\"version\":\"%s\"}", hash, version);
    /* Le sous-dossier initial avait le mode 0755 explicite. Le dossier
     * recréé et l'instantané prennent les droits imposés par l'umask. */
    mode_t mask = umask(077);
    (void)umask(mask);
    unsigned dm = 0777u & ~mask, fm = 0755u & ~mask;
    const char *snapshot = "d base/bin/system-*";
    st_ds_printf(&old, "%s\n%s %o\nf base/bin/.update.lock 600 \nf base/bin/system-*/rtkc-station %o @exe",
                 scene, snapshot, dm, fm);
    st_ds_printf(&files, "d base 755\nd base/bin 755\nd base/bin/%s %o\n%s %o\nf base/bin/.update.lock 600 "
                         "\nf base/bin/%s/rtkc-station %o ", dir, dm, snapshot, dm, dir, fm);
    append_hex(&files, bin.s, bin.len);
    ge_ds_cat(&files, "\nf base/bin/pending.json 600 ");
    append_hex(&files, marker.s, marker.len);
    st_ds_printf(&files, "\nf base/bin/system-*/rtkc-station %o @exe\nl base/bin/current %s\nl base/bin/previous system-*",
                 fm, dir);
    /* Le relevé masque les UUID. Vérifier aussi que le lien previous aboutit
     * effectivement à l'instantané du programme courant. */
    snprintf(previous, sizeof previous, "%s/bin/previous/rtkc-station", base);
    struct stat st;
    ok = ok && !strcmp(actual, hash) && !expected.oom && !marker.oom && !files.oom && !old.oom &&
         !result->oom && !tree->oom && !date->oom && date->s && !strcmp(date->s, "date-ok") &&
         result->len == expected.len && !memcmp(result->s, expected.s, expected.len) &&
         tree->len == files.len && !memcmp(tree->s, files.s, files.len) &&
         !stat(previous, &st) && S_ISREG(st.st_mode) && (size_t)st.st_size == mj_exe()->len;
    C_CHECK(ok, "reprise : programme, version, empreintes, marqueur et arbre complet");
    if (ok && !resumed && atexit(count_resumed)) ok = false;
    if (ok) {
        resumed++;
        sb_b(out, false);
        sb_xs(out, exists);
        sb_xs(out, "");
        sb_x(out, old.s, old.len);
    }
    ge_ds_free(&bin);
    ge_ds_free(&err);
    ge_ds_free(&expected);
    ge_ds_free(&marker);
    ge_ds_free(&files);
    ge_ds_free(&old);
    return ok;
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
        ge_ds d = {0};
        if (r) sj_write(&d, res);
        else ge_ds_catn(&d, e.s ? e.s : "", e.len);
        ge_ds date = masque_pending(base), rv = {0};
        (void)chmod(base, 0755);
        mj_releve(&rv, root);
        if (!reprise(base, sc, sn, release, master, up, un, r, &d, &date, &rv, out)) {
            sb_b(out, r);
            sb_x(out, d.s ? d.s : "", d.len);
            sb_x(out, date.s ? date.s : "", date.len);
            sb_x(out, rv.s ? rv.s : "", rv.len);
        }
        ge_ds_free(&date);
        ge_ds_free(&d);
        ge_ds_free(&e);
        sj_free(res);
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
