/*
 * Cœur réseau (port de crates/gnss-engine/src/netrtk.rs, lot 2d) : entre des bases de position
 * connue, réduction des mesures, voie large (Melbourne-Wübbena) et voie étroite (filtre par
 * liaison, LAMBDA, validation d'ar), maintien, fermeture des triangles de Delaunay,
 * corrections par satellite, corrections rapportées à une base maîtresse, comparaison à la
 * vérité du simulateur.
 *
 * Tables Rust → tableaux : `BTreeMap` triés par clé ; `HashMap`/`HashSet` dont l'ordre ne se
 * voit pas (opérations indépendantes). Chaînes et antennes des stations empruntées.
 */
#ifndef GE_NETRTK_H
#define GE_NETRTK_H

#include "c_port/linalg.h"
#include "gnss_engine/ge_ar.h"
#include "gnss_engine/ge_eph.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_products.h"
#include "gnss_engine/ge_simnet.h"

#define GE_NET_MAX_SYS 8

/* Nom emprunté (pointeur + longueur) et paire de noms. */
typedef struct {
    const char *s;
    size_t n;
} ge_name;
typedef struct {
    ge_name a, b;
} ge_name_pair;

/* `NetConfig` (+ `Default`). `surveillance_only` (stations hors du maillage) et
 * `surveillance_links` (liaisons de surveillance seulement, hors des triangles) sont empruntés :
 * ils doivent vivre aussi longtemps que tout `ge_net_core` qui recopie la configuration. */
typedef struct {
    gc_constellation systems[GE_NET_MAX_SYS];
    size_t n_systems;
    double elevation_mask_deg, max_link_km, sigma_phase_m, sigma_code_m, orbit_sigma_m, corr_time_s;
    uint32_t wl_min_epochs;
    double wl_min_span_s, nl_min_span_s, nl_hold_span_s;
    bool wl_monitor;
    ge_ar_config wl, nl;
    double zwd_sigma_m, zwd_diff_sigma_m, zwd_diff_per_m, zwd_diff_per_height_m, zwd_walk;
    double gf_slip_m, gf_slip_rate, max_gap_s, nl_release_m;
    bool l2_by_tracking;
    const ge_name *surveillance_only;
    size_t n_surveillance_only;
    const ge_name_pair *surveillance_links;
    size_t n_surveillance_links;
} ge_net_config;
void ge_net_config_default(ge_net_config *c);

/* `L2Code`, `L2Tracked`. */
typedef enum { GE_L2_PY = 0, GE_L2_CIVIL = 1 } ge_l2_code;
bool ge_l2_code_has(ge_l2_code c, uint32_t attr);
typedef struct {
    uint64_t l1, py, civil;
} ge_l2_tracked;
void ge_l2_tracked_add(ge_l2_tracked *t, const ge_epoch_obs *obs);

/* Codes de phase d'une (constellation, bande) : ensemble de caractères ASCII. */
typedef struct {
    gc_constellation sys;
    uint8_t band;
    uint64_t chars[2]; /* bits 0..127 */
} ge_phase_codes;
#define GE_NET_MAX_PHASE_CODES 32

/* `NetStation` (nom, récepteur et antenne empruntés). `bands[sys]` : masque des bandes
 * (bit b), présent si has_bands[sys]. */
typedef struct {
    const char *name;
    size_t name_len;
    double marker[3], arp_enu[3];
    const ge_antenna_model *antenna;
    const char *receiver;
    size_t receiver_len;
    bool has_bands[GE_NET_MAX_SYS];
    uint32_t bands[GE_NET_MAX_SYS];
    ge_phase_codes phase_codes[GE_NET_MAX_PHASE_CODES];
    size_t n_phase_codes;
    bool has_l2_tracked;
    ge_l2_tracked l2_tracked;
} ge_net_station;
/* `NetStation::new`. */
void ge_net_station_new(ge_net_station *s, const char *name, size_t n, const double marker[3]);

/* `IntegerFix`, `validate_integers`. */
typedef struct {
    size_t idx;
    int64_t n;
} ge_int_fixed;
typedef struct {
    ge_int_fixed *fixed;
    size_t n_fixed;
    double ratio, success_rate;
    size_t *excluded;
    size_t n_excluded;
} ge_integer_fix;
void ge_integer_fix_free(ge_integer_fix *f);
/* GC_OK (*out), GC_ERR_DOMAIN (*refusal), GC_ERR_NOMEM, GC_ERR_ARG (dimensions). */
[[nodiscard]] int ge_validate_integers(const double *a, size_t k, const cp_mat *q, const ge_ar_config *cfg, size_t min_amb,
                                       ge_integer_fix *out, ge_ar_refusal *refusal);

