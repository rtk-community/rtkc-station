/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Disque qui ne répond plus, pour les essais (LD_PRELOAD) : tant que le fichier DISQUE_MUET existe, chaque accès à l'un
 * des dossiers qu'il nomme (un par ligne) attend, sans erreur, comme un disque débranché ou un disque réseau perdu.
 * L'essai tient ce fichier sous verrou (flock) : l'attente se fait dans le noyau, sans temps de processeur.
 * DISQUE_PRINCIPAL : fichier où s'inscrivent les accès faits par le fil principal à un dossier de DISQUE_DOSSIERS
 * (séparés par « : »), bloqué ou non. */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#define VRAI(t) static typeof(t) v; if (!v) v = (typeof(t))dlsym(RTLD_NEXT, __func__)

/* Sans repasser par les fonctions remplacées. */
static long lire_fichier(const char *p, char *b, size_t n)
{
    long fd = syscall(SYS_openat, AT_FDCWD, p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    long r = syscall(SYS_read, fd, b, n - 1);
    syscall(SYS_close, fd);
    b[r > 0 ? r : 0] = 0;
    return r > 0 ? r : 0;
}

static bool dans(const char *liste, char sep, const char *p)
{
    while (liste && *liste) {
        const char *f = strchr(liste, sep);
        size_t n = f ? (size_t)(f - liste) : strlen(liste);
        if (n && !strncmp(p, liste, n) && (p[n] == 0 || p[n] == '/')) return true;
        liste = f ? f + 1 : nullptr;
    }
    return false;
}

/* Un programme fils ferme les fichiers hérités avant de se lancer : il n'attend rien. */
static pid_t lance;
__attribute__((constructor)) static void debut(void) { lance = getpid(); }

static void acces(const char *quoi, int dir, const char *nom)
{
    if (getpid() != lance) return;
    int garde = errno;
    char p[PATH_MAX], lien[64];
    p[0] = 0;
    if (!nom || nom[0] != '/') {
        if (dir == AT_FDCWD) snprintf(lien, sizeof lien, "/proc/self/cwd");
        else snprintf(lien, sizeof lien, "/proc/self/fd/%d", dir);
        long n = syscall(SYS_readlinkat, AT_FDCWD, lien, p, sizeof p - 1);
        p[n > 0 ? n : 0] = 0;
    }
    if (nom && *nom) {
        size_t n = strlen(p);
        snprintf(p + n, sizeof p - n, "%s%s", n ? "/" : "", nom);
    }
    const char *trace = getenv("DISQUE_PRINCIPAL"), *muet = getenv("DISQUE_MUET");
    if (trace && syscall(SYS_gettid) == lance && !strcmp(program_invocation_short_name, "rtkc-station") && dans(getenv("DISQUE_DOSSIERS"), ':', p)) {
        long fd = syscall(SYS_openat, AT_FDCWD, trace, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        char l[PATH_MAX + 512];
        void *pile[24];
        int k = backtrace(pile, 24), n = snprintf(l, sizeof l, "%s %s", quoi, p);
        for (int i = 2; i < k && n < (int)sizeof l - 32; i++) {
            Dl_info d;
            if (dladdr(pile[i], &d) && d.dli_fname && strstr(d.dli_fname, "rtkc-station"))
                n += snprintf(l + n, sizeof l - (size_t)n, " +%lx", (unsigned long)((char *)pile[i] - (char *)d.dli_fbase));
        }
        l[n++] = '\n';
        syscall(SYS_write, fd, l, n);
        syscall(SYS_close, fd);
    }
    for (char b[4096]; muet && lire_fichier(muet, b, sizeof b) >= 0 && dans(b, '\n', p);) {
        long fd = syscall(SYS_openat, AT_FDCWD, muet, O_RDONLY | O_CLOEXEC);
        syscall(SYS_flock, fd, LOCK_SH);
        syscall(SYS_close, fd);
    }
    errno = garde;
}

int open(const char *p, int f, ...)
{
    VRAI(int (*)(const char *, int, ...));
    va_list a;
    va_start(a, f);
    mode_t m = (f & (O_CREAT | O_TMPFILE)) ? va_arg(a, mode_t) : 0;
    va_end(a);
    acces("open", AT_FDCWD, p);
    return v(p, f, m);
}
int openat(int d, const char *p, int f, ...)
{
    VRAI(int (*)(int, const char *, int, ...));
    va_list a;
    va_start(a, f);
    mode_t m = (f & (O_CREAT | O_TMPFILE)) ? va_arg(a, mode_t) : 0;
    va_end(a);
    acces("openat", d, p);
    return v(d, p, f, m);
}
FILE *fopen(const char *p, const char *m)
{
    VRAI(FILE *(*)(const char *, const char *));
    acces("fopen", AT_FDCWD, p);
    return v(p, m);
}
DIR *opendir(const char *p)
{
    VRAI(DIR *(*)(const char *));
    acces("opendir", AT_FDCWD, p);
    return v(p);
}
#define PAR_FD(type, nom, args, appel, fd) \
    type nom args { VRAI(type (*) args); acces(#nom, fd, nullptr); return v appel; }
#define PAR_NOM(type, nom, args, appel, p) \
    type nom args { VRAI(type (*) args); acces(#nom, AT_FDCWD, p); return v appel; }
#define PAR_AT(type, nom, args, appel, d, p) \
    type nom args { VRAI(type (*) args); acces(#nom, d, p); return v appel; }
PAR_FD(ssize_t, write, (int fd, const void *b, size_t n), (fd, b, n), fd)
PAR_FD(ssize_t, pwrite, (int fd, const void *b, size_t n, off_t o), (fd, b, n, o), fd)
PAR_FD(ssize_t, read, (int fd, void *b, size_t n), (fd, b, n), fd)
PAR_FD(ssize_t, pread, (int fd, void *b, size_t n, off_t o), (fd, b, n, o), fd)
PAR_FD(ssize_t, __read_chk, (int fd, void *b, size_t n, size_t m), (fd, b, n, m), fd)
PAR_FD(ssize_t, __pread_chk, (int fd, void *b, size_t n, off_t o, size_t m), (fd, b, n, o, m), fd)
PAR_FD(ssize_t, sendfile, (int s, int fd, off_t *o, size_t n), (s, fd, o, n), fd)
PAR_FD(int, futimens, (int fd, const struct timespec t[2]), (fd, t), fd)
PAR_FD(int, close, (int fd), (fd), fd)
PAR_FD(int, fsync, (int fd), (fd), fd)
PAR_FD(int, fdatasync, (int fd), (fd), fd)
PAR_FD(int, ftruncate, (int fd, off_t n), (fd, n), fd)
PAR_FD(int, fstat, (int fd, struct stat *s), (fd, s), fd)
PAR_FD(int, fstatvfs, (int fd, struct statvfs *s), (fd, s), fd)
PAR_NOM(int, stat, (const char *p, struct stat *s), (p, s), p)
PAR_NOM(int, lstat, (const char *p, struct stat *s), (p, s), p)
PAR_NOM(int, statvfs, (const char *p, struct statvfs *s), (p, s), p)
PAR_NOM(int, access, (const char *p, int m), (p, m), p)
PAR_NOM(int, mkdir, (const char *p, mode_t m), (p, m), p)
PAR_NOM(int, rmdir, (const char *p), (p), p)
PAR_NOM(int, unlink, (const char *p), (p), p)
PAR_NOM(int, rename, (const char *p, const char *q), (p, q), p)
PAR_NOM(char *, realpath, (const char *p, char *r), (p, r), p)
/* Variantes vérifiées (_FORTIFY_SOURCE) et autres accès par nom ou par descripteur présents dans le programme. */
PAR_NOM(char *, __realpath_chk, (const char *p, char *r, size_t m), (p, r, m), p)
PAR_NOM(ssize_t, readlink, (const char *p, char *b, size_t n), (p, b, n), p)
PAR_NOM(ssize_t, __readlink_chk, (const char *p, char *b, size_t n, size_t m), (p, b, n, m), p)
PAR_NOM(int, chmod, (const char *p, mode_t m), (p, m), p)
PAR_NOM(int, mkstemp, (char *p), (p), p)
PAR_AT(ssize_t, readlinkat, (int d, const char *p, char *b, size_t n), (d, p, b, n), d, p)
PAR_AT(ssize_t, __readlinkat_chk, (int d, const char *p, char *b, size_t n, size_t m), (d, p, b, n, m), d, p)
PAR_AT(int, statx, (int d, const char *p, int f, unsigned k, struct statx *s), (d, p, f, k, s), d, p)
PAR_AT(int, symlinkat, (const char *c, int d, const char *p), (c, d, p), d, p)
PAR_FD(int, fchmod, (int fd, mode_t m), (fd, m), fd)
PAR_FD(ssize_t, fgetxattr, (int fd, const char *n, void *b, size_t t), (fd, n, b, t), fd)
PAR_FD(int, fsetxattr, (int fd, const char *n, const void *b, size_t t, int f), (fd, n, b, t, f), fd)
PAR_FD(DIR *, fdopendir, (int fd), (fd), fd)
PAR_AT(int, fstatat, (int d, const char *p, struct stat *s, int f), (d, p, s, f), d, p)
PAR_AT(int, mkdirat, (int d, const char *p, mode_t m), (d, p, m), d, p)
PAR_AT(int, unlinkat, (int d, const char *p, int f), (d, p, f), d, p)
PAR_AT(int, linkat, (int d, const char *p, int e, const char *q, int f), (d, p, e, q, f), d, p)
PAR_AT(int, renameat, (int d, const char *p, int e, const char *q), (d, p, e, q), d, p)
struct dirent *readdir(DIR *d)
{
    VRAI(struct dirent *(*)(DIR *));
    acces("readdir", dirfd(d), nullptr);
    return v(d);
}
