/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Essais des limites du calcul et de la préparation des fichiers (include/station/st_calcul.h), sur
 * des fichiers fabriqués. Le premier dossier reçoit les fichiers, le second n'a presque pas de place ;
 * position.mk les monte en mémoire, ils disparaissent avec le programme. */
#define _DEFAULT_SOURCE 1
#include <fcntl.h>
#include <sys/statvfs.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <zlib.h>

#include "station/st_mouvement.h"
#include "../src/sp_reserve.h"
#include "gnss_codec/gc_common.h"
#include "gnss_engine/ge_crinex.h"
#include "gnss_engine/ge_products.h"
#include "station/st_calcul.h"
#include "position_fichiers.h"

static int echecs, essais;
#define VERIFIE(c)                                                                                 \
    do {                                                                                           \
        essais++;                                                                                  \
        if (!(c)) {                                                                                \
            echecs++;                                                                              \
            fprintf(stderr, "%s:%d : échec : %s\n", __FILE__, __LINE__, #c);                       \
        }                                                                                          \
    } while (0)
#define ATTENDU(e, v)                                                                                        \
    do {                                                                                                     \
        st_prep_err r_ = (e);                                                                                \
        essais++;                                                                                            \
        if (r_ != (v)) {                                                                                     \
            echecs++;                                                                                        \
            fprintf(stderr, "%s:%d : échec : %s : %s au lieu de %s\n", __FILE__, __LINE__, #e,               \
                    st_prep_code(r_), st_prep_code(v));                                                      \
        }                                                                                                    \
    } while (0)

/* Mémoire bornée : ni sous AddressSanitizer (il réserve des téraoctets), ni sous valgrind. */
#if defined(__SANITIZE_ADDRESS__)
#define ASSAINI 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ASSAINI 1
#endif
#endif
#ifndef ASSAINI
#define ASSAINI 0
#endif
static bool memoire_bornable(void) { return !ASSAINI && !getenv("ST_ESSAI_VALGRIND"); }

static char g_dir[256];
static int64_t g_jour;

/* Chemin dans le dossier d'essai ; quatre valables à la fois. */
static const char *ch(const char *nom)
{
    static char b[4][400];
    static unsigned k;
    k = (k + 1) % 4;
    snprintf(b[k], sizeof b[k], "%s/%s", g_dir, nom);
    return b[k];
}

static void poser(const char *nom, const char *p, size_t n)
{
    FILE *f = fopen(ch(nom), "wb");
    if (!f || (n && fwrite(p, 1, n, f) != n) || fclose(f) != 0) {
        perror(nom);
        exit(2);
    }
}

static void poser_ds(const char *nom, ge_ds *d)
{
    if (d->oom) exit(2);
    poser(nom, d->s ? d->s : "", d->len);
    ge_ds_free(d);
}

/* Ajoute un membre gzip à `out`. */
static void gz(ge_ds *out, const char *p, size_t n)
{
    z_stream z = {0};
    unsigned char b[65536];
    if (deflateInit2(&z, 6, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) exit(2);
    z.next_in = (Bytef *)(uintptr_t)p;
    z.avail_in = (uInt)n;
    int r;
    do {
        z.next_out = b;
        z.avail_out = sizeof b;
        r = deflate(&z, Z_FINISH);
        ge_ds_catn(out, (const char *)b, sizeof b - z.avail_out);
    } while (r == Z_OK);
    deflateEnd(&z);
    if (r != Z_STREAM_END || out->oom) exit(2);
}

static bool existe(const char *nom)
{
    struct stat s;
    return lstat(ch(nom), &s) == 0;
}

static char *lire(const char *nom, size_t *n)
{
    char *t = st_read_small(ch(nom), (size_t)256 << 20, n);
    if (!t) exit(2);
    return t;
}

static bool pareil(const char *nom, const char *p, size_t n)
{
    size_t m;
    char *t = lire(nom, &m);
    bool ok = m == n && memcmp(t, p, n) == 0;
    free(t);
    return ok;
}

static unsigned bits(uint64_t v)
{
    unsigned n = 0;
    for (; v; v &= v - 1) n++;
    return n;
}

/* ---- Limites --------------------------------------------------------------------------------- */
static void t_meminfo(void)
{
    uint64_t v = 0;
    static const char T[] = "MemTotal:         508000 kB\nMemFree:  1 kB\nMemAvailable:     262144 kB\nBuffers: 2 kB\n";
    VERIFIE(st_calc_meminfo(T, sizeof T - 1, &v) && v == ST_CALC_MEMOIRE_LIBRE);
    static const char *const MAUVAIS[] = {"", "MemFree: 3 kB\n", "MemAvailable:\n", "MemAvailable: 12\n", "MemAvailable: 12 MB\n",
                                          "MemAvailable: -1 kB\n", "MemAvailable: 99999999999999999999 kB\n",
                                          " MemAvailable: 12 kB\n"};
    for (size_t k = 0; k < sizeof MAUVAIS / sizeof *MAUVAIS; k++) VERIFIE(!st_calc_meminfo(MAUVAIS[k], strlen(MAUVAIS[k]), &v));
    VERIFIE(!st_calc_meminfo(nullptr, 0, &v));
    VERIFIE(st_calc_memoire_libre(&v) && v > 0);
}

/* Mémoire libre d'une machine fabriquée : /proc/meminfo dit 1000 kB. */
static uint64_t libre(const char *cgroup)
{
    uint64_t v = 1;
    char m[400], c[400], g[400];
    snprintf(m, sizeof m, "%s", ch("meminfo"));
    snprintf(c, sizeof c, "%s", ch("cgroup"));
    snprintf(g, sizeof g, "%s", ch("sys"));
    poser("cgroup", cgroup, strlen(cgroup));
    return st_calc_memoire_libre_de(m, c, g, &v) ? v : 1;
}

static void t_groupes(void)
{
    static const char T[] = "MemAvailable: 1000 kB\n";
    const uint64_t tout = 1000 * 1024;
    poser("meminfo", T, sizeof T - 1);
    static const char *const D[] = {"sys", "sys/a", "sys/a/b"};
    for (size_t k = 0; k < 3; k++)
        if (mkdir(ch(D[k]), 0700) != 0) exit(2);
#define GROUPE(f, t) poser("sys/" f, t, sizeof t - 1)
    /* Aucun groupe v2, ou groupe sans fichier. */
    VERIFIE(libre("4:memory:/a/b\n") == tout && libre("") == tout && libre("0::/a/b\n") == tout);
    VERIFIE(libre("0::/n/existe/pas\n") == tout);
    /* Sans limite ; limite plus grande que la mémoire libre ; plus petite ; atteinte ; dépassée. */
    GROUPE("a/b/memory.max", "max\n");
    GROUPE("a/b/memory.current", "5000\n");
    VERIFIE(libre("0::/a/b\n") == tout);
    GROUPE("a/b/memory.max", "99000000\n");
    VERIFIE(libre("0::/a/b\n") == tout);
    GROUPE("a/b/memory.max", "9000\n");
    VERIFIE(libre("0::/a/b\n") == 4000 && libre("4:memory:/\n0::/a/b\n") == 4000);
    GROUPE("a/b/memory.max", "5000\n");
    VERIFIE(libre("0::/a/b\n") == 0);
    GROUPE("a/b/memory.max", "4999\n");
    VERIFIE(libre("0::/a/b\n") == 0);
    VERIFIE(libre("0::/a\n") == tout);
    /* Cache inactif : pas compté comme pris ; plus grand que le total : rien n'est pris. */
    GROUPE("a/b/memory.max", "9000\n");
    GROUPE("a/b/memory.stat", "anon 9\nfile 4500\nactive_file 1\ninactive_file 2000\nslab 3\n");
    VERIFIE(libre("0::/a/b\n") == 6000);
    GROUPE("a/b/memory.max", "2500\n");
    VERIFIE(libre("0::/a/b\n") == 0);
    GROUPE("a/b/memory.max", "9000\n");
    GROUPE("a/b/memory.stat", "inactive_file 5001\n");
    VERIFIE(libre("0::/a/b\n") == 9000);
    /* Illisible : comme sans ce fichier. */
    static const char *const STAT[] = {"", "inactive_file\n", "inactive_file \n", "inactive_file x\n", "inactive_file -1\n",
                                       "inactive_file 1 2\n", "inactive_file 99999999999999999999999\n",
                                       "total_inactive_file 7\n", "inactive_file_autre 7\n", " inactive_file 7\n"};
    for (size_t k = 0; k < sizeof STAT / sizeof *STAT; k++) {
        poser("sys/a/b/memory.stat", STAT[k], strlen(STAT[k]));
        VERIFIE(libre("0::/a/b\n") == 4000);
    }
    /* Le parent, puis la racine, peuvent être plus serrés. */
    GROUPE("a/b/memory.max", "9000\n");
    GROUPE("a/memory.max", "7000\n");
    GROUPE("a/memory.current", "6000\n");
    VERIFIE(libre("0::/a/b\n") == 1000);
    GROUPE("memory.max", "700\n");
    GROUPE("memory.current", "600\n");
    VERIFIE(libre("0::/a/b\n") == 100 && libre("0::/\n") == 100);
    /* Groupe hors de vue : il reste la racine. */
    VERIFIE(libre("0::/../a/b\n") == 100 && libre("0::/n/existe/pas\n") == 100);
    /* Valeurs illisibles : ce groupe ne compte pas. */
    static const char *const MAUVAIS[] = {"", "\n", "-1\n", "+7\n", "12 kB\n", "1.5\n", "maximum\n", "99999999999999999999999\n", " 7\n"};
    for (size_t k = 0; k < sizeof MAUVAIS / sizeof *MAUVAIS; k++) {
        poser("sys/memory.current", MAUVAIS[k], strlen(MAUVAIS[k]));
        VERIFIE(libre("0::/a/b\n") == 1000);
        poser("sys/memory.current", "600", 3);
        poser("sys/memory.max", MAUVAIS[k], strlen(MAUVAIS[k]));
        VERIFIE(libre("0::/a/b\n") == 1000);
        poser("sys/memory.max", "700", 3);
    }
    /* Fichiers absents. */
    uint64_t v;
    char m[400], g[400];
    snprintf(m, sizeof m, "%s", ch("meminfo"));
    snprintf(g, sizeof g, "%s", ch("absent"));
    VERIFIE(st_calc_memoire_libre_de(m, g, g, &v) && v == tout);
    VERIFIE(!st_calc_memoire_libre_de(g, g, g, &v));
    char petit[4];
    VERIFIE(!st_calc_groupe_chemin("0::/abc\n", 8, petit, sizeof petit) && !st_calc_groupe_chemin(nullptr, 0, petit, sizeof petit));
    VERIFIE(st_calc_groupe_chemin("0::/ab\n", 7, petit, sizeof petit) && !strcmp(petit, "/ab"));
}

/* Les limites sont définitives : chacun de ces essais vit dans son processus. */
static int dans_un_fils(int (*f)(void))
{
    fflush(nullptr);
    pid_t p = fork();
    if (p == 0) _exit(f());
    int s = -1;
    while (p > 0 && waitpid(p, &s, 0) < 0 && errno == EINTR) {
    }
    return p > 0 && WIFEXITED(s) ? WEXITSTATUS(s) : -1;
}

static int f_limites(void)
{
    int avant = echecs;
    bool borne = memoire_bornable();
    unsigned m = ~0u;
    VERIFIE(st_calc_limites(borne ? ST_CALC_MEMOIRE : UINT64_MAX, &m));
    VERIFIE(m == 0);
    VERIFIE(getpriority(PRIO_PROCESS, 0) == 19);
    VERIFIE(syscall(SYS_sched_getscheduler, 0) == 5);
    VERIFIE(syscall(SYS_ioprio_get, 1, 0) == 3 << 13);
    char b[16] = {0};
    int fd = open("/proc/self/oom_score_adj", O_RDONLY | O_CLOEXEC);
    VERIFIE(fd >= 0 && read(fd, b, sizeof b - 1) > 0 && atoi(b) == 1000);
    if (fd >= 0) close(fd);
    struct rlimit r;
    VERIFIE(getrlimit(RLIMIT_CORE, &r) == 0 && r.rlim_max == 0);
    VERIFIE(getrlimit(RLIMIT_FSIZE, &r) == 0 && r.rlim_cur == ST_CALC_FICHIER && r.rlim_max == ST_CALC_FICHIER);
    /* Un fichier trop grand est une erreur, pas un arrêt du processus. */
    fd = open(ch("grand"), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    VERIFIE(fd >= 0 && ftruncate(fd, (off_t)ST_CALC_FICHIER + 1) != 0 && errno == EFBIG);
    if (fd >= 0) close(fd);
    unlink(ch("grand"));
    if (borne) {
        VERIFIE(getrlimit(RLIMIT_AS, &r) == 0 && r.rlim_cur == ST_CALC_MEMOIRE && r.rlim_max == ST_CALC_MEMOIRE);
        void *volatile p = malloc((size_t)ST_CALC_MEMOIRE + 1);
        VERIFIE(!p && errno == ENOMEM);
        free(p);
        /* Une limite dure ne se relève pas. */
        VERIFIE(st_calc_limites(2 * ST_CALC_MEMOIRE, nullptr));
        VERIFIE(getrlimit(RLIMIT_AS, &r) == 0 && r.rlim_cur == ST_CALC_MEMOIRE);
    }
    return echecs > avant;
}

/* Mémoire refusée : un code clair, aucun fichier laissé. */
static int f_sans_memoire(void)
{
    if (!st_calc_limites((uint64_t)1 << 20, nullptr)) return 1;
    st_prep_err r = st_prep_rinex(ch("memoire.crx"), ch("sans_memoire"), g_jour);
    return r == ST_PREP_MEMOIRE && !existe("sans_memoire") && !existe("sans_memoire.part") ? 0 : 1;
}

/* ---- Décompression et RINEX ------------------------------------------------------------------ */
static void t_rinex(void)
{
    ge_ds rnx = {0}, z = {0}, d = {0};
    pf_rinex(&rnx);
    ge_string crx = {0};
    ge_crx_error ce = {0};
    VERIFIE(ge_crx_compress(rnx.s, rnx.len, "essai", 5, "26-Dec-26 00:00", 15, &crx, &ce) == GC_OK);
    ge_crx_error_free(&ce);
    poser("mesures.rnx", rnx.s, rnx.len);
    poser("mesures.crx", crx.s, crx.len);
    gz(&z, crx.s, crx.len);
    poser("mesures.crx.gz", z.s, z.len);
    /* Même contenu, avec 8 Mio de lignes vides : plus que la mémoire laissée par f_sans_memoire. */
    ge_ds_catn(&d, crx.s, crx.len);
    while (d.len < (size_t)8 << 20) ge_ds_cat(&d, "&\n");
    poser_ds("memoire.crx", &d);
    ATTENDU(st_prep_rinex(ch("memoire.crx"), ch("r"), g_jour), ST_PREP_OK);
    VERIFIE(pareil("r", rnx.s, rnx.len));
    static const char *const FORMES[] = {"mesures.rnx", "mesures.crx", "mesures.crx.gz"};
    for (size_t k = 0; k < 3; k++) {
        ATTENDU(st_prep_rinex(ch(FORMES[k]), ch("r"), g_jour), ST_PREP_OK);
        VERIFIE(pareil("r", rnx.s, rnx.len));
        VERIFIE(!existe("r.part"));
    }
    struct stat s;
    VERIFIE(stat(ch("r"), &s) == 0 && (s.st_mode & 0777) == 0600);

    /* Deux membres gzip à la suite, coupés au milieu d'une ligne. */
    z.len = 0;
    gz(&z, rnx.s, 1234);
    gz(&z, rnx.s + 1234, rnx.len - 1234);
    poser("deux.gz", z.s, z.len);
    ATTENDU(st_prep_rinex(ch("deux.gz"), ch("r"), g_jour), ST_PREP_OK);
    VERIFIE(pareil("r", rnx.s, rnx.len));
    /* Jour des données précises : les époques d'un autre jour sont retirées avec leurs mesures, pas les
     * événements ; aucune époque ce jour-là : refusé. */
    {
        ge_ds x = {0}, attendu = {0};
        const char *corps = strstr(rnx.s, "> 2026");
        const size_t tete = (size_t)(corps - rnx.s);
        static const char EVENEMENT[] = ">                              4  1\nAUTRE                                                       MARKER NAME\n";
        ge_ds_catn(&x, rnx.s, tete);
        ge_ds_cat(&x, "> 2026 12 25 23 59 30.0000000  0  1\nG01  21999000.000  \n");
        ge_ds_cat(&x, EVENEMENT);
        ge_ds_cat(&x, "> 2026 12 26  0  0  0.0000000  0  4\nR01  200.00\nG12  210.00\nC01  230.00\nE02  220.00\n");
        ge_ds_cat(&x, corps);
        ge_ds_cat(&x, "> 2026 12 27  0  0  0.0000000  0  1\nG01  23000000.000  \n");
        ge_ds_catn(&attendu, rnx.s, tete);
        ge_ds_cat(&attendu, EVENEMENT);
        ge_ds_cat(&attendu, "> 2026 12 26  0  0  0.0000000  0  2\nG12  210.00\nE02  220.00\n");
        ge_ds_cat(&attendu, corps);
        poser_ds("bords.rnx", &x);
        ATTENDU(st_prep_rinex(ch("bords.rnx"), ch("r"), g_jour), ST_PREP_OK);
        VERIFIE(pareil("r", attendu.s, attendu.len));
        ge_ds_free(&attendu);
        ATTENDU(st_prep_rinex(ch("mesures.rnx"), ch("r"), g_jour + 1), ST_PREP_INCOMPLET);
        ATTENDU(st_prep_rinex(ch("mesures.crx"), ch("r"), g_jour - 1), ST_PREP_INCOMPLET);
        VERIFIE(!existe("r"));
        ge_ds_catn(&x, rnx.s, tete);
        ge_ds_cat(&x, "> 2026 12 26  0 61  0.0000000  0  0\n");
        poser_ds("date.rnx", &x);
        ATTENDU(st_prep_rinex(ch("date.rnx"), ch("r"), g_jour), ST_PREP_FORMAT);
    }
    /* Fins de ligne d'un autre système. */
    for (size_t k = 0; k < rnx.len; k++) {
        if (rnx.s[k] == '\n') ge_ds_ch(&d, '\r');
        ge_ds_ch(&d, rnx.s[k]);
    }
    poser_ds("retours", &d);
    ATTENDU(st_prep_rinex(ch("retours"), ch("r"), g_jour), ST_PREP_OK);
    VERIFIE(pareil("r", rnx.s, rnx.len));
    /* Coupé à n'importe quel endroit : jamais accepté, et l'ancien résultat ne reste pas. */
    z.len = 0;
    gz(&z, rnx.s, rnx.len);
    for (size_t k = 2; k < z.len; k += 1 + z.len / 60) {
        poser("coupe.gz", z.s, k);
        ATTENDU(st_prep_rinex(ch("coupe.gz"), ch("r"), g_jour), ST_PREP_INCOMPLET);
        VERIFIE(!existe("r") && !existe("r.part"));
    }
    /* Octet changé dans les données ou dans la somme de contrôle ; reste après la fin. */
    for (size_t k = 0; k < 2; k++) {
        size_t i = k ? z.len - 6 : z.len / 2;
        z.s[i] ^= 0x55;
        poser("abime.gz", z.s, z.len);
        z.s[i] ^= 0x55;
        st_prep_err r = st_prep_rinex(ch("abime.gz"), ch("r"), g_jour);
        VERIFIE(r == ST_PREP_FORMAT || r == ST_PREP_INCOMPLET);
        VERIFIE(!existe("r"));
    }
    ge_ds_cat(&z, "reste");
    poser("reste.gz", z.s, z.len);
    ATTENDU(st_prep_rinex(ch("reste.gz"), ch("r"), g_jour), ST_PREP_FORMAT);

    /* Fichier qui grossit trop une fois décompressé. */
    ge_ds_cat(&d, rnx.s);
    char *longue = malloc(8001);
    if (!longue) exit(2);
    memset(longue, ' ', 8000);
    longue[8000] = '\n';
    while (d.len <= (size_t)64 << 20) ge_ds_catn(&d, longue, 8001);
    z.len = 0;
    gz(&z, d.s, d.len);
    poser("gros.gz", z.s, z.len);
    ATTENDU(st_prep_rinex(ch("gros.gz"), ch("r"), g_jour), ST_PREP_TROP_GROS);
    VERIFIE(!existe("r") && !existe("r.part"));
    unlink(ch("gros.gz"));
    d.len = rnx.len;
    /* Ligne sans fin. */
    for (int k = 0; k < 2; k++) ge_ds_catn(&d, longue, 8000);
    poser("ligne", d.s, d.len);
    ATTENDU(st_prep_rinex(ch("ligne"), ch("r"), g_jour), ST_PREP_FORMAT);
    free(longue);

    /* Autres contenus. */
    static const char *const AUTRES[] = {"", "\x1f", "\n", "<!DOCTYPE html><html><body>erreur</body></html>\n",
                                         "     2.11           OBSERVATION DATA    M                   RINEX VERSION / TYPE\n",
                                         "     3.04           NAVIGATION DATA     M                   RINEX VERSION / TYPE\n",
                                         "3.0                 COMPACT RINEX FORMAT                    CRINEX VERS   / TYPE\n"};
    for (size_t k = 0; k < sizeof AUTRES / sizeof *AUTRES; k++) {
        poser("autre", AUTRES[k], strlen(AUTRES[k]));
        ATTENDU(st_prep_rinex(ch("autre"), ch("r"), g_jour), ST_PREP_FORMAT);
    }
    poser("entete", rnx.s, 162);
    ATTENDU(st_prep_rinex(ch("entete"), ch("r"), g_jour), ST_PREP_INCOMPLET);

    /* Seulement un fichier ordinaire, et un dossier qui existe. */
    ATTENDU(st_prep_rinex(ch("absent"), ch("r"), g_jour), ST_PREP_LECTURE);
    ATTENDU(st_prep_rinex(g_dir, ch("r"), g_jour), ST_PREP_LECTURE);
    ATTENDU(st_prep_rinex(nullptr, ch("r"), g_jour), ST_PREP_LECTURE);
    if (symlink(ch("mesures.rnx"), ch("lien")) != 0 || mkfifo(ch("tube"), 0600) != 0) exit(2);
    ATTENDU(st_prep_rinex(ch("lien"), ch("r"), g_jour), ST_PREP_LECTURE);
    ATTENDU(st_prep_rinex(ch("tube"), ch("r"), g_jour), ST_PREP_LECTURE);
    ATTENDU(st_prep_rinex(ch("mesures.rnx"), ch("pas/la"), g_jour), ST_PREP_ECRITURE);
    /* Un lien laissé à la place du résultat est remplacé, jamais suivi. */
    if (symlink(ch("mesures.crx"), ch("r")) != 0 || symlink(ch("mesures.crx"), ch("r.part")) != 0) exit(2);
    ATTENDU(st_prep_rinex(ch("mesures.rnx"), ch("r"), g_jour), ST_PREP_OK);
    VERIFIE(pareil("mesures.crx", crx.s, crx.len) && pareil("r", rnx.s, rnx.len));
    ge_string_free(&crx);
    ge_ds_free(&rnx);
    ge_ds_free(&z);
    ge_ds_free(&d);
}

/* ---- Table d'antennes ------------------------------------------------------------------------ */
static st_prep_err antennes(const pf_options *o, const char *nom, const char *serie, st_prep_table *t)
{
    ge_ds d = {0};
    pf_antennes(&d, o);
    poser_ds("igs20.atx", &d);
    return st_prep_antennes(ch("igs20.atx"), ch("a.atx"), nom, serie, g_jour, t);
}

static ge_antex antex(const char *nom)
{
    size_t n;
    char *t = lire(nom, &n);
    ge_antex a;
    if (ge_parse_antex(t, n, &a) != GC_OK) exit(2);
    free(t);
    return a;
}

/* Le moteur fait le même choix dans la table réduite et dans la table entière. */
static void meme_choix(const char *nom, const char *serie)
{
    ge_antex a = antex("igs20.atx"), b = antex("a.atx");
    ge_antenna_match x = GE_ANTENNA_MATCH_EXACT, y = x;
    const ge_antenna_model *m = ge_antex_receiver_or_no_radome(&a, nom, strlen(nom), serie, strlen(serie), &x);
    const ge_antenna_model *q = ge_antex_receiver_or_no_radome(&b, nom, strlen(nom), serie, strlen(serie), &y);
    VERIFIE(m && q && x == y && ge_antenna_model_eq(m, q));
    const ge_epoch t = {g_jour * 86400 - GE_GPS_EPOCH_UNIX + 43200, 0.0};
    for (size_t i = 0; i < a.n_sats; i++) {
        const ge_antenna_model *p = ge_antex_satellite(&a, a.sats[i].sat, t), *r = ge_antex_satellite(&b, a.sats[i].sat, t);
        VERIFIE(a.sats[i].sat.sys == GC_GLONASS ? !r : p && r && ge_antenna_model_eq(p, r));
    }
    ge_antex_free(&a);
    ge_antex_free(&b);
}

static void t_antennes(void)
{
    const pf_options o = {0};
    st_prep_table t;
    ATTENDU(antennes(&o, PF_NOM, nullptr, &t), ST_PREP_OK);
    VERIFIE(bits(t.sats.gps) == PF_GPS && bits(t.sats.gal) == PF_GAL && !(t.sats.gps & 1));
    VERIFIE(!t.sans_radome && t.l1 && t.l2 && t.l5);
    VERIFIE(fabs(t.l1_neu_m[0] - 0.00125) < 1e-12 && fabs(t.l1_neu_m[1] + 0.0005) < 1e-12 && fabs(t.l1_neu_m[2] - 0.090) < 1e-12);
    meme_choix(PF_NOM, "");
    ge_antex a = antex("a.atx");
    VERIFIE(a.n_receivers == 3); /* NONE, DOME et sa série */
    ge_antex_free(&a);
    ATTENDU(antennes(&o, PF_NOM, "12345", &t), ST_PREP_OK);
    VERIFIE(fabs(t.l1_neu_m[2] - 0.095) < 1e-12);
    meme_choix(PF_NOM, "12345");
    ATTENDU(antennes(&o, "essai900.00 dome", "", &t), ST_PREP_OK);
    meme_choix("essai900.00 dome", "");
    ATTENDU(antennes(&o, "ESSAI900.00", "", &t), ST_PREP_OK);
    VERIFIE(!t.sans_radome && !t.l5 && fabs(t.l1_neu_m[2] - 0.080) < 1e-12);
    meme_choix("ESSAI900.00", "");
    /* Radôme absent de la table : repli sans radôme, dit. */
    ATTENDU(antennes(&(pf_options){.sans_dome = true}, PF_NOM, "", &t), ST_PREP_OK);
    VERIFIE(t.sans_radome);
    meme_choix(PF_NOM, "");
    ATTENDU(antennes(&(pf_options){.sans_l1 = true}, PF_NOM, "", &t), ST_PREP_OK);
    VERIFIE(!t.l1 && t.l2);
    /* Antenne vide, nulle ou inconnue : refusée ; vide ou nulle, la table n'est même pas lue. */
    static const char *const SANS[] = {"", "   ", "ADVNULLANTENNA", "ADVNULLANTENNA  NONE", "advnullantenna", "NULLANTENNA"};
    for (size_t k = 0; k < sizeof SANS / sizeof *SANS; k++) {
        ATTENDU(st_prep_antennes(ch("absent"), ch("a.atx"), SANS[k], "", g_jour, &t), ST_PREP_ANTENNE);
        VERIFIE(!existe("a.atx"));
    }
    ATTENDU(st_prep_antennes(ch("absent"), ch("a.atx"), nullptr, "", g_jour, &t), ST_PREP_ANTENNE);
    ATTENDU(antennes(&o, "INCONNUE        NONE", "", &t), ST_PREP_ANTENNE);
    VERIFIE(!existe("a.atx") && bits(t.sats.gps) == PF_GPS);
    ATTENDU(st_prep_antennes(ch("absent"), ch("a.atx"), PF_NOM, "", g_jour, &t), ST_PREP_LECTURE);
    /* Étalonnage du satellite pas encore valable ce jour-là. */
    int64_t avant;
    VERIFIE(st_prep_jour(2019, 12, 31, &avant));
    ATTENDU(st_prep_antennes(ch("igs20.atx"), ch("a.atx"), PF_NOM, "", avant, &t), ST_PREP_TABLE);
    /* Table coupée, autre fichier. */
    ge_ds d = {0};
    pf_antennes(&d, &o);
    poser("coupee.atx", d.s, d.len - 81);
    ATTENDU(st_prep_antennes(ch("coupee.atx"), ch("a.atx"), PF_NOM, "", g_jour, &t), ST_PREP_INCOMPLET);
    poser("coupee.atx", d.s, 162);
    ATTENDU(st_prep_antennes(ch("coupee.atx"), ch("a.atx"), PF_NOM, "", g_jour, &t), ST_PREP_INCOMPLET);
    ge_ds_free(&d);
    ATTENDU(st_prep_antennes(ch("mesures.rnx"), ch("a.atx"), PF_NOM, "", g_jour, &t), ST_PREP_FORMAT);
}

/* ---- Orbites, horloges, biais ---------------------------------------------------------------- */
typedef void (*fabrique)(ge_ds *, const pf_options *);

static st_prep_err prep(fabrique f, const pf_options *o, st_prep_fichier *r)
{
    ge_ds d = {0};
    f(&d, o);
    poser_ds("brut", &d);
    const char *de = ch("brut"), *vers = ch("pret");
    return f == pf_orbites    ? st_prep_orbites(de, vers, g_jour, r)
           : f == pf_horloges ? st_prep_horloges(de, vers, g_jour, nullptr, r)
                              : st_prep_biais(de, vers, g_jour, r);
}

static void t_produits(void)
{
    st_prep_fichier f;
    ATTENDU(prep(pf_orbites, &(pf_options){0}, &f), ST_PREP_OK);
    VERIFIE(!strcmp(f.centre, "COD") && f.epoques == 288 && f.derniere_s == 86400.0);
    VERIFIE(bits(f.sats.gps) == PF_GPS && bits(f.sats.gal) == PF_GAL);
    size_t n;
    char *t = lire("brut", &n);
    VERIFIE(pareil("pret", t, n));
    free(t);
    ATTENDU(prep(pf_biais, &(pf_options){0}, &f), ST_PREP_OK);
    VERIFIE(!strcmp(f.centre, "COD") && f.derniere_s == 86400.0 && bits(f.sats.gps) == PF_GPS && bits(f.sats.gal) == PF_GAL);
    VERIFIE(f.bandes_gps == (1 << 1 | 1 << 2) && f.bandes_gal == (1 << 1 | 1 << 5));
    /* 0 h le lendemain, comprise : le moteur garde le biais jusqu'à la dernière mesure du jour. */
    ge_bias_file bf;
    double v = 0.0;
    t = lire("pret", &n);
    VERIFIE(ge_parse_bia(t, n, &bf) == GC_OK);
    free(t);
    const ge_epoch derniere = {(g_jour + 1) * 86400 - GE_GPS_EPOCH_UNIX - 30, 0.0};
    VERIFIE(ge_bias_phase_osb_ns(&bf, (gc_sat){GC_GALILEO, 2}, (gc_signal){5, 'X'}, derniere, &v) == GC_OK && v == 4.0);
    VERIFIE(ge_bias_phase_osb_ns(&bf, (gc_sat){GC_GALILEO, 2}, (gc_signal){7, 'X'}, derniere, &v) == GC_NONE);
    ge_bias_file_free(&bf);
    t = lire("brut", &n);
    VERIFIE(pareil("pret", t, n));
    free(t);

    /* Horloges réduites : mêmes séries GPS et Galileo pour le moteur, rien d'autre. */
    ATTENDU(prep(pf_horloges, &(pf_options){0}, &f), ST_PREP_OK);
    VERIFIE(!strcmp(f.centre, "COD") && f.epoques == 289 && f.derniere_s == 86370.0 && !f.ecartes.gps && !f.ecartes.gal);
    ge_clock_file a, b;
    size_t m;
    t = lire("brut", &n);
    char *q = lire("pret", &m);
    VERIFIE(ge_parse_clk(t, n, &a) == GC_OK && ge_parse_clk(q, m, &b) == GC_OK);
    VERIFIE(m < n && a.n_sats == PF_GPS + PF_GAL + 2 && b.n_sats == PF_GPS + PF_GAL);
    for (size_t i = 0; i < b.n_sats; i++) {
        const ge_clk_series *s = ge_clk_series_of(&a, b.sats[i].sat);
        VERIFIE(s && s->n == b.sats[i].n && s->n == 289);
        for (size_t k = 0; s && k < s->n; k++)
            if (s->v[k].bias != b.sats[i].v[k].bias || ge_epoch_diff(s->v[k].t, b.sats[i].v[k].t) != 0.0) VERIFIE(false);
    }
    ge_clock_file_free(&a);
    ge_clock_file_free(&b);
    free(t);
    free(q);

    /* Une période qui dépasse 0 h le lendemain n'est pas celle du jour. */
    ATTENDU(prep(pf_biais, &(pf_options){.biais_fin_s = 30}, &f), ST_PREP_JOUR);
    ATTENDU(prep(pf_biais, &(pf_options){.e5b = true}, &f), ST_PREP_OK);
    VERIFIE(f.bandes_gal == (1 << 1 | 1 << 7));
    /* P1 : 97 % des dates d'orbites (280 sur 288, 0 h le lendemain à part), horloges jusqu'à la fin, marques de fin. */
    ATTENDU(prep(pf_orbites, &(pf_options){.dates_en_moins = 9}, &f), ST_PREP_OK);
    ATTENDU(prep(pf_orbites, &(pf_options){.dates_en_moins = 10}, &f), ST_PREP_INCOMPLET);
    ATTENDU(prep(pf_horloges, &(pf_options){.dates_en_moins = 1}, &f), ST_PREP_INCOMPLET);
    VERIFIE(f.derniere_s == 86100.0);
    ATTENDU(prep(pf_orbites, &(pf_options){.sans_fin = true}, &f), ST_PREP_INCOMPLET);
    ATTENDU(prep(pf_biais, &(pf_options){.sans_fin = true}, &f), ST_PREP_INCOMPLET);
    /* P2 : veille et lendemain, lus dans les fichiers. */
    static const fabrique F[3] = {pf_orbites, pf_horloges, pf_biais};
    for (unsigned k = 0; k < 6; k++) {
        ATTENDU(prep(F[k / 2], &(pf_options){.jour = k % 2 ? 27 : 25}, &f), ST_PREP_JOUR);
        VERIFIE(!existe("pret") && !existe("pret.part"));
    }
    /* Un type de fichier à la place d'un autre, une page d'erreur, un fichier vide. */
    for (unsigned k = 0; k < 3; k++)
        for (unsigned i = 0; i < 5; i++) {
            ge_ds d = {0};
            if (i < 3 && i == k) continue;
            if (i < 3) F[i](&d, &(pf_options){0});
            if (i == 3) ge_ds_cat(&d, "<html><body>404</body></html>\n");
            poser_ds("brut", &d);
            st_prep_err r = k == 0   ? st_prep_orbites(ch("brut"), ch("pret"), g_jour, &f)
                            : k == 1 ? st_prep_horloges(ch("brut"), ch("pret"), g_jour, nullptr, &f)
                                     : st_prep_biais(ch("brut"), ch("pret"), g_jour, &f);
            ATTENDU(r, ST_PREP_FORMAT);
        }
}

/* ---- Ensemble -------------------------------------------------------------------------------- */
static void produits_poser(const pf_options *o, const char *centre_biais)
{
    pf_options b = *o;
    if (centre_biais) b.centre = centre_biais;
    ge_ds d = {0}, z = {0};
    pf_antennes(&d, o);
    gz(&z, d.s, d.len);
    poser_ds("igs20.atx.gz", &z);
    d.len = 0;
    pf_orbites(&d, o);
    poser_ds("O.SP3", &d);
    pf_horloges(&d, o);
    gz(&z, d.s, d.len);
    poser_ds("C.CLK.gz", &z);
    d.len = 0;
    pf_biais(&d, &b);
    poser_ds("B.BIA", &d);
}

static st_calc_sortie demande(const char *a, const char *b, st_calc_demande *d);

static void t_tout(void)
{
    if (mkdir(ch("travail"), 0700) != 0) exit(2);
    char src[5][400], dossier[400];
    static const char *const NOMS[5] = {"igs20.atx.gz", "O.SP3", "C.CLK.gz", "B.BIA", "mesures.crx.gz"};
    st_prep_demande d = {.antenne = PF_NOM, .serie = "", .jour = g_jour};
    for (size_t k = 0; k < 5; k++) {
        snprintf(src[k], sizeof src[k], "%s", ch(NOMS[k]));
        d.source[k] = src[k];
    }
    snprintf(dossier, sizeof dossier, "%s", ch("travail"));
    d.dossier = dossier;
    const struct {
        pf_options o;
        const char *centre_biais;
        st_prep_err attendu;
        st_prep_quoi quoi;
        bool reprise;
        unsigned sans_antenne;
    } CAS[] = {
        {{0}, nullptr, ST_PREP_OK, ST_PREP_F_N, false, 0},
        {{.centre = "IGS"}, nullptr, ST_PREP_OK, ST_PREP_F_N, false, 0},
        {{0}, "IGS", ST_PREP_CENTRE, ST_PREP_F_N, false, 0},
        {{.centre = "?"}, nullptr, ST_PREP_CENTRE, ST_PREP_F_N, false, 0},
        {{.gps = 24, .gal = 20}, nullptr, ST_PREP_OK, ST_PREP_F_N, false, 0},
        {{.gps = 23}, nullptr, ST_PREP_SATELLITES, ST_PREP_F_N, false, 0},
        {{.gal = 19}, nullptr, ST_PREP_SATELLITES, ST_PREP_F_N, false, 0},
        {{.sans_antenne = 2}, nullptr, ST_PREP_OK, ST_PREP_F_N, false, 2},
        {{.sans_antenne = 3}, nullptr, ST_PREP_TABLE, ST_PREP_F_N, false, 3},
        /* Table déjà reprise : on continue sans eux, tant qu'il reste assez de satellites. */
        {{.sans_antenne = 3}, nullptr, ST_PREP_OK, ST_PREP_F_N, true, 3},
        {{.sans_antenne = 9}, nullptr, ST_PREP_SATELLITES, ST_PREP_F_N, true, 9},
        {{.jour = 25}, nullptr, ST_PREP_JOUR, ST_PREP_F_ORBITES, false, 0},
    };
    for (size_t k = 0; k < sizeof CAS / sizeof *CAS; k++) {
        produits_poser(&CAS[k].o, CAS[k].centre_biais);
        st_prep_bilan b;
        d.table_reprise = CAS[k].reprise;
        ATTENDU(st_prep_tout(&d, &b), CAS[k].attendu);
        VERIFIE(b.quoi == CAS[k].quoi && st_prep_sans_antenne(&b) == CAS[k].sans_antenne);
        if (CAS[k].o.sans_antenne == 2) VERIFIE(b.horloges.ecartes.gps == 6 && bits(b.horloges.sats.gps) == PF_GPS - 2);
        for (int q = 0; q < ST_PREP_F_N; q++) {
            char nom[64];
            snprintf(nom, sizeof nom, "travail/%s", st_prep_nom((st_prep_quoi)q));
            VERIFIE(existe(nom) == (CAS[k].attendu == ST_PREP_OK));
        }
    }
    produits_poser(&(pf_options){0}, nullptr);
    st_prep_bilan b;
    d.antenne = "ADVNULLANTENNA";
    ATTENDU(st_prep_tout(&d, &b), ST_PREP_ANTENNE);
    VERIFIE(b.quoi == ST_PREP_F_ANTENNES);
    /* De la demande lue à la préparation : table déjà reprise, donc pas demandée une seconde fois. */
    produits_poser(&(pf_options){.sans_antenne = 3}, nullptr);
    for (int k = 0; k < 2; k++) {
        st_calc_demande q;
        st_prep_demande p;
        char nom[48];
        VERIFIE(demande("\"table_reprise\":false", k ? "\"table_reprise\":true" : "\"table_reprise\":false", &q) == ST_SORTIE_VERDICT);
        st_calc_demande_prep(&q, d.source, dossier, nom, &p);
        VERIFIE(p.table_reprise == (k == 1) && p.jour == g_jour && !strcmp(p.antenne, PF_NOM) && !strcmp(p.serie, "12345"));
        ATTENDU(st_prep_tout(&p, &b), k ? ST_PREP_OK : ST_PREP_TABLE);
        VERIFIE(st_prep_sans_antenne(&b) == 3);
    }
    produits_poser(&(pf_options){0}, nullptr);
    d.table_reprise = false;
    /* Base sans Galileo utile (E1 et E5b, sans biais dans les produits) : préparée comme une autre. */
    d.antenne = PF_NOM;
    ge_ds m = {0};
    pf_rinex(&m);
    for (char *q = m.s; q && (q = strstr(q, "C5Q L5Q")); q += 7) memcpy(q, "C7Q L7Q", 7);
    poser_ds("e5b.rnx", &m);
    snprintf(src[ST_PREP_F_RINEX], sizeof src[0], "%s", ch("e5b.rnx"));
    ATTENDU(st_prep_tout(&d, &b), ST_PREP_OK);
    VERIFIE(b.biais.bandes_gal == (1 << 1 | 1 << 5));
    /* Pas de table d'antennes : aucun calcul. */
    d.antenne = PF_NOM;
    unlink(src[ST_PREP_F_ANTENNES]);
    ATTENDU(st_prep_tout(&d, &b), ST_PREP_LECTURE);
    VERIFIE(b.quoi == ST_PREP_F_ANTENNES);
}

/* ---- Demande et résultat --------------------------------------------------------------------- */
static const char DEMANDE[] =
    "{\"format\":1,\"id\":\"essai-1\",\"jour\":\"2026-12-26\",\"produits\":\"rapide\",\"antenne\":\"ESSAI900.00\","
    "\"radome\":\"DOME\",\"serie\":\"12345\",\"hauteur_m\":1.5,\"antenne_confirmee\":false,\"voisine\":false,"
    "\"table_reprise\":false,\"autonome_ecef_m\":[4200000.5,-370000.25,4780000],\"fichiers\":{\"mesures\":\"m.rnx.gz\",\"orbites\":\"O.SP3\","
    "\"horloges\":\"C.CLK\",\"biais\":\"B.BIA\",\"antennes\":\"igs20.atx.gz\"}}";

/* Demande où la première occurrence de `a` devient `b` ; rend le code, et contrôle le message. */
static st_calc_sortie demande(const char *a, const char *b, st_calc_demande *d)
{
    const char *p = strstr(DEMANDE, a);
    if (!p) exit(2);
    ge_ds t = {0}, err = {0};
    ge_ds_catn(&t, DEMANDE, (size_t)(p - DEMANDE));
    ge_ds_cat(&t, b);
    ge_ds_cat(&t, p + strlen(a));
    st_calc_sortie r = st_calc_demande_texte(t.s, t.len, d, &err);
    /* Un refus : une ligne, sans rien de la demande ; et rien n'est rendu. */
    if (r == ST_SORTIE_VERDICT)
        VERIFIE(err.len == 0);
    else
        VERIFIE(err.len > 0 && !strncmp(err.s, "demande_invalide : ", 19) && !strchr(err.s, '\n') && !strchr(err.s, '/') && !strstr(err.s, "4200000") && d->id[0] == '\0' && !d->autonome);
    ge_ds_free(&t);
    ge_ds_free(&err);
    return r;
}

static void t_demande(void)
{
    st_calc_demande d;
    char nom[48];
    VERIFIE(demande("{", "{", &d) == ST_SORTIE_VERDICT);
    VERIFIE(!strcmp(d.id, "essai-1") && d.jour == g_jour && !strcmp(d.jour_texte, "2026-12-26") && !d.final);
    VERIFIE(!strcmp(d.antenne, "ESSAI900.00") && !strcmp(d.radome, "DOME") && !strcmp(d.serie, "12345") && d.hauteur_m == 1.5);
    VERIFIE(!d.antenne_confirmee && !d.voisine && d.autonome && d.autonome_ecef_m[0] == 4200000.5 && d.autonome_ecef_m[2] == 4780000.0);
    VERIFIE(!strcmp(d.fichiers[ST_PREP_F_RINEX], "m.rnx.gz") && !strcmp(d.fichiers[ST_PREP_F_ANTENNES], "igs20.atx.gz") &&
            !strcmp(d.fichiers[ST_PREP_F_ORBITES], "O.SP3") && !strcmp(d.fichiers[ST_PREP_F_HORLOGES], "C.CLK") &&
            !strcmp(d.fichiers[ST_PREP_F_BIAIS], "B.BIA"));
    st_calc_antenne_nom(&d, nom);
    VERIFIE(!strcmp(nom, PF_NOM));
    static const char *const BONS[][2] = {
        {"rapide", "final"}, {"\"hauteur_m\":1.5", "\"hauteur_m\":0"}, {"[4200000.5,-370000.25,4780000]", "null"},
        {"\"antenne_confirmee\":false", "\"antenne_confirmee\":true"}, {"\"voisine\":false", "\"voisine\":true"},
        {"\"table_reprise\":false", "\"table_reprise\":true"},
        {"\"DOME\"", "\"\""}, {"\"ESSAI900.00\"", "\"\""}, {"\"12345\"", "\"A 12\""}};
    for (size_t k = 0; k < sizeof BONS / sizeof *BONS; k++) {
        VERIFIE(demande(BONS[k][0], BONS[k][1], &d) == ST_SORTIE_VERDICT);
        VERIFIE(d.final == (k == 0) && d.autonome == (k != 2) && d.antenne_confirmee == (k == 3) && d.voisine == (k == 4));
        VERIFIE(d.table_reprise == (k == 5));
        st_calc_antenne_nom(&d, nom);
        if (k == 6) VERIFIE(!strcmp(nom, "ESSAI900.00     NONE"));
        if (k == 7) VERIFIE(!nom[0]);
    }
    static const char *const MAUVAIS[][2] = {
        {"{", ""}, {"{", "[{"}, {"\"format\":1", "\"format\":2"}, {"\"format\":1", "\"format\":\"1\""}, {"\"format\":1,", ""},
        {"\"format\":1", "\"format\":1,\"format\":1"}, {"\"format\":1", "\"format\":1,\"autre\":0"}, {"\"voisine\":false,", ""},
        {"\"id\":", "\"id\":\"b\",\"id\":"}, {"essai-1", ""}, {"essai-1", "a/b"}, {"essai-1", "a\\u0000b"}, {"essai-1", "a b"},
        {"essai-1", "../x"}, {"2026-12-26", "2026-02-30"}, {"2026-12-26", "2026-12-6"}, {"2026-12-26", "2026/12/26"}, {"2026-12-26", "+026-12-26"},
        {"rapide", "autre"}, {"rapide", ""}, {"ESSAI900.00", "ESSAI900.00 DOME"}, {"ESSAI900.00", "ESSAI900.00\\n"},
        {"ESSAI900.00", "ESSAI\xc3\xa9"}, {"ESSAI900.00", "ESSAI9000000000000000000"}, {"\"DOME\"", "null"}, {"1.5", "-0.1"}, {"1.5", "7"},
        {"1.5", "null"}, {"1.5", "\"1.5\""}, {"\"voisine\":false", "\"voisine\":0"}, {"\"voisine\":false", "\"voisine\":null"},
        {"\"table_reprise\":false,", ""}, {"\"table_reprise\":false", "\"table_reprise\":1"},
        {"\"table_reprise\":false", "\"table_reprise\":null"}, {"4780000", "4780000,1"}, {",4780000", ""}, {"4780000", "\"4780000\""}, {"4780000", "1e300"}, {"4780000", "null"},
        {"O.SP3", ""}, {"O.SP3", "a/O.SP3"}, {"O.SP3", "/etc/O.SP3"}, {"O.SP3", ".."}, {"O.SP3", ".cache"}, {"O.SP3", "C.CLK"},
        {"O.SP3", "demande.json"}, {"O.SP3", "resultat.json"}, {"O.SP3", "O SP3"}, {"\"orbites\":\"O.SP3\",", ""},
        {"\"orbites\":", "\"autre\":\"x\",\"orbites\":"}, {"}}", "}} {}"}, {"}}", "}"}};
    for (size_t k = 0; k < sizeof MAUVAIS / sizeof *MAUVAIS; k++) VERIFIE(demande(MAUVAIS[k][0], MAUVAIS[k][1], &d) == ST_SORTIE_DEMANDE);
    ge_ds e = {0}, t = {0};
    VERIFIE(st_calc_demande_texte(nullptr, 0, &d, &e) == ST_SORTIE_DEMANDE);
    /* Du fichier : taille bornée (des espaces ne changent pas le sens), fichier ordinaire seulement. */
    if (mkdir(ch("demande"), 0700) != 0) exit(2);
    char dossier[400];
    snprintf(dossier, sizeof dossier, "%s", ch("demande"));
    VERIFIE(st_calc_demande_lire(dossier, &d, &e) == ST_SORTIE_DEMANDE);
    ge_ds_cat(&t, DEMANDE);
    ge_ds_rep(&t, ' ', ST_CALC_DEMANDE_MAX - t.len);
    poser("demande/demande.json", t.s, t.len);
    e.len = 0;
    VERIFIE(st_calc_demande_lire(dossier, &d, &e) == ST_SORTIE_VERDICT && e.len == 0 && !strcmp(d.id, "essai-1"));
    ge_ds_ch(&t, ' ');
    poser("demande/demande.json", t.s, t.len);
    VERIFIE(st_calc_demande_lire(dossier, &d, &e) == ST_SORTIE_DEMANDE && !d.id[0]);
    if (mkdir(ch("demande2"), 0700) != 0 || symlink(ch("demande/demande.json"), ch("demande2/demande.json")) != 0) exit(2);
    VERIFIE(st_calc_demande_lire(ch("demande2"), &d, &e) == ST_SORTIE_DEMANDE);
    ge_ds_free(&e);
    ge_ds_free(&t);
}

typedef struct {
    int appels;
    bool echec, collision, gros;
} faux_calcul;
static bool mesures_fausses(void *ctx, sj *o)
{
    (void)ctx;
    return sj_set(o, "essai_a", sj_f64(0.1));
}
static bool calcul_faux(void *ctx, sj *o)
{
    faux_calcul *f = ctx;
    f->appels++;
    if (f->gros)
        for (unsigned k = 0; k < 9000; k++) {
            char c[16];
            snprintf(c, sizeof c, "k%u", k);
            if (!sj_set(o, c, sj_u64(k))) return false;
        }
    return !f->echec && sj_set(o, f->collision ? "verdict" : "essai_ecef", sj_f64(4200000.123456789));
}

static bool connue(const char *c) { return !strcmp(c, "essai_un") || !strcmp(c, "essai_deux"); }

/* Résultat écrit dans `dossier`, où la première occurrence de `a` devient `b`. */
static bool relire(const char *a, const char *b, st_calc_resultat *r)
{
    size_t n;
    char *t = lire("resultat/resultat.json", &n), *p = strstr(t, a);
    if (!p) exit(2);
    ge_ds d = {0};
    ge_ds_catn(&d, t, (size_t)(p - t));
    ge_ds_cat(&d, b);
    ge_ds_cat(&d, p + strlen(a));
    bool ok = st_calc_resultat_texte(d.s, d.len, "essai-1", connue, r);
    VERIFIE(ok == (r->o != nullptr) && (ok || r->verdict == ST_VERDICT_REFUSE));
    ge_ds_free(&d);
    free(t);
    return ok;
}

/* Lu par le service : le verdict, et jamais de coordonnées dans un refus. */
static void t_relecture(const char *dossier)
{
    st_calc_resultat r;
    VERIFIE(st_calc_resultat_lire(dossier, "essai-1", connue, &r) && r.verdict == ST_VERDICT_CONFIRM && !r.raison_inconnue);
    VERIFIE(sj_get(r.o, "essai_ecef") && sj_get(r.o, "point"));
    sj_free(r.o);
    VERIFIE(!st_calc_resultat_lire(dossier, "essai-2", connue, &r) && !r.o);
    VERIFIE(!st_calc_resultat_lire(ch("absent"), "essai-1", connue, &r) && !r.o);
    /* Raison inconnue, ou aucune liste : refus. Verdict déjà refusé : mêmes membres. */
    for (int k = 0; k < 3; k++) {
        if (k == 0) VERIFIE(relire("essai_deux", "essai_trois", &r) && r.raison_inconnue);
        if (k == 1) VERIFIE(st_calc_resultat_lire(dossier, "essai-1", nullptr, &r) && r.raison_inconnue);
        if (k == 2) VERIFIE(relire("\"confirm\"", "\"refuse\"", &r) && !r.raison_inconnue);
        VERIFIE(r.verdict == ST_VERDICT_REFUSE && !sj_get(r.o, "essai_ecef") && !sj_get(r.o, "point"));
        VERIFIE(sj_len(sj_get(r.o, "raisons")) == 2 && sj_len(r.o) == 11);
        const char *s;
        size_t n;
        VERIFIE(sj_as_str(sj_get(r.o, "verdict"), &s, &n) && !strcmp(s, "refuse"));
        sj_free(r.o);
    }
    static const char *const MAUVAIS[][2] = {
        {"\"confirm\"", "\"ok\""}, {"\"confirm\"", "\"autre\""}, {"\"confirm\"", "\"confirm\",\"verdict\":\"ok\""},
        {"[\"essai_un\",\"essai_deux\"]", "[]"}, {"[\"essai_un\",\"essai_deux\"]", "\"essai_un\""}, {"\"essai_un\"", "1"},
        {"essai_un", "essai\\u0000un"}, {"essai_un", "Phrase libre"}, {"\"essai_ecef\"", "\"point\":1,\"essai_ecef\""},
        {"\"sans_antenne\":3,", ""}, {"}\n", ""}, {"{", "[{"}};
    for (size_t k = 0; k < sizeof MAUVAIS / sizeof *MAUVAIS; k++) VERIFIE(!relire(MAUVAIS[k][0], MAUVAIS[k][1], &r));
}

static void t_resultat(void)
{
    st_calc_demande d;
    VERIFIE(demande("{", "{", &d) == ST_SORTIE_VERDICT);
    if (mkdir(ch("resultat"), 0700) != 0) exit(2);
    char dossier[400];
    snprintf(dossier, sizeof dossier, "%s", ch("resultat"));
    static const char *const RAISONS[] = {"essai_un", "essai_deux"}, *const FAUSSE[] = {"Phrase libre"};
    faux_calcul f = {0};
    st_calc_avis a = {.verdict = ST_VERDICT_CONFIRM, .raisons = RAISONS, .n_raisons = 2, .sans_antenne = 3, .galileo_non_utilise = true,
                      .mesures = mesures_fausses, .calcul = calcul_faux, .ctx = &f};
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &a) == ST_SORTIE_VERDICT && f.appels == 1);
    size_t n;
    char *t = lire("resultat/resultat.json", &n);
    sj *o = sj_parse(t, n);
    const char *s;
    size_t m;
    double x;
    uint64_t u;
    VERIFIE(sj_as_str(sj_get(o, "verdict"), &s, &m) && !strcmp(s, "confirm") && sj_as_str(sj_get(o, "id"), &s, &m) && !strcmp(s, "essai-1"));
    VERIFIE(sj_len(sj_get(o, "raisons")) == 2 && sj_as_str(sj_at(sj_get(o, "raisons"), 1), &s, &m) && !strcmp(s, "essai_deux"));
    VERIFIE(sj_as_f64(sj_get(sj_get(o, "mesures_n"), "essai_a"), &x) && x == 0.1);
    VERIFIE(sj_as_f64(sj_get(o, "essai_ecef"), &x) && x == 4200000.123456789 && sj_as_u64(sj_get(o, "sans_antenne"), &u) && u == 3);
    VERIFIE(sj_as_str(sj_get(o, "point"), &s, &m) && !strcmp(s, "arp"));
    bool g;
    VERIFIE(sj_as_bool(sj_get(o, "galileo_non_utilise"), &g) && g);
    sj_free(o);
    poser("resultat/demande.json", DEMANDE, sizeof DEMANDE - 1);
    t_relecture(dossier);
    char autre[sizeof DEMANDE];
    memcpy(autre, DEMANDE, sizeof DEMANDE);
    memcpy(strstr(autre, "2026-12-26"), "2026-12-25", 10);
    poser("resultat/demande.json", autre, sizeof autre - 1);
    st_calc_resultat ancien;
    VERIFIE(!st_calc_resultat_lire(dossier, "essai-1", connue, &ancien) && !ancien.o);
    poser("resultat/demande.json", DEMANDE, sizeof DEMANDE - 1);
    struct stat st;
    VERIFIE(stat(ch("resultat/resultat.json"), &st) == 0 && (st.st_mode & 0777) == 0600);

    /* Avis qui ne se tient pas, calcul en échec, clé prise, résultat trop long : l'ancien reste. */
    st_calc_avis b = a;
    b.n_raisons = 0;
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &b) == ST_SORTIE_PANNE);
    b.verdict = ST_VERDICT_REFUSE;
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &b) == ST_SORTIE_PANNE);
    b = a;
    b.verdict = ST_VERDICT_OK;
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &b) == ST_SORTIE_PANNE);
    b = a;
    b.raisons = FAUSSE;
    b.n_raisons = 1;
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &b) == ST_SORTIE_PANNE);
    b = a;
    b.calcul = nullptr;
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &b) == ST_SORTIE_PANNE);
    f = (faux_calcul){.echec = true};
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &a) == ST_SORTIE_PANNE);
    f = (faux_calcul){.collision = true};
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &a) == ST_SORTIE_PANNE);
    f = (faux_calcul){.gros = true};
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &a) == ST_SORTIE_PANNE);
    VERIFIE(pareil("resultat/resultat.json", t, n));
    free(t);
    VERIFIE(st_calc_resultat_ecrire(ch("absent"), &d, &a) == ST_SORTIE_PANNE);

    /* Refusé : le calcul n'est pas appelé, aucune coordonnée, celles de la demande non plus. */
    f = (faux_calcul){0};
    a.verdict = ST_VERDICT_REFUSE;
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &a) == ST_SORTIE_VERDICT && f.appels == 0);
    t = lire("resultat/resultat.json", &n);
    VERIFIE(strstr(t, "\"verdict\":\"refuse\"") && !strstr(t, "4200000") && !strstr(t, "ecef") && !strstr(t, "point"));
    free(t);
    a.verdict = ST_VERDICT_OK;
    a.n_raisons = 0;
    a.mesures = nullptr;
    VERIFIE(st_calc_resultat_ecrire(dossier, &d, &a) == ST_SORTIE_VERDICT && f.appels == 1);

    /* Codes de sortie de la préparation. */
    static const st_calc_sortie S[ST_PREP_N] = {
        [ST_PREP_OK] = ST_SORTIE_VERDICT,        [ST_PREP_MEMOIRE] = ST_SORTIE_LIMITE,   [ST_PREP_LECTURE] = ST_SORTIE_DEMANDE,
        [ST_PREP_ECRITURE] = ST_SORTIE_PANNE,    [ST_PREP_PLACE] = ST_SORTIE_PANNE,      [ST_PREP_TROP_GROS] = ST_SORTIE_PRODUITS,
        [ST_PREP_INCOMPLET] = ST_SORTIE_PRODUITS, [ST_PREP_FORMAT] = ST_SORTIE_PRODUITS, [ST_PREP_JOUR] = ST_SORTIE_PRODUITS,
        [ST_PREP_CENTRE] = ST_SORTIE_PRODUITS,   [ST_PREP_SATELLITES] = ST_SORTIE_PRODUITS, [ST_PREP_TABLE] = ST_SORTIE_PRODUITS,
        [ST_PREP_ANTENNE] = ST_SORTIE_VERDICT};
    for (int k = 0; k < ST_PREP_N; k++) VERIFIE(st_calc_sortie_prep((st_prep_err)k, ST_PREP_F_ORBITES) == S[k]);
    VERIFIE(st_calc_sortie_prep(ST_PREP_FORMAT, ST_PREP_F_RINEX) == ST_SORTIE_DEMANDE);
    VERIFIE(ST_SORTIE_VERDICT == 0 && ST_SORTIE_PANNE == 1 && ST_SORTIE_DEMANDE == 2 && ST_SORTIE_PRODUITS == 3 && ST_SORTIE_LIMITE == 4);
}

