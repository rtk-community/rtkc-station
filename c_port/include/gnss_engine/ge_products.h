/*
 * Fichiers de post-traitement (port de crates/gnss-engine/src/products.rs) : lecture des RINEX 3
 * d'observations et de navigation (3.0x et 4.0x), SP3-c/d, horloges RINEX, SINEX BIAS (OSB),
 * ANTEX 1.4 ; fournisseur d'états satellites précis (Lagrange sur le SP3, horloges CLK, PCO
 * satellite, biais OSB) ; écriture RINEX 3.04/3.05/4.02 (observations, navigation), SP3-d,
 * horloges RINEX, SINEX BIAS.
 *
 * Textes : UTF-8 avec longueur (un `&str` en Rust ; une entrée qui n'est pas de l'UTF-8 valide
 * est lue sans débordement, ses champs invalides valant ""). Les tables de hachage Rust deviennent
 * des tableaux à clés distinctes, dans l'ordre d'insertion. Erreurs `ProductError::Format` :
 * GC_ERR_DOMAIN et texte `Display` exact (« format non reconnu : … ») dans *err.
 */
#ifndef GE_PRODUCTS_H
#define GE_PRODUCTS_H

#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_provider.h"

/* Version du paquet écrite dans les en-têtes (`env!("CARGO_PKG_VERSION")`). */
#define GE_PKG_VERSION "0.1.0"

void ge_string_free(ge_string *s);

/* ---- RINEX observations ---------------------------------------------------------------------- */
typedef struct {
    gc_constellation sys;
    ge_string *types;
    size_t n, cap;
} ge_obs_types;

typedef struct {
    double version;
    ge_string marker, receiver_type, antenna_type, antenna_serial;
    bool has_approx_xyz;
    double approx_xyz[3];
    double antenna_delta_hen[3];
    bool has_interval;
    double interval;
    ge_obs_types *obs_types; /* clés distinctes */
    size_t n_obs_types, cap_obs_types;
    ge_glo_channel *glo_channels; /* clés distinctes */
    size_t n_glo_channels, cap_glo_channels;
    ge_string program, agency;
} ge_rinex_obs_header;

typedef struct {
    ge_rinex_obs_header header;
    ge_epoch_obs *epochs;
    size_t n_epochs, cap_epochs;
} ge_rinex_obs;

void ge_rinex_obs_header_free(ge_rinex_obs_header *h);
void ge_rinex_obs_free(ge_rinex_obs *r);
/* Types d'observation d'un système (nullptr si absent). */
const ge_obs_types *ge_rinex_obs_types(const ge_rinex_obs_header *h, gc_constellation sys);
/* `obs_types.entry(sys).or_default()` ; `….push(t)` ; `glo_channels.insert(sat, k)`. */
[[nodiscard]] int ge_rinex_obs_header_add_sys(ge_rinex_obs_header *h, gc_constellation sys);
[[nodiscard]] int ge_rinex_obs_header_add_type(ge_rinex_obs_header *h, gc_constellation sys, const char *t, size_t n);
[[nodiscard]] int ge_rinex_obs_header_set_glo(ge_rinex_obs_header *h, gc_sat sat, int8_t k);
[[nodiscard]] int ge_rinex_obs_header_clone(ge_rinex_obs_header *dst, const ge_rinex_obs_header *src);

[[nodiscard]] int ge_parse_rinex_obs(const char *text, size_t n, ge_rinex_obs *out, ge_string *err);
/* `parse_rinex_nav(text, nav)` : *n_added = éphémérides nouvelles. */
[[nodiscard]] int ge_parse_rinex_nav(const char *text, size_t n, ge_nav_store *nav, size_t *n_added, ge_string *err);

/* ---- SP3, CLK, BIA ------------------------------------------------------------------------- */
typedef struct {
    ge_epoch t;
    double pos[3];
    bool has_clk;
    double clk;
} ge_sp3_point;

typedef struct {
    gc_sat sat;
    ge_sp3_point *v;
    size_t n, cap;
} ge_sp3_series;

typedef struct {
    ge_string agency, coord_sys, time_sys;
    double interval;
    ge_sp3_series *sats; /* clés distinctes */
    size_t n_sats, cap_sats;
} ge_sp3;

typedef struct {
    ge_epoch t;
    double bias;
} ge_clk_point;

typedef struct {
    gc_sat sat;
    ge_clk_point *v;
    size_t n, cap;
} ge_clk_series;

typedef struct {
    ge_clk_series *sats;
    size_t n_sats, cap_sats;
} ge_clock_file;