/* `band_plan` : has[sys] et paire (b1, b2). */
typedef struct {
    bool has[GE_NET_MAX_SYS];
    uint8_t b1[GE_NET_MAX_SYS], b2[GE_NET_MAX_SYS];
} ge_band_plan;
void ge_band_plan_of(const ge_net_station *st, size_t n, const gc_constellation *systems, size_t ns, ge_band_plan *out);
/* `l2_plan` : GC_OK (*out) ou GC_NONE. */
[[nodiscard]] int ge_l2_plan(const ge_net_station *st, size_t n, const ge_band_plan *plan, ge_l2_code *out);
/* `l2_station_plan` : has[k], code[k] pour chaque station. */
void ge_l2_station_plan(const ge_net_station *st, size_t n, const ge_band_plan *plan, bool by_tracking, bool *has,
                        ge_l2_code *code);

/* `Stage`. */
typedef enum { GE_STAGE_WIDE_LANE = 0, GE_STAGE_NARROW_LANE = 1 } ge_stage;

/* `SatCorrection`, `DdCorrection`, `LinkEpoch`. */
typedef struct {
    gc_sat sat;
    double el_deg;
    int64_t wl, n1;
    double iono_m, nondisp_m, tropo_model_m, sigma_iono_m, sigma_nondisp_m;
    bool closed;
} ge_sat_correction;
typedef struct {
    gc_sat sat, reference;
    int64_t wl, n1;
    double iono_m, nondisp_m, sigma_iono_m, sigma_nondisp_m;
    bool closed;
} ge_dd_correction;
typedef struct {
    size_t link, n_sats, n_wl, n_nl;
    double zwd_a_m, zwd_b_m;
    ge_sat_correction *sats;
    size_t n_corr;
} ge_link_epoch;
/* `double_differences` : tableau alloué. */
[[nodiscard]] int ge_link_epoch_double_differences(const ge_link_epoch *e, ge_dd_correction **out, size_t *n);

/* `LinkStats` : `nl_refusals` par motif, dans l'ordre des noms (BTreeMap). */
#define GE_NET_N_REFUSAL_KINDS 12
typedef struct {
    uint64_t epochs, sat_epochs, wl_sat_epochs, nl_sat_epochs, closed_sat_epochs;
    bool has_first_wl_s, has_first_nl_s;
    double first_wl_s, first_nl_s;
    uint64_t wl_fixed, nl_fixed, slips, wl_released, nl_released, closure_resets;
    uint64_t nl_refusals[GE_NET_N_REFUSAL_KINDS]; /* indice : ge_ar_refusal_kind */
} ge_link_stats;
/* Nom du motif (`refusal_kind`). */
const char *ge_refusal_kind_name(ge_ar_refusal_kind k);

/* État interne d'un satellite sur une liaison (`SatLink`). */
typedef struct {
    gc_sat sat;
    ge_epoch last_t;
    double last_gf;
    bool has_last_lock[4];
    uint64_t last_lock[4];
    bool active;
    uint32_t mw_n;
    double mw_mean, mw_m2, mw_var_sum;
    ge_epoch mw_t0;
    bool has_wl;
    int64_t wl;
    bool has_slot;
    size_t slot;
    uint32_t nl_epochs;
    ge_epoch nl_t0;
    bool has_nl;
    int64_t nl;
    bool has_streak, streak_has_key;
    gc_sat streak_key;
    int64_t streak_n;
    uint32_t streak_count;
    ge_epoch streak_t0;
    double mon0, mon1;
    uint32_t mon2;
    ge_epoch mon_t0; /* instant du premier échantillon du bloc de surveillance */
} ge_sat_link;

typedef struct {
    double f1, f2, l_wl, l_nl, alpha, beta, k_wl, gamma1;
} ge_net_combo;

typedef struct {
    gc_constellation sys;
    uint8_t b1, b2;
    gc_signal sig_a[2], sig_b[2];
    ge_net_combo combo;
} ge_sys_sel;

/* `Link`. */
typedef struct {
    size_t a, b;
    double len_m, dh_m;
    bool avoid_l2w;
    ge_sys_sel *sel;
    size_t n_sel, cap_sel;
    ge_sat_link *sats; /* triés par satellite */
    size_t n_sats, cap_sats;
    cp_mat x, p;
    bool *slot_used;
    gc_sat *slot_sat;
    size_t n_slots, cap_slots;
    bool has_t_first, has_t_filter;
    ge_epoch t_first, t_filter;
    ge_link_stats stats;
    bool surveillance_only; /* liaison de surveillance seulement : dans aucun triangle */
} ge_net_link;
/* `signals` (« G 1C+2W, E 1C+5Q ») : chaîne allouée. */
[[nodiscard]] int ge_net_link_signals(const ge_net_link *l, ge_string *out);
/* `band_pair` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_net_link_band_pair(const ge_net_link *l, gc_constellation sys, uint8_t *b1, uint8_t *b2);
/* `held` : GC_OK (*n) ou GC_NONE. */
[[nodiscard]] int ge_net_link_held(const ge_net_link *l, gc_sat sat, ge_stage stage, int64_t *n);
/* `integers` : (voie large, première fréquence). */
void ge_net_link_integers(const ge_net_link *l, gc_sat sat, bool *has_wl, int64_t *wl, bool *has_n1, int64_t *n1);
/* `station_signals` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_net_link_station_signals(const ge_net_link *l, gc_constellation sys, size_t station, gc_signal out[2]);

/* `delaunay` : triangles (rangs croissants), tableau alloué de 3 × n. */
[[nodiscard]] int ge_delaunay(const double *pts, size_t n, size_t **tris, size_t *ntri);

