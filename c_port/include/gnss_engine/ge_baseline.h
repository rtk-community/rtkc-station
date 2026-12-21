/*
 * Ligne de base RTK entre deux stations (port de crates/gnss-engine/src/baseline.rs, lot 2d) :
 * simples différences entre stations traitées par le filtre PPP comme des observations de la
 * station contrôlée, harmonisation des codes de signal, troposphère relative a priori selon la
 * ligne de base.
 */
#ifndef GE_BASELINE_H
#define GE_BASELINE_H

#include "gnss_engine/ge_ppp.h"
#include "gnss_engine/ge_products.h" /* ge_string */

#define GE_ZTD_MIN_M 0.001
#define GE_ZTD_PPM 2.0e-6
#define GE_ZTD_HEIGHT 1.0e-4
#define GE_MAX_POS_VAR_RATIO 2.0
#define GE_MAX_POS_SIGMA_H_M 0.05
#define GE_MAX_POS_SIGMA_U_M 0.10

/* `BaselineProvider` : fournisseur radiodiffusé sans biais de code, biais de phase nuls
 * « connus ». Le contexte est le magasin (emprunté). */
ge_sat_provider ge_baseline_provider(const ge_nav_store *nav);

/* `BaselineConfig` (+ `Default`). `ref_antenna` empruntée (nullptr : None). */
typedef struct {
    ge_ppp_config ppp;
    double iono_ppm, iono_min_m, iono_tau_s;
    double ztd_ppm, ztd_height, ztd_min_m;
    double humidity;
    const ge_antenna_model *ref_antenna;
    bool avoid_gps_l2w_b, avoid_gps_l2w_a;
} ge_baseline_config;
void ge_baseline_config_default(ge_baseline_config *c);
double ge_baseline_ztd_sigma(const ge_baseline_config *c, double len_m, double dh_m);

/* `l2w_unreliable`, `same_signal`. */
bool ge_l2w_unreliable(const char *receiver, size_t n);
bool ge_same_signal(gc_constellation sys, gc_signal a, gc_signal b);

typedef struct {
    gc_constellation sys;
    uint8_t band;
    uint32_t code_b, code_a;
} ge_signal_choice;

/* `Baseline`. */
typedef struct {
    ge_baseline_config cfg;
    double ref_pos[3];
    ge_geodetic ref_geo;
    ge_ppp ppp;
    bool has_pending_ref;
    ge_epoch_obs pending_ref;
    uint64_t n_epochs, n_skipped;
    ge_signal_choice *signal_choice;
    size_t n_choice, cap_choice;
    bool has_ztd_sigma;
    double ztd_sigma;
} ge_baseline;

[[nodiscard]] int ge_baseline_new(ge_baseline *b, const ge_baseline_config *cfg, const double ref_pos[3]);
void ge_baseline_free(ge_baseline *b);
/* `antenna_fallbacks` : triés, sans doublon ; rend leur nombre (au plus 140). */
size_t ge_baseline_antenna_fallbacks(const ge_baseline *b, ge_antenna_fallback out[140]);
[[nodiscard]] int ge_baseline_reset(ge_baseline *b);
void ge_baseline_move_reference(ge_baseline *b, const double ref_pos[3]);
void ge_baseline_reference(const ge_baseline *b, double out[3]);
/* `push_reference` : copie de l'époque. */
[[nodiscard]] int ge_baseline_push_reference(ge_baseline *b, const ge_epoch_obs *obs);
/* `push_rover` : GC_NONE (pas d'époque de référence correspondante), sinon comme
 * ge_baseline_process_pair. */
[[nodiscard]] int ge_baseline_push_rover(ge_baseline *b, const ge_epoch_obs *obs, const ge_nav_store *nav,
                                         ge_ppp_solution *sol, ge_ppp_error *err);
/* `process_pair` : GC_OK (*sol) ou GC_ERR_DOMAIN (*err, `PppError`). */
[[nodiscard]] int ge_baseline_process_pair(ge_baseline *b, const ge_epoch_obs *a, const ge_epoch_obs *bo,
                                           const ge_nav_store *nav, ge_ppp_solution *sol, ge_ppp_error *err);
/* `signal_codes` (« G1C G2W E1C E5Q ») : chaîne allouée. */
[[nodiscard]] int ge_baseline_signal_codes(const ge_baseline *b, ge_string *out);

#endif
