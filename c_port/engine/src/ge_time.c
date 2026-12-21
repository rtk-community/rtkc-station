/* Échelles de temps : port de crates/gnss-engine/src/time.rs. */
#include "gnss_engine/ge_time.h"

#include <inttypes.h>
#include <math.h>
#include <stdckdint.h>
#include <stdio.h>
#include <string.h>

#include "gnss_codec/gc_rs.h"
#include "gnss_codec/gc_time.h"

#define SEC_LIMIT (INT64_C(1) << 50)
#define YEAR_LIMIT INT64_C(1000000)
#define MAX_LEAP_STEP_S 2

static inline int64_t sat_add(int64_t a, int64_t b)
{
    int64_t r;
    if (ckd_add(&r, a, b)) return b > 0 ? INT64_MAX : INT64_MIN;
    return r;
}
static inline int64_t sat_sub(int64_t a, int64_t b)
{
    int64_t r;
    if (ckd_sub(&r, a, b)) return b < 0 ? INT64_MAX : INT64_MIN;
    return r;
}
static inline int64_t sat_mul(int64_t a, int64_t b)
{
    int64_t r;
    if (ckd_mul(&r, a, b)) return (a < 0) != (b < 0) ? INT64_MIN : INT64_MAX;
    return r;
}

/* ---- Calendrier ---------------------------------------------------------------------------- */
int64_t ge_days_from_civil(int64_t y, uint32_t m, uint32_t d)
{
    y = y > YEAR_LIMIT ? YEAR_LIMIT : y < -YEAR_LIMIT ? -YEAR_LIMIT : y;
    if (m <= 2) y -= 1;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t mp = ((int64_t)m + 9) % 12;
    int64_t doy = (153 * mp + 2) / 5 + (int64_t)d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void ge_civil_from_days(int64_t z, int64_t *y, uint32_t *m, uint32_t *d)
{
    z = gc_wrap_add(z, 719468);
    int64_t era = (z >= 0 ? z : gc_wrap_sub(z, 146096)) / 146097;
    int64_t doe = gc_wrap_sub(z, gc_wrap_mul(era, 146097));
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = gc_wrap_add(yoe, gc_wrap_mul(era, 400));
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    uint32_t dd = (uint32_t)(doy - (153 * mp + 2) / 5 + 1);
    uint32_t mm = (uint32_t)(mp < 10 ? mp + 3 : mp - 9);
    if (y) *y = mm <= 2 ? gc_wrap_add(yy, 1) : yy;
    if (m) *m = mm;
    if (d) *d = dd;
}

static int64_t days_gps(int64_t y, uint32_t m, uint32_t d) { return ge_days_from_civil(y, m, d) * GE_DAY_S - GE_GPS_EPOCH_UNIX; }

typedef struct {
    int16_t y;
    uint8_t m;
    int8_t leap;
} leap_row;
static const leap_row LEAP_ROWS[] = {
    {2017, 1, 18}, {2015, 7, 17}, {2012, 7, 16}, {2009, 1, 15}, {2006, 1, 14}, {1999, 1, 13},
    {1997, 7, 12}, {1996, 1, 11}, {1994, 7, 10}, {1993, 7, 9},  {1992, 7, 8},  {1991, 1, 7},
    {1990, 1, 6},  {1988, 1, 5},  {1985, 7, 4},  {1983, 7, 3},  {1982, 7, 2},  {1981, 7, 1},
};
#define N_LEAPS (sizeof LEAP_ROWS / sizeof LEAP_ROWS[0])

static int64_t leap_start(size_t k) { return days_gps(LEAP_ROWS[k].y, LEAP_ROWS[k].m, 1); }

int64_t ge_table_leap_seconds(int64_t gps_sec)
{
    for (size_t k = 0; k < N_LEAPS; k++)
        if (gps_sec >= leap_start(k) + LEAP_ROWS[k].leap) return LEAP_ROWS[k].leap;
    return 0;
}

static int64_t table_leap_seconds_utc(int64_t nominal)
{
    for (size_t k = 0; k < N_LEAPS; k++)
        if (nominal >= leap_start(k)) return LEAP_ROWS[k].leap;
    return 0;
}

int64_t ge_resolve_week(int64_t truncated, uint32_t bits, int64_t near_week)
{
    int64_t m = INT64_C(1) << (bits < 30 ? bits : 30);
    int64_t d = gc_rem_euclid(gc_wrap_sub(truncated, near_week), m);
    return d > m / 2 ? gc_wrap_sub(gc_wrap_add(near_week, d), m) : gc_wrap_add(near_week, d);
}

double ge_fold_week(double dt)
{
    double w = (double)GE_WEEK_S;
    if (dt > w / 2.0) return dt - w;
    if (dt < -w / 2.0) return dt + w;
    return dt;
}

/* ---- Sources ------------------------------------------------------------------------------- */
ge_leap_announcement ge_leap_announcement_from_week_day(int64_t wn_lsf, int64_t dn, int64_t after_s)
{
    return (ge_leap_announcement){sat_add(sat_mul(wn_lsf, GE_WEEK_S), gc_wrap_mul(dn, GE_DAY_S)), after_s};
}

void ge_leap_source_init(ge_leap_source *s)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
}

