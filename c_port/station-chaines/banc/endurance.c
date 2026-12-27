/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Routeur C en mémoire. Ni socket ouverte, ni commande, ni journal de trames. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>
#include "gnss_codec/gc_bits.h"
#include "gnss_codec/gc_time.h"
#include "station/st_route.h"

static_assert(SECONDS > 0 && SECONDS <= 366 * 86400);
static const char config[] =
    "[[pipeline]]\nid=\"banc\"\n%s"
    "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n";

typedef struct {
    uint64_t raw, sent, closed;
    unsigned systems;
    bool bad;
} results;

static void emit(void *arg, const uint8_t *f, size_t n)
{
    results *r = arg;
    size_t off, len;
    gc_frame_payload(f, n, &off, &len);
    gc_msm_header h;
    if (gc_decode_msm_header(f + off, len, &h) != GC_OK) return;
    if (n < 6 || gc_crc24q(f, n) != 0 || !gc_constellation_valid(h.constellation)) {
        r->bad = true;
        return;
    }
    r->systems |= 1u << h.constellation;
    r->sent++;
    r->closed += !h.multiple_message;
}

static void raw(void *arg, const uint8_t *f, size_t n)
{
    (void)f;
    (void)n;
    ((results *)arg)->raw++;
}

/* Une cellule MSM7 synthétique, sans prétention de précision géodésique. */
static bool send_epoch(st_router *router, int64_t wall, int64_t mono, uint64_t session, unsigned count)
{
    const int64_t week = 604800000, day = 86400000;
    for (unsigned i = 0; i < count; i++) {
        int64_t epoch = gc_gps_tow_ms(wall);
        if (i == GC_BEIDOU) epoch = (epoch + week - 14000) % week;
        if (i == GC_GLONASS) {
            epoch = (epoch + 10800000 - 1000 * gc_gps_utc_leap_s(wall)) % week;
            epoch = (epoch / day << 27) | (epoch % day);
        }
        uint8_t payload[40] = {0}, frame[46];
        gc_bitwriter w;
        gc_bw_init(&w, payload, sizeof payload);
        gc_bw_u(&w, 1077 + i * 10, 12);
        gc_bw_u(&w, 1, 12);
        gc_bw_u(&w, (uint64_t)epoch, 30);
        gc_bw_bool(&w, i + 1 < count);
        gc_bw_u(&w, 0, 18);
        gc_bw_u(&w, UINT64_C(1) << 63, 64);
        gc_bw_u(&w, 1u << 30, 32);
        gc_bw_bool(&w, true);
        gc_bw_u(&w, 70, 8);
        gc_bw_u(&w, 7, 4);
        gc_bw_u(&w, 0, 24);
        gc_bw_u(&w, 0, 44);
        gc_bw_u(&w, 0, 11);
        gc_bw_u(&w, 640, 10);
        gc_bw_u(&w, 0, 15);
        size_t n = 0;
        if (gc_encode_frame(payload, gc_bw_len_bytes(&w), frame, sizeof frame, &n) != GC_OK ||
            !st_router_input_mono(router, 0, session, frame, n, wall, mono)) return false;
    }
    return true;
}

static bool wait_second(struct timespec *t)
{
    t->tv_sec++;
    int rc;
    do rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, t, nullptr); while (rc == EINTR);
    return !rc;
}

static int exercise(bool defaults)
{
    struct timespec start;
    if (clock_gettime(CLOCK_MONOTONIC, &start)) return 1;
    st_config cfg = {0};
    char toml[sizeof config + 32];
    int n = snprintf(toml, sizeof toml, config, defaults ? "" : "failover_after_s=90\n");
    if (n < 0 || (size_t)n >= sizeof toml || !st_config_parse(toml, (size_t)n, &cfg)) return 1;
    uint64_t delay = cfg.pipelines[0].failover_after_s;
    int64_t switches[256] = {0};
    st_pipeline_status ps = {.id = "banc", .switch_times_ms = switches};
    results res = {0};
    st_router *r = st_router_new(&cfg, &cfg.pipelines[0], &ps, emit, raw, &res);
    bool ok = r != nullptr && delay == (defaults ? 10u : 90u);
    uint64_t frames = 0, epochs = 0;
    for (int s = 0; ok && s < SECONDS; s++) {
        if (PACED && !wait_second(&start)) { ok = false; break; }
        /* Une remise à l'heure par jour, puis retour. La monotonie est indépendante. */
        int phase = s % 86400;
        int64_t mono = (int64_t)s * 1000;
        int64_t now = 1790000000000LL + mono - (phase >= 300 && phase < 360 ? 120000 : 0);
        /* Silence de deux minutes, nouvelle connexion, puis une mesure par
         * minute pendant trente minutes. Les autres heures sont à 1 Hz. */
        bool arrival = phase < 600 || phase >= 2520 || (phase >= 720 && !(phase % 60));
        if (arrival) {
            unsigned k = s % 60 ? 1 : GC_N_CONSTELLATIONS;
            ok = send_epoch(r, now, mono, (uint64_t)(s + 86400 - 720) / 86400 + 1, k);
            frames += k;
            epochs++;
        }
        ok = ok && st_router_tick_mono(r, now + 500, mono + 500) && !res.bad &&
             frames == res.raw && frames == res.sent && epochs == res.closed &&
             /* À 10 s la sélection peut expirer entre deux mesures à la minute.
              * À 90 s elle doit tenir pendant toute la phase lente. */
             (defaults ? (!arrival || ps.has_active_input) :
                         (phase < 720 || phase >= 2520 || ps.has_active_input));
        if (!ok || phase == 86399 || s + 1 == SECONDS) {
            struct rusage ru = {0};
            if (getrusage(RUSAGE_SELF, &ru)) ok = false;
            printf("mode=%s failover_after_s=%" PRIu64 " seconds=%d frames=%" PRIu64 " raw=%" PRIu64 " sent=%" PRIu64
                   " epochs=%" PRIu64 " closed=%" PRIu64 " systems=%x peak_kib=%ld cpu_s=%.3f\n",
                   PACED ? "paced" : "simulated", delay, s + 1, frames, res.raw, res.sent, epochs, res.closed, res.systems,
                   ru.ru_maxrss, (double)clock() / CLOCKS_PER_SEC);
            fflush(stdout);
        }
    }
    st_router_free(r);
    st_config_free(&cfg);
    return ok && res.systems == (1u << GC_N_CONSTELLATIONS) - 1 ? 0 : 1;
}

int main(void)
{
    if (exercise(false)) return 1;
    return PACED ? 0 : exercise(true);
}
