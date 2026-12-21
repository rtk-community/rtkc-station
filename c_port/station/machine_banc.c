// SPDX-License-Identifier: AGPL-3.0-or-later
/* Machine fictive des bancs figés de la Station (sortie du Rust, étape 4 :
 * c_port/docs/station-sortie-du-rust.md). Chargée par LD_PRELOAD (station/gel.mk), aux deux temps
 * (geler avec la Station Rust, gel avec la Station C) et aux deux places, jamais en service.
 *
 * Côte à côte, les deux Stations lisaient la même machine au même instant ; figées, leurs réponses
 * changeraient avec la machine du banc. Deux lectures font naître des alertes et changent donc la
 * forme des réponses (alertes, table SNMP, rapports au hub) : elles rendent ici une valeur fixe.
 *   - statvfs, statvfs64 : le vrai appel (erreurs comprises), puis un disque de 32 Gio rempli à
 *     moitié (aucune alerte « disque plein », quel que soit le remplissage de la machine) ;
 *   - adjtimex : horloge du noyau « non synchronisée » (alerte « horloge » toujours présente,
 *     machine du banc avec ou sans NTP), en lecture seule comme les deux Stations ;
 *   - /proc/loadavg (open, open64, openat, openat64 sur ce chemin exact) : charge fixe et basse
 *     (aucune alerte « charge » : la surveillance en lève une au-dessus de deux fois le nombre de
 *     processeurs sur 5 min, ce qui arrivait sur une machine de développement chargée par d'autres
 *     travaux, et ajoutait une ligne au journal de la station dans le banc du diagnostic). Les
 *     valeurs de charge sont masquées par les bancs comme avant ; seule l'alerte disparaît.
 * Les autres valeurs de la machine (nom, noyau, nombre de cœurs, charge…) sont masquées par
 * tools/banc_gel.py et déclarées dans station/ecarts_c.json. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/timex.h>
#include <unistd.h>

enum { BLOC = 4096 };
static const unsigned long long BLOCS = 32ULL * 1024 * 1024 * 1024 / BLOC;

static void *suivant(const char *nom)
{
    return dlsym(RTLD_NEXT, nom);
}

static void disque(struct statvfs *s)
{
    s->f_bsize = BLOC;
    s->f_frsize = BLOC;
    s->f_blocks = BLOCS;
    s->f_bfree = BLOCS / 2;
    s->f_bavail = BLOCS / 2;
}

int statvfs(const char *restrict chemin, struct statvfs *restrict s)
{
    int (*f)(const char *, struct statvfs *) = nullptr;
    void *p = suivant("statvfs");
    if (!p) return -1;
    memcpy(&f, &p, sizeof f);
    int r = f(chemin, s);
    if (r == 0) disque(s);
    return r;
}

int statvfs64(const char *restrict chemin, struct statvfs64 *restrict s)
{
    int (*f)(const char *, struct statvfs64 *) = nullptr;
    void *p = suivant("statvfs64");
    if (!p) return -1;
    memcpy(&f, &p, sizeof f);
    int r = f(chemin, s);
    if (r == 0) {
        s->f_bsize = BLOC;
        s->f_frsize = BLOC;
        s->f_blocks = BLOCS;
        s->f_bfree = BLOCS / 2;
        s->f_bavail = BLOCS / 2;
    }
    return r;
}

int adjtimex(struct timex *t)
{
    if (t->modes != 0) {
        int (*f)(struct timex *) = nullptr;
        void *p = suivant("adjtimex");
        if (!p) return -1;
        memcpy(&f, &p, sizeof f);
        return f(t);
    }
    memset(t, 0, sizeof *t);
    t->status = STA_UNSYNC;
    return TIME_ERROR;
}

/* Charge fixe : 0,25 sur 1, 5 et 15 min (bien sous le seuil des alertes, quel que soit le nombre
 * de processeurs). Un fichier en mémoire, relu du début comme /proc/loadavg. */
static const char CHARGE[] = "0.25 0.25 0.25 1/100 4242\n";

static bool est_charge(const char *chemin)
{
    return chemin && strcmp(chemin, "/proc/loadavg") == 0;
}

static int fausse_charge(int drapeaux)
{
    int fd = memfd_create("loadavg", (drapeaux & O_CLOEXEC) ? MFD_CLOEXEC : 0U);
    if (fd < 0) return -1;
    size_t n = sizeof CHARGE - 1;
    if (write(fd, CHARGE, n) != (ssize_t)n || lseek(fd, 0, SEEK_SET) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static mode_t mode_de(int drapeaux, va_list *ap)
{
    /* Comme __OPEN_NEEDS_MODE de la glibc : le mode n'est passé qu'avec O_CREAT ou O_TMPFILE. */
    return ((drapeaux & O_CREAT) || (drapeaux & __O_TMPFILE) == __O_TMPFILE) ? (mode_t)va_arg(*ap, int) : 0;
}

#define VRAI_OPEN(nom, ...)                                                                         \
    do {                                                                                           \
        void *p = suivant(nom);                                                                    \
        if (!p) return -1;                                                                         \
        memcpy(&f, &p, sizeof f);                                                                  \
        return f(__VA_ARGS__);                                                                     \
    } while (0)

int open(const char *chemin, int drapeaux, ...)
{
    va_list ap;
    va_start(ap, drapeaux);
    mode_t m = mode_de(drapeaux, &ap);
    va_end(ap);
    if (est_charge(chemin)) return fausse_charge(drapeaux);
    int (*f)(const char *, int, ...) = nullptr;
    VRAI_OPEN("open", chemin, drapeaux, m);
}

int open64(const char *chemin, int drapeaux, ...)
{
    va_list ap;
    va_start(ap, drapeaux);
    mode_t m = mode_de(drapeaux, &ap);
    va_end(ap);
    if (est_charge(chemin)) return fausse_charge(drapeaux);
    int (*f)(const char *, int, ...) = nullptr;
    VRAI_OPEN("open64", chemin, drapeaux, m);
}

int openat(int dir, const char *chemin, int drapeaux, ...)
{
    va_list ap;
    va_start(ap, drapeaux);
    mode_t m = mode_de(drapeaux, &ap);
    va_end(ap);
    if (est_charge(chemin)) return fausse_charge(drapeaux);
    int (*f)(int, const char *, int, ...) = nullptr;
    VRAI_OPEN("openat", dir, chemin, drapeaux, m);
}

int openat64(int dir, const char *chemin, int drapeaux, ...)
{
    va_list ap;
    va_start(ap, drapeaux);
    mode_t m = mode_de(drapeaux, &ap);
    va_end(ap);
    if (est_charge(chemin)) return fausse_charge(drapeaux);
    int (*f)(int, const char *, int, ...) = nullptr;
    VRAI_OPEN("openat64", dir, chemin, drapeaux, m);
}