typedef struct {
    ge_epoch start, end;
    double value;
} ge_bias_interval;

typedef struct {
    gc_sat sat;
    gc_signal sig;
    bool phase;
    ge_bias_interval *v;
    size_t n, cap;
} ge_osb_series;

typedef struct {
    ge_osb_series *osb;
    size_t n, cap;
} ge_bias_file;

[[nodiscard]] int ge_parse_sp3(const char *text, size_t n, ge_sp3 *out, ge_string *err);
[[nodiscard]] int ge_parse_clk(const char *text, size_t n, ge_clock_file *out);
[[nodiscard]] int ge_parse_bia(const char *text, size_t n, ge_bias_file *out);
void ge_sp3_free(ge_sp3 *s);
void ge_clock_file_free(ge_clock_file *c);
void ge_bias_file_free(ge_bias_file *b);
const ge_sp3_series *ge_sp3_series_of(const ge_sp3 *s, gc_sat sat);
const ge_clk_series *ge_clk_series_of(const ge_clock_file *c, gc_sat sat);
/* `osb_ns` / `phase_osb_ns` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_bias_osb_ns(const ge_bias_file *b, gc_sat sat, gc_signal sig, ge_epoch t, double *out);
[[nodiscard]] int ge_bias_phase_osb_ns(const ge_bias_file *b, gc_sat sat, gc_signal sig, ge_epoch t, double *out);

/* ---- ANTEX ------------------------------------------------------------------------------------ */
typedef enum { GE_ANTENNA_MATCH_EXACT = 0, GE_ANTENNA_MATCH_NO_RADOME } ge_antenna_match;
const char *ge_antenna_match_label(ge_antenna_match m);

typedef struct {
    ge_string serial; /* clé : (model.name, serial) */
    ge_antenna_model model;
} ge_antex_rcv;

typedef struct {
    ge_epoch from, until;
    ge_antenna_model model;
    bool fausse; /* une valeur non finie, ou impossible (plus de 10 m de décalage, plus de 200 mm de variation) */
} ge_antex_sat_entry;

typedef struct {
    gc_sat sat;
    ge_antex_sat_entry *v;
    size_t n, cap;
} ge_antex_sat;

typedef struct ge_antex {
    ge_antex_rcv *receivers; /* clés distinctes, ordre d'insertion */
    size_t n_receivers, cap_receivers;
    ge_antex_sat *sats;
    size_t n_sats, cap_sats;
} ge_antex;

[[nodiscard]] int ge_parse_antex(const char *text, size_t n, ge_antex *out);
void ge_antex_free(ge_antex *a);
/* `Antex::receiver(type, serial)` : nullptr si aucune. Plusieurs calibrations du même nom
 * (séries différentes, sans générique) : la première insérée (ordre d'une table de hachage en
 * Rust, voir README). */
const ge_antenna_model *ge_antex_receiver(const ge_antex *a, const char *type, size_t tn, const char *serial,
                                          size_t sn);
const ge_antenna_model *ge_antex_receiver_or_no_radome(const ge_antex *a, const char *type, size_t tn,
                                                       const char *serial, size_t sn, ge_antenna_match *how);
/* `merge_receivers(other)` : les antennes de `other` (copiées) absentes de `a`. */
[[nodiscard]] int ge_antex_merge_receivers(ge_antex *a, const ge_antex *other);
/* `receiver_names()` : tableau de chaînes alloué (ge_strings_free). */
typedef struct {
    ge_string *v;
    size_t n;
} ge_strings;
void ge_strings_free(ge_strings *s);
[[nodiscard]] int ge_antex_receiver_names(const ge_antex *a, ge_strings *out);
/* Entrée de `sat` valable à `t`, telle qu'elle est écrite. */
const ge_antenna_model *ge_antex_satellite(const ge_antex *a, gc_sat sat, ge_epoch t);
/* La même pour les calculs : une entrée fausse ne compte pas, le satellite est alors comme absent (nullptr). */
const ge_antenna_model *ge_antex_satellite_utile(const ge_antex *a, gc_sat sat, ge_epoch t);
/* Variation du centre de phase de l'antenne de `sat` valable à `t` (voir ge_antenna_satellite_variation),
 * à la fréquence dont le fournisseur précis applique le décalage fixe : celle de la bande, sinon la
 * bande 1, sinon la première de la table (les satellites GPS IIR et IIF n'ont pas de L5 dans igs20.atx).
 * GC_NONE : pas de table, satellite absent à cette date, entrée sans décalage, ou dont une bande n'a pas de
 * variation (ge_antenna_satellite_variation_complete) : aucune n'est alors appliquée à ce satellite. */
