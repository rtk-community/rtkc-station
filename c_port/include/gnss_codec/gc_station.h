/* Messages de description de station : 1005/1006, 1033, 1230. Port de `station.rs`. */
#ifndef GC_STATION_H
#define GC_STATION_H

#include "gc_common.h"

/* Hauteur d'antenne maximale représentable (DF028). */
#define GC_MAX_ANTENNA_HEIGHT_M 6.5535

/* `StationPosition`. */
typedef struct {
    uint16_t msg_type;
    uint16_t station_id;
    uint8_t itrf_year;
    bool gps, glonass, galileo;
    bool non_physical;      /* DF141 */
    bool single_oscillator; /* DF142 */
    uint8_t quarter_cycle;  /* DF364 */
    double x, y, z;
    bool has_antenna_height;
    double antenna_height;
} gc_station_position;

/* Charge 1005 : 19 octets ; 1006 : 21 octets. */
#define GC_1005_MAX_LEN 21u

[[nodiscard]] int gc_decode_1005(const uint8_t *payload, size_t len, gc_station_position *out);
/* `encode_1005` : écrit la charge (19 ou 21 octets) ; GC_ERR_BUF si `cap` ne suffit pas. */
[[nodiscard]] int gc_encode_1005(const gc_station_position *p, uint8_t *out, size_t cap, size_t *out_len);
/* `rewrite_1005` : GC_NONE si la charge n'est pas un 1005/1006 lisible. */
[[nodiscard]] int gc_rewrite_1005(const uint8_t *payload, size_t len, double x, double y, double z,
                    uint8_t *out, size_t cap, size_t *out_len);

/* Chaîne RTCM décodée (DF030…) : jusqu'à 255 octets, chacun pouvant devenir U+FFFD (3 octets)
 * au décodage UTF-8 tolérant. Toujours terminée par un NUL (le contenu peut en contenir). */
#define GC_RTCM_STR_CAP 766u
typedef struct {
    size_t len;
    char s[GC_RTCM_STR_CAP];
} gc_rtcm_str;

/* Remplit une gc_rtcm_str (tronquée à GC_RTCM_STR_CAP - 1 octets). */
void gc_rtcm_str_set(gc_rtcm_str *dst, const char *s, size_t len);

/* `ReceiverInfo` (1033). À l'encodage, seuls les 31 premiers octets de chaque chaîne comptent. */
typedef struct {
    uint16_t station_id;
    gc_rtcm_str antenna;
    uint8_t antenna_setup_id;
    gc_rtcm_str antenna_serial;
    gc_rtcm_str receiver;
    gc_rtcm_str firmware;
    gc_rtcm_str receiver_serial;
} gc_receiver_info;

/* Charge 1033 la plus longue : 24 + 5 × (8 + 31 × 8) + 8 bits. */
#define GC_1033_MAX_LEN 164u

[[nodiscard]] int gc_decode_1033(const uint8_t *payload, size_t len, gc_receiver_info *out);
[[nodiscard]] int gc_encode_1033(const gc_receiver_info *i, uint8_t *out, size_t cap, size_t *out_len);

/* `GlonassBias` (1230). */
typedef struct {
    uint16_t station_id;
    bool aligned;
    bool has_l1ca, has_l1p, has_l2ca, has_l2p;
    double l1ca, l1p, l2ca, l2p;
} gc_glonass_bias;

#define GC_1230_MAX_LEN 12u

[[nodiscard]] int gc_decode_1230(const uint8_t *payload, size_t len, gc_glonass_bias *out);
[[nodiscard]] int gc_encode_1230(const gc_glonass_bias *b, uint8_t *out, size_t cap, size_t *out_len);

#endif
