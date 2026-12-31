/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Extrait à 30 s d'une journée enregistrée (include/station/st_service.h) : processus à part, RINEX 3 ou 4 lu
 * ligne à ligne, écrit compressé. Une journée à 1 s pèse des centaines de mégaoctets ; son extrait quelques-uns.
 *
 * Les pertes de verrouillage (LLI) des époques écartées sont reportées sur la mesure gardée suivante du même
 * satellite : un saut de cycle ne se perd pas entre deux époques de 30 s. */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/xattr.h>
#include <zlib.h>

#include "station/st_service.h"
#include "../../station/src/st_rinex_compte.h"
#include "sp_crx.h"

#define LIGNE 2048                       /* 64 observations de 16 caractères et l'identifiant */
#define OBS_MAX 64
#define SATS 512
/* Plafond contre un fichier fabriqué pour épuiser la machine : une journée à 1 s, quatre constellations et
 * quatre fréquences, fait moins de 1 Gio en clair. */
#define CLAIR_MAX (4ull << 30)

typedef struct {
    char id[3];
    unsigned char lli[OBS_MAX];
} satellite;

typedef struct {
    gzFile de, vers;
    sp_crx *crx;              /* Hatanaka, sinon nul */
    unsigned long long lu, max; /* octets clairs lus, et leur plafond */
    bool trop;
} flux;

/* Une ligne du fichier sans sa fin : 1 ; fin : 0 ; illisible, trop longue ou fichier trop gros : -1. */
static int ligne_fichier(void *ctx, char *l, size_t cap, size_t *n)
{
    flux *f = ctx;
    if (!gzgets(f->de, l, (int)cap)) {
        int e;
        (void)gzerror(f->de, &e);
        return e != Z_OK && e != Z_STREAM_END ? -1 : 0;
    }
    size_t k = strlen(l);
    if (k && l[k - 1] != '\n' && !gzeof(f->de)) return -1;
    f->lu += k;
    if (f->lu > f->max) {
        f->trop = true;
        return -1;
    }
    while (k && (l[k - 1] == '\n' || l[k - 1] == '\r')) k--;
    l[k] = '\0';
    *n = k;
    return 1;
}

/* La ligne RINEX suivante ; faux : fin ou erreur. */
static bool lire(flux *f, char *l, size_t *n, bool *erreur)
{
    char grande[SP_CRX_LIGNE];
    int r = f->crx ? sp_crx_ligne(f->crx, grande, sizeof grande, n) : ligne_fichier(f, grande, sizeof grande, n);
    if (r == 1 && *n < LIGNE) {
        memcpy(l, grande, *n + 1);
        return true;
    }
    *erreur = r != 0;
    return false;
}

static bool ecrire(flux *f, const char *l, size_t n)
{
    return (!n || gzwrite(f->vers, l, (unsigned)n) == (int)n) && gzputc(f->vers, '\n') == '\n';
}

static satellite *chercher(satellite *t, size_t *n, const char *id)
{
    for (size_t k = 0; k < *n; k++)
        if (!memcmp(t[k].id, id, 3)) return &t[k];
    if (*n == SATS) return nullptr;
    satellite *s = &t[(*n)++];
    *s = (satellite){0};
    memcpy(s->id, id, 3);
    return s;
}

