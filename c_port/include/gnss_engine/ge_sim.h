/*
 * Simulateur d'observations GNSS (port de crates/gnss-engine/src/sim.rs) : constellations
 * synthétiques, éphémérides radiodiffusées quantifiées par les messages RTCM, orbites et horloges
 * « vraies » (radiodiffusées + corrections SSR connues), récepteur statique ou mobile, horloge,
 * troposphère, ionosphère (propre au monde ou atmosphère commune), marées, enroulement de phase,
 * biais, ambiguïtés entières, bruit et sauts de cycle.
 *
 * Reproductible au bit près avec le Rust : le générateur (cp_stdrng, ChaCha12 de rand 0.8 et
 * ziggurat de rand_distr 0.4) donne les mêmes tirages dans le même ordre.
 */
#ifndef GE_SIM_H
#define GE_SIM_H

#include "c_port/rng.h"
#include "gnss_engine/ge_combine.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_provider.h"
#include "gnss_engine/ge_simatmo.h"

typedef enum { GE_MOTION_STATIC = 0, GE_MOTION_CIRCLE, GE_MOTION_STEP, GE_MOTION_LINE } ge_motion_kind;

typedef struct {
    ge_motion_kind kind;
    double radius_m, period_s;                /* Circle */
    double at_s, enu[3];                      /* Step */
    double speed_mps, azimuth, length_m;      /* Line */
} ge_motion;

#define GE_SIM_MAX_SYSTEMS 16
#define GE_SIM_MAX_SIGNALS 16

typedef struct {
    gc_constellation sys;
    gc_signal sigs[GE_SIM_MAX_SIGNALS];
    size_t n;
} ge_sim_signals;

typedef struct {
    ge_epoch start;
    double duration_s, interval_s;
    ge_geodetic marker;
    ge_motion motion;
    gc_constellation systems[GE_SIM_MAX_SYSTEMS];
    size_t n_systems;
    ge_sim_signals signals[GE_SIM_MAX_SYSTEMS];
    size_t n_signals;
    double noise_code, noise_phase, vtec_tecu, vtec_amplitude, zwd_m, zwd_amplitude, clk_rcv_s, clk_rcv_drift;
    bool tides, windup, ssr_offsets;
    double sat_code_bias_m, sat_phase_bias_m, rcv_code_bias_m, rcv_phase_bias_m;
    bool has_slip_every;
    double slip_every_s;
    double elevation_mask_deg;
    double arp_offset_enu[3];
    uint64_t seed, receiver_seed;
    bool has_atmosphere;
    ge_atmosphere atmosphere;
} ge_sim_config;

void ge_sim_config_default(ge_sim_config *c);

typedef struct {
    double sqrt_a, e, i0, omega0;
    ge_epoch t_ref;
    double omega, m0, af0, af1;
} ge_sim_elements;

typedef struct {
    gc_signal sig;
    int64_t n;
} ge_sig_ambiguity;

typedef struct {
    gc_sat sat;
    double az, el, stec, vtec, tropo, range, sat_clock, orbit, windup;
    ge_sig_ambiguity *ambiguities;
    size_t n_ambiguities;
} ge_sat_truth;

typedef struct {
    ge_epoch t;
    double pos[3];
    double clock_s, zhd, zwd;
    ge_sat_truth *sats;
    size_t n_sats;
} ge_epoch_truth;

void ge_epoch_truth_free(ge_epoch_truth *t);

typedef struct {
    gc_sat sat;
    gc_signal sig;
    double v;
} ge_sim_sat_bias;

typedef struct {
    gc_constellation sys;
    uint8_t band;
    double v;
} ge_sim_rcv_bias;

typedef struct {
    gc_sat sat;
    uint8_t band;
    int64_t n;
    uint64_t lock_ms;
} ge_sim_arc;

typedef struct {
    gc_sat sat;
    double w;
} ge_sim_windup;

typedef struct {
    gc_sat sat;
    ge_sim_elements el;
    uint32_t first_iode;
    bool has_last_toe;
    ge_epoch last_toe;
    bool has_glo_truth;
    ge_glo_eph glo_truth;
} ge_sim_sat;

