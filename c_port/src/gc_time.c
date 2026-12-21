/* Port de `time.rs`. Les débordements entiers (instants à ±2^63 ms) se replient comme en
 * profil release Rust (le profil debug panique) : aucun comportement indéfini en C. */
#include "gnss_codec/gc_time.h"

#include "gnss_codec/gc_rs.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#define GPS_EPOCH_UNIX_S INT64_C(315964800)
#define WEEK_MS INT64_C(604800000)
#define DAY_MS INT64_C(86400000)

static gc_leap *signal_leaps;
static size_t signal_n;

static int leap_cmp(const void *a, const void *b)
{
    const gc_leap *x = a, *y = b;
    if (x->start_unix_s != y->start_unix_s) return x->start_unix_s < y->start_unix_s ? -1 : 1;
    return (x->leap_s > y->leap_s) - (x->leap_s < y->leap_s);
}

int gc_set_signal_leaps(const gc_leap *leaps, size_t n)
{
    if (!leaps && n) return GC_ERR_NULL;
    gc_leap *v = nullptr;
    if (n) {
        v = malloc(n * sizeof *v);
        if (!v) return GC_ERR_NOMEM;
        memcpy(v, leaps, n * sizeof *v);
        qsort(v, n, sizeof *v, leap_cmp);
    }
    free(signal_leaps);
    signal_leaps = v;
    signal_n = n;
    return GC_OK;
}

int64_t gc_gps_utc_leap_s(int64_t unix_ms)
{
    if (signal_n) {
        int64_t unix_s = gc_div_euclid(unix_ms, 1000);
        for (size_t k = signal_n; k-- > 0;)
            if (unix_s >= signal_leaps[k].start_unix_s) return signal_leaps[k].leap_s;
    }
    return GC_GPS_UTC_LEAP_S;
}

int64_t gc_current_gps_utc_leap_s(void) { return gc_gps_utc_leap_s(gc_now_unix_ms()); }

static int64_t gps_ms(int64_t unix_ms)
{
    int64_t t = gc_wrap_sub(unix_ms, GPS_EPOCH_UNIX_S * 1000);
    return gc_wrap_add(t, gc_wrap_mul(gc_gps_utc_leap_s(unix_ms), 1000));
}

int64_t gc_gps_tow_ms(int64_t unix_ms) { return gc_rem_euclid(gps_ms(unix_ms), WEEK_MS); }

int64_t gc_gps_week(int64_t unix_ms) { return gc_div_euclid(gps_ms(unix_ms), WEEK_MS); }

static int64_t fold_week(int64_t d)
{
    d = gc_rem_euclid(d, WEEK_MS);
    return d > WEEK_MS / 2 ? d - WEEK_MS : d;
}

int gc_latency_ms(const gc_msm_epoch *epoch, int64_t now_unix_ms, int64_t *out)
{
    if (!epoch || !out) return GC_ERR_NULL;
    int64_t now_tow = gc_gps_tow_ms(now_unix_ms);
    switch (epoch->kind) {
    case GC_EPOCH_GPS_TOW: *out = fold_week(now_tow - (int64_t)epoch->tow); return GC_OK;
    case GC_EPOCH_BDS_TOW:
        *out = fold_week(now_tow - 14000 - (int64_t)epoch->tow);
        return GC_OK;
    case GC_EPOCH_GLONASS: {
        int64_t glo_ms = gc_wrap_add(now_unix_ms, 3 * 3600000);
        if (epoch->day > 6) {
            int64_t g = gc_rem_euclid(glo_ms, DAY_MS);
            int64_t d = gc_rem_euclid(g - (int64_t)epoch->tod_ms, DAY_MS);
            if (d > DAY_MS / 2) d -= DAY_MS;
            *out = d;
            return GC_OK;
        }
        int64_t days = gc_div_euclid(glo_ms, DAY_MS);
        int64_t dow = gc_rem_euclid(days + 4, 7);
        int64_t now_week_ms = dow * DAY_MS + gc_rem_euclid(glo_ms, DAY_MS);
        int64_t epoch_week_ms = (int64_t)epoch->day * DAY_MS + (int64_t)epoch->tod_ms;
        *out = fold_week(now_week_ms - epoch_week_ms);
        return GC_OK;
    }
    default: return GC_ERR_ARG;
    }
}

int64_t gc_now_unix_ms(void)
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) return 0;
    if (ts.tv_sec < 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}
