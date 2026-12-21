/* Port de `sat.rs`. */
#include "gnss_codec/gc_sat.h"

#include "gnss_codec/gc_rs.h"

#include <stdio.h>
#include <string.h>

gc_sat gc_sat_new(gc_constellation sys, uint8_t prn)
{
    gc_sat s = {sys, prn};
    return s;
}

char gc_sys_letter(gc_constellation sys)
{
    switch (sys) {
    case GC_GPS: return 'G';
    case GC_GLONASS: return 'R';
    case GC_GALILEO: return 'E';
    case GC_BEIDOU: return 'C';
    case GC_QZSS: return 'J';
    case GC_SBAS: return 'S';
    case GC_NAVIC: return 'I';
    default: return 0;
    }
}

int gc_sys_from_letter(uint32_t c, gc_constellation *out)
{
    gc_constellation k;
    switch (c) {
    case 'G': k = GC_GPS; break;
    case 'R': k = GC_GLONASS; break;
    case 'E': k = GC_GALILEO; break;
    case 'C': k = GC_BEIDOU; break;
    case 'J': k = GC_QZSS; break;
    case 'S': k = GC_SBAS; break;
    case 'I': k = GC_NAVIC; break;
    default: return GC_NONE;
    }
    if (out) *out = k;
    return GC_OK;
}

int gc_sat_parse(const char *s, size_t len, gc_sat *out)
{
    if (!out || (!s && len)) return GC_ERR_NULL;
    uint32_t cp;
    size_t w = gc_utf8_decode((const uint8_t *)s, len, &cp);
    if (!w) return GC_NONE;
    gc_constellation sys;
    if (gc_sys_from_letter(cp, &sys) != GC_OK) return GC_NONE;
    size_t a, e;
    gc_str_trim(s + w, len - w, &a, &e);
    uint8_t prn;
    if (!gc_parse_u8(s + w + a, e - a, &prn) || prn == 0) return GC_NONE;
    out->sys = sys;
    out->prn = prn;
    return GC_OK;
}

size_t gc_sat_format(gc_sat s, char *out, size_t cap)
{
    char l = gc_sys_letter(s.sys);
    int n = snprintf(out, cap, "%c%02u", l ? l : '?', (unsigned)s.prn);
    return n < 0 ? 0 : (size_t)n;
}

int gc_sat_cmp(gc_sat a, gc_sat b)
{
    if (a.sys != b.sys) return a.sys < b.sys ? -1 : 1;
    return (a.prn > b.prn) - (a.prn < b.prn);
}

gc_signal gc_signal_new(uint8_t band, uint32_t attr)
{
    gc_signal s = {band, attr};
    return s;
}

int gc_signal_parse(const char *s, size_t len, gc_signal *out)
{
    if (!out || (!s && len)) return GC_ERR_NULL;
    /* Chaîne absente et vide : rien à lire. On ne forme pas d'adresse sur un pointeur nul. */
    if (!s) return GC_NONE;
    size_t a, e;
    gc_str_trim(s, len, &a, &e);
    const char *p = s + a;
    size_t n = e - a;
    if (n && (p[0] == 'L' || p[0] == 'C' || p[0] == 'D' || p[0] == 'S')) {
        p++;
        n--;
    }
    /* `char::to_digit(10)` : chiffre ASCII seulement. */
    if (!n || p[0] < '0' || p[0] > '9') return GC_NONE;
    uint8_t band = (uint8_t)(p[0] - '0');
    uint32_t cp;
    size_t w = gc_utf8_decode((const uint8_t *)p + 1, n - 1, &cp);
    if (!w) return GC_NONE;
    out->band = band;
    out->attr = cp;
    return GC_OK;
}

size_t gc_signal_format(gc_signal s, char *out, size_t cap)
{
    uint8_t u[4];
    size_t w = gc_utf8_encode(s.attr, u);
    if (!w) {
        /* Point de code invalide : U+FFFD (inaccessible depuis `Signal::parse`). */
        w = gc_utf8_encode(0xFFFD, u);
    }
    char tmp[16];
    int n = snprintf(tmp, sizeof tmp, "%u", (unsigned)s.band);
    memcpy(tmp + n, u, w);
    size_t total = (size_t)n + w;
    if (cap) {
        size_t c = total < cap - 1 ? total : cap - 1;
        memcpy(out, tmp, c);
        out[c] = 0;
    }
    return total;
}

int gc_signal_cmp(gc_signal a, gc_signal b)
{
    if (a.band != b.band) return a.band < b.band ? -1 : 1;
    return (a.attr > b.attr) - (a.attr < b.attr);
}

bool gc_signal_eq(gc_signal a, gc_signal b) { return a.band == b.band && a.attr == b.attr; }

int gc_frequency(gc_constellation sys, uint8_t band, bool has_channel, int8_t glo_channel,
                 double *out)
{
    if (!out) return GC_ERR_NULL;
    double f;
    bool gqs = sys == GC_GPS || sys == GC_QZSS || sys == GC_SBAS;
    bool gq = sys == GC_GPS || sys == GC_QZSS;
    if (gqs && band == 1) f = 1575.42e6;
    else if (gq && band == 2) f = 1227.60e6;
    else if (gqs && band == 5) f = 1176.45e6;
    else if (sys == GC_QZSS && band == 6) f = 1278.75e6;
    else if (sys == GC_GLONASS && band == 1) {
        if (!has_channel) return GC_NONE;
        f = 1602.0e6 + (double)glo_channel * 562.5e3;
    } else if (sys == GC_GLONASS && band == 2) {
        if (!has_channel) return GC_NONE;
        f = 1246.0e6 + (double)glo_channel * 437.5e3;
    } else if (sys == GC_GLONASS && band == 3) f = 1202.025e6;
    else if (sys == GC_GLONASS && band == 4) f = 1600.995e6;
    else if (sys == GC_GLONASS && band == 6) f = 1248.06e6;
    else if (sys == GC_GALILEO && band == 1) f = 1575.42e6;
    else if (sys == GC_GALILEO && band == 5) f = 1176.45e6;
    else if (sys == GC_GALILEO && band == 6) f = 1278.75e6;
    else if (sys == GC_GALILEO && band == 7) f = 1207.14e6;
    else if (sys == GC_GALILEO && band == 8) f = 1191.795e6;
    else if (sys == GC_BEIDOU && band == 1) f = 1575.42e6;
    else if (sys == GC_BEIDOU && band == 2) f = 1561.098e6;
    else if (sys == GC_BEIDOU && band == 5) f = 1176.45e6;
    else if (sys == GC_BEIDOU && band == 6) f = 1268.52e6;
    else if (sys == GC_BEIDOU && band == 7) f = 1207.14e6;
    else if (sys == GC_BEIDOU && band == 8) f = 1191.795e6;
    else if (sys == GC_NAVIC && band == 5) f = 1176.45e6;
    else if (sys == GC_NAVIC && band == 9) f = 2492.028e6;
    else return GC_NONE;
    *out = f;
    return GC_OK;
}

int gc_wavelength(gc_constellation sys, uint8_t band, bool has_channel, int8_t glo_channel,
                  double *out)
{
    if (!out) return GC_ERR_NULL;
    double f;
    int rc = gc_frequency(sys, band, has_channel, glo_channel, &f);
    if (rc != GC_OK) return rc;
    *out = GC_C / f;
    return GC_OK;
}
