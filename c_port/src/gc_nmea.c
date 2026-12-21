/* Port de `nmea.rs`. */
#include "gnss_codec/gc_nmea.h"

#include "gnss_codec/gc_rs.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

uint8_t gc_nmea_checksum(const char *body, size_t len)
{
    uint8_t acc = 0;
    for (size_t k = 0; k < len; k++) acc ^= (uint8_t)body[k];
    return acc;
}

int gc_build_gga(double lat, double lon, double alt_m, uint32_t h, uint32_t m, double s,
                 char *out, size_t cap, size_t *out_len)
{
    gc_gga_fields g = {lat, lon, alt_m, h, m, s, 1, 12, 1.0, false, 0.0};
    return gc_build_gga_full(&g, out, cap, out_len);
}

/* Minutes arrondies à la précision écrite avant de séparer les degrés. */
static void split(double abs_deg, double *deg, double *min)
{
    double total_min = round(abs_deg * 60.0 * 1e7) / 1e7;
    double d = floor(total_min / 60.0);
    *deg = d;
    *min = total_min - d * 60.0;
}

/* Tampon de construction borné : rien n'est écrit au-delà. */
typedef struct {
    char *p;
    size_t cap, n;
} sbuf;

static void sb_put(sbuf *b, const char *s, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        if (b->n < b->cap) b->p[b->n] = s[k];
        b->n++;
    }
}

static void sb_str(sbuf *b, const char *s) { sb_put(b, s, strlen(s)); }

static void sb_fixed(sbuf *b, double v, int prec, int width, bool zero)
{
    char tmp[512];
    size_t n = gc_fmt_fixed(tmp, sizeof tmp, v, prec, width, zero);
    sb_put(b, tmp, n < sizeof tmp ? n : sizeof tmp - 1);
}

static void sb_uint(sbuf *b, unsigned long long v, int width)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof tmp, "%0*llu", width, v);
    sb_put(b, tmp, (size_t)n);
}

int gc_build_gga_full(const gc_gga_fields *g, char *out, size_t cap, size_t *out_len)
{
    if (!g || (!out && cap)) return GC_ERR_NULL;
    double lat_deg, lat_min, lon_deg, lon_min;
    split(fabs(g->lat), &lat_deg, &lat_min);
    split(fabs(g->lon), &lon_deg, &lon_min);
    /* Corps (entre « $ » et « * ») construit d'abord dans un tampon local assez grand : chaque
     * flottant fait au plus ~330 caractères. */
    char body[4096];
    sbuf b = {body, sizeof body, 0};
    sb_str(&b, "GPGGA,");
    sb_uint(&b, g->utc_h, 2);
    sb_uint(&b, g->utc_m, 2);
    sb_fixed(&b, g->utc_s, 2, 5, true);
    sb_str(&b, ",");
    sb_uint(&b, gc_f64_as_u32(lat_deg), 2);
    sb_fixed(&b, lat_min, 7, 10, true);
    sb_str(&b, g->lat >= 0.0 ? ",N," : ",S,");
    sb_uint(&b, gc_f64_as_u32(lon_deg), 3);
    sb_fixed(&b, lon_min, 7, 10, true);
    sb_str(&b, g->lon >= 0.0 ? ",E," : ",W,");
    sb_uint(&b, g->quality, 0);
    sb_str(&b, ",");
    sb_uint(&b, g->nsats, 2);
    sb_str(&b, ",");
    sb_fixed(&b, g->hdop, 1, 0, false);
    sb_str(&b, ",");
    sb_fixed(&b, g->alt_m, 3, 0, false);
    sb_str(&b, ",M,0.0,M,");
    if (g->has_diff_age) {
        sb_fixed(&b, g->diff_age_s, 1, 0, false);
        sb_str(&b, ",0000");
    } else {
        sb_str(&b, ",");
    }
    size_t blen = b.n < sizeof body ? b.n : sizeof body;
    char tail[8];
    snprintf(tail, sizeof tail, "*%02X\r\n", gc_nmea_checksum(body, blen));
    size_t total, with_nul;
    if (ckd_add(&total, blen, strlen(tail) + 1) || ckd_add(&with_nul, total, (size_t)1))
        return GC_ERR_BUF;
    if (out_len) *out_len = total;
    if (with_nul > cap) {
        if (cap) out[0] = 0;
        return GC_ERR_BUF;
    }
    out[0] = '$';
    memcpy(out + 1, body, blen);
    memcpy(out + 1 + blen, tail, strlen(tail));
    out[total] = 0;
    return GC_OK;
}

