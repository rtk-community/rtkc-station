/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Banc hors Station. Un point connu, un rover indépendant, GGA à 1 Hz.
 * Première ligne de l'entrée standard : latitude,longitude,hauteur ellipsoïdale.
 * Les coordonnées ne sont jamais recopiées dans le rapport. */
#include "gnss_codec/gc_geo.h"
#include "station/st_rover_gga.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    gc_llh ref;
    uint64_t span, seen, fixed, floating, first, heights, ages, rejected;
    unsigned last, consecutive;
    double h2, v2, worst_h, worst_v, max_age;
} point;

static bool decimal(const char *s, size_t n, int k, double *out)
{
    const char *f;
    size_t len;
    if (!st_gga_field(s, n, k, &f, &len) || !len) return false;
    bool neg = f[0] == '-';
    if (!st_gga_num(f + neg, len - neg, out) || *out > 100000) return false;
    if (neg) *out = -*out;
    return true;
}

static bool reference(point *p, const char *s, size_t n)
{
    const char *f;
    size_t len;
    return !memchr(s, '*', n) && decimal(s, n, 0, &p->ref.lat) && fabs(p->ref.lat) <= 90 &&
           decimal(s, n, 1, &p->ref.lon) && fabs(p->ref.lon) <= 180 &&
           decimal(s, n, 2, &p->ref.h) && !st_gga_field(s, n, 3, &f, &len);
}

static bool metres(const char *s, size_t n, int k, double *x)
{
    const char *f;
    size_t len;
    return decimal(s, n, k, x) && st_gga_field(s, n, k + 1, &f, &len) && len == 1 && *f == 'M';
}

static bool observe(point *p, const char *s, size_t n)
{
    st_gga g;
    const char *f;
    size_t len;
    double utc;
    if (n < 10 || memchr(s, '*', n) != s + n - 3 || !st_rover_gga_parse(s, n, &g) ||
        !st_gga_field(s, n, 6, &f, &len) || len != 1 || (g.quality && !g.has_pos) ||
        !st_gga_field(s, n, 1, &f, &len) || len < 6 || (len > 6 && f[6] != '.') ||
        !st_gga_num(f, len, &utc) || utc >= 240000) return false;
    for (int i = 0; i < 6; i++) if (f[i] < '0' || f[i] > '9') return false;
    unsigned t = (unsigned)utc;
    if (t % 100 >= 60 || t / 100 % 100 >= 60) return false;
    unsigned sec = t / 10000 * 3600 + t / 100 % 100 * 60 + t % 100;
    unsigned delta = p->seen ? (86400 + sec - p->last) % 86400 : 1;
    /* Pas de date dans GGA. Au-delà de 12 h, impossible de trancher. */
    if (!delta || delta >= 43200) return false;
    p->last = sec;
    p->span += delta;
    p->seen++;
    p->floating += g.quality == 5;
    double age;
    if (decimal(s, n, 13, &age) && age >= 0) {
        p->ages++;
        p->max_age = fmax(age, p->max_age);
    }
    if (g.quality != 4) return true;
    if (!p->fixed++) p->first = p->span - 1;
    double msl, geoid, e, north, up;
    bool vertical = metres(s, n, 9, &msl) && metres(s, n, 11, &geoid);
    gc_llh fix = {g.lat, g.lon, vertical ? msl + geoid : p->ref.h};
    gc_enu_delta(gc_llh_to_ecef(p->ref), gc_llh_to_ecef(fix), &e, &north, &up);
    p->h2 += e * e + north * north;
    p->worst_h = fmax(p->worst_h, hypot(e, north));
    if (vertical) {
        p->heights++;
        p->v2 += up * up;
        p->worst_v = fmax(p->worst_v, fabs(up));
    }
    return true;
}

enum { REJECT_LIMIT = 5 };

static bool feed(point *p, st_rover_gga *buf, uint8_t c)
{
    if (!st_rover_gga_feed(buf, &c, 1)) return true;
    if (observe(p, buf->last, buf->last_n)) {
        p->consecutive = 0;
        return true;
    }
    p->rejected++;
    /* Au démarrage, un rover sans solution peut ne pas encore connaître l'heure. */
    const char *f;
    size_t len;
    if (st_gga_field(buf->last, buf->last_n, 1, &f, &len) && !len &&
        st_gga_field(buf->last, buf->last_n, 6, &f, &len) && len == 1 && *f == '0') return true;
    return ++p->consecutive < REJECT_LIMIT;
}

#if defined(FUZZ_TEMOIN)
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t n)
{
    point p = {0};
    st_rover_gga buf = {0};
    (void)reference(&p, (const char *)data, n);
    for (size_t i = 0; i < n; i++) if (!feed(&p, &buf, data[i])) return 0;
    feed(&p, &buf, '\n');
    return 0;
}
#elif defined(TEST_TEMOIN)
#include <assert.h>