static ge_leap_source GLOBAL = {.publish = true};

ge_leap_source *ge_leap_global(void) { return &GLOBAL; }

static const ge_leap_source *src(const ge_leap_source *s) { return s ? s : &GLOBAL; }

int64_t ge_leap_at_gps(const ge_leap_source *s, int64_t gps_sec)
{
    s = src(s);
    if (s->active)
        for (size_t k = s->n_ev; k-- > 0;)
            if (gps_sec >= sat_add(s->ev_start[k], s->ev_leap[k])) return s->ev_leap[k];
    return ge_table_leap_seconds(gps_sec);
}

int64_t ge_leap_at_utc_nominal(const ge_leap_source *s, int64_t nominal)
{
    s = src(s);
    if (s->active)
        for (size_t k = s->n_ev; k-- > 0;)
            if (nominal >= s->ev_start[k]) return s->ev_leap[k];
    return table_leap_seconds_utc(nominal);
}

int64_t ge_leap_seconds(int64_t gps_sec) { return ge_leap_at_gps(&GLOBAL, gps_sec); }

static bool plausible(int64_t v, int64_t table)
{
    if (!(v >= 0 && v <= 100)) return false;
    int64_t d = v - table;
    return (d < 0 ? -d : d) <= MAX_LEAP_STEP_S;
}

static void ev_add(ge_leap_source *s, int64_t start, int64_t leap)
{
    size_t w = 0;
    for (size_t k = 0; k < s->n_ev; k++)
        if (s->ev_start[k] != start) {
            s->ev_start[w] = s->ev_start[k];
            s->ev_leap[w] = s->ev_leap[k];
            w++;
        }
    s->n_ev = w;
    s->ev_start[s->n_ev] = start;
    s->ev_leap[s->n_ev] = leap;
    s->n_ev++;
}

bool ge_leap_observe(ge_leap_source *s, const ge_leap_observation *o)
{
    if (!s || !o) return false;
    s->has_last = true;
    s->last = *o;
    int64_t t = o->at.sec;
    int64_t table_now = ge_table_leap_seconds(t);
    int64_t tbl_next = o->has_next ? table_leap_seconds_utc(o->next.utc_nominal) : 0;
    bool disagree = o->current_s != table_now || (o->has_next && o->next.after_s != tbl_next);
    if (disagree) s->disagreements++;
    if (!plausible(o->current_s, table_now) || (o->has_next && !plausible(o->next.after_s, tbl_next))) {
        s->rejected++;
        return false;
    }
    if (!o->validated) return false;
    int64_t last_start = leap_start(0);
    int64_t add_s[2], add_l[2];
    size_t n_add = 0;
    if (t >= last_start + LEAP_ROWS[0].leap && ge_leap_at_gps(s, t) != o->current_s) {
        add_s[n_add] = t - o->current_s;
        add_l[n_add++] = o->current_s;
    }
    if (o->has_next && o->next.utc_nominal > last_start &&
        ge_leap_at_utc_nominal(s, o->next.utc_nominal) != o->next.after_s) {
        add_s[n_add] = o->next.utc_nominal;
        add_l[n_add++] = o->next.after_s;
    }
    if (n_add == 0) return false;
    for (size_t k = 0; k < n_add; k++) ev_add(s, add_s[k], add_l[k]);
    /* tri des couples (début, saut) : les débuts sont distincts */
    for (size_t k = 1; k < s->n_ev; k++) {
        int64_t a = s->ev_start[k], b = s->ev_leap[k];
        size_t j = k;
        while (j > 0 && (s->ev_start[j - 1] > a || (s->ev_start[j - 1] == a && s->ev_leap[j - 1] > b))) {
            s->ev_start[j] = s->ev_start[j - 1];
            s->ev_leap[j] = s->ev_leap[j - 1];
            j--;
        }
        s->ev_start[j] = a;
        s->ev_leap[j] = b;
    }
    if (s->n_ev > GE_MAX_SIGNAL_LEAPS) {
        size_t excess = s->n_ev - GE_MAX_SIGNAL_LEAPS;
        memmove(s->ev_start, s->ev_start + excess, GE_MAX_SIGNAL_LEAPS * sizeof(int64_t));
        memmove(s->ev_leap, s->ev_leap + excess, GE_MAX_SIGNAL_LEAPS * sizeof(int64_t));
        s->n_ev = GE_MAX_SIGNAL_LEAPS;
    }
    s->active = true;
    if (s->publish) {
        gc_leap tab[GE_MAX_SIGNAL_LEAPS];
        for (size_t k = 0; k < s->n_ev; k++) tab[k] = (gc_leap){gc_wrap_add(s->ev_start[k], GE_GPS_EPOCH_UNIX), s->ev_leap[k]};
        int rc = gc_set_signal_leaps(tab, s->n_ev);
        (void)rc; /* le Rust n'a pas d'échec ici ; en C, table précédente conservée */
    }
    return true;
}

