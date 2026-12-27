/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "st_archive.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>
#include "station/st_files.h"
#include "station/st_horloge.h"
#include "station/st_rinex_run.h"
#include "../../station/src/st_util.h"

/* Une seule copie par trame. Le compteur de références du diffuseur appartient
 * exclusivement au fil réseau. Aucune opération disque sous le verrou. */
enum { MAX_FRAMES = 512, MAX_BYTES = 128 * 1024 };
typedef struct packet {
    struct packet *next;
    time_t at;
    size_t n;
    unsigned char data[];
} packet;

struct st_archive {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    pthread_t thread;
    packet *head, *tail;
    size_t queued;
    bool stop, done, abandoned;
    int notify;
    st_archive_stats stats;
    /* Privés au travailleur. Aucun pointeur emprunté à la configuration. */
    char *dir, *label;
    uint32_t days;
    int ffd;
    char cur_name[64], last_purge[40], hour[64], hour_file[72];
};

/* Fichier de l'heure `name` (« AAAAMMJJ/HH.rtcm3 »). Heure pas encore sûre et fichier déjà là : « HH-2 »
 * (puis -3…), pour ne pas mêler deux moments (écart voulu : le Rust ajoute au fichier trouvé). Le choix
 * tient toute l'heure. */
static void pick_hour_file(st_archive *o, const char *name)
{
    if (!strcmp(o->hour, name)) return;
    snprintf(o->hour, sizeof o->hour, "%s", name);
    snprintf(o->hour_file, sizeof o->hour_file, "%s", name);
    if (st_horloge_etat_noyau() != ST_HORLOGE_NON_SYNCHRO) return;
    for (int k = 2; k < 1000; k++) {
        struct stat st;
        ge_ds p = {0};
        st_ds_printf(&p, "%s/%s", o->dir, o->hour_file);
        bool taken = p.s && !p.oom && lstat(p.s, &st) == 0;
        ge_ds_free(&p);
        if (!taken) break;
        snprintf(o->hour_file, sizeof o->hour_file, "%.*s-%d.rtcm3", (int)(strlen(name) - 6), name, k);
    }
    if (strcmp(o->hour_file, name))
        fprintf(stderr, "WARN %s : heure pas encore sûre, %s existe déjà : suite dans %s\n", o->label, name,
                o->hour_file);
}


static int append(st_archive *o, const packet *f)
{
    time_t now = f->at;
    struct tm tm;
    if (!gmtime_r(&now, &tm)) return EOVERFLOW;
    char day[40], name[64];
    snprintf(day, sizeof day, "%04d%02d%02d", tm.tm_year + 1900, (tm.tm_mon + 1) % 100, tm.tm_mday % 100);
    snprintf(name, sizeof name, "%s/%02d.rtcm3", day, tm.tm_hour % 100);
    if (o->ffd < 0 || strcmp(o->cur_name, name)) {
        if (o->ffd >= 0) close(o->ffd);
        o->ffd = -1;
        if (strcmp(o->last_purge, day)) {
            snprintf(o->last_purge, sizeof o->last_purge, "%s", day);
            st_output_purge(o->dir, o->days, (int64_t)now);
        }
        pick_hour_file(o, name);
        ge_ds path = {0};
        st_ds_printf(&path, "%s/%s", o->dir, o->hour_file);
        int fd = path.oom || !path.s ? -ENOMEM : st_ad_append(path.s);
        ge_ds_free(&path);
        if (fd < 0) return -fd;
        o->ffd = fd;
        snprintf(o->cur_name, sizeof o->cur_name, "%s", name);
    }
    for (size_t off = 0; off < f->n;) {
        ssize_t w = write(o->ffd, f->data + off, f->n - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            int e = w ? errno : EIO;
            close(o->ffd);
            o->ffd = -1;
            return e;
        }
        off += (size_t)w;
    }
    return 0;
}

static void destroy(st_archive *a)
{
    if (a->notify >= 0) close(a->notify);
    pthread_cond_destroy(&a->wake);
    pthread_mutex_destroy(&a->lock);
    free(a->dir);
    free(a->label);
    free(a);
}

