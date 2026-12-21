/* Port de `eph.rs`. */
#include "gnss_codec/gc_eph.h"

#include "gnss_codec/gc_bits.h"

const uint16_t GC_EPHEMERIS_TYPES[7] = {1019, 1020, 1041, 1042, 1044, 1045, 1046};

bool gc_is_ephemeris(uint16_t t)
{
    for (int k = 0; k < 7; k++)
        if (GC_EPHEMERIS_TYPES[k] == t) return true;
    return false;
}

uint64_t gc_validity_s(uint16_t t) { return t == 1020 ? 30 * 60 : 4 * 3600; }

int gc_ephemeris_id(const uint8_t *payload, size_t len, gc_eph_id *out)
{
    if (!out || (!payload && len)) return GC_ERR_NULL;
    gc_bitreader r;
    gc_br_init(&r, payload, len);
    uint64_t t, prn, issue;
    gc_eph_id id;
    if (!gc_br_u(&r, 12, &t)) return GC_NONE;
    id.msg_type = (uint16_t)t;
    switch (id.msg_type) {
    case 1019:
        if (!gc_br_u(&r, 6, &prn) || !gc_br_skip(&r, 10 + 4 + 2 + 14) || !gc_br_u(&r, 8, &issue))
            return GC_NONE;
        id.sys = 'G';
        break;
    case 1020:
        if (!gc_br_u(&r, 6, &prn) || !gc_br_skip(&r, 5 + 1 + 1 + 2 + 12 + 1 + 1) ||
            !gc_br_u(&r, 7, &issue))
            return GC_NONE;
        id.sys = 'R';
        break;
    case 1041:
        if (!gc_br_u(&r, 6, &prn) || !gc_br_skip(&r, 10 + 22 + 16 + 8 + 4 + 16 + 22) ||
            !gc_br_u(&r, 8, &issue))
            return GC_NONE;
        id.sys = 'I';
        break;
    case 1042: {
        uint64_t aode, toe;
        if (!gc_br_u(&r, 6, &prn) || !gc_br_skip(&r, 13 + 4 + 14) || !gc_br_u(&r, 5, &aode) ||
            !gc_br_skip(&r, 17 + 11 + 22 + 24 + 5 + 18 + 16 + 32 + 18 + 32 + 18 + 32) ||
            !gc_br_u(&r, 17, &toe))
            return GC_NONE;
        issue = (uint64_t)(((uint32_t)toe << 5) | (uint32_t)aode);
        id.sys = 'C';
        break;
    }
    case 1044:
        if (!gc_br_u(&r, 4, &prn) || !gc_br_skip(&r, 16 + 8 + 16 + 22) || !gc_br_u(&r, 8, &issue))
            return GC_NONE;
        id.sys = 'J';
        break;
    case 1045:
    case 1046:
        if (!gc_br_u(&r, 6, &prn) || !gc_br_skip(&r, 12) || !gc_br_u(&r, 10, &issue))
            return GC_NONE;
        id.sys = 'E';
        break;
    default: return GC_NONE;
    }
    id.prn = (uint8_t)prn;
    id.issue = (uint32_t)issue;
    *out = id;
    return GC_OK;
}
