/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité de backup.rs (voir oracle-station-diag/src/m_backup.rs). */
#define _DEFAULT_SOURCE /* memmem, timegm */
#include "sd_th.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>

#include "station/st_age.h"
#include "station/st_backup.h"

/* Identifiant posé d'avance dans le dossier d'état des essais. */
#define BK_ID "0123456789abcdef"

static bool h_slug(tr_t *in, sb_t *out)
{
    const char *s = th_str(in);
    ge_ds d = {0};
    st_backup_slug(&d, s);
    sb_x(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    return true;
}

/* Écart voulu (st_backup.h) : le Rust prend tout nom qui commence par « rtkc-station-<nom>- » ; le C
 * exige la date juste après (ou l'identifiant, puis la date). On rend la règle du Rust, comparée à
 * l'oracle, et on vérifie que le C en garde exactement les noms datés, dans le même ordre. */
static bool h_ours(tr_t *in, sb_t *out)
{
    const char *slug = th_str(in);
    uint64_t n = tr_u(in);
    const char **v = case_alloc((n + 1) * sizeof *v);
    for (uint64_t k = 0; k < n; k++) v[k] = th_str(in);
    size_t *idx, ni, nr = 0, nd = 0;
    if (!st_backup_ours(v, (size_t)n, slug, BK_ID, v, (size_t)n, &idx, &ni)) return false;
    char pre[128];
    size_t pn = (size_t)snprintf(pre, sizeof pre, "%s%s-", ST_BACKUP_PREFIX, slug);
    const char **rust = case_alloc((n + 1) * sizeof *rust);
    for (uint64_t k = 0; k < n; k++) {
        size_t l = strlen(v[k]), x = strlen(ST_BACKUP_EXT);
        if (strncmp(v[k], pre, pn) || l < x || strcmp(v[k] + l - x, ST_BACKUP_EXT)) continue;
        size_t j = nr++;
        for (; j > 0 && strcmp(rust[j - 1], v[k]) > 0; j--) rust[j] = rust[j - 1];
        rust[j] = v[k];
    }
    sb_u(out, nr);
    bool same = true;
    for (size_t k = 0; k < nr; k++) {
        sb_xs(out, rust[k]);
        int fin = 0;
        if (sscanf(rust[k] + pn, "%*8[0-9]T%*6[0-9]Z.tar.gz.age%n",
                &fin) < 0 || fin != 27 || rust[k][pn + 27]) continue;
        same = same && nd < ni && !strcmp(v[idx[nd]], rust[k]);
        nd++;
    }
    C_CHECK(same && nd == ni, "sauvegarde : archives reconnues = celles du Rust, date exacte en plus");
    free(idx);
    return true;
}

static bool h_recipients(tr_t *in, sb_t *out)
{
    uint64_t n = tr_u(in);
    char **v = case_alloc((n + 1) * sizeof *v);
    for (uint64_t k = 0; k < n; k++) v[k] = th_str(in);
    uint8_t(*pks)[32];
    ge_ds e = {0};
    if (st_backup_recipients(v, (size_t)n, &pks, &e)) {
        sb_tok(out, "ok");
        sb_u(out, n);
        for (uint64_t k = 0; k < n; k++) {
            ge_ds d = {0};
            st_bech32_encode(&d, "age", pks[k], 32, false);
            sb_x(out, d.s, d.len);
            ge_ds_free(&d);
        }
        free(pks);
    } else {
        sb_tok(out, "err");
        sb_x(out, e.s ? e.s : "", e.len);
    }
    ge_ds_free(&e);
    return true;
}

static void rm_rf(const char *p)
{
    struct stat st;
    if (lstat(p, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        chmod(p, 0700);
        DIR *d = opendir(p);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char q[4096];
                snprintf(q, sizeof q, "%s/%s", p, e->d_name);
                rm_rf(q);
            }
            closedir(d);
        }
        rmdir(p);
    } else {
        unlink(p);
    }
}

