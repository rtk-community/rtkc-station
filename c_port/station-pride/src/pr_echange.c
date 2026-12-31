/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Côté Station : dépôt d'une demande et relecture de la réponse, puis la commande. La Station et le calcul
 * n'ont pas le même compte : ils n'échangent que par ces deux dossiers. */
#define _GNU_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "station/st_pride.h"
#include "../../station/src/st_util.h"

bool st_pride_installe(const char *moteur)
{
    char p[PATH_MAX];
    return (size_t)snprintf(p, sizeof p, "%s/bin/pdp3", moteur) < sizeof p && access(p, F_OK) == 0;
}

static void vider(int racine, const char *nom)
{
    int d = openat(racine, nom, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d >= 0) {
        for (int i = 0; i < ST_PRIDE_F_N; i++) (void)unlinkat(d, st_pride_fichier_nom((st_pride_fichier)i), 0);
        (void)unlinkat(d, "demande.json", 0);
        (void)unlinkat(d, "arret", 0);
        close(d);
    }
    (void)unlinkat(racine, nom, d >= 0 ? AT_REMOVEDIR : 0);
}

/* Fichier lisible par le compte du calcul, quel que soit le masque du service ; le dossier de la Station, lui,
 * reste fermé aux autres comptes. */
static st_pride_err poser(int dir, const char *nom, int de, const char *t, size_t n)
{
    int fd = openat(dir, nom, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return errno == ENOSPC || errno == EDQUOT ? ST_PRIDE_DISQUE : ST_PRIDE_PANNE;
    bool ok = fchmod(fd, 0644) == 0;
    static char tampon[65536];
    int e = 0;
    while (ok) {
        ssize_t k = de >= 0 ? read(de, tampon, sizeof tampon) : (ssize_t)n;
        if (k <= 0) {
            ok = k == 0;
            break;
        }
        ok = write(fd, de >= 0 ? tampon : t, (size_t)k) == k;
        if (!ok) e = errno;
        if (de < 0) break;
    }
    if (close(fd) != 0) {
        ok = false;
        e = errno;
    }
    return ok ? ST_PRIDE_OK : e == ENOSPC || e == EDQUOT ? ST_PRIDE_DISQUE : ST_PRIDE_PANNE;
}

st_pride_err st_pride_deposer(const char *echange, const st_pride_demande *d, const char *const sources[ST_PRIDE_F_N])
{
    ge_ds t = {0};
    if (!st_pride_demande_ecrire(d, &t)) {
        ge_ds_free(&t);
        return ST_PRIDE_DEMANDE;
    }
    st_pride_err err = ST_PRIDE_OK;
    int r = open(echange, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC), n = -1;
    if (r >= 0) {
        vider(r, "nouvelle");
        if (mkdirat(r, "nouvelle", 0755) == 0) n = openat(r, "nouvelle", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    }
    if (n < 0 || fchmod(n, 0755) != 0) err = ST_PRIDE_PANNE;
    for (int i = 0; i < ST_PRIDE_F_N && !err; i++) {
        if (!sources[i]) {
            if (i != ST_PRIDE_F_MAREE) err = ST_PRIDE_PRODUIT_ABSENT;
            continue;
        }
        int de = open(sources[i], O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        struct stat s;
        if (de < 0) err = errno == ENOENT ? ST_PRIDE_PRODUIT_ABSENT : ST_PRIDE_PANNE;
        else if (fstat(de, &s) != 0 || !S_ISREG(s.st_mode)) err = ST_PRIDE_PRODUIT;
        else err = poser(n, st_pride_fichier_nom((st_pride_fichier)i), de, nullptr, 0);
        if (de >= 0) close(de);
    }
    if (!err) err = poser(n, "demande.json", -1, t.s, t.len);
    if (n >= 0) close(n);
    if (!err) {
        /* Une demande n'est jamais vue à moitié : le calcul tient le dossier qu'il a ouvert. */
        vider(r, "demande");
        if (renameat(r, "nouvelle", r, "demande") != 0) err = ST_PRIDE_PANNE;
    } else if (r >= 0) {
        vider(r, "nouvelle");
    }
    if (!err) {
        (void)unlinkat(r, "depart", 0);
        err = poser(r, "depart", -1, "1\n", 2);
    }
    if (r >= 0) close(r);
    ge_ds_free(&t);
    return err;
}

bool st_pride_arreter(const char *echange)
{
    char p[PATH_MAX];
    if ((size_t)snprintf(p, sizeof p, "%s/demande", echange) >= sizeof p) return false;
    int d = open(p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0) return false;
    struct stat s;
    st_pride_err err = fstatat(d, "arret", &s, AT_SYMLINK_NOFOLLOW) == 0 ? ST_PRIDE_OK : poser(d, "arret", -1, "1\n", 2);
    close(d);
    return err == ST_PRIDE_OK;
}

static bool champ(const sj *o, const char *k, char *out, size_t cap)
{
    const char *p;
    size_t n;
    if (!sj_as_str(sj_get(o, k), &p, &n) || !n || n >= cap || memchr(p, 0, n)) return false;
    memcpy(out, p, n);
    out[n] = '\0';
    return true;
}

static bool vaut(const sj *o, const char *k, const char *v)
{
    char t[32];
    return champ(o, k, t, sizeof t) && strcmp(t, v) == 0;
}

bool st_pride_second_lire(const char *t, size_t n, st_pride_second *s)
{
    *s = (st_pride_second){.err = ST_PRIDE_PANNE};
    if (!t || n > 16384) return false;
    sj *o = sj_parse(t, n);
    char code[32], jour[11];
    uint64_t v;
    bool ok = o && sj_as_u64(sj_get(o, "version"), &v) && v == 1 && champ(o, "code", code, sizeof code);
    if (ok) {
        int e = 0;
        while (e < ST_PRIDE_N && strcmp(code, st_pride_code((st_pride_err)e)) != 0) e++;
        ok = e < ST_PRIDE_N;
        s->err = ok ? (st_pride_err)e : ST_PRIDE_PANNE;
        /* Une demande illisible n'a pas d'identifiant à rendre. */
        if (ok && !champ(o, "id", s->id, sizeof s->id)) ok = s->err == ST_PRIDE_DEMANDE;
    }
    if (ok && !s->err) {
        const sj *a = sj_get(o, "ecef_m");
        double r2 = 0;
        long mjd;
        ok = champ(o, "jour", jour, sizeof jour) && strlen(jour) == 10 && jour[4] == '-' && jour[7] == '-' &&
             strspn(jour, "0123456789") == 4 && strspn(jour + 5, "0123456789") == 2 && strspn(jour + 8, "0123456789") == 2 &&
             sscanf(jour, "%4d-%2u-%2u", &s->annee, &s->mois, &s->jour) == 3 &&
             st_pride_mjd(s->annee, s->mois, s->jour, &mjd) && champ(o, "antenne", s->antenne, sizeof s->antenne) &&
             sj_as_f64(sj_get(o, "hauteur_m"), &s->hauteur_m) && s->hauteur_m >= 0 && s->hauteur_m <= 20 &&
             sj_as_f64(sj_get(o, "debut_mjd"), &s->debut_mjd) && sj_as_f64(sj_get(o, "fin_mjd"), &s->fin_mjd) &&
             s->debut_mjd >= (double)mjd - 1e-6 && s->fin_mjd > s->debut_mjd && s->fin_mjd <= (double)mjd + 1 &&
             sj_as_bool(sj_get(o, "gps_seul"), &s->gps_seul) && sj_as_bool(sj_get(o, "sans_maree"), &s->sans_maree) &&
             sj_as_bool(sj_get(o, "sans_radome"), &s->sans_radome) && vaut(o, "point", "repere_sol") &&
             vaut(o, "repere", "ITRF2020") && a && a->kind == SJ_ARR && sj_len(a) == 3;
        for (size_t i = 0; ok && i < 3; i++) {
            ok = sj_as_f64(sj_at(a, i), &s->ecef_m[i]);
            r2 += s->ecef_m[i] * s->ecef_m[i];
        }
        ok = ok && r2 > 6.30e6 * 6.30e6 && r2 < 6.42e6 * 6.42e6;
    }
    sj_free(o);
    if (!ok) *s = (st_pride_second){.err = ST_PRIDE_PANNE};
    return ok;
}

st_pride_etat st_pride_relire(const char *sortie, const char *id, st_pride_second *s)
{
    *s = (st_pride_second){.err = ST_PRIDE_PANNE};
    int d = open(sortie, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0) return ST_PRIDE_ILLISIBLE;
    int fd = openat(d, "resultat.json", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    int e = errno;
    close(d);
    if (fd < 0) return e == ENOENT ? ST_PRIDE_ATTENTE : ST_PRIDE_ILLISIBLE;
    char t[16385];
    struct stat st;
    ssize_t n = -1;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) n = read(fd, t, sizeof t);
    close(fd);
    if (n <= 0 || (size_t)n == sizeof t || !st_pride_second_lire(t, (size_t)n, s)) return ST_PRIDE_ILLISIBLE;
    return strcmp(s->id, id) == 0 ? ST_PRIDE_FAIT : ST_PRIDE_ATTENTE;
}

/* ==== Commande ================================================================================== */
static int montrer(const st_pride_resultat *r)
{
    sj *o = st_pride_resultat_json(r);
    ge_ds t = {0};
    if (o) sj_write_pretty(&t, o);
    sj_free(o);
    if (t.s) puts(t.s);
    ge_ds_free(&t);
    if (r->err) fprintf(stderr, "%s : %s\n", st_pride_code(r->err), st_pride_texte(r->err, false));
    return r->err ? 1 : 0;
}

int st_pride_commande(int argc, char **argv)
{
    if ((argc == 3 || argc == 4) && strcmp(argv[0], "calculer") == 0) {
        static st_pride_resultat r;
        st_pride_calculer(argc == 4 ? argv[3] : ST_PRIDE_MOTEUR, argv[1], argv[2], &r);
        return montrer(&r);
    }
    if (argc == 2 && strcmp(argv[0], "lire") == 0) {
        size_t n;
        st_pride_pos p;
        char *t = st_read_small(argv[1], ST_PRIDE_POS_MAX, &n);
        bool ok = t && st_pride_pos_lire(t, n, &p);
        free(t);
        if (!ok) {
            fputs("fichier « pos_ » illisible\n", stderr);
            return 1;
        }
        printf("%s %s  %.5f %.5f %.5f  %s haut. %.4f m  GPS %u Galileo %u fixées  %lu mesures\n", p.station, p.mode, p.ecef_m[0],
               p.ecef_m[1], p.ecef_m[2], p.antenne, p.enh_m[2], p.fixees[ST_PRIDE_G], p.fixees[ST_PRIDE_E], p.mesures);
        return 0;
    }
    fputs("usage : rtkc-station --second-calcul calculer <demande> <sortie> [dossier de PRIDE]\n"
          "        rtkc-station --second-calcul lire <fichier pos_ de PRIDE>\n",
          stderr);
    return 2;
}
