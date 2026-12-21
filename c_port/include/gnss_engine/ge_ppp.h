/*
 * Positionnement ponctuel précis (port de crates/gnss-engine/src/ppp.rs) : filtre de Kalman
 * étendu non combiné, multi-fréquence et multi-constellation (position, horloges par
 * constellation, ZWD, ionosphère oblique par satellite, ambiguïtés par bande, biais
 * inter-fréquences), sauts de cycle (verrouillage, GF, MW), tests d'innovation et a posteriori,
 * facteurs de variance, résolution des ambiguïtés (ge_ar.h) et contrainte ionosphérique externe
 * (ge_atmo.h).
 *
 * Les tables de hachage Rust (index des états, suivi des satellites) deviennent des tableaux.
 * Le filtre garde l'ordre des états du Rust, d'où des matrices identiques au bit près.
 */
#ifndef GE_PPP_H
#define GE_PPP_H

#include "c_port/linalg.h"
#include "gnss_engine/ge_ar.h"
#include "gnss_engine/ge_combine.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_provider.h"
#include "gnss_engine/ge_tides.h"

typedef enum { GE_POS_STATIC = 0, GE_POS_KINEMATIC, GE_POS_FIXED } ge_pos_mode_kind;

typedef struct {
    ge_pos_mode_kind kind;
    double q;        /* cinématique (m²/s) */
    double fixed[3]; /* position imposée */
} ge_pos_mode;

#define GE_PPP_MAX_SYS 8
#define GE_PPP_MAX_BANDS 8

typedef struct {
    gc_constellation sys;
    uint8_t bands[GE_PPP_MAX_BANDS];
    size_t n;
} ge_sys_bands;

typedef struct {
    ge_pos_mode mode;
    gc_constellation systems[GE_PPP_MAX_SYS];
    size_t n_systems;
    ge_sys_bands bands[GE_PPP_MAX_SYS];
    size_t n_bands;
    double elevation_mask_deg, sigma_code, sigma_phase, glonass_code_factor, q_ztd, q_iono;
    double sigma0_pos, sigma0_ztd, sigma0_iono, sigma0_amb, max_gap_s, outlier_sigma, gf_slip_m, mw_slip_cycles;
    double noise_correlation_s;
    bool tides;
    ge_station_tides station_tides;
    bool windup;
    const ge_antenna_model *rcv_antenna; /* nullptr : None (emprunté) */
    double arp_offset_enu[3];
    double humidity;
    bool use_code_bias, use_phase_bias;
    bool has_ar;
    ge_ar_config ar;
    bool has_iono_gm;
    double iono_gm_sz, iono_gm_tau;
} ge_ppp_config;

void ge_ppp_config_default(ge_ppp_config *c);
/* `iono_mapping(el)` (couche à 350 km). */
double ge_iono_mapping(double el);
/* `signal_priority(sys, band)` : attributs (points de code), *n leur nombre. */
const uint32_t *ge_signal_priority(gc_constellation sys, uint8_t band, size_t *n);

typedef enum { GE_SK_POS = 0, GE_SK_CLK, GE_SK_ZTD, GE_SK_IONO, GE_SK_AMB, GE_SK_IFB } ge_sk_kind;

typedef struct {
    ge_sk_kind kind;
    uint8_t k;            /* Pos(k) */
    gc_constellation sys; /* Clk, Ifb */
    gc_sat sat;           /* Iono, Amb */
    uint8_t band;         /* Amb, Ifb */
} ge_state_key;

bool ge_state_key_eq(ge_state_key a, ge_state_key b);
ge_state_key ge_sk_pos(uint8_t k);
ge_state_key ge_sk_clk(gc_constellation s);
ge_state_key ge_sk_ztd(void);
ge_state_key ge_sk_iono(gc_sat s);
ge_state_key ge_sk_amb(gc_sat s, uint8_t band);
ge_state_key ge_sk_ifb(gc_constellation s, uint8_t band);

/* Suivi d'un satellite (`SatTrack`) : tables par bande. */
#define GE_TRACK_MAX_BANDS 16
typedef struct {
    uint8_t band;
    bool has_lock;
    uint64_t lock_ms;
    bool has_arc;
    uint32_t arc;
    bool has_arc_epochs;
    uint32_t arc_epochs;
    bool has_arc_t0;
    ge_epoch arc_t0; /* début de l'arc courant */
    bool has_pb_ok, pb_ok;
    bool has_half, half;
    bool has_rejects;
    uint32_t rejects;
    ge_epoch rejects_t0; /* instant du premier rejet consécutif */
} ge_track_band;

typedef struct {
    gc_sat sat;
    bool has_last_t;
    ge_epoch last_t;
    bool has_windup;
    double windup;
    ge_track_band b[GE_TRACK_MAX_BANDS];
    size_t nb;
    bool has_gf;
    double gf;
    bool has_mw;
    double mw_mean, mw_var;
    size_t mw_n;
    ge_epoch mw_t0; /* instant du premier échantillon */
    uint8_t force_slip[GE_TRACK_MAX_BANDS];
    size_t n_force_slip;
    double el_deg;
} ge_sat_track;

