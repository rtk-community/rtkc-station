/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "st_capture.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "station/st_files.h"

enum { BEFORE = 128, AFTER = 64, MAX_FRAME = 1029, SLOTS = 8 };
typedef struct {
    size_t n;
    uint8_t bytes[MAX_FRAME];
} frame;

typedef struct {
    int fd;
    atomic_uint refs;
    size_t n;
    int error;
    char *dir;
    uint8_t data[(BEFORE + AFTER) * MAX_FRAME];
} clip;

struct st_capture {
    frame ring[BEFORE];
    size_t head, count, after;
    int fd;
    char *dir;
    uint64_t last, changes, until, gaps[8];
    unsigned samples, cursor;
    clip *job;
    bool running;
    int reported;
};

static bool dedicated(int fd)
{
    struct stat dest, parent, grand, root;
    return !fstat(fd, &dest) && !fstatat(fd, "..", &parent, 0) &&
           !fstatat(fd, "../..", &grand, 0) && !stat("/", &root) &&
           dest.st_dev != root.st_dev && dest.st_dev == parent.st_dev &&
           parent.st_dev != grand.st_dev;
}

/* Une seule chaîne exacte. Le chemin reste soumis à la validation du volume. */
const char *st_capture_target(const char *spec, const char *id)
{
    if (!spec || !id || !*id) return nullptr;
    const char *sep = strchr(spec, '=');
    if (!sep || sep[1] != '/' || !sep[2]) return nullptr;
    size_t n = (size_t)(sep - spec);
    return strlen(id) == n && !memcmp(spec, id, n) ? sep + 1 : nullptr;
}

st_capture *st_capture_open(const char *dir)
{
    if (!dir || dir[0] != '/') return nullptr;
    int fd = st_ad_open(dir);
    if (fd < 0) return nullptr;
    if (dedicated(fd)) {
        st_capture *c = calloc(1, sizeof *c);
        if (c && (c->dir = strdup(dir))) {
            c->fd = fd;
            return c;
        }
        free(c);
    }
    close(fd);
    return nullptr;
}

static int publish(const clip *j)
{
    struct stat old, current;
    /* Toujours écrire via le descripteur épinglé, y compris si le montage
     * disparaît entre la vérification et l'ouverture du fichier. */
    if (fstat(j->fd, &old) || stat(j->dir, &current) || old.st_dev != current.st_dev ||
        old.st_ino != current.st_ino) return ENODEV;
    bool free_slot = false;
    for (int k = 1; k <= SLOTS; k++) {
        char name[32];
        snprintf(name, sizeof name, "incident-%02d.rtcm3", k);
        struct stat st;
        if (fstatat(j->fd, name, &st, AT_SYMLINK_NOFOLLOW)) {
            if (errno != ENOENT) return errno;
            free_slot = true;
            break;
        }
    }
    if (!free_slot) return ENOSPC;
    char temp[64];
    snprintf(temp, sizeof temp, ".extrait-%ld.tmp", (long)getpid());
    int fd = openat(j->fd, temp, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return errno;
    int error = 0;
    for (size_t pos = 0; pos < j->n;) {
        ssize_t w = write(fd, j->data + pos, j->n - pos);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            error = w ? errno : EIO;
            break;
        }
        pos += (size_t)w;
    }
    if (!error && fdatasync(fd)) error = errno;
    if (close(fd) && !error) error = errno;
    if (!error) {
        error = ENOSPC;
        for (int k = 1; k <= SLOTS; k++) {
            char name[32];
            snprintf(name, sizeof name, "incident-%02d.rtcm3", k);
            if (!linkat(j->fd, temp, j->fd, name, 0)) { error = 0; break; }
            if (errno != EEXIST) { error = errno; break; }
        }
    }
    unlinkat(j->fd, temp, 0);
    return error;
}

static void release(clip *j)
{
    if (j && atomic_fetch_sub(&j->refs, 1) == 1) {
        close(j->fd);
        free(j->dir);
        free(j);
    }
}

static void *save(void *arg)
{
    clip *j = arg;
    j->error = publish(j);
    release(j);
    return nullptr;
}

static void report(st_capture *c, int e)
{
    if (e && c->reported != e) fprintf(stderr, "WARN capture RTCM suspendue (%d)\n", e);
    c->reported = e;
}

bool st_capture_done(st_capture *c)
{
    if (!c || !c->job) return true;
    if (!c->running || atomic_load(&c->job->refs) != 1) return false;
    report(c, c->job->error);
    release(c->job);
    c->job = nullptr;
    c->running = false;
    return true;
}

void st_capture_tick(st_capture *c, uint64_t now)
{
    if (st_capture_done(c) || c->running || (now < c->until && c->after < AFTER)) return;
    pthread_t th;
    atomic_fetch_add(&c->job->refs, 1);
    int rc = pthread_create(&th, nullptr, save, c->job);
    if (!rc) {
        c->running = true;
        pthread_detach(th);
    } else {
        release(c->job);
        release(c->job);
        c->job = nullptr;
        report(c, rc);
    }
}

static clip *snapshot(const st_capture *c)
{
    clip *j = malloc(sizeof *j);
    if (!j) return nullptr;
    j->fd = fcntl(c->fd, F_DUPFD_CLOEXEC, 3);
    j->dir = strdup(c->dir);
    j->n = 0;
    atomic_init(&j->refs, 1);
    if (j->fd < 0 || !j->dir) { release(j); return nullptr; }
    for (size_t i = 0; i < c->count; i++) {
        const frame *f = &c->ring[(c->head + BEFORE - c->count + i) % BEFORE];
        memcpy(j->data + j->n, f->bytes, f->n);
        j->n += f->n;
    }
    return j;
}

void st_capture_frame(st_capture *c, uint64_t now, uint64_t switches, const void *p, size_t n)
{
    if (!c || !n || n > MAX_FRAME) return;
    st_capture_tick(c, now);
    uint64_t gap = now >= c->last ? now - c->last : 0;
    uint64_t longest = 2000;
    for (unsigned i = 0; i < c->samples; i++)
        if (c->gaps[i] > longest) longest = c->gaps[i];
    bool pause = c->samples == 8 && gap / 5 >= longest;
    if (c->count && !c->job && (switches != c->changes || pause)) {
        c->job = snapshot(c);
        if (!c->job) report(c, ENOMEM);
        c->until = now + 10000;
        c->after = 0;
    }
    if (c->job && !c->running && c->after < AFTER) {
        memcpy(c->job->data + c->job->n, p, n);
        c->job->n += n;
        c->after++;
    }
    if (c->count && !pause && gap >= 100) {
        c->gaps[c->cursor++ % 8] = gap;
        if (c->samples < 8) c->samples++;
    }
    frame *f = &c->ring[c->head];
    f->n = n;
    memcpy(f->bytes, p, n);
    c->head = (c->head + 1) % BEFORE;
    if (c->count < BEFORE) c->count++;
    c->last = now;
    c->changes = switches;
}

void st_capture_free(st_capture *c)
{
    if (!c) return;
    release(c->job);
    close(c->fd);
    free(c->dir);
    free(c);
}
