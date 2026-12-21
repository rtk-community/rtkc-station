/* Port de `crs.rs`. */
#include "gnss_codec/gc_crs.h"

#include "gnss_codec/gc_bits.h"

#include <string.h>

static bool read_name(gc_bitreader *r, char name[32], size_t *name_len)
{
    uint64_t n, b;
    if (!gc_br_u(r, 5, &n)) return false;
    char tmp[32];
    size_t k = 0;
    for (uint64_t i = 0; i < n; i++) {
        if (!gc_br_u(r, 8, &b)) return false;
        if (b == 0) continue;
        tmp[k++] = ((b >= 0x21 && b <= 0x7E) || b == 0x20) ? (char)b : '?';
    }
    /* `trim` : seuls des espaces ASCII peuvent rester en bord. */
    size_t a = 0, e = k;
    while (a < e && tmp[a] == ' ') a++;
    while (e > a && tmp[e - 1] == ' ') e--;
    memcpy(name, tmp + a, e - a);
    name[e - a] = 0;
    *name_len = e - a;
    return true;
}

int gc_decode_crs(const uint8_t *payload, size_t len, gc_announced_crs *out)
{
    if (!out || (!payload && len)) return GC_ERR_NULL;
    gc_bitreader r;
    gc_br_init(&r, payload, len);
    gc_announced_crs c;
    memset(&c, 0, sizeof c);
    uint64_t t, v;
    if (!gc_br_u(&r, 12, &t)) return GC_NONE;
    c.msg_type = (uint16_t)t;
    if (c.msg_type == GC_MSG_SERVICE_CRS) {
        if (!read_name(&r, c.name, &c.name_len)) return GC_NONE;
        if (!gc_br_u(&r, 16, &v)) return GC_NONE;
        c.has_coord_epoch_raw = v != 0;
        c.coord_epoch_raw = c.has_coord_epoch_raw ? (uint16_t)v : 0;
    } else if (c.msg_type == GC_MSG_RTCM_CRS) {
        if (!read_name(&r, c.name, &c.name_len)) return GC_NONE;
        if (!gc_br_bool(&r, &c.plate_fixed)) return GC_NONE;
        if (!gc_br_u(&r, 5, &v)) return GC_NONE;
        c.has_plate_fixed = true;
        c.has_plate = true;
        c.plate = (uint8_t)v;
    } else {
        return GC_NONE;
    }
    *out = c;
    return GC_OK;
}

int gc_encode_service_crs(const char *name, size_t name_len, uint16_t coord_epoch_raw,
                          uint8_t *out, size_t cap, size_t *out_len)
{
    if ((!name && name_len) || (!out && cap)) return GC_ERR_NULL;
    size_t n = name_len < 31 ? name_len : 31;
    gc_bitwriter w;
    gc_bw_init(&w, out, cap);
    gc_bw_u(&w, GC_MSG_SERVICE_CRS, 12);
    gc_bw_u(&w, n, 5);
    for (size_t k = 0; k < n; k++) gc_bw_u(&w, (uint8_t)name[k], 8);
    gc_bw_u(&w, coord_epoch_raw, 16);
    if (out_len) *out_len = gc_bw_len_bytes(&w);
    return w.overflow ? GC_ERR_BUF : GC_OK;
}

/* Caractère filtré (`to_ascii_uppercase` puis `is_ascii_alphanumeric`) à partir de *i, ou 0
 * en fin de chaîne. Un octet >= 0x80 n'est jamais alphanumérique ASCII : le filtrage ne dépend
 * pas du découpage UTF-8. */
static char next_alnum(const char *s, size_t n, size_t *i)
{
    while (*i < n) {
        unsigned char c = (unsigned char)s[(*i)++];
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return (char)c;
    }
    return 0;
}

/* `n.contains(needle)` sur la chaîne filtrée, sans allocation. */
static bool contains(const char *s, size_t n, const char *needle)
{
    size_t start = 0;
    for (;;) {
        size_t i = start;
        char c = next_alnum(s, n, &i);
        if (!c) return false;
        size_t after_first = i;
        size_t k = 0;
        while (needle[k] && c == needle[k]) {
            k++;
            if (!needle[k]) return true;
            c = next_alnum(s, n, &i);
        }
        start = after_first;
    }
}

gc_crs_family gc_crs_family_of(const char *n, size_t k)
{
    if (!n) k = 0;
    if (contains(n, k, "IGS20") || contains(n, k, "IGB20") || contains(n, k, "ITRF2020"))
        return GC_CRS_ITRF2020;
    if (contains(n, k, "IGS14") || contains(n, k, "IGB14") || contains(n, k, "ITRF2014"))
        return GC_CRS_ITRF2014;
    if (contains(n, k, "ETRF") || contains(n, k, "ETRS") || contains(n, k, "RGF93"))
        return GC_CRS_ETRS89;
    return GC_CRS_UNKNOWN;
}