static void mkdir_p(const char *p)
{
    char b[4096];
    snprintf(b, sizeof b, "%s", p);
    for (char *s = b + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(b, 0755);
            *s = '/';
        }
    mkdir(b, 0755);
}

static bool put(const char *path, const void *d, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = !n || fwrite(d, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

static char BASE[512];

static void base_of(const char *nom)
{
    snprintf(BASE, sizeof BASE, "/tmp/essai-0/sd-c-%s-%d", nom, (int)getpid());
}

/* `<base>` à la place du dossier d'essai. */
static void masque(ge_ds *d, const char *s, size_t n)
{
    size_t bl = strlen(BASE);
    for (size_t i = 0; i < n;) {
        if (i + bl <= n && !memcmp(s + i, BASE, bl)) {
            ge_ds_cat(d, "<base>");
            i += bl;
        } else {
            ge_ds_ch(d, s[i++]);
        }
    }
}

static bool lire_arbre(tr_t *in)
{
    uint64_t nd = tr_u(in);
    for (uint64_t k = 0; k < nd; k++) {
        char p[4096];
        snprintf(p, sizeof p, "%s/%s", BASE, th_str(in));
        mkdir_p(p);
    }
    uint64_t nf = tr_u(in);
    for (uint64_t k = 0; k < nf; k++) {
        const char *rel = th_str(in);
        size_t n;
        const char *d = th_bytes(in, &n);
        uint64_t mode = tr_u(in);
        int64_t mt = tr_i(in);
        char p[4096];
        snprintf(p, sizeof p, "%s/%s", BASE, rel);
        char *sl = strrchr(p, '/');
        *sl = 0;
        mkdir_p(p);
        *sl = '/';
        if (!put(p, d, n)) return false;
        chmod(p, (mode_t)mode);
        struct timespec ts[2] = {{(time_t)mt, 0}, {(time_t)mt, 0}};
        utimensat(AT_FDCWD, p, ts, 0);
    }
    uint64_t nl = tr_u(in);
    for (uint64_t k = 0; k < nl; k++) {
        const char *l = th_str(in), *t = th_str(in);
        char p[4096];
        snprintf(p, sizeof p, "%s/%s", BASE, l);
        char *sl = strrchr(p, '/');
        *sl = 0;
        mkdir_p(p);
        *sl = '/';
        if (symlink(t, p) != 0) return false;
    }
    return true;
}

static void err_out(sb_t *out, const char *e, size_t n)
{
    ge_ds m = {0};
    masque(&m, e, n);
    const char *s = m.s ? m.s : "";
#define SW(lit) (!strncmp(s, lit, strlen(lit)))
    if (SW("archive illisible")) {
        sb_tok(out, "E-entete");
    } else if (SW("déchiffrement : No matching keys") || SW("déchiffrement : Header MAC")) {
        sb_tok(out, "E-cle");
        sb_x(out, m.s, m.len);
    } else if (SW("déchiffrement")) {
        sb_tok(out, "E-dechiffrement");
    } else if (SW("clé ") || SW("identity file") || strstr(s, "n'est pas vide") || SW("archive ") ||
               strstr(s, "SHA-256 différent") || strstr(s, "chemin refusé")) {
#undef SW
        sb_tok(out, "E-texte");
        sb_x(out, m.s, m.len);
    } else {
        sb_tok(out, "E-flux");
    }
    ge_ds_free(&m);
}

/* Arborescence restaurée : chemins triés (dossiers terminés par « / »), droits, contenu. */
static void liste(sb_t *out, const char *dir, const char *rel)
{
    DIR *d = opendir(dir);
    if (!d) return;
    char **v = nullptr;
    size_t n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char **nv = realloc(v, (n + 1) * sizeof *nv);
        if (!nv) break;
        v = nv;
        v[n++] = strdup(e->d_name);
    }
    closedir(d);
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j > 0 && strcmp(v[j - 1], v[j]) > 0; j--) {
            char *t = v[j];
            v[j] = v[j - 1];
            v[j - 1] = t;
        }
    for (size_t i = 0; i < n; i++) {
        char p[4096], r[4096];
        snprintf(p, sizeof p, "%s/%s", dir, v[i]);
        struct stat st;
        lstat(p, &st);
        if (S_ISDIR(st.st_mode)) {
            snprintf(r, sizeof r, "%s%s/", rel, v[i]);
            sb_xs(out, r);
            sb_u(out, st.st_mode & 07777);
            sb_x(out, "", 0);
            liste(out, p, r);
        } else {
            snprintf(r, sizeof r, "%s%s", rel, v[i]);
            sb_xs(out, r);
            sb_u(out, st.st_mode & 07777);
            FILE *f = fopen(p, "rb");
            ge_ds c = {0};
            char buf[65536];
            size_t m;
            while (f && (m = fread(buf, 1, sizeof buf, f)) > 0) ge_ds_catn(&c, buf, m);
            if (f) fclose(f);
            sb_x(out, c.s ? c.s : "", c.len);
            ge_ds_free(&c);
        }
        free(v[i]);
    }
    free(v);
}

