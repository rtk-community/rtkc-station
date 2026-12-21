/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/setup.rs (parties pures) : voir include/station/st_setup.h. */
#include "station/st_setup.h"

#include <math.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/rand.h>

#include "gnss_codec/gc_geo.h"

void st_accum_push(st_accum *a, const double p[3])
{
    a->n++;
    double n = (double)a->n;
    double d[3] = {p[0] - a->mean[0], p[1] - a->mean[1], p[2] - a->mean[2]};
    for (size_t k = 0; k < 3; k++) a->mean[k] += d[k] / n;
    double d2[3] = {p[0] - a->mean[0], p[1] - a->mean[1], p[2] - a->mean[2]};
    for (size_t i = 0; i < 3; i++)
        for (size_t j = 0; j < 3; j++) a->m2[i][j] += d[i] * d2[j];
}

/* `f64::max(x, 0.0)` : 0 si x est NaN. */
static double max0(double x) { return x != x ? 0.0 : (x < 0.0 ? 0.0 : x); }

bool st_accum_result(const st_accum *a, double llh[3], double std_enu[3])
{
    if (a->n == 0) return false;
    gc_llh l = gc_ecef_to_llh((gc_ecef){a->mean[0], a->mean[1], a->mean[2]});
    double la = gc_to_radians(l.lat), lo = gc_to_radians(l.lon);
    double sl = sin(la), cl = cos(la), so = sin(lo), co = cos(lo);
    const double basis[3][3] = {{-so, co, 0.0}, {-sl * co, -sl * so, cl}, {cl * co, cl * so, sl}};
    double n = (double)a->n;
    for (size_t k = 0; k < 3; k++) {
        double v = -0.0; /* Sum de f64 : part de −0 */
        for (size_t i = 0; i < 3; i++)
            for (size_t j = 0; j < 3; j++) v += basis[k][i] * a->m2[i][j] * basis[k][j];
        std_enu[k] = sqrt(max0(v / n));
    }
    llh[0] = l.lat;
    llh[1] = l.lon;
    llh[2] = l.h;
    return true;
}

void st_setup_normalize_code(ge_ds *d, const char *s, size_t n)
{
    ge_ds_cat(d, "");
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '-' || c == ' ') continue;
        ge_ds_ch(d, (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c);
    }
}

static const char ALPHABET[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

bool st_setup_new_code(char out[12])
{
    unsigned char r[10];
    if (RAND_bytes(r, sizeof r) != 1) return false;
    size_t k = 0;
    for (size_t i = 0; i < 10; i++) {
        if (i == 5) out[k++] = '-';
        out[k++] = ALPHABET[r[i] & 31u];
    }
    out[k] = 0;
    OPENSSL_cleanse(r, sizeof r);
    return true;
}
