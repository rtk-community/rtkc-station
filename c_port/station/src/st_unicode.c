/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Propriétés Unicode de Rust (voir st_unicode.h). */
#include "station/st_unicode.h"

#include "gnss_codec/gc_rs.h"
#include "st_unicode_tables.h"

#define NB(a) (sizeof(a) / sizeof((a)[0]))

#define MAP_FN(name, TABLE)                                                                     \
    size_t name(uint32_t cp, uint32_t out[3])                                                   \
    {                                                                                           \
        size_t lo = 0, hi = NB(TABLE);                                                          \
        while (lo < hi) {                                                                       \
            size_t mid = lo + (hi - lo) / 2;                                                    \
            if (TABLE[mid].cp == cp) {                                                          \
                for (size_t k = 0; k < TABLE[mid].n; k++) out[k] = TABLE[mid].to[k];            \
                return TABLE[mid].n;                                                            \
            }                                                                                   \
            if (TABLE[mid].cp < cp)                                                             \
                lo = mid + 1;                                                                   \
            else                                                                                \
                hi = mid;                                                                       \
        }                                                                                       \
        out[0] = cp;                                                                            \
        return 1;                                                                               \
    }

MAP_FN(st_char_upper, ST_UPPER)
MAP_FN(st_char_lower, ST_LOWER)

static bool in_ranges(const uint32_t (*r)[2], size_t n, uint32_t cp)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cp < r[mid][0])
            hi = mid;
        else if (cp > r[mid][1])
            lo = mid + 1;
        else
            return true;
    }
    return false;
}

bool st_is_alphabetic(uint32_t cp)
{
    if (cp < 0x80) return (cp | 32) >= 'a' && (cp | 32) <= 'z';
    return in_ranges(ST_ALPHA, NB(ST_ALPHA), cp);
}
bool st_is_numeric(uint32_t cp)
{
    if (cp < 0x80) return cp >= '0' && cp <= '9';
    return in_ranges(ST_NUMERIC, NB(ST_NUMERIC), cp);
}
bool st_is_alphanumeric(uint32_t cp) { return st_is_alphabetic(cp) || st_is_numeric(cp); }

static void map_str(ge_ds *d, const char *s, size_t n, size_t (*f)(uint32_t, uint32_t[3]))
{
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t l = gc_utf8_decode((const uint8_t *)s + i, n - i, &cp);
        if (l == 0) {
            ge_ds_ch(d, s[i]);
            i++;
            continue;
        }
        if (cp < 0x80) {
            char c = (char)cp;
            if (f == st_char_upper && c >= 'a' && c <= 'z') c = (char)(c - 32);
            if (f == st_char_lower && c >= 'A' && c <= 'Z') c = (char)(c + 32);
            ge_ds_ch(d, c);
        } else {
            uint32_t o[3];
            size_t m = f(cp, o);
            for (size_t k = 0; k < m; k++) {
                uint8_t b[4];
                size_t bl = gc_utf8_encode(o[k], b);
                ge_ds_catn(d, (const char *)b, bl);
            }
        }
        i += l;
    }
}

void st_str_upper(ge_ds *d, const char *s, size_t n) { map_str(d, s, n, st_char_upper); }
void st_str_lower_simple(ge_ds *d, const char *s, size_t n) { map_str(d, s, n, st_char_lower); }