static void *writer(void *arg)
{
    st_archive *a = arg;
    pthread_mutex_lock(&a->lock);
    for (;;) {
        while (!a->head && !a->stop) pthread_cond_wait(&a->wake, &a->lock);
        if (!a->head) break;
        packet *f = a->head;
        a->head = f->next;
        if (!a->head) a->tail = nullptr;
        pthread_mutex_unlock(&a->lock);
        size_t n = f->n;
        int e = append(a, f);
        free(f);
        pthread_mutex_lock(&a->lock);
        a->queued -= n;
        a->stats.pending--;
        bool change = e != a->stats.error || (!e && !a->stats.frames);
        a->stats.error = e;
        if (e) a->stats.missed++;
        else {
            a->stats.frames++;
            a->stats.bytes += n;
        }
        if (change) {
            while (eventfd_write(a->notify, 1) < 0 && errno == EINTR) {}
        }
    }
    pthread_mutex_unlock(&a->lock);
    if (a->ffd >= 0) close(a->ffd);
    pthread_mutex_lock(&a->lock);
    a->done = true;
    bool orphan = a->abandoned;
    pthread_mutex_unlock(&a->lock);
    if (orphan) destroy(a);
    return nullptr;
}

st_archive *st_archive_new(const char *dir, uint32_t days, const char *label)
{
    st_archive *a = calloc(1, sizeof *a);
    if (!a) return nullptr;
    if (pthread_mutex_init(&a->lock, nullptr)) { free(a); return nullptr; }
    if (pthread_cond_init(&a->wake, nullptr)) {
        pthread_mutex_destroy(&a->lock);
        free(a);
        return nullptr;
    }
    a->notify = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    a->ffd = -1;
    a->days = days;
    a->dir = strdup(dir);
    a->label = strdup(label ? label : "RTCM");
    if (a->notify < 0 || !a->dir || !a->label || pthread_create(&a->thread, nullptr, writer, a)) {
        destroy(a);
        return nullptr;
    }
    return a;
}

int st_archive_fd(const st_archive *a) { return a->notify; }

bool st_archive_add(st_archive *a, const void *p, size_t n, time_t at)
{
    if (!a || !n || n > MAX_BYTES) return false;
    packet *f = malloc(sizeof *f + n);
    if (!f) return false;
    *f = (packet){.at = at, .n = n};
    memcpy(f->data, p, n);
    pthread_mutex_lock(&a->lock);
    if (a->stop || a->stats.pending >= MAX_FRAMES || a->queued > MAX_BYTES - n) {
        pthread_mutex_unlock(&a->lock);
        free(f);
        return false;
    }
    if (a->tail) a->tail->next = f;
    else a->head = f;
    a->tail = f;
    a->queued += n;
    a->stats.pending++;
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->lock);
    return true;
}

st_archive_stats st_archive_read(st_archive *a)
{
    pthread_mutex_lock(&a->lock);
    st_archive_stats s = a->stats;
    pthread_mutex_unlock(&a->lock);
    return s;
}

void st_archive_stop(st_archive *a)
{
    if (!a) return;
    pthread_mutex_lock(&a->lock);
    a->stop = true;
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->lock);
}

bool st_archive_done(st_archive *a)
{
    if (!a) return true;
    pthread_mutex_lock(&a->lock);
    bool done = a->done;
    pthread_mutex_unlock(&a->lock);
    return done;
}

void st_archive_free(st_archive *a)
{
    if (!a) return;
    st_archive_stop(a);
    /* Arrêt forcé sur disque bloqué : le travailleur garde ses propres ressources. */
    pthread_mutex_lock(&a->lock);
    if (!a->done) {
        pthread_detach(a->thread);
        a->abandoned = true;
        pthread_mutex_unlock(&a->lock);
        return;
    }
    pthread_mutex_unlock(&a->lock);
    pthread_join(a->thread, nullptr);
    destroy(a);
}