/* `Triangle`, `ClosureStats`, `ClosureFailure`, `NetEpoch`. */
typedef struct {
    size_t stations[3];
    size_t link[3];
    int8_t sign[3];
} ge_triangle;
typedef struct {
    uint64_t wl_checked, wl_failed, nl_checked, nl_failed, wl_incomparable, nl_incomparable;
    bool has_no_majority[GE_NET_MAX_SYS], has_too_few[GE_NET_MAX_SYS];
    uint64_t no_majority[GE_NET_MAX_SYS][2], too_few[GE_NET_MAX_SYS][2];
} ge_closure_stats;
uint64_t ge_closure_stats_no_majority_total(const ge_closure_stats *s, ge_stage stage);
uint64_t ge_closure_stats_too_few_total(const ge_closure_stats *s, ge_stage stage);
typedef struct {
    size_t triangle;
    gc_sat sat;
    ge_stage stage;
    int64_t misclosure;
} ge_closure_failure;
typedef struct {
    ge_link_epoch *links;
    size_t n_links;
    ge_closure_failure *failures;
    size_t n_failures;
} ge_net_epoch;
void ge_net_epoch_free(ge_net_epoch *e);

/* `NetCore` (stations recopiées, leurs chaînes et antennes restent empruntées). */
typedef struct {
    ge_net_config cfg;
    ge_net_station *stations;
    size_t n_stations;
    ge_net_link *links;
    size_t n_links;
    ge_triangle *triangles;
    size_t n_triangles;
    ge_closure_stats *closures;
    ge_band_plan band_plan;
    bool has_l2_plan;
    ge_l2_code l2_plan;
    bool *has_l2_station;
    ge_l2_code *l2_station;
    uint64_t epochs;
} ge_net_core;
[[nodiscard]] int ge_net_core_new(ge_net_core *c, const ge_net_config *cfg, const ge_net_station *stations, size_t n);
void ge_net_core_free(ge_net_core *c);
/* `station(name)` : GC_OK (*k) ou GC_NONE. */
[[nodiscard]] int ge_net_core_station(const ge_net_core *c, const char *name, size_t n, size_t *k);
/* `link_between` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_net_core_link_between(const ge_net_core *c, size_t a, size_t b, size_t *link, int8_t *sign);
/* `deplacer_station` : nouvelle position d'une base ; ses liaisons repartent de zéro, compteurs
 * gardés. GC_OK, GC_NONE si la base n'existe pas, GC_ERR_NOMEM (cœur alors inutilisable, à libérer). */
[[nodiscard]] int ge_net_core_move_station(ge_net_core *c, size_t i, const double marker[3]);
bool ge_net_core_inject_integer_error(ge_net_core *c, size_t link, gc_sat sat, ge_stage stage, int64_t delta);
/* `process` : obs[k] nul = pas de mesure de la station k (n_obs peut être plus court). */
[[nodiscard]] int ge_net_core_process(ge_net_core *c, ge_epoch t, const ge_epoch_obs *const *obs, size_t n_obs,
                                      const ge_nav_store *nav, ge_net_epoch *out);

/* `BaseCorrections`, `corrections_from`. */
typedef struct {
    size_t station, hops;
    ge_sat_correction *sats;
    size_t n_sats;
} ge_base_corrections;
[[nodiscard]] int ge_net_core_corrections_from(const ge_net_core *c, size_t master, const ge_net_epoch *e, bool closed_only,
                                               ge_base_corrections **out, size_t *n);
void ge_base_corrections_free(ge_base_corrections *v, size_t n);

/* `TruthStats` (+ `compare`). */
typedef struct {
    uint64_t wl_checked, wl_wrong, nl_checked, nl_wrong, nl_wrong_closed, corrections;
    double iono_rms_m, iono_max_m, nondisp_rms_m, nondisp_max_m, iono_truth_rms_m, nondisp_truth_rms_m;
    double iono_max_sigma, nondisp_max_sigma, iono_chi2, nondisp_chi2;
    double sums[6];
} ge_truth_stats;
void ge_truth_stats_compare(ge_truth_stats *s, const ge_net_core *core, const ge_net_epoch *e, const ge_network_truth *truth,
                            size_t k);

#endif