static void t_textes(void)
{
    VERIFIE(st_calc_mot_connu(ST_MOT_DEMANDE) && st_calc_mot_connu(ST_MOT_CALCUL) && !st_calc_mot_connu("autre") && !st_calc_mot_connu("ok"));
    for (int e = 0; e < ST_PREP_N; e++) {
        const char *c = st_prep_code((st_prep_err)e);
        VERIFIE(c[0] && strspn(c, "abcdefghijklmnopqrstuvwxyz_") == strlen(c));
        VERIFIE(st_prep_texte((st_prep_err)e, false)[0] && st_prep_texte((st_prep_err)e, true)[0]);
        for (int k = 0; k < e; k++) VERIFIE(strcmp(c, st_prep_code((st_prep_err)k)) != 0);
        ge_ds l = {0};
        st_calc_ligne_prep(&l, (st_prep_err)e);
        size_t m = strlen(c);
        VERIFIE(l.len > m + 3 && !strncmp(l.s, c, m) && !strncmp(l.s + m, " : ", 3) && !strpbrk(l.s, "\r\n/0123456789"));
        VERIFIE(st_calc_mot_connu(c) == (e != ST_PREP_OK));
        VERIFIE(!strcmp(l.s + m + 3, st_prep_texte((st_prep_err)e, false)));
        ge_ds_free(&l);
    }
    int64_t j;
    VERIFIE(st_prep_jour(2026, 12, 26, &j) && j == 20813);
    VERIFIE(st_prep_jour(2028, 2, 29, &j) && !st_prep_jour(2026, 2, 29, &j) && !st_prep_jour(2026, 13, 1, &j) &&
            !st_prep_jour(1970, 1, 1, &j) && !st_prep_jour(2026, 4, 31, &j));
}