/* Octal d'un champ tar. */
static uint64_t oct(const uint8_t *p, size_t n)
{
    uint64_t v = 0;
    for (size_t k = 0; k < n && p[k] >= '0' && p[k] <= '7'; k++) v = v * 8 + (uint64_t)(p[k] - '0');
    return v;
}

/* Écart voulu (st_backup.h) : le C signale les dossiers cachés et les sous-dossiers trop profonds de
 * secrets/ et receiver/, que le Rust écarte sans rien dire. Ces lignes doivent être exactement celles
 * de l'arbre posé ; elles sont ensuite retirées, pour comparer tout le reste à l'oracle. */
static bool ecart_attendu(const char *conf, st_bk_collected *c)
{
    static const char *const OU[] = {"secrets/.cache", "receiver/a/b/c"};
    static const char *const POURQUOI[] = {"dossier caché", "sous-dossier trop profond"};
    bool ok = true;
    for (size_t k = 0; k < 2; k++) {
        char p[700];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", conf, OU[k]);
        bool la = lstat(p, &st) == 0;
        /* receiver/ posé comme lien : tout entier écarté, sans y entrer */
        snprintf(p, sizeof p, "%s/receiver", conf);
        if (k == 1 && lstat(p, &st) == 0 && S_ISLNK(st.st_mode)) la = false;
        size_t vus = 0, j = 0;
        for (size_t i = 0; i < c->ns; i++) {
            if (!strcmp(c->skipped[i].rel, OU[k]) && !strcmp(c->skipped[i].why, POURQUOI[k])) {
                vus++;
                free(c->skipped[i].rel);
            } else {
                c->skipped[j++] = c->skipped[i];
            }
        }
        c->ns = j;
        ok = ok && vus == (la ? 1 : 0);
    }
    return ok;
}

