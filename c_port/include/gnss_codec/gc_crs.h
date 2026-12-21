/* Messages RTCM 1300 (Service CRS) et 1302 (RTCM CRS). Port de `crs.rs`. */
#ifndef GC_CRS_H
#define GC_CRS_H

#include "gc_common.h"

#define GC_MSG_SERVICE_CRS 1300u
#define GC_MSG_RTCM_CRS 1302u

/* `AnnouncedCrs` : nom ASCII de 31 caractères au plus (octets nuls retirés, caractères non
 * imprimables remplacés par « ? », espaces de bord retirés). */
typedef struct {
    uint16_t msg_type;
    char name[32];
    size_t name_len;
    bool has_coord_epoch_raw;
    uint16_t coord_epoch_raw;
    bool has_plate_fixed;
    bool plate_fixed;
    bool has_plate;
    uint8_t plate;
} gc_announced_crs;

[[nodiscard]] int gc_decode_crs(const uint8_t *payload, size_t len, gc_announced_crs *out);

/* `encode_service_crs(name, coord_epoch_raw)` : 31 premiers octets du nom. Charge de 39 octets
 * au plus. */
#define GC_SERVICE_CRS_MAX_LEN 39u
[[nodiscard]] int gc_encode_service_crs(const char *name, size_t name_len, uint16_t coord_epoch_raw,
                          uint8_t *out, size_t cap, size_t *out_len);

typedef enum {
    GC_CRS_ITRF2020 = 0,
    GC_CRS_ITRF2014,
    GC_CRS_ETRS89,
    GC_CRS_UNKNOWN
} gc_crs_family;

/* `crs_family(name)` (name en UTF-8 ; seuls les caractères ASCII alphanumériques comptent). */
gc_crs_family gc_crs_family_of(const char *name, size_t len);

#endif
