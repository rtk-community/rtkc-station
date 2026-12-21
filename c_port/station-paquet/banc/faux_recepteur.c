/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Faux récepteur du banc d'installation de la Station C : flux simulé (SimWorld de
 * gnss-engine, porté en C) à l'heure du moment, une époque par seconde, servi sur 127.0.0.1.
 *
 *   faux_recepteur rtcm|ubx|sbf <graine> <port>
 *
 * rtcm : MSM7 et éphémérides RTCM (UM980 réglé en RTCM 3) ; ubx : RXM-RAWX et RXM-SFRBX
 * (X20P) ; sbf : MeasEpoch et navigation brute (mosaic-X5). Éphémérides à chaque connexion
 * puis toutes les 30 s. Un client à la fois (l'entrée TCP de la Station) ; SIGTERM arrête.
 * Outil d'essai seulement : il n'ouvre aucun port série et ne parle à aucun vrai récepteur. */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sbf.h"
#include "gnss_engine/ge_sim.h"
#include "gnss_engine/ge_time.h"
#include "gnss_engine/ge_ubx.h"

static volatile sig_atomic_t stop = 0;
static void on_term(int s) { (void)s; stop = 1; }

static bool put(ge_bytes *o, const uint8_t *d, size_t n)
{
    if (o->n + n > o->cap) {
        size_t c = (o->n + n) * 2;
        uint8_t *b = realloc(o->b, c);
        if (!b) return false;
        o->b = b;
        o->cap = c;
    }
    memcpy(o->b + o->n, d, n);
    o->n += n;
    return true;
}

static bool rtcm(ge_bytes *o, const uint8_t *p, size_t n)
{
    uint8_t f[1100];
    size_t k = 0;
    if (gc_encode_frame(p, n, f, sizeof f, &k) != GC_OK) return false;
    return put(o, f, k);
}

static void ephemerides(int mode, const ge_sim_world *w, ge_epoch t, ge_bytes *o)
{
    gc_sat sats[256];
    size_t total = 0, ns = ge_nav_store_sats(&w->nav, sats, 256, &total);
    for (size_t i = 0; i < ns; i++) {
        const ge_ephemeris *e = ge_nav_store_select(&w->nav, sats[i], t);
        if (!e) continue;
        if (mode == 1) {
            ge_bytes *fr = nullptr;
            size_t n = 0;
            if (ge_ubx_encode_sfrbx(e, t, &fr, &n) != GC_OK) continue;
            for (size_t k = 0; k < n; k++) {
                (void)put(o, fr[k].b, fr[k].n);
                ge_bytes_free(&fr[k]);
            }
            free(fr);
        } else if (mode == 2) {
            ge_bytes *fr = nullptr;
            size_t n = 0;
            if (ge_sbf_encode_raw_nav(e, t, &fr, &n) != GC_OK) continue;
            for (size_t k = 0; k < n; k++) {
                (void)put(o, fr[k].b, fr[k].n);
                ge_bytes_free(&fr[k]);
            }
            free(fr);
        } else {
            uint8_t p[GE_EPH_RTCM_MAX_LEN];
            size_t n = 0;
            int r = e->glonass ? ge_eph_to_rtcm_glonass(&e->g, p, sizeof p, &n) : ge_eph_to_rtcm(&e->k, p, sizeof p, &n);
            if (r == GC_OK) (void)rtcm(o, p, n);
        }
    }
}

static bool observations(int mode, const ge_epoch_obs *ep, ge_bytes *o)
{
    if (mode == 1) {
        uint8_t *b = nullptr;
        size_t n = 0;
        if (ge_ubx_encode_rawx(ep, &b, &n) != GC_OK) return false;
        bool ok = put(o, b, n);
        free(b);
        return ok;
    }
    if (mode == 2) {
        ge_bytes b = {0};
        if (ge_sbf_encode_meas_epoch(ep, &b) != GC_OK) return false;
        bool ok = put(o, b.b, b.n);
        ge_bytes_free(&b);
        return ok;
    }
    ge_payloads pl = {0};
    if (ge_encode_msm7(ep, 0, &pl) != GC_OK) return false;
    for (size_t k = 0; k < pl.n; k++) (void)rtcm(o, pl.items[k].data, pl.items[k].len);
    ge_payloads_free(&pl);
    return true;
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage : faux_recepteur rtcm|ubx|sbf <graine> <port>\n");
        return 2;
    }
    int mode = !strcmp(argv[1], "ubx") ? 1 : !strcmp(argv[1], "sbf") ? 2 : !strcmp(argv[1], "rtcm") ? 0 : -1;
    if (mode < 0) return 2;
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa = {0};
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);

    ge_sim_config cfg;
    ge_sim_config_default(&cfg);
    double t0 = floor(now_s()) - 120.0;
    cfg.start = ge_epoch_from_unix_utc(t0, ge_leap_global());
    cfg.duration_s = 12 * 3600.0;
    cfg.interval_s = 1.0;
    cfg.marker = (ge_geodetic){45.1234567 * (3.14159265358979323846 / 180.0), 5.7654321 * (3.14159265358979323846 / 180.0), 312.4};
    cfg.seed = strtoull(argv[2], nullptr, 10);
    ge_sim_world w;
    if (ge_sim_world_new(&w, &cfg) != GC_OK) return 1;

    int ls = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)atoi(argv[3]))};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1)) {
        perror("faux_recepteur");
        return 1;
    }
    unsigned long long epochs = 0;
    while (!stop) {
        int c = accept(ls, nullptr, nullptr);
        if (c < 0) continue;
        struct timeval tv = {.tv_sec = 2};
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        double next_eph = 0;
        while (!stop) {
            double t = floor(now_s());
            ge_epoch te = ge_epoch_from_unix_utc(t, ge_leap_global());
            ge_bytes o = {0};
            if (t >= next_eph) {
                ephemerides(mode, &w, te, &o);
                next_eph = t + 30.0;
            }
            ge_epoch_obs ep = {0};
            if (ge_sim_next_epoch(&w, te, &ep, nullptr) == GC_OK) {
                (void)observations(mode, &ep, &o);
                ge_epoch_obs_free(&ep);
                epochs++;
            }
            bool ok = o.n == 0 || send(c, o.b, o.n, 0) == (ssize_t)o.n;
            ge_bytes_free(&o);
            if (!ok) break;
            double wait = t + 1.0 - now_s();
            if (wait > 0) {
                struct timespec ts = {(time_t)wait, (long)((wait - floor(wait)) * 1e9)};
                nanosleep(&ts, nullptr);
            }
        }
        close(c);
    }
    fprintf(stderr, "faux_recepteur %s : %llu époques\n", argv[1], epochs);
    close(ls);
    ge_sim_world_free(&w);
    return 0;
}