/* ---- Mouvement lent ---------------------------------------------------------------------------- */
static void t_mouvement(void)
{
    static const double BRUX[3] = {4027881.6, 306998.9, 4919499.4}, ZECK[3] = {3451174.6, 3060335.5, 4391955.4};
    double v[3], w[3];
    VERIFIE(st_mv_vitesse_plaque(BRUX, v));
    /* Eurasie à Bruxelles : environ 23 mm par an vers le nord-est. */
    const double norme = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    VERIFIE(norme > 0.021 && norme < 0.026 && v[1] > 0.015);
    VERIFIE(!st_mv_vitesse_plaque(ZECK, w)); /* Caucase : plaque non dite */
    VERIFIE(!st_mv_vitesse_plaque((double[3]){0, 0, 0}, w));

    const st_mv_seuils s = {.jours = 5, .relatif_m = {0.008, 0.016}, .diffusee_m = {0.030, 0.050}};
    st_mv_jour j[40] = {0};
    for (size_t i = 0; i < 40; i++) {
        j[i].jour = 61000 + (long)i;
        j[i].retenu = true;
        for (int q = 0; q < 3; q++) j[i].itrf[q] = BRUX[q] + v[q] * (double)i / 365.25; /* la plaque seule */
    }
    const st_mv_diffusee d = {.presente = true, .jour = 61000, .xyz = {BRUX[0], BRUX[1], BRUX[2]}};
    st_mv_avis a = st_mv_evaluer(j, 18, &s, &d, 0);
    VERIFIE(a.etat == ST_MV_PAS_ASSEZ && a.retenus == 18);
    a = st_mv_evaluer(j, 19, &s, &d, 0);
    VERIFIE(a.etat == ST_MV_STABLE && a.reference_m[0] < 0.0005 && a.diffusee_m[0] < 0.0005);
    a = st_mv_evaluer(j, 40, &s, &d, 0);
    VERIFIE(a.etat == ST_MV_STABLE && a.reference_m[0] < 0.0005);
    /* Saut de 2 cm vers l'est sur les cinq derniers jours. */
    for (size_t i = 35; i < 40; i++) j[i].itrf[1] += 0.020;
    a = st_mv_evaluer(j, 40, &s, nullptr, 0);
    VERIFIE(a.etat == ST_MV_MOUVEMENT && a.contre_reference && !a.contre_diffusee && a.reference_m[0] > 0.015);
    /* Deux jours seulement de saut : la médiane de cinq ne bouge pas. */
    a = st_mv_evaluer(j, 37, &s, nullptr, 0);
    VERIFIE(a.etat == ST_MV_STABLE);
    /* Changement déclaré : on repart de zéro. */
    a = st_mv_evaluer(j, 40, &s, &d, 61034);
    VERIFIE(a.etat == ST_MV_PAS_ASSEZ && a.retenus == 5);
    /* Journée non retenue : comptée pour rien. */
    j[0].retenu = false;
    a = st_mv_evaluer(j, 19, &s, &d, 0);
    VERIFIE(a.etat == ST_MV_PAS_ASSEZ && a.retenus == 18);
    j[0].retenu = true;
    /* Position diffusée fausse de 5 cm : dit, même sans mouvement. */
    const st_mv_diffusee fausse = {.presente = true, .jour = 61000, .xyz = {BRUX[0], BRUX[1] + 0.05, BRUX[2]}};
    a = st_mv_evaluer(j, 30, &s, &fausse, 0);
    VERIFIE(a.etat == ST_MV_MOUVEMENT && a.contre_diffusee && !a.contre_reference);
    /* Plaque inconnue hors d'Europe ; en ETRF2000, rien à retirer. */
    for (size_t i = 0; i < 40; i++) memcpy(j[i].itrf, ZECK, sizeof ZECK);
    a = st_mv_evaluer(j, 40, &s, nullptr, 0);
    VERIFIE(a.etat == ST_MV_PLAQUE_INCONNUE);
    for (size_t i = 0; i < 40; i++) {
        j[i].europe = true;
        memcpy(j[i].etrf, BRUX, sizeof BRUX);
    }
    a = st_mv_evaluer(j, 40, &s, nullptr, 0);
    VERIFIE(a.etat == ST_MV_STABLE);
    j[3].jour = j[2].jour; /* jours mal rangés */
    a = st_mv_evaluer(j, 40, &s, nullptr, 0);
    VERIFIE(a.etat == ST_MV_PAS_ASSEZ);
    VERIFIE(!strcmp(st_mv_etat_code(ST_MV_PLAQUE_INCONNUE), "plaque_inconnue"));
}