static bool h_archive(tr_t *in, sb_t *out)
{
    base_of("bk");
    rm_rf(BASE);
    mkdir_p(BASE);
    if (!lire_arbre(in)) return false;
    bool state_sep = tr_b(in);
    char cd[600], sd[600], ex1[600], ex2[600];
    snprintf(cd, sizeof cd, "%s/conf", BASE);
    snprintf(sd, sizeof sd, "%s/%s", BASE, state_sep ? "etat" : "conf");
    snprintf(ex1, sizeof ex1, "%s/conf/sauvegardes", BASE);
    snprintf(ex2, sizeof ex2, "%s/conf/rtcm", BASE);
    const char *ex[] = {ex1, ex2};
    st_bk_collected c;
    ge_ds e = {0};
    if (!st_backup_collect(cd, sd, ex, 2, &c, &e)) {
        sb_tok(out, "err");
        ge_ds m = {0};
        masque(&m, e.s ? e.s : "", e.len);
        sb_x(out, m.s ? m.s : "", m.len);
        ge_ds_free(&m);
        ge_ds_free(&e);
        rm_rf(BASE);
        return true;
    }
    C_CHECK(ecart_attendu(cd, &c), "sauvegarde : dossiers cachés ou trop profonds signalés, eux seuls");
    sb_tok(out, "ok");
    sb_u(out, c.nf);
    for (size_t k = 0; k < c.nf; k++) sb_xs(out, c.files[k].rel);
    sb_u(out, c.ns);
    for (size_t k = 0; k < c.ns; k++) {
        sb_xs(out, c.skipped[k].rel);
        sb_xs(out, c.skipped[k].why);
    }
    sb_u(out, c.total);
    const char *station = th_str(in);
    size_t k1n, k2n, an;
    const char *k1 = th_bytes(in, &k1n), *k2 = th_bytes(in, &k2n);
    bool both = tr_b(in);
    const uint8_t *arch = tr_x(in, &an);
    (void)both;
    /* (a) l'archive Rust déchiffrée par le C ; (b) le tar refait par le C à la même date */
    char kp1[700], kp2[700], kp3[700], ap[700];
    snprintf(kp1, sizeof kp1, "%s/cle1.txt", BASE);
    snprintf(kp2, sizeof kp2, "%s/cle2.txt", BASE);
    snprintf(kp3, sizeof kp3, "%s/cle-invalide.txt", BASE);
    snprintf(ap, sizeof ap, "%s/a.tar.gz.age", BASE);
    bool ok = put(kp1, k1, k1n) && put(kp2, k2, k2n) && put(ap, arch, an);
    ge_ds tar = {0}, me = {0};
    ok = ok && st_backup_open(ap, kp1, &tar, &me);
    ge_ds mine = {0};
    size_t n = 0;
    if (ok) {
        /* date du manifeste (en-tête) et created_utc */
        const uint8_t *h = (const uint8_t *)tar.s;
        int64_t mtime = (int64_t)oct(h + 136, 11);
        uint64_t msz = oct(h + 124, 11);
        const char *man = tar.s + 512;
        const char *cu = memmem(man, (size_t)msz, "\"created_utc\": \"", 16);
        int64_t created = mtime;
        if (cu) {
            int y, mo, d, hh, mi, ss;
            if (sscanf(cu + 16, "%4d-%2d-%2dT%2d:%2d:%2dZ", &y, &mo, &d, &hh, &mi, &ss) == 6) {
                struct tm t = {.tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = hh, .tm_min = mi, .tm_sec = ss};
                created = (int64_t)timegm(&t);
            }
        }
        ok = st_backup_tar(&c, station, created, mtime, &n, &mine, &me);
        C_CHECK(ok && mine.len == tar.len && !memcmp(mine.s, tar.s, tar.len), "sauvegarde : tar refait identique");
    }
    if (!ok) {
        ge_ds_free(&tar);
        ge_ds_free(&mine);
        ge_ds_free(&me);
        st_bk_collected_free(&c);
        rm_rf(BASE);
        return false;
    }
    sb_u(out, n);
    sb_x(out, tar.s, tar.len);
    /* (c) archive du C, relue par le C */
    uint8_t(*pks)[32] = nullptr;
    uint8_t(*sks)[32] = nullptr;
    size_t nsk = 0;
    ge_ds ce = {0}, carch = {0}, cgz = {0};
    if (st_age_identity_file(k1, k1n, &sks, &nsk, &ce) && nsk == 1) {
        pks = calloc(1, 32);
        if (pks && st_age_public(sks[0], pks[0])) {
            size_t cn;
            bool w = st_backup_write_archive(&c, (const uint8_t(*)[32])pks, 1, station, (int64_t)time(nullptr), &cn,
                                             &carch, &ce);
            int rc = w ? st_age_decrypt((const uint8_t *)carch.s, carch.len, (const uint8_t(*)[32])sks, 1, &cgz, &ce)
                       : -1;
            C_CHECK(w && rc == ST_AGE_OK && cn == n, "sauvegarde : archive C relue");
        }
    }
    free(pks);
    st_age_keys_free(sks, nsk);
    ge_ds_free(&ce);
    ge_ds_free(&carch);
    ge_ds_free(&cgz);
    ge_ds_free(&tar);
    ge_ds_free(&mine);
    ge_ds_free(&me);
    st_bk_collected_free(&c);
    /* (d) list et restore de l'archive (éventuellement altérée) */
    uint64_t alter = tr_u(in);
    size_t abn;
    const uint8_t *abuf = tr_x(in, &abn);
    (void)alter;
    uint64_t key = tr_u(in);
    if (!put(ap, abuf, abn)) return false;
    if (key == 3 && !put(kp3, "# commentaire\n\nAGE-SECRET-KEY-PASBON\n", 37)) return false;
    char kp4[700];
    snprintf(kp4, sizeof kp4, "%s/cle-absente.txt", BASE);
    const char *kp = key == 2 ? kp2 : key == 3 ? kp3 : key == 4 ? kp4 : kp1;
    sj *l = nullptr;
    ge_ds le = {0};
    if (st_backup_list(ap, kp, &l, &le)) {
        sb_tok(out, "ok");
        sb_u(out, sj_len(l));
        for (size_t k = 0; k < sj_len(l); k++) {
            const sj *x = sj_at(l, k);
            const char *p;
            size_t pn;
            uint64_t s;
            (void)sj_as_str(sj_at(x, 0), &p, &pn);
            (void)sj_as_u64(sj_at(x, 1), &s);
            sb_x(out, p, pn);
            sb_u(out, s);
        }
        sj_free(l);
    } else {
        err_out(out, le.s ? le.s : "", le.len);
    }
    ge_ds_free(&le);
    char to[700];
    snprintf(to, sizeof to, "%s/restaure", BASE);
    /* même choix que l'oracle : parfois par-dessus « conf » (non vide : refusé) */
    ge_ds re = {0};
    size_t rn = 0;
    const char *tgt = to;
    char conf_to[700];
    snprintf(conf_to, sizeof conf_to, "%s/conf", BASE);
    if (tr_b(in)) tgt = conf_to;
    if (st_backup_restore(ap, kp, tgt, &rn, &re)) {
        sb_tok(out, "ok");
        sb_u(out, rn);
        liste(out, tgt, "");
    } else {
        err_out(out, re.s ? re.s : "", re.len);
    }
    ge_ds_free(&re);
    rm_rf(BASE);
    return true;
}

