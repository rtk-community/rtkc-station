/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "st_imu.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/* Interface en lecture seule avec le pilote local. Trois entiers signés
 * en milli-g, sans unité dans le flux. Aucune commande ni accès au bus. */
st_imu *st_imu_open(const char *fifo, bool antenna)
{
    struct stat st;
    if (!fifo || fifo[0] != '/' || lstat(fifo, &st) || !S_ISFIFO(st.st_mode)) return nullptr;
    int fd = open(fifo, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return nullptr;
    st_imu *s = nullptr;
    if (!fstat(fd, &st) && S_ISFIFO(st.st_mode)) s = calloc(1, sizeof *s);
    if (!s) close(fd);
    else *s = (st_imu){.fd = fd, .antenna = antenna};
    return s;
}

void st_imu_free(st_imu *s)
{
    if (!s) return;
    close(s->fd);
    free(s);
}

bool st_imu_fresh(const st_imu *s, uint64_t now)
{
    return s && s->samples && now >= s->last_ms && now - s->last_ms <= 3000;
}

static double norm(const double v[3])
{
    return sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

static void reset_candidate(st_imu *s)
{
    s->alarm = s->tilted = false;
    if (s->baseline < 5) s->baseline = 0;
}

static void sample(st_imu *s, const double v[3], uint64_t now)
{
    if (!st_imu_fresh(s, now)) reset_candidate(s);
    s->samples++;
    s->last_ms = now;
    double g = norm(v);
    if (g < 900 || g > 1100) {
        if (g >= 2000 && (!s->shocks || now - s->shock_ms >= 1000)) {
            s->shocks++;
            s->shock_ms = now;
        }
        reset_candidate(s);
        return;
    }
    /* Un lot reçu en retard ne peut pas valider dix secondes de mouvement. */
    if (s->samples > 1 && now >= s->evaluated && now - s->evaluated < 800) return;
    s->evaluated = now;
    if (s->baseline < 5) {
        if (s->baseline) {
            double dot = 0;
            for (int i = 0; i < 3; i++) dot += v[i] * s->ref[i];
            if (dot < 0.999 * g * norm(s->ref)) s->baseline = 0;
        }
        for (int i = 0; i < 3; i++) s->ref[i] = (s->baseline ? s->ref[i] : 0) + v[i] / g;
        s->baseline++;
        return;
    }
    double dot = 0;
    for (int i = 0; i < 3; i++) dot += v[i] * s->ref[i];
    s->angle = acos(fmin(1.0, fmax(-1.0, dot / (g * norm(s->ref))))) * (180.0 / 3.141592653589793);
    s->stable_ms = now;
    if (s->angle < 3 || (!s->alarm && s->angle < 5)) reset_candidate(s);
    else if (!s->tilted) {
        s->tilted = true;
        s->since = now;
    } else if (now >= s->since && now - s->since >= 10000) s->alarm = true;
}

static bool decode(st_imu *s, uint64_t now)
{
    double v[3];
    size_t pos = 0;
    for (int i = 0; i < 3; i++) {
        if (i && (pos >= s->n || s->line[pos++] != ' ')) return false;
        bool neg = pos < s->n && s->line[pos] == '-';
        if (neg) pos++;
        size_t first = pos;
        unsigned value = 0;
        while (pos < s->n && s->line[pos] >= '0' && s->line[pos] <= '9') {
            value = value * 10 + (unsigned)(s->line[pos++] - '0');
            if (value > 32000) return false;
        }
        if (first == pos) return false;
        v[i] = neg ? -(double)value : (double)value;
    }
    if (pos != s->n) return false;
    sample(s, v, now);
    return true;
}

void st_imu_feed(st_imu *s, const void *buf, size_t n, uint64_t now)
{
    const unsigned char *p = buf;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == '\n') {
            if (s->dropping || !decode(s, now)) s->rejected++;
            s->n = 0;
            s->dropping = false;
        } else if (s->n == sizeof s->line) s->dropping = true;
        else s->line[s->n++] = (char)p[i];
    }
}

void st_imu_poll(st_imu *s, uint64_t now)
{
    char block[4096];
    ssize_t n = read(s->fd, block, sizeof block);
    if (n == (ssize_t)sizeof block) {
        /* Source trop rapide. Ne pas dater comme actuel un lot accumulé. */
        s->rejected++;
        s->n = 0;
        s->dropping = true;
        reset_candidate(s);
    } else if (n > 0) st_imu_feed(s, block, (size_t)n, now);
    else if (!n || (errno != EAGAIN && errno != EINTR)) {
        if (s->n) s->rejected++;
        s->n = 0;
        s->dropping = false;
    }
}