/* Carte presque pleine : de la place reste, mais moins que la réserve de la Station. Rien n'est écrit. */
static void t_reserve(void)
{
    static const uint64_t TAILLES[] = {0, 1000, 512U << 20, 8000000000ULL, 32000000000ULL, 64000000000ULL, 1000000000000ULL};
    for (size_t i = 0; i < sizeof TAILLES / sizeof *TAILLES; i++)
        VERIFIE(sp_reserve_octets(TAILLES[i]) == st_place_reserve(TAILLES[i], true));
    ge_ds d = {0};
    pf_orbites(&d, &(pf_options){0});
    poser_ds("brut", &d);
    char de[400];
    snprintf(de, sizeof de, "%s", ch("brut"));
    struct statvfs v;
    if (statvfs(g_dir, &v) != 0) exit(2);
    const off_t libre = (off_t)((uint64_t)v.f_bavail * v.f_frsize), garde = 50 << 20;
    int fd = open(ch("rempli"), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0 || libre <= garde || posix_fallocate(fd, 0, libre - garde) != 0 || close(fd) != 0) exit(2);
    st_prep_fichier f;
    ATTENDU(st_prep_orbites(de, ch("pret"), g_jour, &f), ST_PREP_PLACE);
    VERIFIE(!existe("pret") && !existe("pret.part"));
    if (unlink(ch("rempli")) != 0) exit(2);
    ATTENDU(st_prep_orbites(de, ch("pret"), g_jour, &f), ST_PREP_OK);
    (void)unlink(ch("pret"));
}