/* ---- run_once ---------------------------------------------------------------------------- */
static void masque_nom(ge_ds *d, const char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        bool m = i + 16 <= n && s[i + 8] == 'T' && s[i + 15] == 'Z';
        for (size_t k = 0; m && k < 8; k++) m = s[i + k] >= '0' && s[i + k] <= '9';
        for (size_t k = 9; m && k < 15; k++) m = s[i + k] >= '0' && s[i + k] <= '9';
        if (m) {
            ge_ds_cat(d, "<date>");
            i += 16;
        } else {
            ge_ds_ch(d, s[i++]);
        }
    }
}

/* Écart voulu : retire l'identifiant du nom des archives (« -<id>- » → « - »). */
static void sans_id(ge_ds *d, const char *s, size_t n)
{
    const size_t l = strlen(BK_ID) + 1;
    for (size_t i = 0; i < n;) {
        if (i + l <= n && i > 0 && s[i - 1] == '-' && !memcmp(s + i, BK_ID "-", l))
            i += l;
        else
            ge_ds_ch(d, s[i++]);
    }
}

typedef struct {
    bool done;
    st_bk_status st;
    struct event_base *b;
} run_ctx;

static void run_done(void *arg, const st_bk_status *st)
{
    run_ctx *c = arg;
    c->done = true;
    c->st = *st;
    c->st.at_utc = st->at_utc ? strdup(st->at_utc) : nullptr;
    c->st.file = st->file ? strdup(st->file) : nullptr;
    c->st.error = st->error ? strdup(st->error) : nullptr;
    c->st.next_utc = st->next_utc ? strdup(st->next_utc) : nullptr;
    event_base_loopbreak(c->b);
}

