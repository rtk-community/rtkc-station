/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Lancement d'un programme extérieur : sans réseau, sans privilège, après tout le reste, borné, et arrêté avec
 * tous ses descendants. Le service systemd rtkc-pride ajoute ses propres barrières (deploy/station/rtkc-pride). */
#define _GNU_SOURCE 1
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "station/st_pride.h"
#include "../../station/src/st_util.h"

#define POLITIQUE_IDLE 5
#define DISQUE_IDLE (3 << 13)
#define SORTIE_RESEAU 120 /* code du processus préparé, avant exec */
#define SORTIE_EXEC 121

bool st_pride_reseau_ferme(const char *t, size_t n)
{
    ge_lines it;
    ge_lines_init(&it, t, n);
    ge_sv l;
    size_t interfaces = 0;
    while (ge_lines_next(&it, &l)) {
        const char *p = memchr(l.p, ':', l.n);
        if (!p) continue;
        interfaces++;
        if (!ge_sv_eq(ge_sv_trim((ge_sv){l.p, (size_t)(p - l.p)}), "lo")) return false;
    }
    return interfaces <= 1;
}

bool st_pride_compte_separe(uid_t uid, const char *reglages)
{
    if (uid == 0) return false;
    struct passwd *p = getpwnam("rtkc");
    if (p && p->pw_uid == uid) return false;
    return faccessat(AT_FDCWD, reglages, R_OK, AT_EACCESS) != 0;
}