static bool is_hex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static unsigned hexval(char c)
{
    if (c >= '0' && c <= '9') return (unsigned)(c - '0');
    if (c >= 'a' && c <= 'f') return (unsigned)(c - 'a' + 10);
    return (unsigned)(c - 'A' + 10);
}

/* `dm` : « ddmm.mmmm » (deg_len chiffres de degrés). */
static bool dm(const char *v, size_t n, size_t deg_len, double *out)
{
    for (size_t k = 0; k < n; k++)
        if ((unsigned char)v[k] >= 0x80) return false;
    if (n < deg_len + 2) return false;
    for (size_t k = 0; k < n; k++)
        if (!((v[k] >= '0' && v[k] <= '9') || v[k] == '.')) return false;
    double d, m;
    if (!gc_parse_f64(v, deg_len, &d)) return false;
    if (!gc_parse_f64(v + deg_len, n - deg_len, &m)) return false;
    if (!(m < 60.0)) return false;
    *out = d + m / 60.0;
    return true;
}

#define MAX_FIELDS 10

int gc_parse_gga(const char *line, size_t len, gc_gga *out)
{
    if (!out || (!line && len)) return GC_ERR_NULL;
    size_t a, e;
    gc_str_trim(line, len, &a, &e);
    if (a == e || line[a] != '$') return GC_NONE;
    const char *body = line + a + 1;
    size_t blen = e - a - 1;
    const char *star = memchr(body, '*', blen);
    if (star) {
        const char *cs = star + 1;
        size_t cslen = blen - (size_t)(star - body) - 1;
        blen = (size_t)(star - body);
        /* `cs.get(..2)` puis `u8::from_str_radix(_, 16)` (un « + » de tête est admis). */
        if (cslen < 2) return GC_NONE;
        unsigned v;
        if (cs[0] == '+' && is_hex(cs[1]))
            v = hexval(cs[1]);
        else if (is_hex(cs[0]) && is_hex(cs[1]))
            v = hexval(cs[0]) * 16 + hexval(cs[1]);
        else
            return GC_NONE;
        if (v != gc_nmea_checksum(body, blen)) return GC_NONE;
    }
    /* Découpe sur « , » : les 10 premiers champs suffisent, on compte les autres. */
    const char *f[MAX_FIELDS];
    size_t fl[MAX_FIELDS];
    size_t nf = 0, start = 0;
    for (size_t k = 0; k <= blen; k++) {
        if (k == blen || body[k] == ',') {
            if (nf < MAX_FIELDS) {
                f[nf] = body + start;
                fl[nf] = k - start;
            }
            nf++;
            start = k + 1;
        }
    }
    if (nf < 10 || fl[0] < 3 || memcmp(f[0] + fl[0] - 3, "GGA", 3) != 0) return GC_NONE;
    double lat, lon;
    if (!dm(f[2], fl[2], 2, &lat)) return GC_NONE;
    if (fl[3] == 1 && f[3][0] == 'S') lat = -lat;
    if (!dm(f[4], fl[4], 3, &lon)) return GC_NONE;
    if (fl[5] == 1 && f[5][0] == 'W') lon = -lon;
    if (fabs(lat) > 90.0 || fabs(lon) > 180.0) return GC_NONE;
    gc_gga g;
    g.lat = lat;
    g.lon = lon;
    if (!gc_parse_u8(f[6], fl[6], &g.quality)) g.quality = 0;
    if (!gc_parse_u8(f[7], fl[7], &g.satellites)) g.satellites = 0;
    g.has_hdop = gc_parse_f64(f[8], fl[8], &g.hdop) && isfinite(g.hdop);
    if (!g.has_hdop) g.hdop = 0.0;
    g.has_alt = gc_parse_f64(f[9], fl[9], &g.alt_m) && isfinite(g.alt_m);
    if (!g.has_alt) g.alt_m = 0.0;
    *out = g;
    return GC_OK;
}
