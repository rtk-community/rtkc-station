/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Limites du processus de calcul (include/station/st_calcul.h) : il passe après la diffusion pour le
 * processeur et le disque, et meurt avant elle si la mémoire manque. */
#define _DEFAULT_SOURCE 1 /* syscall */
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "station/st_calcul.h"
#include "../../station/src/st_util.h"

/* Valeurs du noyau (linux/sched.h, linux/ioprio.h) : les en-têtes de la libc ne les donnent pas toujours. */
#define POLITIQUE_IDLE 5
#define DISQUE_PROCESSUS 1
#define DISQUE_IDLE (3 << 13)

/* Limite souple et dure ; une limite dure déjà plus basse est gardée. */
static bool borner(int quoi, uint64_t octets)
{
    struct rlimit r;
    if (getrlimit(quoi, &r) != 0) return false;
    rlim_t v = octets > (uint64_t)RLIM_INFINITY ? RLIM_INFINITY : (rlim_t)octets;
    if (r.rlim_max != RLIM_INFINITY && r.rlim_max < v) v = r.rlim_max;
    r.rlim_cur = r.rlim_max = v;
    return setrlimit(quoi, &r) == 0;
}

static bool premier_sacrifie(void)
{
    int fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = write(fd, "1000", 4) == 4;
    return close(fd) == 0 && ok;
}

bool st_calc_limites(uint64_t memoire, unsigned *manques)
{
    unsigned m = 0;
    if (setpriority(PRIO_PROCESS, 0, 19) != 0) m |= ST_CALC_SANS_NICE;
    /* Appel direct : sched_setscheduler de musl ne fait que rendre une erreur. */
    const struct sched_param p = {.sched_priority = 0};
    if (syscall(SYS_sched_setscheduler, 0, POLITIQUE_IDLE, &p) != 0) m |= ST_CALC_SANS_IDLE;
    if (syscall(SYS_ioprio_set, DISQUE_PROCESSUS, 0, DISQUE_IDLE) != 0) m |= ST_CALC_SANS_DISQUE;
    if (!premier_sacrifie()) m |= ST_CALC_SANS_OOM;
    if (!borner(RLIMIT_CORE, 0)) m |= ST_CALC_SANS_CORE;
    /* Au-delà de RLIMIT_FSIZE, le noyau arrête le processus sauf si ce signal est ignoré. */
    if (!borner(RLIMIT_FSIZE, ST_CALC_FICHIER) || signal(SIGXFSZ, SIG_IGN) == SIG_ERR) m |= ST_CALC_SANS_FICHIER;
    if (manques) *manques = m;
    return borner(RLIMIT_AS, memoire);
}

bool st_calc_meminfo(const char *texte, size_t n, uint64_t *octets)
{
    ge_lines it;
    ge_lines_init(&it, texte ? texte : "", texte ? n : 0);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        static const char NOM[] = "MemAvailable:";
        if (!ge_sv_starts_with(l, NOM)) continue;
        ge_ws_iter w = ge_ws((ge_sv){l.p + sizeof NOM - 1, l.n - (sizeof NOM - 1)});
        ge_sv valeur, unite;
        uint64_t k;
        if (!ge_ws_next(&w, &valeur) || !ge_ws_next(&w, &unite) || !ge_sv_eq(unite, "kB") ||
            !ge_parse_uint(valeur, UINT64_MAX / 1024, &k))
            return false;
        *octets = k * 1024;
        return true;
    }
    return false;
}

bool st_calc_groupe_chemin(const char *texte, size_t n, char *out, size_t cap)
{
    ge_lines it;
    ge_lines_init(&it, texte ? texte : "", texte ? n : 0);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        if (!ge_sv_starts_with(l, "0::/")) continue;
        const char *p = l.p + 3;
        size_t m = l.n - 3;
        if (m >= cap || memchr(p, 0, m)) return false;
        memcpy(out, p, m);
        out[m] = '\0';
        for (const char *q = out; (q = strstr(q, "/..")); q += 3)
            if (q[3] == '/' || q[3] == '\0') return false;
        return true;
    }
    return false;
}

bool st_calc_groupe_valeur(const char *texte, size_t n, uint64_t *octets)
{
    if (!texte) return false;
    ge_sv s = {texte, n};
    if (s.n && s.p[s.n - 1] == '\n') s.n--;
    if (ge_sv_eq(s, "max")) {
        *octets = UINT64_MAX;
        return true;
    }
    return s.n && s.p[0] >= '0' && s.p[0] <= '9' && ge_parse_uint(s, UINT64_MAX, octets);
}

bool st_calc_groupe_inactif(const char *texte, size_t n, uint64_t *octets)
{
    static const char NOM[] = "inactive_file ";
    ge_lines it;
    ge_lines_init(&it, texte ? texte : "", texte ? n : 0);
    ge_sv l;
    while (ge_lines_next(&it, &l)) {
        if (!ge_sv_starts_with(l, NOM)) continue;
        ge_sv v = {l.p + sizeof NOM - 1, l.n - (sizeof NOM - 1)};
        return v.n && v.p[0] >= '0' && v.p[0] <= '9' && ge_parse_uint(v, UINT64_MAX, octets);
    }
    return false;
}

typedef bool (*lecture)(const char *texte, size_t n, uint64_t *octets);

static bool groupe_lire(const char *montage, const char *chemin, const char *nom, lecture lire, uint64_t *octets)
{
    ge_ds c = {0};
    st_ds_printf(&c, "%s%s/%s", montage, chemin, nom);
    char *p = st_ds_take(&c);
    size_t n = 0;
    char *t = p ? st_read_small(p, 64 * 1024, &n) : nullptr;
    bool ok = t && lire(t, n, octets);
    free(t);
    free(p);
    return ok;
}

bool st_calc_memoire_libre_de(const char *meminfo, const char *cgroup, const char *montage, uint64_t *octets)
{
    size_t n = 0;
    char *t = st_read_small(meminfo, 64 * 1024, &n);
    uint64_t libre = 0;
    bool ok = t && st_calc_meminfo(t, n, &libre);
    free(t);
    if (!ok) return false;
    char chemin[4096];
    t = st_read_small(cgroup, 64 * 1024, &n);
    bool groupe = t != nullptr;
    /* Groupe hors de vue : il reste la racine du montage, celle du conteneur. */
    if (groupe && !st_calc_groupe_chemin(t, n, chemin, sizeof chemin)) groupe = false;
    free(t);
    if (!groupe) chemin[0] = '\0';
    for (;;) {
        size_t m = strlen(chemin);
        while (m && chemin[m - 1] == '/') chemin[--m] = '\0';
        uint64_t limite, pris, inactif;
        if (groupe_lire(montage, chemin, "memory.max", st_calc_groupe_valeur, &limite) && limite != UINT64_MAX &&
            groupe_lire(montage, chemin, "memory.current", st_calc_groupe_valeur, &pris)) {
            /* Le noyau reprend ce cache avant de manquer de mémoire. */
            if (groupe_lire(montage, chemin, "memory.stat", st_calc_groupe_inactif, &inactif))
                pris = pris > inactif ? pris - inactif : 0;
            uint64_t reste = limite > pris ? limite - pris : 0;
            if (reste < libre) libre = reste;
        }
        char *parent = strrchr(chemin, '/');
        if (!parent) break;
        *parent = '\0';
    }
    *octets = libre;
    return true;
}

bool st_calc_memoire_libre(uint64_t *octets)
{
    return st_calc_memoire_libre_de("/proc/meminfo", "/proc/self/cgroup", "/sys/fs/cgroup", octets);
}