static bool ecrire(const char *chemin, const char *s)
{
    int fd = open(chemin, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = write(fd, s, strlen(s)) == (ssize_t)strlen(s);
    return close(fd) == 0 && ok;
}

/* Une limite dure déjà plus basse est gardée. */
static bool borner(int quoi, uint64_t v)
{
    struct rlimit r;
    if (getrlimit(quoi, &r) != 0) return false;
    if (r.rlim_max == RLIM_INFINITY || r.rlim_max > v) r.rlim_max = (rlim_t)v;
    r.rlim_cur = r.rlim_max;
    return setrlimit(quoi, &r) == 0;
}

static bool sans_reseau(void)
{
    char t[4096];
    int fd = open("/proc/self/net/dev", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, t, sizeof t);
    close(fd);
    return n > 0 && (size_t)n < sizeof t && st_pride_reseau_ferme(t, (size_t)n);
}

/* Dans le processus fils : tout poser, puis lancer. Ne revient pas. */
[[noreturn]] static void fils(const st_pride_lancement *l, uid_t uid, gid_t gid, bool espace, pid_t pere)
{
    signal(SIGPIPE, SIG_DFL);
    sigset_t rien;
    sigemptyset(&rien);
    sigprocmask(SIG_SETMASK, &rien, nullptr);
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || (!espace && getppid() != pere)) _exit(SORTIE_EXEC);
    if (espace) {
        /* Son propre compte et rien d'autre dans le nouvel espace : sans cela, il ne peut créer de fichier. */
        char m[64];
        if (!ecrire("/proc/self/setgroups", "deny")) _exit(SORTIE_RESEAU);
        snprintf(m, sizeof m, "%lu %lu 1\n", (unsigned long)uid, (unsigned long)uid);
        if (!ecrire("/proc/self/uid_map", m)) _exit(SORTIE_RESEAU);
        snprintf(m, sizeof m, "%lu %lu 1\n", (unsigned long)gid, (unsigned long)gid);
        if (!ecrire("/proc/self/gid_map", m)) _exit(SORTIE_RESEAU);
    }
    if (!sans_reseau()) _exit(SORTIE_RESEAU);
    if (setsid() < 0 || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) _exit(SORTIE_EXEC);
    /* Priorités : un refus du système ne change pas le résultat, il n'arrête donc rien. */
    setpriority(PRIO_PROCESS, 0, 19);
    const struct sched_param p = {.sched_priority = 0};
    syscall(SYS_sched_setscheduler, 0, POLITIQUE_IDLE, &p);
    syscall(SYS_ioprio_set, 1, 0, DISQUE_IDLE);
    (void)!ecrire("/proc/self/oom_score_adj", "1000");
    cpu_set_t c;
    if (sched_getaffinity(0, sizeof c, &c) == 0)
        for (int i = CPU_SETSIZE - 1; i >= 0; i--)
            if (CPU_ISSET(i, &c)) {
                CPU_ZERO(&c);
                CPU_SET(i, &c);
                sched_setaffinity(0, sizeof c, &c);
                break;
            }
    if (!borner(RLIMIT_CORE, 0) || !borner(RLIMIT_AS, l->adresses) || !borner(RLIMIT_FSIZE, l->fichier) ||
        !borner(RLIMIT_NOFILE, 256) || !borner(RLIMIT_CPU, (uint64_t)l->duree_s + 60))
        _exit(SORTIE_EXEC);
    umask(077);
    int zero = open("/dev/null", O_RDONLY), sortie = open(l->journal, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (chdir(l->dossier) != 0 || zero < 0 || sortie < 0 || dup2(zero, 0) < 0 || dup2(sortie, 1) < 0 || dup2(sortie, 2) < 0)
        _exit(SORTIE_EXEC);
    if (syscall(SYS_close_range, 3u, ~0u, 0u) != 0)
        for (int fd = 3; fd < 1024; fd++) close(fd);
    execve(l->argv[0], l->argv, l->envp);
    _exit(SORTIE_EXEC);
}

/* Arrête le groupe, puis tout descendant qui en serait sorti (nous sommes leur parent d'adoption), et les attend. */
static void tout_arreter(pid_t pid, bool fini)
{
    kill(-pid, SIGKILL);
    if (!fini) kill(pid, SIGKILL);
    char chemin[64], t[4096];
    for (int tour = 0; tour < 2000; tour++) {
        while (waitpid(-1, nullptr, WNOHANG) > 0) {}
        /* Nos seuls enfants sont ceux du lancement : la commande n'en a pas d'autre. */
        snprintf(chemin, sizeof chemin, "/proc/self/task/%ld/children", (long)syscall(SYS_gettid));
        int fd = open(chemin, O_RDONLY | O_CLOEXEC);
        ssize_t n = fd < 0 ? -1 : read(fd, t, sizeof t - 1);
        if (fd >= 0) close(fd);
        if (n > 0) {
            t[n] = '\0';
            char *q = t;
            for (long e; (e = strtol(q, &q, 10)) > 1;) kill((pid_t)e, SIGKILL);
        } else if (waitpid(-1, nullptr, WNOHANG) < 0 && errno == ECHILD) {
            return;
        }
        nanosleep(&(struct timespec){.tv_nsec = 5000000}, nullptr);
    }
}

/* Mémoire occupée par les descendants de `pid`, lui compris. Le noyau ne limite que les adresses réservées, et
 * PRIDE en réserve bien plus qu'il n'en emploie. */
static uint64_t memoire(pid_t pid, int niveau)
{
    char chemin[64], t[2048];
    unsigned long long pages = 0;
    snprintf(chemin, sizeof chemin, "/proc/%d/statm", (int)pid);
    int fd = open(chemin, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, t, sizeof t - 1);
    if (fd >= 0) close(fd);
    if (n > 0) {
        t[n] = '\0';
        if (sscanf(t, "%*u %llu", &pages) != 1) pages = 0;
    }
    uint64_t total = (uint64_t)pages * (uint64_t)sysconf(_SC_PAGESIZE);
    snprintf(chemin, sizeof chemin, "/proc/%d/task/%d/children", (int)pid, (int)pid);
    fd = niveau < 16 ? open(chemin, O_RDONLY | O_CLOEXEC) : -1;
    n = fd < 0 ? -1 : read(fd, t, sizeof t - 1);
    if (fd >= 0) close(fd);
    if (n > 0) {
        t[n] = '\0';
        char *q = t;
        for (long e; (e = strtol(q, &q, 10)) > 1;) total += memoire((pid_t)e, niveau + 1);
    }
    return total;
}

static double maintenant(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static st_pride_err une_fois(const st_pride_lancement *l, bool espace)
{
    sigset_t s, avant;
    sigemptyset(&s);
    sigaddset(&s, SIGCHLD);
    sigaddset(&s, SIGTERM);
    sigaddset(&s, SIGINT);
    sigaddset(&s, SIGHUP);
    if (sigprocmask(SIG_BLOCK, &s, &avant) != 0 || prctl(PR_SET_CHILD_SUBREAPER, 1) != 0) return ST_PRIDE_PANNE;
    uid_t uid = geteuid();
    gid_t gid = getegid();
    pid_t moi = getpid();
    fflush(nullptr);
    long pid = espace ? syscall(SYS_clone, (unsigned long)(CLONE_NEWUSER | CLONE_NEWNET | CLONE_NEWPID | CLONE_NEWIPC | SIGCHLD),
                                0, 0, 0, 0)
                      : fork();
    if (pid == 0) fils(l, uid, gid, espace, moi);
    if (pid < 0) {
        sigprocmask(SIG_SETMASK, &avant, nullptr);
        return espace ? ST_PRIDE_ISOLEMENT : ST_PRIDE_PANNE;
    }
    st_pride_err err = ST_PRIDE_OK;
    double fin = maintenant() + l->duree_s;
    int code = 0;
    bool fini = false;
    while (!fini && !err) {
        siginfo_t i;
        struct stat st;
        int sig = sigtimedwait(&s, &i, &(struct timespec){.tv_sec = 0, .tv_nsec = 500000000});
        if (sig == SIGTERM || sig == SIGINT || sig == SIGHUP) err = ST_PRIDE_ARRET;
        for (pid_t q; (q = waitpid(-1, &code, WNOHANG)) > 0;)
            if (q == pid) {
                fini = true;
                break;
            }
        if (fini || err) break;
        struct statvfs v;
        if (maintenant() >= fin) err = ST_PRIDE_DUREE;
        else if (l->arret_fd >= 0 && fstatat(l->arret_fd, "arret", &st, AT_SYMLINK_NOFOLLOW) == 0) err = ST_PRIDE_ARRET;
        else if (memoire((pid_t)pid, 0) > l->memoire) err = ST_PRIDE_MEMOIRE;
        else if (statvfs(l->dossier, &v) == 0 && (uint64_t)v.f_bavail * v.f_frsize < l->disque_min) err = ST_PRIDE_DISQUE;
    }
    tout_arreter((pid_t)pid, fini);
    prctl(PR_SET_CHILD_SUBREAPER, 0);
    sigprocmask(SIG_SETMASK, &avant, nullptr);
    if (err) return err;
    if (WIFEXITED(code) && WEXITSTATUS(code) == SORTIE_RESEAU) return ST_PRIDE_ISOLEMENT;
    if (WIFEXITED(code) && WEXITSTATUS(code) == SORTIE_EXEC) return ST_PRIDE_PANNE;
    return ST_PRIDE_OK;
}

st_pride_err st_pride_lancer(const st_pride_lancement *l)
{
    /* Espaces à part : sans réseau, et tous les processus meurent avec le premier. Certains systèmes les refusent,
     * et le service systemd aussi ; il a alors déjà fermé le réseau (PrivateNetwork). Le fils vérifie dans tous les
     * cas qu'il n'a plus de réseau, et ne lance rien sinon. */
    st_pride_err err = une_fois(l, true);
    return err == ST_PRIDE_ISOLEMENT ? une_fois(l, false) : err;
}
