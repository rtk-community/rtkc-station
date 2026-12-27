/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "../src/st_archive.h"

/* Simulation déterministe : le disque attend le diffuseur, jamais l'inverse.
 * Pas de vraie écriture sur le volume d'archives. */
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static bool entered, release;
#ifdef TRANSIENT
static bool injected;
#endif
static unsigned writes;
ssize_t __real_write(int fd, const void *buf, size_t n);
ssize_t __wrap_write(int fd, const void *buf, size_t n);
ssize_t __wrap_write(int fd, const void *buf, size_t n)
{
    writes++;
#ifdef TRANSIENT
    if (!injected && n > 1) {
        injected = true;
        errno = EIO;
        return -1;
    }
#endif
    return __real_write(fd, buf, n);
}
static int sink[2];
int __wrap_st_ad_append(const char *path);
int __wrap_st_ad_append(const char *path)
{
    static unsigned opens;
    opens++;
    if (opens == 1) {
        assert(strstr(path, "20260101/23.rtcm3"));
        pthread_mutex_lock(&gate);
        entered = true;
        pthread_cond_signal(&cv);
        while (!release) pthread_cond_wait(&cv, &gate);
        pthread_mutex_unlock(&gate);
        return -ENOSPC;
    }
    if (opens == 2) return -ENODEV;
    if (opens == 3) return open("/dev/full", O_WRONLY);
    unsigned turn = opens;
#ifdef TRANSIENT
    if (injected) turn--;
#endif
    assert(strstr(path, turn == 4 ? "20260101/23.rtcm3" : "20260102/00.rtcm3"));
    return dup(sink[1]);
}

int main(void)
{
    alarm(10);
    assert(!pipe(sink));
    st_archive *a = st_archive_new("/dev/null/archive", 0, "test");
    time_t at = 1767311999;
    assert(a && st_archive_add(a, "x", 1, at));
    pthread_mutex_lock(&gate);
    while (!entered) pthread_cond_wait(&cv, &gate);
    for (unsigned i = 1; i < 512; i++) {
        unsigned char b = (unsigned char)i;
        assert(st_archive_add(a, &b, 1, at + (i >= 256)));
    }
    assert(!st_archive_add(a, "y", 1, at));
    assert(st_archive_read(a).pending == 512);
    st_archive_stop(a);
    assert(!st_archive_add(a, "z", 1, at) && !st_archive_done(a));
    release = true;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&gate);
    while (!st_archive_done(a)) nanosleep(&(struct timespec){0, 1000000}, nullptr);
    st_archive_stats s = st_archive_read(a);
    assert(!s.pending && !s.error && s.missed == 3 && s.frames == 509 && s.bytes == 509);
    st_archive_free(a);
#ifdef TRANSIENT
    assert(injected);
#endif
    assert(writes < 20);
    assert(s.writes == writes && s.accepted == 509); /* 509 octets répartis sur deux heures, plus le disque plein */
    close(sink[1]);
    unsigned char b;
    for (unsigned i = 3; i < 512; i++)
        assert(read(sink[0], &b, 1) == 1 && b == (unsigned char)i);
    assert(!read(sink[0], &b, 1));
    close(sink[0]);
    puts("Archive RTCM : blocage, saturation, retrait, reprise, ordre, minuit et arrêt vérifiés");
}