/* Dossier sans place (petit disque monté par l'appelant) : dit, et rien ne reste. */
static void t_plein(const char *plein)
{
    ge_ds d = {0};
    pf_orbites(&d, &(pf_options){0});
    poser_ds("brut", &d);
    char de[400], garde[256];
    snprintf(de, sizeof de, "%s", ch("brut"));
    memcpy(garde, g_dir, sizeof garde);
    snprintf(g_dir, sizeof g_dir, "%s", plein);
    st_prep_fichier f;
    ATTENDU(st_prep_orbites(de, ch("pret"), g_jour, &f), ST_PREP_PLACE);
    VERIFIE(!existe("pret") && !existe("pret.part"));
    /* Le disque se remplit pendant le calcul : le résultat ne s'écrit pas à moitié. */
    char *reste = calloc(1, 65536);
    FILE *g = fopen(ch("reste"), "wb");
    if (!reste || !g) exit(2);
    setvbuf(g, nullptr, _IONBF, 0);
    while (fwrite(reste, 1, 65536, g) == 65536) {
    }
    (void)fclose(g);
    free(reste);
    st_calc_demande dem;
    static const char *const RAISON[] = {"essai"};
    VERIFIE(demande("{", "{", &dem) == ST_SORTIE_VERDICT);
    VERIFIE(st_calc_resultat_ecrire(plein, &dem, &(st_calc_avis){.verdict = ST_VERDICT_REFUSE, .raisons = RAISON, .n_raisons = 1}) ==
            ST_SORTIE_PANNE);
    VERIFIE(!existe("resultat.json"));
    memcpy(g_dir, garde, sizeof garde);
}

int main(int argc, char **argv)
{
    if (argc != 3 || !st_prep_jour(2026, 12, 26, &g_jour)) {
        fputs("usage : test_station_position <dossier vide> <dossier de 64 Kio>\n", stderr);
        return 2;
    }
    snprintf(g_dir, sizeof g_dir, "%s", argv[1]);
    t_textes();
    t_meminfo();
    /* Avant tout appel d'OpenSSL : valgrind compterait sa mémoire comme une fuite du fils. */
    VERIFIE(dans_un_fils(f_limites) == 0);
    t_groupes();
    t_demande();
    t_resultat();
    t_rinex();
    if (memoire_bornable())
        VERIFIE(dans_un_fils(f_sans_memoire) == 0);
    else
        puts("position : mémoire bornée essayée seulement hors AddressSanitizer et valgrind");
    t_antennes();
    t_produits();
    t_tout();
    t_reserve();
    t_mouvement();
    t_plein(argv[2]);
    printf("position : %d vérifications, %d échec(s)\n", essais, echecs);
    return echecs != 0;
}