typedef struct {
    uint8_t band;
    bool has_code;
    double code;
    bool has_phase;
    double phase;
} ge_band_residual;

typedef struct {
    gc_sat sat;
    double az_deg, el_deg;
    ge_band_residual *residuals;
    size_t n_residuals;
    bool has_iono;
    double iono_m;
    bool slip, rejected;
} ge_sat_solution;

typedef struct {
    ge_epoch t;
    double pos[3];
    double cov[3][3];
    double sigma_enu[3];
    double ztd_wet, ztd_sigma, zhd;
    ge_sys_value *clk;
    size_t n_clk;
    size_t n_sat, n_obs, n_rejected;
    double rms_code, rms_phase;
    uint64_t epochs;
    bool fixed;
    double ratio;
    ge_sat_solution *sats;
    size_t n_sats;
    bool has_ar;
    ge_ar_summary ar;
} ge_ppp_solution;

void ge_ppp_solution_free(ge_ppp_solution *s);
[[nodiscard]] int ge_ppp_solution_clone(ge_ppp_solution *dst, const ge_ppp_solution *src);
ge_geodetic ge_ppp_solution_geodetic(const ge_ppp_solution *s);

/* `PppError` : texte `Display` exact dans msg. */
typedef enum { GE_PPP_NOT_ENOUGH_SATS = 0, GE_PPP_INIT, GE_PPP_UPDATE } ge_ppp_error_kind;
typedef struct {
    ge_ppp_error_kind kind;
    size_t n;
    char msg[160];
} ge_ppp_error;

/* Modèle d'ionosphère externe (`IonoModel`) : `zwd_m` peut être nullptr (None). Rend GC_OK ou
 * GC_NONE. */
typedef struct {
    int (*stec_tecu)(const void *ctx, gc_sat sat, double lat_pp, double lon_pp, double mf, ge_epoch t, double *stec,
                     double *sigma);
    int (*zwd_m)(const void *ctx, double lat, double lon, double h, ge_epoch t, double *zwd, double *sigma);
} ge_iono_model_vt;

typedef struct {
    const ge_iono_model_vt *vt;
    const void *ctx;
} ge_iono_model;

typedef struct ge_ppp {
    ge_ppp_config cfg;
    cp_mat x, p;
    ge_state_key *keys;
    size_t n_keys, cap_keys;
    ge_sat_track *tracks;
    size_t n_tracks, cap_tracks;
    bool has_last_t;
    ge_epoch last_t;
    uint64_t epochs;
    bool has_solution;
    ge_ppp_solution solution;
    bool fixed;
    double ratio;
    ge_ar_memory ar_mem;
    double vf_code, vf_phase;
} ge_ppp;

/* `Ppp::new(cfg)` : GC_ERR_NOMEM possible. */
[[nodiscard]] int ge_ppp_new(ge_ppp *p, const ge_ppp_config *cfg);
void ge_ppp_free(ge_ppp *p);
/* `reset()`. */
[[nodiscard]] int ge_ppp_reset(ge_ppp *p);
/* `state(key)` / `variance(key)` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_ppp_state(const ge_ppp *p, ge_state_key key, double *out);
[[nodiscard]] int ge_ppp_variance(const ge_ppp *p, ge_state_key key, double *out);
/* Indice d'un état (SIZE_MAX si absent). */
size_t ge_ppp_index(const ge_ppp *p, ge_state_key key);
[[nodiscard]] int ge_ppp_position(const ge_ppp *p, double out[3]);
/* `process(obs, prov)` / `process_with(obs, prov, iono)` (iono nullptr : None) : GC_OK et
 * *sol (à libérer), GC_ERR_DOMAIN et *err, GC_ERR_NOMEM. */
[[nodiscard]] int ge_ppp_process(ge_ppp *p, const ge_epoch_obs *obs, const ge_sat_provider *prov, ge_ppp_solution *sol,
                                 ge_ppp_error *err);
[[nodiscard]] int ge_ppp_process_with(ge_ppp *p, const ge_epoch_obs *obs, const ge_sat_provider *prov,
                                      const ge_iono_model *iono, ge_ppp_solution *sol, ge_ppp_error *err);
/* `amb_infos()` / `ambiguities()` : tableaux alloués. */
[[nodiscard]] int ge_ppp_amb_infos(const ge_ppp *p, ge_amb_info **out, size_t *n);
typedef struct {
    gc_sat sat;
    uint8_t band;
    double value;
    size_t idx;
} ge_ppp_ambiguity;
[[nodiscard]] int ge_ppp_ambiguities(const ge_ppp *p, ge_ppp_ambiguity **out, size_t *n);
/* `apply_update(dx, p)` (p copiée). */
[[nodiscard]] int ge_ppp_apply_update(ge_ppp *p, const cp_mat *dx, const cp_mat *pm);
[[nodiscard]] int ge_ppp_reset_ambiguities(ge_ppp *p);
void ge_ppp_inflate_position(ge_ppp *p, double var);
void ge_ppp_inflate_ztd(ge_ppp *p, double var);
void ge_ppp_variance_factors(const ge_ppp *p, double *code, double *phase);
void ge_ppp_shift_position(ge_ppp *p, const double d[3]);

#endif
