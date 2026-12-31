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

#include "gnss_engine/ge_crinex.h"
#include "station/st_service.h"
#include "../../station/src/st_rinex_compte.h"

#define LIGNE 2048                       /* 64 observations de 16 caractères et l'identifiant */
#define OBS_MAX 64
#define SATS 512
#define HATANAKA_MAX ((size_t)192 << 20) /* un fichier Hatanaka se décompresse d'un bloc */

typedef struct {
    char id[3];
    unsigned char lli[OBS_MAX];
} satellite;

typedef struct {
    gzFile de, vers;
    const char *texte; /* Hatanaka décompressé, sinon nul */
    size_t reste;
} flux;

/* Une ligne sans sa fin ; faux : fin ou ligne trop longue. */
static bool lire(flux *f, char *l, size_t *n, bool *erreur)
{
    if (f->texte) {
        if (!f->reste) return false;
        const char *fin = memchr(f->texte, '\n', f->reste);
        size_t k = fin ? (size_t)(fin - f->texte) : f->reste;
        if (k >= LIGNE) {
            *erreur = true;
            return false;
        }
        memcpy(l, f->texte, k);
        f->texte += k + (fin != nullptr);
        f->reste -= k + (fin != nullptr);
        while (k && l[k - 1] == '\r') k--;
        l[k] = '\0';
        *n = k;
        return true;
    }
    if (!gzgets(f->de, l, LIGNE)) {
        int e;
        (void)gzerror(f->de, &e);
        *erreur = e != Z_OK && e != Z_STREAM_END;
        return false;
    }
    size_t k = strlen(l);
    if (k && l[k - 1] != '\n' && !gzeof(f->de)) {
        *erreur = true;
        return false;
    }
    while (k && (l[k - 1] == '\n' || l[k - 1] == '\r')) k--;
    l[k] = '\0';
    *n = k;
    return true;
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

/* Fichier Hatanaka : entier en mémoire, borné. */
static char *hatanaka(gzFile de, const char *debut, size_t deja, size_t *n)
{
    size_t cap = 1 << 20, k = deja;
    char *t = malloc(cap);
    if (t) memcpy(t, debut, deja);
    while (t) {
        if (k == cap) {
            char *p = cap < HATANAKA_MAX ? realloc(t, cap * 2) : nullptr;
            if (!p) {
                free(t);
                return nullptr;
            }
            t = p;
            cap *= 2;
        }
        int r = gzread(de, t + k, (unsigned)(cap - k));
        if (r < 0) {
            free(t);
            return nullptr;
        }
        if (!r) break;
        k += (size_t)r;
    }
    if (!t) return nullptr;
    ge_string clair = {0};
    ge_crx_error e = {0};
    bool ok = ge_crx_decompress_limited(t, k, HATANAKA_MAX, &clair, &e) == 0 && clair.s;
    ge_crx_error_free(&e);
    free(t);
    if (!ok) {
        ge_string_free(&clair);
        return nullptr;
    }
    *n = clair.len;
    return clair.s;
}

bool st_extrait_faire(const char *source, const char *vers)
{
    size_t nv = strlen(vers);
    char *tmp = malloc(nv + 5);
    if (!tmp) return false;
    memcpy(tmp, vers, nv);
    memcpy(tmp + nv, ".tmp", 5);
    int a = open(source, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (a < 0 || fstat(a, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (a >= 0) close(a);
        free(tmp);
        return false;
    }
    (void)unlink(tmp);
    int b = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    flux f = {.de = gzdopen(a, "rb"), .vers = b >= 0 ? gzdopen(b, "wb6") : nullptr};
    if (!f.de) close(a);
    if (b >= 0 && !f.vers) close(b);
    satellite *sats = malloc(SATS * sizeof *sats);
    char *clair = nullptr;
    bool ok = f.de && f.vers && sats;
    if (ok) {
        char tete[96];
        int k = gzread(f.de, tete, sizeof tete);
        ok = k > 0;
        if (ok && k >= 72 && !memcmp(tete + 60, "CRINEX VERS", 11)) {
            size_t n = 0;
            clair = hatanaka(f.de, tete, (size_t)k, &n);
            ok = clair != nullptr;
            f.texte = clair;
            f.reste = n;
        } else if (ok) {
            ok = gzrewind(f.de) == 0;
        }
    }
    ok = ok && epoques(&f, sats);
    if (f.vers) ok = gzclose(f.vers) == Z_OK && ok;
    if (f.de) (void)gzclose(f.de);
    /* La marque « base voisine » suit l'extrait. */
    char v;
    if (ok && getxattr(source, ST_RINEX_VOISINE, &v, 1) == 1) ok = setxattr(tmp, ST_RINEX_VOISINE, "1", 1, 0) == 0;
    ok = ok && rename(tmp, vers) == 0;
    if (!ok) (void)unlink(tmp);
    free(clair);
    free(sats);
    free(tmp);
    return ok;
}

int st_extrait_commande(const char *source, const char *vers)
{
    /* Après la diffusion. */
    if (nice(19) == -1) errno = 0; /* refusée : on continue */
    return st_extrait_faire(source, vers) ? 0 : 1;
}