[[nodiscard]] int ge_antex_satellite_variation(const ge_antex *a, gc_sat sat, uint8_t band, ge_epoch t,
                                               const double sat_pos[3], const double rcv_pos[3], double *out);
/* `antenna_key(name)` : type et radôme en majuscules (chaînes allouées). */
[[nodiscard]] int ge_antenna_key(const char *name, size_t n, ge_string *type, ge_string *radome);
/* `receiver_antenna(atx, header)` : copie du modèle (journal partagé) ; GC_NONE sans modèle. */
[[nodiscard]] int ge_receiver_antenna(const ge_antex *a, const ge_rinex_obs_header *h, ge_antenna_model *out);

/* ---- Fournisseur précis ------------------------------------------------------------------- */
typedef struct {
    const ge_sp3 *sp3;
    const ge_clock_file *clk;  /* facultatif */
    const ge_bias_file *bia;   /* facultatif */
    const ge_antex *antex;     /* facultatif */
    const ge_nav_store *nav;   /* facultatif */
    size_t n_points;
} ge_precise_provider;

/* Fournisseur générique (ge_sat_provider) adossé à `pp` (qui doit lui survivre). */
ge_sat_provider ge_precise_provider_as(const ge_precise_provider *pp);

/* ---- Écriture ------------------------------------------------------------------------------- */
typedef enum { GE_RINEX_V304 = 0, GE_RINEX_V305, GE_RINEX_V402 } ge_rinex_version;
ge_rinex_version ge_rinex_version_from_f64(double v);
const char *ge_rinex_version_label(ge_rinex_version v);

/* Toutes les fonctions d'écriture rendent une chaîne UTF-8 allouée (*out, à libérer par
 * ge_string_free) ; GC_ERR_NOMEM possible. Les variantes sans date prennent l'horloge du
 * système pour la ligne « PGM / RUN BY / DATE » (non comparable à l'oracle). */
[[nodiscard]] int ge_write_rinex_obs(const ge_rinex_obs_header *h, const ge_epoch_obs *e, size_t n, ge_string *out);
[[nodiscard]] int ge_write_rinex_obs_dated(const ge_rinex_obs_header *h, const ge_epoch_obs *e, size_t n,
                                           double created_unix_s, ge_string *out);
/* `add_glo_channels(header, epochs)`. */
[[nodiscard]] int ge_add_glo_channels(ge_rinex_obs_header *h, const ge_epoch_obs *e, size_t n);
/* `rinex_obs_header(header, first)` (first = nullptr : None). */
[[nodiscard]] int ge_rinex_obs_header_text(const ge_rinex_obs_header *h, const ge_epoch *first, ge_string *out);
[[nodiscard]] int ge_rinex_obs_header_text_dated(const ge_rinex_obs_header *h, const ge_epoch *first,
                                                 double created_unix_s, ge_string *out);
/* `rinex_obs_epoch(header, e, out)` : ajoute à *out (chaîne existante, éventuellement vide). */
[[nodiscard]] int ge_rinex_obs_epoch(const ge_rinex_obs_header *h, const ge_epoch_obs *e, ge_string *out);
[[nodiscard]] int ge_write_rinex_nav(const ge_nav_store *nav, ge_string *out);
[[nodiscard]] int ge_write_rinex_nav_version(const ge_nav_store *nav, ge_rinex_version v, ge_string *out);
[[nodiscard]] int ge_write_rinex_nav_dated(const ge_nav_store *nav, ge_rinex_version v, double created_unix_s,
                                           ge_string *out);

typedef struct {
    gc_sat sat;
    double pos[3];
    bool has_clk;
    double clk;
} ge_sp3_sat_value;
typedef struct {
    ge_epoch t;
    const ge_sp3_sat_value *v;
    size_t n;
} ge_sp3_epoch;
typedef struct {
    gc_sat sat;
    double bias;
} ge_clk_sat_value;
typedef struct {
    ge_epoch t;
    const ge_clk_sat_value *v;
    size_t n;
} ge_clk_epoch;
typedef struct {
    gc_sat sat;
    gc_signal sig;
    bool phase;
    double ns;
} ge_osb_value;

[[nodiscard]] int ge_write_sp3(const ge_sp3_epoch *e, size_t n, double interval_s, ge_string *out);
[[nodiscard]] int ge_write_clk(const ge_clk_epoch *e, size_t n, ge_string *out);
[[nodiscard]] int ge_write_bia(const ge_osb_value *osb, size_t n, ge_epoch start, ge_epoch end, ge_string *out);

#endif
