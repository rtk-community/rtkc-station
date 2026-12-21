/* Repères de référence : port de crates/gnss-engine/src/frames.rs (sans frames::rtcm). */
#include "gnss_engine/ge_frames.h"

#include <string.h>

int ge_ref_frame_parse(const char *s, size_t n, ge_ref_frame *out)
{
    if ((!s && n) || !out) return GC_ERR_NULL;
    /* caractères ASCII alphanumériques seulement (les octets ≥ 0x80 appartiennent à des
     * caractères non ASCII et sont écartés), puis majuscules */
    char k[16];
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        bool alnum = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (!alnum) continue;
        if (m == sizeof k) return GC_NONE; /* plus long que tout nom reconnu */
        k[m++] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    static const char *const ITRF[] = {"ITRF2020", "IGS20", "ITRF", "WGS84"};
    static const char *const ETRF[] = {"ETRF2000", "ETRS89", "RGF93", "RGF93V2", "RGF93V2B"};
    for (size_t i = 0; i < sizeof ITRF / sizeof *ITRF; i++)
        if (strlen(ITRF[i]) == m && memcmp(ITRF[i], k, m) == 0) {
            *out = GE_FRAME_ITRF2020;
            return GC_OK;
        }
    for (size_t i = 0; i < sizeof ETRF / sizeof *ETRF; i++)
        if (strlen(ETRF[i]) == m && memcmp(ETRF[i], k, m) == 0) {
            *out = GE_FRAME_ETRF2000;
            return GC_OK;
        }
    return GC_NONE;
}

const char *ge_ref_frame_name(ge_ref_frame f)
{
    switch (f) {
    case GE_FRAME_ITRF2020: return "ITRF2020";
    case GE_FRAME_ETRF2000: return "ETRF2000";
    }
    return nullptr;
}

double ge_decimal_year(ge_epoch t) { return 2000.0 + (ge_epoch_mjd_utc(t) - 51544.5) / 365.25; }

#define MAS (1e-3 / 3600.0 * 3.141592653589793 / 180.0)
static const double T0[3] = {0.0538, 0.0518, -0.0822};
static const double TD[3] = {0.0001, 0.0, -0.0017};
static const double R0[3] = {2.106, 12.740, -20.592};
static const double RD[3] = {0.081, 0.490, -0.792};
#define D0 2.25
#define DD 0.11
#define EPOCH0 2015.0

void ge_frames_params(double year, double t[3], double r[3], double *d)
{
    double dt = year - EPOCH0;
    t[0] = T0[0] + TD[0] * dt;
    t[1] = T0[1] + TD[1] * dt;
    t[2] = T0[2] + TD[2] * dt;
    r[0] = (R0[0] + RD[0] * dt) * MAS;
    r[1] = (R0[1] + RD[1] * dt) * MAS;
    r[2] = (R0[2] + RD[2] * dt) * MAS;
    *d = (D0 + DD * dt) * 1e-9;
}

void ge_frames_helmert(const double p[3], const double t[3], const double r[3], double d, double out[3])
{
    double o0 = p[0] + t[0] + d * p[0] - r[2] * p[1] + r[1] * p[2];
    double o1 = p[1] + t[1] + r[2] * p[0] + d * p[1] - r[0] * p[2];
    double o2 = p[2] + t[2] - r[1] * p[0] + r[0] * p[1] + d * p[2];
    out[0] = o0;
    out[1] = o1;
    out[2] = o2;
}

void ge_itrf2020_to_etrf2000(const double p[3], double year, double out[3])
{
    double t[3], r[3], d;
    ge_frames_params(year, t, r, &d);
    ge_frames_helmert(p, t, r, d, out);
}

void ge_etrf2000_to_itrf2020(const double p[3], double year, double out[3])
{
    double x[3] = {p[0], p[1], p[2]}, y[3];
    for (int it = 0; it < 3; it++) {
        ge_itrf2020_to_etrf2000(x, year, y);
        for (int i = 0; i < 3; i++) x[i] -= y[i] - p[i];
    }
    out[0] = x[0];
    out[1] = x[1];
    out[2] = x[2];
}

void ge_ref_frame_from_itrf2020(ge_ref_frame f, const double p[3], ge_epoch t, double out[3])
{
    if (f == GE_FRAME_ETRF2000)
        ge_itrf2020_to_etrf2000(p, ge_decimal_year(t), out);
    else
        memmove(out, p, 3 * sizeof(double));
}

void ge_ref_frame_to_itrf2020(ge_ref_frame f, const double p[3], ge_epoch t, double out[3])
{
    if (f == GE_FRAME_ETRF2000)
        ge_etrf2000_to_itrf2020(p, ge_decimal_year(t), out);
    else
        memmove(out, p, 3 * sizeof(double));
}