/* Lignes d'un fichier qui commencent par `debut`. */
static size_t compte(const char *path, const char *debut)
{
    FILE *f = fopen(path, "rb");
    char l[2048];
    size_t n = 0;
    while (f && fgets(l, sizeof l, f)) n += !strncmp(l, debut, strlen(debut));
    if (f) fclose(f);
    return n;
}

/* Ligne d'état/journal masquée comme l'oracle : at_utc, taille non nulle, dossier, date du nom. */
static void ligne(sb_t *out, const char *json, size_t n)
{
    ge_ds id = {0};
    sans_id(&id, json, n);
    sj *v = sj_parse(id.s ? id.s : "", id.len);
    ge_ds_free(&id);
    if (!v) {
        sb_x(out, json, n);
        return;
    }
    (void)sj_set(v, "at_utc", sj_str("<date>"));
    uint64_t sz, nf;
    /* le journal posé d'avance par l'essai (h_run) est dans l'archive : un fichier de plus */
    if (sj_as_u64(sj_get(v, "files"), &nf) && nf > 0) (void)sj_set(v, "files", sj_u64(nf - 1));
    if (sj_as_u64(sj_get(v, "size"), &sz) && sz > 0) (void)sj_set(v, "size", sj_str("<taille>"));
    ge_ds d = {0}, m = {0}, f = {0};
    sj_write(&d, v);
    masque(&m, d.s, d.len);
    masque_nom(&f, m.s, m.len);
    sb_x(out, f.s, f.len);
    ge_ds_free(&d);
    ge_ds_free(&m);
    ge_ds_free(&f);
    sj_free(v);
}

static void noms(sb_t *out, const char *dir)
{
    DIR *d = opendir(dir);
    char **v = nullptr;
    size_t n = 0;
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        ge_ds m = {0}, id = {0};
        sans_id(&id, e->d_name, strlen(e->d_name));
        masque_nom(&m, id.s ? id.s : "", id.len);
        ge_ds_free(&id);
        char **nv = realloc(v, (n + 1) * sizeof *nv);
        if (!nv) break;
        v = nv;
        v[n++] = m.s ? m.s : strdup("");
    }
    if (d) closedir(d);
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j > 0 && strcmp(v[j - 1], v[j]) > 0; j--) {
            char *t = v[j];
            v[j] = v[j - 1];
            v[j - 1] = t;
        }
    sb_u(out, n);
    for (size_t i = 0; i < n; i++) {
        sb_xs(out, v[i]);
        free(v[i]);
    }
    free(v);
}

/* Écart voulu : purge du dépôt en échec, dite dans `error` avec `ok` (le Rust n'en dit rien). Le
 * texte est vérifié, exactement quand la purge a échoué, puis retiré de la ligne. */
static void avis_purge(ge_ds *l, const char *attendu)
{
    ge_ds t = {0};
    if (attendu) st_ds_printf(&t, ",\"error\":\"%s\"", attendu);
    char *p = strstr(l->s, ",\"error\":\"purge");
    C_CHECK(attendu ? p && !strncmp(p, t.s, t.len) && strstr(l->s, "\"ok\":true") : !p,
            "sauvegarde : purge du dépôt en échec signalée, elle seule");
    if (attendu && p) {
        memmove(p, p + t.len, strlen(p + t.len) + 1);
        l->len -= t.len;
    }
    ge_ds_free(&t);
}

