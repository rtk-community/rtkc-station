/*
 * Jeux de paramètres des messages RTCM de transformation pour la France (port de
 * crates/gnss-engine/src/frames/rtcm.rs, lot 2d) : 1021 (Helmert ITRF2020 → RGF93 v2b), 1026
 * (Lambert-93, CC42 à CC50), 1023 (altitudes par une grille de géoïde), projection conique
 * conforme (EPSG 9802), grilles régulières (MGRD, texte). Le codage binaire est dans
 * gnss_codec/gc_transfo.h.
 */
#ifndef GE_FRAMES_RTCM_H
#define GE_FRAMES_RTCM_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_transfo.h"
#include "gnss_engine/ge_frames.h"
#include "gnss_engine/ge_products.h" /* ge_string, ge_string_free */

#define GE_GRS80_A 6378137.0
#define GE_GRS80_B 6356752.314140356
#define GE_NOM_ITRF2020 "ITRF2020"
#define GE_NOM_RGF93 "RGF93 v2b"
#define GE_DF170_LCC2SP 4
#define GE_DF148_1023 (1u << 9)
#define GE_DF148_1026 (1u << 6)
#define GE_MARGE_ZONE_DEG 2.0
#define GE_ETENDUE_GRILLE_DEFAUT_DEG 0.02

/* `ConventionRotation` (défaut : rotation du repère). */
typedef enum { GE_ROT_VECTEUR_POSITION = 0, GE_ROT_ROTATION_REPERE = 1 } ge_convention_rotation;
/* `parse` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_convention_rotation_parse(const char *s, size_t n, ge_convention_rotation *out);

/* `RepereBase` (et `From<RefFrame>` : ge_repere_base_of). */
typedef enum { GE_REPERE_ITRF2020 = 0, GE_REPERE_RGF93 = 1 } ge_repere_base;
ge_repere_base ge_repere_base_of(ge_ref_frame f);

/* `Zone`. */
typedef struct {
    double lat_origine, lon_origine, dlat, dlon;
} ge_zone;
ge_zone ge_zone_robuste(double lat, double lon, double d);

/* `helmert_1021`, `appliquer_1021`. */
void ge_helmert_1021(ge_repere_base repere, double annee, ge_convention_rotation convention, uint8_t system_id,
                     ge_zone zone, bool avec_grille_hauteurs, gc_helmert1021 *out);
void ge_appliquer_1021(const gc_helmert1021 *m, ge_convention_rotation convention, const double p[3], double out[3]);

/* `ProjectionFrance` : Lambert93, ou Cc(z) (z quelconque, comme en Rust). */
typedef struct {
    bool lambert93;
    uint8_t cc;
} ge_projection_france;
[[nodiscard]] int ge_projection_france_parse(const char *s, size_t n, ge_projection_france *out);
uint16_t ge_projection_france_epsg(ge_projection_france p);
void ge_projection_france_lcc_1026(ge_projection_france p, uint8_t system_id, gc_lcc2sp1026 *out);

/* `Lcc` (EPSG 9802 sur GRS80). */
typedef struct {
    double e, n, af, rf, lon0, e0, n0;
} ge_lcc;
ge_lcc ge_lcc_from_1026(const gc_lcc2sp1026 *p);
void ge_lcc_forward(const ge_lcc *l, double lat, double lon, double *e, double *n);
void ge_lcc_inverse(const ge_lcc *l, double e, double n, double *lat, double *lon);

/* `GrilleGeoide` : ondulation au point (GC_OK) ou hors grille (GC_NONE). */
typedef struct {
    int (*ondulation)(const void *ctx, double lat, double lon, double *n);
    const void *ctx;
} ge_grille_geoide;

/* `GrilleReguliere`. Erreurs (`Err(String)`) : GC_ERR_DOMAIN, texte dans *err. */
typedef struct {
    double lon0, lat0, dlon, dlat;
    size_t cols, rows;
    double *vals;
} ge_grille_reguliere;
/* `new` : `vals` (cols × rows) est recopié. */
[[nodiscard]] int ge_grille_new(double lat_nord, double lon_ouest, double dlat, double dlon, size_t cols, size_t rows,
                                const double *vals, size_t n_vals, ge_grille_reguliere *out, ge_string *err);
[[nodiscard]] int ge_grille_parse_mgrd(const uint8_t *b, size_t n, ge_grille_reguliere *out, ge_string *err);
[[nodiscard]] int ge_grille_parse_texte(const char *s, size_t n, ge_grille_reguliere *out, ge_string *err);
/* `charger` : chemin terminé par NUL (le texte d'erreur reprend celui de Rust pour les erreurs
 * du système : « {chemin} : {message} (os error {n}) »). */
[[nodiscard]] int ge_grille_charger(const char *chemin, ge_grille_reguliere *out, ge_string *err);
void ge_grille_free(ge_grille_reguliere *g);
[[nodiscard]] int ge_grille_ondulation(const ge_grille_reguliere *g, double lat, double lon, double *n);
ge_grille_geoide ge_grille_as(const ge_grille_reguliere *g);

/* `noeud_grille`. */
void ge_noeud_grille(double origine_lat, double origine_lon, double pas_lat, double pas_lon, size_t i, double *lat,
                     double *lon);

/* `ErreurGrille` (+ `Display`). */
typedef enum { GE_GRILLE_HORS_GRILLE = 0, GE_GRILLE_TROP_DE_RELIEF, GE_GRILLE_CHAMP } ge_erreur_grille_kind;
typedef struct {
    ge_erreur_grille_kind kind;
    double lat, lon;          /* HorsGrille */
    gc_transfo_error champ; /* Champ */
} ge_erreur_grille;
size_t ge_erreur_grille_format(const ge_erreur_grille *e, char *out, size_t cap);

/* `Hauteurs1023`, `residus_1023` (GC_OK ou GC_ERR_DOMAIN, *err rempli). */
typedef struct {
    gc_residuals1023 message;
    double ecart_crete_m;
} ge_hauteurs1023;
[[nodiscard]] int ge_residus_1023(const ge_grille_geoide *grille, double centre_lat, double centre_lon, double etendue_lat,
                                  double etendue_lon, uint8_t system_id, uint16_t mjd, ge_hauteurs1023 *out,
                                  ge_erreur_grille *err);
/* `dh_interpole` : GC_OK ou GC_NONE (hors de la grille). */
[[nodiscard]] int ge_dh_interpole(const gc_residuals1023 *m, double lat, double lon, double *dh);

#endif
