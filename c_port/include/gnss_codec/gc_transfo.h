/* Messages RTCM 3 de transformation de coordonnées 1021, 1023, 1025, 1026, 1027. Port de
 * `crs/transfo.rs` (mêmes champs, résolutions, bornes et erreurs). */
#ifndef GC_TRANSFO_H
#define GC_TRANSFO_H

#include "gc_common.h"

#define GC_MSG_HELMERT 1021u
#define GC_MSG_RESIDUS_ELLIPSOIDAUX 1023u
#define GC_MSG_PROJECTION 1025u
#define GC_MSG_PROJECTION_LCC2SP 1026u
#define GC_MSG_PROJECTION_OM 1027u
#define GC_POINTS_GRILLE 16
/* Charge la plus longue de ces messages (1021 : 114 octets). */
#define GC_TRANSFO_MAX_LEN 128u

typedef enum {
    GC_TRANSFO_HORS_PLAGE = 0, /* champ, valeur */
    GC_TRANSFO_NON_FINI,       /* champ */
    GC_TRANSFO_ENTIER_TROP_GRAND, /* champ, valeur_u, bits */
    GC_TRANSFO_NOM_INVALIDE,   /* champ */
    GC_TRANSFO_TRONQUE,
    GC_TRANSFO_MAUVAIS_TYPE /* msg_type */
} gc_transfo_err_kind;

/* `TransfoError`. `champ` pointe sur une chaîne statique (UTF-8). */
typedef struct {
    gc_transfo_err_kind kind;
    const char *champ;
    double valeur;
    uint64_t valeur_u;
    size_t bits;
    uint16_t msg_type;
} gc_transfo_error;

/* `Display` de l'erreur (même texte que thiserror). Convention snprintf. */
size_t gc_transfo_error_format(const gc_transfo_error *e, char *out, size_t cap);

/* Nom de repère en UTF-8 (caractères ISO 8859-1 seulement, 31 au plus, donc 62 octets au plus
 * pour un nom valide). Un nom plus long que la capacité est refusé comme en Rust
 * (NomInvalide). */
#define GC_TRANSFO_NAME_CAP 128u

typedef struct {
    char source_name[GC_TRANSFO_NAME_CAP];
    size_t source_name_len;
    char target_name[GC_TRANSFO_NAME_CAP];
    size_t target_name_len;
    uint8_t system_id;
    uint16_t utilized_msgs;
    uint8_t plate_number;
    uint8_t computation;
    uint8_t height_indicator;
    double validity_lat_deg, validity_lon_deg, validity_dlat_deg, validity_dlon_deg;
    double dx_m, dy_m, dz_m;
    double r1_arcsec, r2_arcsec, r3_arcsec;
    double ds_ppm;
    bool has_source_a_m, has_source_b_m, has_target_a_m, has_target_b_m;
    double source_a_m, source_b_m, target_a_m, target_b_m;
    uint8_t hor_quality, ver_quality;
} gc_helmert1021;

typedef struct {
    double dlat_arcsec, dlon_arcsec, dh_m;
} gc_grid_residual;

typedef struct {
    uint8_t system_id;
    bool horizontal_shift, vertical_shift;
    double origin_lat_deg, origin_lon_deg;
    double spacing_lat_deg, spacing_lon_deg;
    double mean_dlat_arcsec, mean_dlon_arcsec, mean_dh_m;
    gc_grid_residual points[GC_POINTS_GRILLE];
    uint8_t hor_interp, ver_interp, hor_quality, ver_quality;
    uint16_t mjd;
} gc_residuals1023;

typedef struct {
    uint8_t system_id, projection_type;
    double lat_origin_deg, lon_origin_deg, scale_ppm, false_easting_m, false_northing_m;
} gc_projection1025;

typedef struct {
    uint8_t system_id, projection_type;
    double lat_false_origin_deg, lon_false_origin_deg, lat_sp1_deg, lat_sp2_deg;
    double easting_false_origin_m, northing_false_origin_m;
} gc_lcc2sp1026;

typedef struct {
    uint8_t system_id, projection_type;
    bool rectification;
    double lat_center_deg, lon_center_deg, azimuth_deg, diff_arsg_deg, scale_ppm;
    double easting_center_m, northing_center_m;
} gc_oblique_mercator1027;

/* Encodeurs : GC_OK, GC_ERR_DOMAIN (*err rempli), GC_ERR_BUF (longueur nécessaire dans
 * *out_len ; une erreur du domaine l'emporte toujours sur le manque de place), GC_ERR_NULL. */
[[nodiscard]] int gc_encode_1021(const gc_helmert1021 *m, uint8_t *out, size_t cap, size_t *out_len,
                   gc_transfo_error *err);
[[nodiscard]] int gc_encode_1023(const gc_residuals1023 *m, uint8_t *out, size_t cap, size_t *out_len,
                   gc_transfo_error *err);
[[nodiscard]] int gc_encode_1025(const gc_projection1025 *m, uint8_t *out, size_t cap, size_t *out_len,
                   gc_transfo_error *err);
[[nodiscard]] int gc_encode_1026(const gc_lcc2sp1026 *m, uint8_t *out, size_t cap, size_t *out_len,
                   gc_transfo_error *err);
[[nodiscard]] int gc_encode_1027(const gc_oblique_mercator1027 *m, uint8_t *out, size_t cap,
                   size_t *out_len, gc_transfo_error *err);

/* Décodeurs : GC_OK ou GC_ERR_DOMAIN (Tronque / MauvaisType dans *err). */
[[nodiscard]] int gc_decode_1021(const uint8_t *p, size_t len, gc_helmert1021 *out, gc_transfo_error *err);
[[nodiscard]] int gc_decode_1023(const uint8_t *p, size_t len, gc_residuals1023 *out, gc_transfo_error *err);
[[nodiscard]] int gc_decode_1025(const uint8_t *p, size_t len, gc_projection1025 *out,
                   gc_transfo_error *err);
[[nodiscard]] int gc_decode_1026(const uint8_t *p, size_t len, gc_lcc2sp1026 *out, gc_transfo_error *err);
[[nodiscard]] int gc_decode_1027(const uint8_t *p, size_t len, gc_oblique_mercator1027 *out,
                   gc_transfo_error *err);

typedef enum {
    GC_TRANSFO_HELMERT = 0,
    GC_TRANSFO_RESIDUALS,
    GC_TRANSFO_PROJECTION,
    GC_TRANSFO_LCC2SP,
    GC_TRANSFO_OBLIQUE_MERCATOR
} gc_transfo_kind;

/* `TransfoMessage`. */
typedef struct {
    gc_transfo_kind kind;
    union {
        gc_helmert1021 helmert;
        gc_residuals1023 residuals;
        gc_projection1025 projection;
        gc_lcc2sp1026 lcc2sp;
        gc_oblique_mercator1027 oblique_mercator;
    } u;
} gc_transfo_message;

/* `decode_transfo`. */
[[nodiscard]] int gc_decode_transfo(const uint8_t *p, size_t len, gc_transfo_message *out,
                      gc_transfo_error *err);

#endif