static bool h_run(tr_t *in, sb_t *out)
{
    const char *rclone = getenv("ST_FAUX_RCLONE_SAUVEGARDE");
    if (!rclone) return false;
    base_of("bkrun");
    rm_rf(BASE);
    char p[1024], rc[700], dir[700], conf[700];
    snprintf(conf, sizeof conf, "%s/conf", BASE);
    snprintf(p, sizeof p, "%s/secrets", conf);
    mkdir_p(p);
    snprintf(p, sizeof p, "%s/station.toml", conf);
    put(p, "[station]\nname = \"x\"\n", 21);
    snprintf(p, sizeof p, "%s/secrets/jeton", conf);
    put(p, "J", 1);
    snprintf(rc, sizeof rc, "%s/rclone", BASE);
    mkdir_p(rc);
    bool with_dir = tr_b(in), with_remote = tr_b(in);
    uint64_t keep = tr_u(in);
    const char *station = th_str(in);
    size_t kn;
    const char *key = th_bytes(in, &kn);
    snprintf(p, sizeof p, "%s/cle.txt", BASE);
    put(p, key, kn);
    uint64_t nr = tr_u(in);
    char **recips = case_alloc((nr + 1) * sizeof *recips);
    for (uint64_t k = 0; k < nr; k++) recips[k] = th_str(in);
    bool bad_dir = tr_b(in);
    const char *remote = th_str(in);
    snprintf(dir, sizeof dir, "%s/%s", BASE, bad_dir ? "conf/secrets/jeton/x" : "usb");
    uint64_t no = tr_u(in);
    const char **olds = case_alloc((no + 1) * sizeof *olds);
    for (uint64_t k = 0; k < no; k++) olds[k] = th_str(in);
    size_t cn;
    const char *ctl = th_bytes(in, &cn);
    bool piege = tr_b(in);
    if (with_dir && !bad_dir) {
        mkdir_p(dir);
        for (uint64_t k = 0; k < no; k++) {
            snprintf(p, sizeof p, "%s/%s", dir, olds[k]);
            put(p, "x", 1);
        }
    }
    /* Écart voulu : le C n'efface une ancienne archive (sans identifiant) que si son journal la nomme.
     * Le journal de l'essai les nomme donc toutes ; ces lignes ne sont pas rendues. */
    snprintf(p, sizeof p, "%s/%s", conf, ST_BACKUP_ID_FILE);
    put(p, BK_ID "\n", strlen(BK_ID) + 1);
    ge_ds avant = {0};
    ge_ds_catn(&avant, "", 0);
    for (uint64_t k = 0; k < no; k++) st_ds_printf(&avant, "{\"file\":\"%s\"}\n", olds[k]);
    snprintf(p, sizeof p, "%s/backups.jsonl", conf);
    put(p, avant.s, avant.len);
    size_t saute = avant.len;
    ge_ds_free(&avant);
    /* Audit ST-14 : « .part » des 10 prochaines secondes posés comme liens vers « victime ». */
    if (piege) {
        snprintf(p, sizeof p, "%s/victime", BASE);
        put(p, "V", 1);
        ge_ds sl = {0};
        st_backup_slug(&sl, station);
        time_t t0 = time(nullptr);
        for (time_t s = 0; s < 10; s++) {
            time_t t = t0 + s;
            struct tm tm;
            char d[32];
            gmtime_r(&t, &tm);
            strftime(d, sizeof d, "%Y%m%dT%H%M%SZ", &tm);
            snprintf(p, sizeof p, "%s/%s%s-%s-%s%s.part", dir, ST_BACKUP_PREFIX, sl.s ? sl.s : "", BK_ID, d,
                     ST_BACKUP_EXT);
            if (symlink("../victime", p) != 0) {
                ge_ds_free(&sl);
                return false;
            }
        }
        ge_ds_free(&sl);
    }
    if (with_remote) {
        snprintf(p, sizeof p, "%s/depot/chemin", rc);
        mkdir_p(p);
        for (uint64_t k = 0; k < no; k++) {
            snprintf(p, sizeof p, "%s/depot/chemin/%s", rc, olds[k]);
            put(p, "x", 1);
        }
    }
    snprintf(p, sizeof p, "%s/ctl", rc);
    put(p, ctl, cn);
    st_backup_config cfg = {.dir = with_dir ? dir : nullptr,
                            .remote = with_remote ? (char *)remote : nullptr,
                            .recipients = recips,
                            .n_recipients = (size_t)nr,
                            .every_h = 24,
                            .keep = keep};
    setenv("STATION_RCLONE", rclone, 1);
    setenv("FAUX_RCLONE_DIR", rc, 1);
    struct event_base *b = event_base_new();
    run_ctx c = {.b = b};
    st_bk_run *r = st_backup_run_once(b, &cfg, station, conf, conf, nullptr, 0, run_done, &c);
    if (r) event_base_dispatch(b);
    event_base_free(b);
    unsetenv("STATION_RCLONE");
    unsetenv("FAUX_RCLONE_DIR");
    if (!c.done) return false;
    C_CHECK(!c.st.file || strstr(c.st.file, "-" BK_ID "-"), "sauvegarde : identifiant dans le nom de l'archive");
    snprintf(p, sizeof p, "%s/rclone.log", rc);
    size_t nd = compte(p, "deletefile ");
    char attendu[256];
    snprintf(attendu, sizeof attendu,
            "purge du dépôt impossible (%zu ancienne(s) archive(s) gardée(s)) : rclone deletefile : "
             "suppression impossible", nd);
    const char *purge = !c.st.remote ? nullptr
                        : memmem(ctl, cn, "faillsf", 7)
                                ? "purge du dépôt impossible : rclone lsf : lsf impossible"
                        : memmem(ctl, cn, "faildelete", 10) && nd ? attendu
                                                                  : nullptr;
    ge_ds l = {0};
    st_bk_status_line(&l, &c.st);
    avis_purge(&l, purge);
    ligne(out, l.s, l.len);
    ge_ds_free(&l);
    st_bk_status_free(&c.st);
    /* journal */
    snprintf(p, sizeof p, "%s/backups.jsonl", conf);
    FILE *f = fopen(p, "rb");
    ge_ds j = {0};
    char buf[65536];
    size_t m;
    while (f && (m = fread(buf, 1, sizeof buf, f)) > 0) ge_ds_catn(&j, buf, m);
    if (f) fclose(f);
    size_t nl = 0;
    for (size_t k = saute; k < j.len; k++) nl += j.s[k] == '\n';
    sb_u(out, nl);
    for (size_t a = saute, k = saute; k < j.len; k++)
        if (j.s[k] == '\n') {
            ge_ds un = {0};
            ge_ds_catn(&un, j.s + a, k - a);
            avis_purge(&un, purge);
            ligne(out, un.s, un.len);
            ge_ds_free(&un);
            a = k + 1;
        }
    ge_ds_free(&j);
    noms(out, dir);
    snprintf(p, sizeof p, "%s/depot/chemin", rc);
    noms(out, p);
    snprintf(p, sizeof p, "%s/sauvegardes-envoi", conf);
    noms(out, p);
    snprintf(p, sizeof p, "%s/rclone.log", rc);
    f = fopen(p, "rb");
    ge_ds lg = {0}, lm = {0}, lf = {0}, li = {0};
    ge_ds_catn(&lg, "", 0);
    while (f && (m = fread(buf, 1, sizeof buf, f)) > 0) ge_ds_catn(&lg, buf, m);
    if (f) fclose(f);
    sans_id(&li, lg.s, lg.len);
    masque(&lm, li.s ? li.s : "", li.len);
    ge_ds_free(&li);
    masque_nom(&lf, lm.s ? lm.s : "", lm.len);
    sb_x(out, lf.s ? lf.s : "", lf.len);
    ge_ds_free(&lg);
    ge_ds_free(&lm);
    ge_ds_free(&lf);
    snprintf(p, sizeof p, "%s/victime", BASE);
    f = fopen(p, "rb");
    ge_ds v = {0};
    ge_ds_catn(&v, "", 0);
    while (f && (m = fread(buf, 1, sizeof buf, f)) > 0) ge_ds_catn(&v, buf, m);
    if (f) fclose(f);
    sb_x(out, v.s, v.len);
    ge_ds_free(&v);
    rm_rf(BASE);
    return true;
}

const handler_t BACKUP_HANDLERS[] = {
    {"sd_bk_slug", h_slug},     {"sd_bk_ours", h_ours}, {"sd_bk_recipients", h_recipients},
    {"sd_bk_archive", h_archive}, {"sd_bk_run", h_run},   {nullptr, nullptr},
};
