/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Fichiers pour le contrôle par PRIDE (include/station/st_service.h) : processus à part, qui décompresse ce
 * que la Station a reçu. PRIDE relit et réécrit ensuite chaque fichier (station-pride). */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "gnss_engine/ge_crinex.h"
#include "station/st_json.h"
#include "station/st_pride.h"
#include "station/st_service.h"
#include "../../station/src/st_util.h"

#define TAILLE_MAX ((size_t)200 << 20) /* décompressé : la table d'antennes entière fait 62 Mo */

/* Le fichier entier, décompressé s'il est en gzip ; nul au-delà de TAILLE_MAX. */
static char *lire(int dir, const char *nom, size_t *n)
{
    int fd = openat(dir, nom, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        return nullptr;
    }
    gzFile z = gzdopen(fd, "rb");
    if (!z) {
        close(fd);
        return nullptr;
    }
    size_t cap = 1 << 20, k = 0;
    char *t = malloc(cap + 1);
    while (t) {
        if (k == cap) {
            char *p = cap < TAILLE_MAX ? realloc(t, cap * 2 + 1) : nullptr;
            if (!p) {
                free(t);
                t = nullptr;
                break;
            }
            t = p;
            cap *= 2;
        }
        int r = gzread(z, t + k, (unsigned)(cap - k));
        if (r < 0) {
            free(t);
            t = nullptr;
        } else if (r == 0) {
            break;
        } else {
            k += (size_t)r;
        }
    }
    int e = Z_OK;
    if (t) (void)gzerror(z, &e);
    if (gzclose(z) != Z_OK || (e != Z_OK && e != Z_STREAM_END)) {
        free(t);
        t = nullptr;
    }
    if (t) t[k] = '\0';
    *n = k;
    return t;
}

static bool ecrire(int dir, const char *nom, const char *t, size_t n)
{
    int fd = openat(dir, nom, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = true;
    for (size_t k = 0; ok && k < n;) {
        ssize_t w = write(fd, t + k, n - k);
        if (w > 0) k += (size_t)w;
        else ok = w < 0 && errno == EINTR;
    }
    return close(fd) == 0 && ok;
}

/* Première et dernière époque d'un RINEX 3 (jour julien modifié). */
static bool session(const char *t, double *debut, double *fin)
{
    bool vu = false;
    for (const char *l = t; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : nullptr) {
        int a, mo, j, h, mi;
        double s;
        long mjd;
        if (l[0] != '>' || sscanf(l + 1, "%d %d %d %d %d %lf", &a, &mo, &j, &h, &mi, &s) != 6) continue;
        if (mo < 1 || mo > 12 || j < 1 || j > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || !(s >= 0 && s < 61) ||
            !st_pride_mjd(a, (unsigned)mo, (unsigned)j, &mjd))
            continue;
        double v = (double)mjd + (h * 3600 + mi * 60 + s) / 86400.0;
        if (!vu || v < *debut) *debut = v;
        if (!vu || v > *fin) *fin = v;
        vu = true;
    }
    return vu && *fin > *debut;
}

/* « LEAP SECONDS » de l'en-tête de navigation ; 18 sans elle (valeur depuis 2017). */
static unsigned ecart_utc(const char *t)
{
    const char *fin = strstr(t, "END OF HEADER"), *p = strstr(t, "LEAP SECONDS");
    if (!p || !fin || p > fin) return 18;
    const char *l = p;
    while (l > t && l[-1] != '\n') l--;
    long v = strtol(l, nullptr, 10);
    return v >= 1 && v <= 60 ? (unsigned)v : 18;
}

bool st_second_preparer(const char *dossier, const char *const noms[ST_SECOND_N])
{
    static const st_pride_fichier QUOI[ST_SECOND_N] = {ST_PRIDE_F_MESURES, ST_PRIDE_F_EPHEMERIDES, ST_PRIDE_F_ORBITES,
                                                       ST_PRIDE_F_HORLOGES, ST_PRIDE_F_BIAIS, ST_PRIDE_F_ROTATION,
                                                       ST_PRIDE_F_ANTENNES};
    int d = open(dossier, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0) return false;
    int s = mkdirat(d, ST_SECOND_DOSSIER, 0700) == 0 ? openat(d, ST_SECOND_DOSSIER, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    double debut = 0, fin = 0;
    unsigned utc = 18;
    bool ok = s >= 0;
    for (size_t k = 0; ok && k < ST_SECOND_N; k++) {
        size_t n = 0;
        char *t = lire(d, noms[k], &n);
        ok = t != nullptr;
        if (ok && QUOI[k] == ST_PRIDE_F_MESURES && strstr(t, "CRINEX VERS") && strstr(t, "CRINEX VERS") < t + 100) {
            ge_string clair = {0};
            ge_crx_error e = {0};
            ok = ge_crx_decompress_limited(t, n, TAILLE_MAX, &clair, &e) == 0 && clair.s;
            ge_crx_error_free(&e);
            free(t);
            t = ok ? clair.s : nullptr;
            n = ok ? clair.len : 0;
            if (!ok) ge_string_free(&clair);
        }
        if (ok && QUOI[k] == ST_PRIDE_F_MESURES) ok = session(t, &debut, &fin);
        if (ok && QUOI[k] == ST_PRIDE_F_EPHEMERIDES) utc = ecart_utc(t);
        ok = ok && ecrire(s, st_pride_fichier_nom(QUOI[k]), t, n);
        free(t);
    }
    if (ok) {
        sj *o = sj_obj();
        ge_ds t = {0};
        ok = o && sj_set(o, "debut_mjd", sj_f64(debut)) && sj_set(o, "fin_mjd", sj_f64(fin)) && sj_set(o, "gps_utc_s", sj_u64(utc));
        if (ok) sj_write(&t, o);
        ok = ok && !t.oom && ecrire(s, ST_SECOND_SESSION, t.s, t.len);
        sj_free(o);
        ge_ds_free(&t);
    }
    if (s >= 0) close(s);
    close(d);
    return ok;
}

int st_second_commande(int argc, char **argv)
{
    if (argc != 1 + ST_SECOND_N) return 2;
    const char *noms[ST_SECOND_N];
    for (size_t k = 0; k < ST_SECOND_N; k++) {
        noms[k] = argv[1 + k];
        if (noms[k][0] == '.' || strchr(noms[k], '/')) return 2;
    }
    return st_second_preparer(argv[0], noms) ? 0 : 1;
}