void ge_leap_status_get(const ge_leap_source *s, ge_leap_status *st)
{
    if (!st) return;
    s = src(s);
    memset(st, 0, sizeof *st);
    st->n_signal_leaps = s->n_ev;
    for (size_t k = 0; k < s->n_ev; k++) {
        st->signal_start[k] = s->ev_start[k];
        st->signal_leap[k] = s->ev_leap[k];
    }
    st->disagreements = s->disagreements;
    st->rejected = s->rejected;
    st->has_last = s->has_last;
    st->last = s->last;
}

bool ge_leap_disagrees(const ge_leap_source *s) { return src(s)->disagreements > 0; }

/* ---- Époque -------------------------------------------------------------------------------- */
ge_epoch ge_epoch_new(int64_t sec, double frac)
{
    ge_epoch e = {sec, frac};
    if (!(frac >= 0.0 && frac < 1.0)) {
        double f = floor(e.frac);
        e.sec = sat_add(e.sec, gc_f64_as_i64(f));
        e.frac -= f;
        if (e.frac >= 1.0) {
            e.sec = sat_add(e.sec, 1);
            e.frac -= 1.0;
        }
    }
    e.sec = e.sec < -SEC_LIMIT ? -SEC_LIMIT : e.sec > SEC_LIMIT ? SEC_LIMIT : e.sec;
    return e;
}

ge_epoch ge_epoch_from_gps(int64_t week, double tow) { return ge_epoch_new(sat_mul(week, GE_WEEK_S), tow); }

void ge_epoch_to_gps(ge_epoch e, int64_t *week, double *tow)
{
    int64_t w = gc_div_euclid(e.sec, GE_WEEK_S);
    if (week) *week = w;
    if (tow) *tow = (double)(e.sec - w * GE_WEEK_S) + e.frac;
}

ge_epoch ge_epoch_from_gst(int64_t week, double tow) { return ge_epoch_from_gps(sat_add(week, GE_GST_WEEK0_GPS), tow); }

ge_epoch ge_epoch_from_bdt(int64_t week, double tow)
{
    return ge_epoch_new(sat_add(sat_mul(sat_add(week, GE_BDT_WEEK0_GPS), GE_WEEK_S), GE_BDT_GPS_OFFSET_S), tow);
}

void ge_epoch_to_bdt(ge_epoch e, int64_t *week, double *tow)
{
    ge_epoch b = ge_epoch_new(gc_wrap_sub(e.sec, GE_BDT_GPS_OFFSET_S), e.frac);
    int64_t w;
    ge_epoch_to_gps(b, &w, tow);
    if (week) *week = gc_wrap_sub(w, GE_BDT_WEEK0_GPS);
}

ge_epoch ge_epoch_from_unix_utc(double unix_s, const ge_leap_source *leaps)
{
    double whole = floor(unix_s);
    int64_t nominal = sat_sub(gc_f64_as_i64(whole), GE_GPS_EPOCH_UNIX);
    return ge_epoch_new(gc_wrap_add(nominal, ge_leap_at_utc_nominal(leaps, nominal)), unix_s - whole);
}

ge_epoch ge_epoch_from_utc(int64_t y, uint32_t m, uint32_t d, uint32_t h, uint32_t min, double s)
{
    int64_t days = ge_days_from_civil(y, m, d);
    return ge_epoch_from_unix_utc((double)(days * GE_DAY_S + (int64_t)h * 3600 + (int64_t)min * 60) + s, nullptr);
}

double ge_epoch_to_unix_utc(ge_epoch e, const ge_leap_source *leaps)
{
    return (double)gc_wrap_add(gc_wrap_sub(e.sec, ge_leap_at_gps(leaps, e.sec)), GE_GPS_EPOCH_UNIX) + e.frac;
}