static bool sentence(point *p, const char *s)
{
    unsigned x = 0;
    for (size_t i = 0; s[i]; i++) x ^= (unsigned char)s[i];
    char line[128];
    snprintf(line, sizeof line, "$%s*%02X\r\n", s, x);
    st_rover_gga b = {0};
    for (size_t i = 0; line[i]; i++) if (!feed(p, &b, (uint8_t)line[i])) return false;
    return true;
}

int main(void)
{
    point p = {0};
    assert(!reference(&p, "91,0,0", 6));
    assert(reference(&p, "0,0,10", 6));
    sentence(&p, "GNGGA,235957,,,,,0,,,,,,,,");
    sentence(&p, "GNGGA,235958,0000,N,00000,E,5,12,1,7,M,4,M,,");
    sentence(&p, "GNGGA,000001,0000,N,00000,E,4,12,1,15,M,-4,M,2.1,");
    assert(p.seen == 3 && p.fixed == 1 && p.floating == 1 && p.first == 4 && p.span == 5);
    assert(p.heights == 1 && p.worst_h < 1e-7 && fabs(p.worst_v - 1) < 1e-6);
    sentence(&p, "GNGGA,000001,0000,N,00000,E,4,12,1,7,M,4,M,,");
    sentence(&p, "GNGGA,235959,,,,,0,,,,,,,,");
    sentence(&p, "GNGGA,240001,,,,,0,,,,,,,,");
    sentence(&p, "GNGGA,000002,0000,N,00000.00060,E,4,12,1,7,M,,M,,");
    assert(p.rejected == 3 && p.worst_h > 1.11 && p.worst_h < 1.12 && p.heights == 1);
    assert(p.ages == 1 && fabs(p.max_age - 2.1) < 1e-6 && p.span == 6);
    assert(!observe(&p, "$GNGGA,000003,,,,,0*zz", 22));
    assert(p.consecutive == 0);
    for (int i = 0; i < 30; i++) assert(sentence(&p, "GNGGA,,,,,,0,00,99.99,,,,,,"));
    assert(p.consecutive == 0 && p.rejected == 33);
    p.rejected = 3;
    assert(sentence(&p, "GNGGA,010000,,,,,0,,,,,,,,"));
    assert(sentence(&p, "GNGGA,000003,,,,,0,,,,,,,,"));
    assert(sentence(&p, "GNGGA,000004,,,,,0,,,,,,,,"));
    assert(sentence(&p, "GNGGA,000005,,,,,0,,,,,,,,"));
    assert(sentence(&p, "GNGGA,000006,,,,,0,,,,,,,,"));
    assert(!sentence(&p, "GNGGA,000007,,,,,0,,,,,,,,"));
    assert(p.consecutive == 5 && p.rejected == 8);
    return 0;
}
#else
static void number(const char *name, bool known, double value)
{
    printf(",\"%s\":", name);
    if (known) printf("%.5f", value);
    else printf("null");
}

static void report(const point *p)
{
    printf("{\"span_s\":%" PRIu64 ",\"observed\":%" PRIu64 ",\"missing_s\":%" PRIu64
           ",\"fixed\":%" PRIu64 ",\"float\":%" PRIu64 ",\"rejected\":%" PRIu64,
           p->span, p->seen, p->span - p->seen, p->fixed, p->floating, p->rejected);
    number("fix_pct_observed", p->seen, p->seen ? 100.0 * p->fixed / p->seen : 0);
    number("fix_pct_window", p->span, p->span ? 100.0 * p->fixed / p->span : 0);
    number("first_fix_s", p->fixed, (double)p->first);
    number("horizontal_rms_m", p->fixed, p->fixed ? sqrt(p->h2 / p->fixed) : 0);
    number("horizontal_max_m", p->fixed, p->worst_h);
    number("vertical_rms_m", p->heights, p->heights ? sqrt(p->v2 / p->heights) : 0);
    number("vertical_max_m", p->heights, p->worst_v);
    number("age_max_s", p->ages, p->max_age);
    printf(",\"heights\":%" PRIu64 ",\"ages\":%" PRIu64 "}\n", p->heights, p->ages);
    fflush(stdout);
}

int main(void)
{
    point p = {0};
    char line[96];
    if (!fgets(line, sizeof line, stdin) || !strchr(line, '\n') ||
        !reference(&p, line, strcspn(line, "\r\n"))) {
        fputs("Première ligne attendue : latitude,longitude,hauteur_ellipsoïdale_m\n", stderr);
        return 2;
    }
    st_rover_gga buf = {0};
    uint64_t next = 3600;
    for (int ch; (ch = getchar()) != EOF;) {
        if (!feed(&p, &buf, (uint8_t)ch)) goto rejected;
        if (p.span >= next) {
            report(&p);
            next += 3600;
        }
    }
    if (!feed(&p, &buf, '\n')) goto rejected;
    report(&p);
    return ferror(stdin) || ferror(stdout) || !p.seen ? 1 : 0;
rejected:
    fprintf(stderr, "Arrêt après %u relevés GGA rejetés de suite. "
                    "Vérifier les heures et le format avant de reprendre la mesure.\n", p.consecutive);
    return 1;
}
#endif
