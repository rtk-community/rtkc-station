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

#define HEAD 8u
#define REC 12u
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
static size_t record(const st_attente *a, uint64_t off, int64_t *mono_ms)
{
    uint8_t h[REC];
    if (off + REC > a->len || !read_at(a->fd, h, REC, off)) return 0;
    size_t n = (size_t)get_le(h, 4);
    *mono_ms = (int64_t)get_le(h + 4, 8);
    return n && n <= ST_ATTENTE_TRAME_MAX && off + REC + n <= a->len ? n : 0;
}

int st_attente_open(st_attente *a, const char *dir)
{
    char path[4200];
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
    uint8_t h[HEAD] = {0};
    a->len = (uint64_t)st.st_size;
    a->rd = HEAD;
    if (a->len >= HEAD && read_at(fd, h, HEAD, 0) && get_le(h, HEAD) >= HEAD && get_le(h, HEAD) <= a->len) {
        a->rd = get_le(h, HEAD);
        uint64_t off = a->rd;
        int64_t ms;
        for (size_t n; (n = record(a, off, &ms)) != 0;) off += REC + n;
        a->len = off;
    } else {
        a->len = HEAD;
        put_le(h, HEAD, HEAD);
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

int st_attente_put(st_attente *a, const uint8_t *p, size_t n, int64_t mono_ms)
{
    if (!n || n > ST_ATTENTE_TRAME_MAX) return 0; /* jamais une trame RTCM */
    if (a->len + REC + n > ST_ATTENTE_MAX) return -EFBIG;
    uint8_t b[REC + ST_ATTENTE_TRAME_MAX];
    put_le(b, n, 4);
    put_le(b + 4, (uint64_t)mono_ms, 8);
    memcpy(b + REC, p, n);
    int r = write_at(a->fd, b, REC + n, a->len);
    if (!r) a->len += REC + n; /* échec : la trame suivante récrit la même place */
    return r;
}

bool st_attente_left(const st_attente *a) { return a->fd >= 0 && a->rd < a->len; }

bool st_attente_next(st_attente *a, uint8_t *buf, size_t *n, int64_t *mono_ms)
{
    size_t k = a->fd >= 0 ? record(a, a->rd, mono_ms) : 0;
    if (!k || !read_at(a->fd, buf, k, a->rd + REC)) {
        a->rd = a->len;
        return false;
    }
    a->rd += REC + k;
    *n = k;
    return true;
}

void st_attente_mark(st_attente *a)
{
    uint8_t h[HEAD];
    put_le(h, a->rd, HEAD);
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
        if (n <= pl + sl || n >= 64 || strncmp(e->d_name, PREFIX, pl) || strcmp(e->d_name + n - sl, SUFFIX) ||
            !strcmp(e->d_name, mine))
            continue;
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
