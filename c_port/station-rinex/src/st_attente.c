/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Trames reçues avant que l'heure soit sûre (voir st_attente.h). */
#define _POSIX_C_SOURCE 200809L
#include "st_attente.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "station/st_files.h"

#define HEAD 16u
#define REC 12u
#define ANTENNA 0x80000000u
#define PREFIX ".attente-"
#define SUFFIX ".rtcm"

static void put_le(uint8_t *b, uint64_t v, size_t n)
{
    for (size_t k = 0; k < n; k++) b[k] = (uint8_t)(v >> (8 * k));
}

static uint64_t get_le(const uint8_t *b, size_t n)
{
    uint64_t v = 0;
    for (size_t k = 0; k < n; k++) v |= (uint64_t)b[k] << (8 * k);
    return v;
}

static bool read_at(int fd, uint8_t *b, size_t n, uint64_t off)
{
    while (n) {
        ssize_t r = pread(fd, b, n, (off_t)off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        b += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

static int write_at(int fd, const uint8_t *b, size_t n, uint64_t off)
{
    while (n) {
        ssize_t r = pwrite(fd, b, n, (off_t)off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return r < 0 ? -errno : -EIO;
        b += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return 0;
}

static void boot_name(char out[64])
{
    char id[40] = "";
    FILE *f = fopen("/proc/sys/kernel/random/boot_id", "r");
    if (f) {
        if (fscanf(f, "%36[0-9a-f-]", id) != 1) id[0] = 0;
        fclose(f);
    }
    snprintf(out, 64, PREFIX "%s" SUFFIX, id[0] ? id : "0");
}

/* Longueur de la trame inscrite à `off` ; 0 : fin, ou enregistrement incomplet. */
static size_t record(const st_attente *a, uint64_t off, int64_t *mono_ms, bool *antenna)
{
    uint8_t h[REC];
    if (off + REC > a->len || !read_at(a->fd, h, REC, off)) return 0;
    size_t n = (size_t)(get_le(h, 4) & ~(uint64_t)ANTENNA);
    *antenna = get_le(h, 4) & ANTENNA;
    *mono_ms = (int64_t)get_le(h + 4, 8);
    return n && n <= ST_ATTENTE_TRAME_MAX && off + REC + n <= a->len ? n : 0;
}

/* Fichier d'un démarrage précédent ? */
static bool is_other(const char *name, const char *mine)
{
    size_t n = strlen(name), pl = strlen(PREFIX), sl = strlen(SUFFIX);
    return n > pl + sl && n < 64 && !strncmp(name, PREFIX, pl) && !strcmp(name + n - sl, SUFFIX) && strcmp(name, mine);
}

/* Octets des fichiers des démarrages précédents ; le plus ancien dans `oldest` (vide : aucun). */
static uint64_t others(const char *dir, const char *mine, char oldest[64])
{
    uint64_t sum = 0;
    struct timespec first = {0};
    oldest[0] = 0;
    int fd = st_ad_open(dir);
    DIR *d = fd >= 0 ? fdopendir(fd) : nullptr;
    if (!d && fd >= 0) close(fd);
    for (const struct dirent *e; d && (e = readdir(d));) {
        struct stat st;
        if (!is_other(e->d_name, mine) || fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(st.st_mode))
            continue;
        sum += (uint64_t)st.st_size;
        if (!oldest[0] || st.st_mtim.tv_sec < first.tv_sec ||
            (st.st_mtim.tv_sec == first.tv_sec && st.st_mtim.tv_nsec < first.tv_nsec)) {
            first = st.st_mtim;
            snprintf(oldest, 64, "%.63s", e->d_name); /* is_other : moins de 64 */
        }
    }
    if (d) closedir(d);
    return sum;
}

int st_attente_open(st_attente *a, const char *dir)
{
    char path[4200], old[64];
    *a = (st_attente){.fd = -1};
    boot_name(a->name);
    if (snprintf(path, sizeof path, "%s/%s", dir, a->name) >= (int)sizeof path) return -ENAMETOOLONG;
    int fd = st_ad_append_read(path);
    if (fd < 0) return fd;
    /* Écritures à leur place, pas en ajout : la position de lecture se récrit en tête. */
    int fl = fcntl(fd, F_GETFL);
    struct stat st;
    if (fl < 0 || fcntl(fd, F_SETFL, fl & ~O_APPEND) < 0 || fstat(fd, &st) != 0) {
        int e = -errno;
        close(fd);
        return e;
    }
    a->fd = fd;
    a->others = others(dir, a->name, old);
    uint8_t h[HEAD] = {0};
    a->len = (uint64_t)st.st_size;
    a->rd = HEAD;
    if (a->len >= HEAD && read_at(fd, h, HEAD, 0) && get_le(h, 8) >= HEAD && get_le(h, 8) <= a->len) {
        a->rd = get_le(h, 8);
        a->ant = get_le(h + 8, 8);
        a->again = a->ant >= HEAD && a->ant < a->rd;
        uint64_t off = a->rd;
        int64_t ms;
        bool antenna;
        for (size_t n; (n = record(a, off, &ms, &antenna)) != 0;) off += REC + n;
        a->len = off;
    } else {
        a->len = HEAD;
        memset(h, 0, sizeof h);
        put_le(h, HEAD, 8);
        int r = write_at(fd, h, HEAD, 0);
        if (r) {
            st_attente_close(a, nullptr);
            return r;
        }
    }
    if (ftruncate(fd, (off_t)a->len) != 0) {
        int e = -errno;
        st_attente_close(a, nullptr);
        return e;
    }
    return 0;
}

bool st_attente_resume(st_attente *a, const char *dir)
{
    char name[64], path[4200];
    struct stat st;
    *a = (st_attente){.fd = -1};
    boot_name(name);
    if (snprintf(path, sizeof path, "%s/%s", dir, name) >= (int)sizeof path || lstat(path, &st) != 0) return false;
    if (st_attente_open(a, dir)) return false;
    if (st_attente_left(a)) return true;
    st_attente_close(a, dir);
    return false;
}

int st_attente_put(st_attente *a, const uint8_t *p, size_t n, int64_t mono_ms, bool antenna)
{
    if (!n || n > ST_ATTENTE_TRAME_MAX) return 0; /* jamais une trame RTCM */
    if (a->others + a->len + REC + n > ST_ATTENTE_MAX) return -EFBIG;
    uint8_t b[REC + ST_ATTENTE_TRAME_MAX];
    put_le(b, antenna ? n | ANTENNA : n, 4);
    put_le(b + 4, (uint64_t)mono_ms, 8);
    memcpy(b + REC, p, n);
    int r = write_at(a->fd, b, REC + n, a->len);
    if (!r) a->len += REC + n; /* échec : la trame suivante récrit la même place */
    return r;
}

bool st_attente_drop_oldest(st_attente *a, const char *dir)
{
    char old[64];
    if (!a->others) return false;
    a->others = others(dir, a->name, old);
    int d = old[0] ? st_ad_open(dir) : -1;
    if (d < 0) return false;
    bool ok = unlinkat(d, old, 0) == 0;
    close(d);
    if (ok) a->others = others(dir, a->name, old);
    return ok;
}

bool st_attente_left(const st_attente *a) { return a->fd >= 0 && a->rd < a->len; }

bool st_attente_next(st_attente *a, uint8_t *buf, size_t *n, int64_t *mono_ms, bool *antenna)
{
    if (a->fd >= 0 && a->again) {
        a->again = false;
        *n = record(a, a->ant, mono_ms, antenna);
        if (*n && *antenna && read_at(a->fd, buf, *n, a->ant + REC)) return true;
    }
    size_t k = a->fd >= 0 ? record(a, a->rd, mono_ms, antenna) : 0;
    if (!k || !read_at(a->fd, buf, k, a->rd + REC)) {
        a->rd = a->len;
        return false;
    }
    if (*antenna) a->ant = a->rd;
    a->rd += REC + k;
    *n = k;
    return true;
}

void st_attente_mark(st_attente *a)
{
    uint8_t h[HEAD];
    put_le(h, a->rd, 8);
    put_le(h + 8, a->ant, 8);
    if (a->fd >= 0) (void)write_at(a->fd, h, HEAD, 0);
}

void st_attente_close(st_attente *a, const char *dir)
{
    if (a->fd < 0) return;
    close(a->fd);
    a->fd = -1;
    int d = dir ? st_ad_open(dir) : -1;
    if (d < 0) return;
    (void)unlinkat(d, a->name, 0);
    close(d);
}

size_t st_attente_put_aside(const char *dir, const char *day)
{
    char mine[64], path[4200];
    boot_name(mine);
    int root = st_ad_open(dir);
    if (root < 0) return 0;
    int lfd = fcntl(root, F_DUPFD_CLOEXEC, 0);
    DIR *d = lfd >= 0 ? fdopendir(lfd) : nullptr;
    if (!d && lfd >= 0) close(lfd);
    size_t count = 0, pl = strlen(PREFIX), sl = strlen(SUFFIX);
    /* Relu depuis le début après chaque rangement : le dossier change pendant la lecture. */
    for (const struct dirent *e; d && (e = readdir(d));) {
        size_t n = strlen(e->d_name);
        if (!is_other(e->d_name, mine)) continue;
        if (snprintf(path, sizeof path, "%s/%s", dir, day) >= (int)sizeof path) break;
        int to = st_ad_create(path);
        if (to < 0) break;
        char dest[96];
        snprintf(dest, sizeof dest, "heure-inconnue-%.*s.rtcm3", (int)(n - pl - sl), e->d_name + pl);
        struct stat st;
        bool ok = fstatat(to, dest, &st, AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT &&
                  renameat(root, e->d_name, to, dest) == 0;
        close(to);
        if (!ok) continue;
        count++;
        rewinddir(d);
    }
    if (d) closedir(d);
    close(root);
    return count;
}
