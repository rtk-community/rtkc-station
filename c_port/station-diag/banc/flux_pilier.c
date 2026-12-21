/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Flux du banc du contrôle de position (station-diag/banc/diag.py, scénario « pilier flux ») :
 * port C de la sous-commande `flux-pilier <dossier> <début, s Unix>` de l'oracle Rust
 * (oracle-station-diag/src/m_pilier.rs, `flux` et `frames_of`), sur le simulateur du moteur C.
 *
 * Deux flux RTCM à 1 Hz (référence `ref.rtcm`, chaîne surveillée `rov.rtcm`), 240 époques,
 * éphémérides en tête toutes les 30 époques, sans 1005, quelques trames coupées et octets parasites
 * (même tirage splitmix64, graine 1, que l'oracle) ; écrit sur la sortie les positions ECEF des deux
 * antennes (`x y z` par ligne, f64 écrits comme le `Display` de Rust). Même début, mêmes octets que
 * l'oracle Rust (vérifié par `make essai-flux-pilier`, tant que le Rust est là).
 *
 * Code 0, 1 (écriture impossible) ou 2 (usage), comme l'oracle. */
#include "st_test/sgel_json.h"

#include <errno.h>
#include <math.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sim.h"
#include "gnss_engine/ge_time.h"

typedef struct {
    uint8_t *p;
    size_t n, cap;
    bool oom;
} octets;

static void ajouter(octets *o, const uint8_t *p, size_t n)
{
    if (o->oom) return;
    if (o->n + n > o->cap) {
        size_t c = o->cap ? o->cap : 1u << 16;
        while (c < o->n + n) c *= 2;
        uint8_t *q = realloc(o->p, c);
        if (!q) {
            o->oom = true;
            return;
        }
        o->p = q;
        o->cap = c;
    }
    memcpy(o->p + o->n, p, n);
    o->n += n;
}

static bool trame(octets *o, const uint8_t *payload, size_t len, bool coupe)
{
    uint8_t b[GC_MAX_FRAME];
    size_t n = 0;
    if (gc_encode_frame(payload, len, b, sizeof b, &n) != GC_OK) return false;
    if (coupe) n /= 2;
    ajouter(o, b, n);
    return true;
}

/* `frames_of` : éphémérides (Kepler seules) si `eph`, MSM7 de l'époque, octets parasites. */
static bool trames_de(ge_sim_world *w, ge_epoch t, bool eph, sg_rng *g, octets *o)
{
    if (eph) {
        size_t total = 0;
        (void)ge_nav_store_sats(&w->nav, nullptr, 0, &total);
        gc_sat *sats = calloc(total ? total : 1, sizeof *sats);
        if (!sats) return false;
        (void)ge_nav_store_sats(&w->nav, sats, total, &total);
        for (size_t s = 0; s < total; s++) {
            const ge_ephemeris *e;
            for (size_t k = 0; (e = ge_nav_store_all(&w->nav, sats[s], k)); k++) {
                if (e->glonass) continue;
                uint8_t p[GC_MAX_PAYLOAD];
                size_t pl = 0;
                int r = ge_eph_to_rtcm(&e->k, p, sizeof p, &pl);
                if (r == GC_OK) {
                    if (!trame(o, p, pl, false)) {
                        free(sats);
                        return false;
                    }
                } else if (r != GC_NONE) {
                    free(sats);
                    return false;
                }
            }
        }
        free(sats);
    }
    ge_epoch_obs ob;
    if (ge_sim_next_epoch(w, t, &ob, nullptr) != GC_OK) return false;
    ge_payloads pls = {0};
    bool ok = ge_encode_msm7(&ob, 7, &pls) == GC_OK;
    for (size_t q = 0; ok && q < pls.n; q++) {
        bool coupe = sg_chance(g, 1, 400);
        ok = trame(o, pls.items[q].data, pls.items[q].len, coupe);
    }
    ge_payloads_free(&pls);
    ge_epoch_obs_free(&ob);
    if (ok && sg_chance(g, 1, 200)) {
        size_t nb = 1 + (size_t)sg_below(g, 30);
        uint8_t b[30];
        sg_bytes(g, b, nb);
        ajouter(o, b, nb);
    }
    return ok;
}

static bool ecrire(const char *dir, const char *nom, const octets *o)
{
    char chemin[4096];
    if (snprintf(chemin, sizeof chemin, "%s/%s", dir, nom) >= (int)sizeof chemin) return false;
    FILE *f = fopen(chemin, "wb");
    if (!f) return false;
    bool ok = fwrite(o->p ? o->p : (const uint8_t *)"", 1, o->n, f) == o->n;
    return fclose(f) == 0 && ok;
}

/* `str::parse::<i64>` de Rust : signe facultatif, chiffres ASCII seuls, sans dépassement. */
static bool parse_i64(const char *s, int64_t *v)
{
    const char *q = s;
    if (*q == '+' || *q == '-') q++;
    if (!*q) return false;
    for (const char *c = q; *c; c++)
        if (*c < '0' || *c > '9') return false;
    errno = 0;
    char *fin = nullptr;
    long long x = strtoll(s, &fin, 10);
    if (errno || !fin || *fin) return false;
    *v = (int64_t)x;
    return true;
}

static double radians(double d) { return d * (3.14159265358979323846 / 180.0); }

int main(int argc, char **argv)
{
    int64_t t0 = 0;
    if (argc < 3 || !parse_i64(argv[2], &t0)) {
        fprintf(stderr, "usage : flux-pilier <dossier> <début>\n");
        return 2;
    }
    const char *dir = argv[1];
    ge_geodetic m_ref = {radians(43.6), radians(4.4), 90.0};
    ge_geodetic m_rov = {m_ref.lat + 0.3 / 6371.0, m_ref.lon, 92.0};
    ge_epoch start = ge_epoch_from_unix_utc((double)t0, nullptr);
    const size_t n_ep = 240;
    sg_rng g = {1};
    struct {
        const char *nom;
        ge_geodetic marker;
        uint64_t rs;
    } const flux[2] = {{"ref.rtcm", m_ref, 11}, {"rov.rtcm", m_rov, 912}};
    for (size_t f = 0; f < 2; f++) {
        ge_sim_config cfg;
        ge_sim_config_default(&cfg);
        cfg.seed = 7;
        cfg.receiver_seed = flux[f].rs;
        cfg.start = start;
        cfg.marker = flux[f].marker;
        cfg.motion = (ge_motion){.kind = GE_MOTION_STATIC};
        cfg.interval_s = 1.0;
        cfg.duration_s = (double)n_ep + 10.0;
        ge_sim_world w;
        if (ge_sim_world_new(&w, &cfg) != GC_OK) {
            fprintf(stderr, "flux-pilier : simulateur\n");
            return 1;
        }
        octets o = {0};
        bool ok = true;
        for (size_t k = 0; ok && k < n_ep; k++)
            ok = trames_de(&w, ge_epoch_add_secs(start, (double)k), k % 30 == 0, &g, &o);
        ge_sim_world_free(&w);
        ok = ok && !o.oom && ecrire(dir, flux[f].nom, &o);
        free(o.p);
        if (!ok) return 1;
    }
    ge_geodetic m[2] = {m_ref, m_rov};
    for (size_t k = 0; k < 2; k++) {
        double p[3];
        ge_geodetic_to_ecef(m[k], p);
        sg_txt t = {0};
        for (int c = 0; c < 3; c++) {
            if (c) sg_cat(&t, " ");
            sg_f64_display(&t, p[c]);
        }
        printf("%s\n", sg_str(&t));
        sg_free(&t);
    }
    return 0;
}