typedef struct {
    ge_epoch t;
    gc_sat sat;
} ge_sim_slip;

typedef struct {
    ge_sim_config cfg;
    ge_nav_store nav;
    ge_ssr_store ssr;
    cp_stdrng rng;
    ge_sim_sat_bias *sat_code_bias, *sat_phase_bias;
    size_t n_sat_code_bias, n_sat_phase_bias, cap_sat_code_bias, cap_sat_phase_bias;
    ge_sim_rcv_bias *rcv_code_bias, *rcv_phase_bias; /* triés par (système, bande) */
    size_t n_rcv_code_bias, n_rcv_phase_bias, cap_rcv_code_bias, cap_rcv_phase_bias;
    ge_sim_arc *arcs;
    size_t n_arcs, cap_arcs;
    ge_sim_windup *windup;
    size_t n_windup, cap_windup;
    ge_sim_slip *injected_slips;
    size_t n_injected_slips, cap_injected_slips;
    ge_sim_sat *sats; /* éléments, dernier toe, vérité GLONASS */
    size_t n_sats, cap_sats;
} ge_sim_world;

/* `SimWorld::new(cfg)` : GC_ERR_NOMEM, ou GC_ERR_ARG là où rand panique (amplitude de biais
 * négative ou non finie). */
[[nodiscard]] int ge_sim_world_new(ge_sim_world *w, const ge_sim_config *cfg);
void ge_sim_world_free(ge_sim_world *w);
/* `extend_nav(t)` : éphémérides ajoutées dans *added. */
[[nodiscard]] int ge_sim_extend_nav(ge_sim_world *w, ge_epoch t, size_t *added);
/* Fournisseurs : vérité (`provider()`) et radiodiffusé + SSR (`ssr_provider()`). */
ge_sat_provider ge_sim_provider(const ge_sim_world *w);
ge_sat_provider ge_sim_ssr_provider(const ge_sim_world *w);
void ge_sim_truth_sat_bias(const ge_sim_world *w, gc_sat sat, gc_signal sig, double *code, double *phase);
/* `truth_state(sat, t_tx)` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_sim_truth_state(const ge_sim_world *w, gc_sat sat, ge_epoch t_tx, ge_sat_state *out);
void ge_sim_truth_position(const ge_sim_world *w, ge_epoch t, double out[3]);
double ge_sim_truth_zwd(const ge_sim_world *w, ge_epoch t);
double ge_sim_truth_vtec(const ge_sim_world *w, ge_epoch t, double lon_pp);
/* `generate()` / `generate_with_truth()` : tableaux alloués (truths facultatif). */
[[nodiscard]] int ge_sim_generate(ge_sim_world *w, ge_epoch_obs **epochs, ge_epoch_truth **truths, size_t *n);
/* `next_epoch(t)` / `next_epoch_with_truth(t)` (truth facultatif). */
[[nodiscard]] int ge_sim_next_epoch(ge_sim_world *w, ge_epoch t_obs, ge_epoch_obs *out, ge_epoch_truth *truth);
/* `truth_ssr_messages(t, cfg, iod_ssr)`. */
[[nodiscard]] int ge_sim_truth_ssr_messages(const ge_sim_world *w, ge_epoch t, const ge_combine_config *cfg,
                                            uint8_t iod_ssr, ge_ssr_messages *out);

/* `Elements::glonass_at` / `at_toe`, et `constellation(sys, cfg, rng)` (tableaux alloués). */
ge_glo_eph ge_sim_elements_glonass_at(const ge_sim_elements *el, gc_sat sat, ge_epoch tb);
ge_kepler_eph ge_sim_elements_at_toe(const ge_sim_elements *el, gc_sat sat, ge_epoch toe, uint32_t iode);
[[nodiscard]] int ge_sim_constellation(gc_constellation sys, const ge_sim_config *cfg, cp_stdrng *rng, gc_sat **sats,
                                       ge_sim_elements **els, size_t *n);

#endif