static ge_civil civil_of(int64_t u, double frac)
{
    ge_civil c;
    int64_t days = gc_div_euclid(u, GE_DAY_S);
    int64_t sod = u - days * GE_DAY_S;
    ge_civil_from_days(days, &c.y, &c.m, &c.d);
    c.h = (uint32_t)(sod / 3600);
    c.min = (uint32_t)((sod % 3600) / 60);
    c.s = (double)(sod % 60) + frac;
    return c;
}

ge_civil ge_epoch_to_utc(ge_epoch e, const ge_leap_source *leaps)
{
    return civil_of(gc_wrap_add(gc_wrap_sub(e.sec, ge_leap_at_gps(leaps, e.sec)), GE_GPS_EPOCH_UNIX), e.frac);
}

ge_civil ge_epoch_to_gps_civil(ge_epoch e) { return civil_of(gc_wrap_add(e.sec, GE_GPS_EPOCH_UNIX), e.frac); }

ge_epoch ge_epoch_from_gps_civil(int64_t y, uint32_t m, uint32_t d, uint32_t h, uint32_t min, double s)
{
    int64_t days = ge_days_from_civil(y, m, d);
    return ge_epoch_new(days * GE_DAY_S + (int64_t)h * 3600 + (int64_t)min * 60 - GE_GPS_EPOCH_UNIX, s);
}

ge_epoch ge_epoch_from_glonass_tod(double tod_s, ge_epoch near, const ge_leap_source *leaps)
{
    double day = (double)GE_DAY_S;
    double near_utc = ge_epoch_to_unix_utc(near, leaps) + 3.0 * 3600.0;
    double day0 = floor(near_utc / day) * day;
    double t = day0 + tod_s;
    if (t - near_utc > day / 2.0)
        t -= day;
    else if (near_utc - t > day / 2.0)
        t += day;
    return ge_epoch_from_unix_utc(t - 3.0 * 3600.0, leaps);
}

/* `f64::rem_euclid`. */
static double rem_euclid_f(double x, double rhs)
{
    double r = fmod(x, rhs);
    return r < 0.0 ? r + fabs(rhs) : r;
}

double ge_epoch_to_glonass_tod(ge_epoch e, const ge_leap_source *leaps)
{
    double u = ge_epoch_to_unix_utc(e, leaps) + 3.0 * 3600.0;
    return rem_euclid_f(u, (double)GE_DAY_S);
}

ge_epoch ge_epoch_add_secs(ge_epoch e, double dt) { return ge_epoch_new(e.sec, e.frac + dt); }

double ge_epoch_diff(ge_epoch a, ge_epoch b) { return (double)gc_wrap_sub(a.sec, b.sec) + (a.frac - b.frac); }

double ge_epoch_mjd_utc(ge_epoch e) { return ge_epoch_to_unix_utc(e, nullptr) / (double)GE_DAY_S + 40587.0; }

double ge_epoch_julian_centuries_tt(ge_epoch e)
{
    double jd_tt = ((double)e.sec + e.frac + GE_TT_GPS_OFFSET_S) / (double)GE_DAY_S + 2444244.5;
    return (jd_tt - 2451545.0) / 36525.0;
}

double ge_epoch_gmst(ge_epoch e)
{
    double day = (double)GE_DAY_S;
    double jd_ut = ge_epoch_to_unix_utc(e, nullptr) / day + 2440587.5;
    double jd0 = floor(jd_ut - 0.5) + 0.5;
    double ut_s = (jd_ut - jd0) * day;
    double t = (jd0 - 2451545.0) / 36525.0;
    double gmst0 = 24110.54841 + 8640184.812866 * t + 0.093104 * t * t - 6.2e-6 * t * t * t;
    double gmst_s = gmst0 + 1.002737909350795 * ut_s;
    return (rem_euclid_f(gmst_s, day) / day) * 6.283185307179586;
}

int ge_epoch_partial_cmp(ge_epoch a, ge_epoch b)
{
    if (a.sec != b.sec) return a.sec < b.sec ? -1 : 1;
    if (a.frac < b.frac) return -1;
    if (a.frac > b.frac) return 1;
    if (a.frac == b.frac) return 0;
    return 2;
}

size_t ge_epoch_format(ge_epoch e, char *out, size_t cap)
{
    ge_civil c = ge_epoch_to_utc(e, nullptr);
    char sbuf[400];
    gc_fmt_fixed(sbuf, sizeof sbuf, c.s, 3, 6, true);
    int n = snprintf(out, cap, "%04" PRId64 "-%02" PRIu32 "-%02" PRIu32 "T%02" PRIu32 ":%02" PRIu32 ":%sZ", c.y,
                     c.m, c.d, c.h, c.min, sbuf);
    return n < 0 ? 0 : (size_t)n;
}
