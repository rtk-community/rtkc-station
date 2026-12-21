/* Phrases NMEA GGA : construction et lecture. Port de `nmea.rs`. */
#ifndef GC_NMEA_H
#define GC_NMEA_H

#include "gc_common.h"

/* Champs d'une trame GGA à construire (`GgaFields`). */
typedef struct {
    double lat, lon, alt_m;
    uint32_t utc_h, utc_m;
    double utc_s;
    /* 0 invalide, 1 GNSS, 2 DGNSS, 4 RTK fixe, 5 RTK flottant. */
    uint8_t quality;
    uint8_t nsats;
    double hdop;
    bool has_diff_age;
    double diff_age_s;
} gc_gga_fields;

/* `build_gga_full` : phrase complète (« $GPGGA,…*CS\r\n »). Écrit au plus cap-1 octets suivis
 * d'un NUL ; rend GC_ERR_BUF si la phrase (longueur dans *out_len, sans le NUL) ne tient pas. */
[[nodiscard]] int gc_build_gga_full(const gc_gga_fields *g, char *out, size_t cap, size_t *out_len);

/* `build_gga(lat, lon, alt_m, (h, m, s))` : qualité 1, 12 satellites, HDOP 1,0, sans âge. */
[[nodiscard]] int gc_build_gga(double lat, double lon, double alt_m, uint32_t h, uint32_t m, double s,
                 char *out, size_t cap, size_t *out_len);

/* Phrase GGA lue (`Gga`). */
typedef struct {
    double lat, lon;
    uint8_t quality;
    uint8_t satellites;
    bool has_hdop;
    double hdop;
    bool has_alt;
    double alt_m;
} gc_gga;

/* `parse_gga(line)` : `line[0..len]` en UTF-8. GC_OK (résultat dans *out), GC_NONE (phrase
 * refusée), GC_ERR_NULL. */
[[nodiscard]] int gc_parse_gga(const char *line, size_t len, gc_gga *out);

/* Somme de contrôle NMEA (XOR des octets). */
uint8_t gc_nmea_checksum(const char *body, size_t len);

#endif
