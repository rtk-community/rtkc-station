/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Sémantique Rust utile au port de station-core (voir st_rs.h). */
#include "station/st_rs.h"

#include <math.h>

#include "station/st_u128.h"

bool st_dur_from_secs_f64(double s, st_dur *out)
{
    if (!(s >= 0.0) || !isfinite(s) || s >= 18446744073709551616.0) return false;
    if (s == 0.0) {
        *out = (st_dur){0, 0};
        return true;
    }
    int e2;
    double fr = frexp(s, &e2); /* s = fr × 2^e2, fr dans [0,5 ; 1[ */
    uint64_t m = (uint64_t)ldexp(fr, 53);
    int e = e2 - 53; /* s = m × 2^e exactement */
    if (e >= 0) {
        *out = (st_dur){m << e, 0};
        return true;
    }
    unsigned k = (unsigned)-e;
    uint64_t secs = k < 64 ? m >> k : 0;
    uint64_t frac = k < 64 ? m - (secs << k) : m;
    st_u128 p = st_u128_mul64(frac, 1000000000u);
    uint64_t ns;
    if (k >= 100) {
        ns = 0; /* p < 2^83 : moins d'une demi-nanoseconde */
    } else {
        st_u128 q = st_u128_shr(p, k);
        st_u128 rem = st_u128_sub(p, st_u128_shl(q, k));
        int c = st_u128_cmp(rem, st_u128_pow2(k - 1));
        ns = q.lo;
        if (c > 0 || (c == 0 && (ns & 1))) ns++;
    }
    if (ns >= 1000000000u) {
        secs++;
        ns -= 1000000000u;
    }
    *out = (st_dur){secs, (uint32_t)ns};
    return true;
}

bool st_dur_add(st_dur a, st_dur b, st_dur *out)
{
    uint64_t s;
    if (ckd_add(&s, a.secs, b.secs)) return false;
    uint32_t n = a.nanos + b.nanos;
    if (n >= 1000000000u) {
        n -= 1000000000u;
        if (ckd_add(&s, s, (uint64_t)1)) return false;
    }
    *out = (st_dur){s, n};
    return true;
}

int st_dur_cmp(st_dur a, st_dur b)
{
    if (a.secs != b.secs) return a.secs < b.secs ? -1 : 1;
    if (a.nanos != b.nanos) return a.nanos < b.nanos ? -1 : 1;
    return 0;
}

double st_dur_as_secs_f64(st_dur d) { return (double)d.secs + (double)d.nanos / 1e9; }