static bool epoques(flux *f, satellite *sats)
{
    char l[LIGNE];
    size_t n, n_sats = 0;
    bool erreur = false, entete = true;
    while (lire(f, l, &n, &erreur)) {
        if (entete) {
            if (n > 60 && !strncmp(l + 60, "INTERVAL", 8)) n = (size_t)snprintf(l, sizeof l, "%10.3f%50sINTERVAL", 30.0, "");
            if (!ecrire(f, l, n)) return false;
            if (n > 60 && !strncmp(l + 60, "END OF HEADER", 13)) entete = false;
            continue;
        }
        if (l[0] != '>') return false;
        int a, mo, j, h, mi, drapeau;
        double s;
        unsigned nb;
        if (sscanf(l + 1, "%d %d %d %d %d %lf %d %u", &a, &mo, &j, &h, &mi, &s, &drapeau, &nb) != 8 || nb > 999 || !(s >= 0 && s < 61)) {
            /* Événement sans date : drapeau et nombre de lignes seuls. */
            if (sscanf(l + 1, " %d %u", &drapeau, &nb) != 2 || drapeau < 2 || nb > 999) return false;
            s = 0;
        }
        if (drapeau > 1) {
            /* Événements (nouvel en-tête, repère) : toujours gardés ; les sauts signalés à part (6) non. */
            bool garde = drapeau != 6;
            if (garde && !ecrire(f, l, n)) return false;
            for (unsigned k = 0; k < nb; k++)
                if (!lire(f, l, &n, &erreur) || (garde && !ecrire(f, l, n))) return false;
            continue;
        }
        double r = fmod(s, 30.0);
        bool garde = r < 0.05 || r > 29.95;
        if (garde && !ecrire(f, l, n)) return false;
        for (unsigned k = 0; k < nb; k++) {
            if (!lire(f, l, &n, &erreur) || n < 3) return false;
            satellite *sat = chercher(sats, &n_sats, l);
            if (!sat) return false;
            for (size_t o = 0; o < OBS_MAX && 3 + 16 * o + 14 < LIGNE - 1; o++) {
                size_t p = 3 + 16 * o;
                if (p >= n) break;
                bool mesure = strspn(l + p, " ") < 14;
                unsigned lli = p + 14 < n && l[p + 14] >= '0' && l[p + 14] <= '7' ? (unsigned)(l[p + 14] - '0') : 0;
                if (!garde) {
                    sat->lli[o] |= (unsigned char)(lli & 1);
                } else if (mesure && sat->lli[o]) {
                    while (n <= p + 14) l[n++] = ' ';
                    l[n] = '\0';
                    l[p + 14] = (char)('0' + (lli | sat->lli[o]));
                    sat->lli[o] = 0;
                }
            }
            if (garde && !ecrire(f, l, n)) return false;
        }
    }
    return !erreur && !entete;
}

st_extrait_issue st_extrait_faire(const char *source, const char *vers, unsigned long long max)
{
    size_t nv = strlen(vers);
    char *tmp = malloc(nv + 5);
    if (!tmp) return ST_EXTRAIT_RATE;
    memcpy(tmp, vers, nv);
    memcpy(tmp + nv, ".tmp", 5);
    int a = open(source, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (a < 0 || fstat(a, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (a >= 0) close(a);
        free(tmp);
        return ST_EXTRAIT_RATE;
    }
    (void)unlink(tmp);
    int b = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    flux f = {.de = gzdopen(a, "rb"), .vers = b >= 0 ? gzdopen(b, "wb6") : nullptr, .max = max ? max : CLAIR_MAX};
    if (!f.de) close(a);
    if (b >= 0 && !f.vers) close(b);
    satellite *sats = malloc(SATS * sizeof *sats);
    bool ok = f.de && f.vers && sats;
    if (ok) {
        char tete[96];
        int k = gzread(f.de, tete, sizeof tete);
        ok = k > 0 && gzrewind(f.de) == 0;
        if (ok && k >= 72 && !memcmp(tete + 60, "CRINEX VERS", 11)) ok = (f.crx = sp_crx_new(ligne_fichier, &f)) != nullptr;
    }
    ok = ok && epoques(&f, sats);
    if (f.vers) ok = gzclose(f.vers) == Z_OK && ok;
    if (f.de) (void)gzclose(f.de);
    /* La marque « base voisine » suit l'extrait. */
    char v;
    if (ok && getxattr(source, ST_RINEX_VOISINE, &v, 1) == 1) ok = setxattr(tmp, ST_RINEX_VOISINE, "1", 1, 0) == 0;
    ok = ok && rename(tmp, vers) == 0;
    if (!ok) (void)unlink(tmp);
    sp_crx_free(f.crx);
    free(sats);
    free(tmp);
    return ok ? ST_EXTRAIT_FAIT : f.trop ? ST_EXTRAIT_TROP_GROS : ST_EXTRAIT_RATE;
}

int st_extrait_commande(const char *source, const char *vers, unsigned long long max)
{
    /* Après la diffusion. */
    if (nice(19) == -1) errno = 0; /* refusée : on continue */
    return (int)st_extrait_faire(source, vers, max);
}
