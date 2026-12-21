/* Banc d'essai de parité du port de gnss-engine (programme build/test_engine). */
#ifndef GE_TEST_ENG_H
#define GE_TEST_ENG_H

#include "c_port/linalg.h"
#include "c_port/rng.h"
#include "gc_test/harness.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_simatmo.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_ssr.h"
#include "gnss_engine/ge_combine.h"
#include "gnss_engine/ge_sim.h"

/* Matrice d'entrée `r c v…` (par colonnes) ; libérée à la fin du cas (case_alloc). */
bool tr_mat(tr_t *t, cp_mat *m);
/* Matrice de sortie (flottants calculés : tout NaN écrit 7ff8…). */
void sb_mat(sb_t *b, const cp_mat *m);

extern const handler_t LA_HANDLERS[];
extern const handler_t RNG_HANDLERS[];
extern const handler_t TIME_HANDLERS[];
extern const handler_t MOTION_HANDLERS[];
extern const handler_t FRAMES_HANDLERS[];
extern const handler_t LAMBDA_HANDLERS[];
extern const handler_t RINEXQC_HANDLERS[];
extern const handler_t EPH_HANDLERS[];
extern const handler_t SERIES_HANDLERS[];
extern const handler_t OBS_HANDLERS[];
extern const handler_t SSR_ENGINE_HANDLERS[];
extern const handler_t MODELS_HANDLERS[];
extern const handler_t SIMATMO_HANDLERS[];
extern const handler_t COMBINE_HANDLERS[];
extern const handler_t PRODUCTS_HANDLERS[];
extern const handler_t SIM_HANDLERS[];
extern const handler_t PPP_HANDLERS[];
extern const handler_t SPP_HANDLERS[];
extern const handler_t CRINEX_HANDLERS[];
extern const handler_t RX_HANDLERS[];
extern const handler_t NETRTK_HANDLERS[];
extern const handler_t BASELINE_HANDLERS[];
extern const handler_t SIMNET_HANDLERS[];
extern const handler_t HYBRID_HANDLERS[];
extern const handler_t FRAMES_RTCM_HANDLERS[];
extern const handler_t BASES_HANDLERS[];
/* Lot 3 : surveillance des bases (engine/tests/h_bases.c), aussi pour bs_run (h_netrtk.c). */
#include "gnss_engine/ge_bases.h"
bool tr_reglages_bases(tr_t *in, ge_reglages_bases *r);
void sb_variations(sb_t *o, const ge_variation *v, size_t n);
void sb_evenements(sb_t *o, const ge_evenement_base *ev, size_t n);

/* Lecture et écriture communes au lot 2c (engine/tests/h_models.c). */
ge_epoch tr_epoch(tr_t *in);
void tr_v3(tr_t *in, double v[3]);
void sb_v3(sb_t *b, const double v[3]);
ge_geodetic tr_geo(tr_t *in);
gc_constellation tr_sys(tr_t *in);
bool tr_vtec(tr_t *in, gc_vtec *v);
bool tr_antenna(tr_t *in, ge_antenna_model *a);
bool tr_atmosphere(tr_t *in, ge_atmosphere *a);
/* Lots 2a/2b, exportés pour le lot 2c (h_obs.c, h_ssr.c). */
bool tr_sat_obs(tr_t *in, ge_sat_obs *s);
void sb_sat_obs(sb_t *o, const ge_sat_obs *s);
void sb_epoch_obs(sb_t *o, const ge_epoch_obs *e);
bool tr_epoch_obs(tr_t *in, ge_epoch_obs *e);
void tr_eph(tr_t *in, ge_ephemeris *e);
void sb_state(sb_t *o, int rc, const ge_sat_state *s);
void sb_ssr_messages(sb_t *o, const ge_ssr_messages *m);
void sb_eph(sb_t *o, const ge_ephemeris *e);
void sb_nav(sb_t *o, const ge_nav_store *nav);
void sb_antenna(sb_t *o, const ge_antenna_model *a);
bool tr_sim_config(tr_t *in, ge_sim_config *c);
void sb_truth(sb_t *o, const ge_epoch_truth *t);
/* Lot 2c, exportés pour le lot 2d (h_ppp.c). */
#include "gnss_engine/ge_ppp.h"
bool tr_ppp_config(tr_t *in, ge_ppp_config *c);
bool tr_ar_config(tr_t *in, ge_ar_config *a);
void sb_ppp_result(sb_t *o, int rc, const ge_ppp_solution *s, const ge_ppp_error *err);
/* Lot 2d : générateur splitmix64 de l'oracle (`tok::Rng`), altérations de baseline.rs. */
uint64_t orng_next(uint64_t *s);
uint64_t orng_below(uint64_t *s, uint64_t n);
void bl_alter(uint64_t *h, ge_epoch_obs *e);
/* Contrôles propres au C du lot 2c (engine/tests/c_engine2c.c). */
void run_c_specific_2c(void);
/* Fichier BLQ au format d'Onsala, issue #174 (engine/tests/c_blq_onsala.c). */
void run_c_blq_onsala(void);
/* Contrôles propres au C du lot 2d (engine/tests/c_engine2d.c). */
void run_c_specific_2d(void);
/* Contrôles propres au C du lot 3 (engine/tests/c_engine3.c). */
void run_c_specific_3(void);
/* PPP cinématique, issue #177 (engine/tests/c_ppp_cinematique.c). */
void run_c_ppp_cinematique(void);

#endif
