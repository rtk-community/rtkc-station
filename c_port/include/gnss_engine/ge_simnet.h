/*
 * Réseau simulé (port de crates/gnss-engine/src/simnet.rs, lot 2d) : plusieurs récepteurs
 * qui voient les mêmes satellites et la même atmosphère, dispositions de bases, poids d'un
 * plan, fichier de vérité JSON (écriture identique octet pour octet à serde_json ; relecture
 * avec la grammaire et les règles de serde_json et des dérivations serde).
 */
#ifndef GE_SIMNET_H
#define GE_SIMNET_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_engine/ge_products.h"
#include "gnss_engine/ge_sim.h"

#define GE_TRUTH_FORMAT "gnss-sim-network/1"

/* `Role`. */
typedef enum { GE_ROLE_BASE = 0, GE_ROLE_ROVER = 1 } ge_net_role;

/* `NetReceiver` (le nom est possédé : ge_net_receiver_free). */
typedef struct {
    ge_string name;
    ge_net_role role;
    ge_geodetic marker;
    ge_motion motion;
    double arp_h;
    uint64_t receiver_seed;
    bool has_clock_s;
    double clock_s;
} ge_net_receiver;
[[nodiscard]] int ge_net_receiver_base(const char *name, size_t n, ge_geodetic marker, ge_net_receiver *out);
[[nodiscard]] int ge_net_receiver_rover(const char *name, size_t n, ge_geodetic marker, ge_motion motion,
                                        ge_net_receiver *out);
void ge_net_receiver_free(ge_net_receiver *r);

/* `NetworkConfig` (le tableau des récepteurs est emprunté). */
typedef struct {
    ge_sim_config world;
    ge_atmosphere atmosphere;
    const ge_net_receiver *receivers;
    size_t n_receivers;
} ge_simnet_config;
/* `NetworkConfig::new(center, world)` (sans récepteurs). */
void ge_simnet_config_new(ge_simnet_config *c, ge_geodetic center, const ge_sim_config *world);
uint64_t ge_simnet_receiver_seed(const ge_simnet_config *c, size_t k);
/* `receiver_config` : GC_OK ou GC_NONE (rang hors du réseau). */
[[nodiscard]] int ge_simnet_receiver_config(const ge_simnet_config *c, size_t k, ge_sim_config *out);
void ge_simnet_plane_km(const ge_simnet_config *c, const ge_net_receiver *r, double *east, double *north);

/* `ReceiverRun`, `NetworkRun`. */
typedef struct {
    ge_net_receiver receiver; /* copie (nom possédé) */
    uint64_t receiver_seed;
    ge_epoch_obs *obs;
    ge_epoch_truth *truth;
    size_t n;
} ge_receiver_run;
typedef struct {
    ge_nav_store nav;
    ge_receiver_run *receivers;
    size_t n_receivers;
} ge_network_run;
[[nodiscard]] int ge_simnet_simulate(const ge_simnet_config *c, ge_network_run *out);
void ge_network_run_free(ge_network_run *r);
const ge_receiver_run *ge_network_run_receiver(const ge_network_run *r, const char *name, size_t n);

/* Dispositions (est, nord, km) : tableaux alloués de 2 × n doubles. */
[[nodiscard]] int ge_simnet_triangle(double side_km, double **out, size_t *n);
[[nodiscard]] int ge_simnet_grid(size_t nx, size_t ny, double spacing_km, double **out, size_t *n);
[[nodiscard]] int ge_simnet_sparse(size_t nx, size_t ny, double spacing_km, uint64_t seed, double **out, size_t *n);
double ge_simnet_distance_km(const ge_geodetic *a, const ge_geodetic *b);
/* `plane_weights` : GC_OK ou GC_NONE (points alignés). */
[[nodiscard]] int ge_simnet_plane_weights(const double a[2], const double b[2], const double c[2], const double p[2],
                                          double w[3]);

/* ---- Fichier de vérité ------------------------------------------------------------------- */
typedef struct {
    ge_string sig;
    int64_t n;
} ge_amb_entry;

/* `SatRecord` : `amb` trié par clé (BTreeMap). */
typedef struct {
    ge_string sat;
    double az_deg, el_deg, stec_tecu, vtec_tecu, tropo_m, range_m, sat_clock_m, orbit_m, windup_cycles;
    ge_amb_entry *amb;
    size_t n_amb;
} ge_sat_record;
double ge_sat_record_iono_m(const ge_sat_record *s, double f_hz);

typedef struct {
    double t_s;
    double ecef[3];
    double clock_s, zhd_m, zwd_m;
    ge_sat_record *sats;
    size_t n_sats;
} ge_epoch_record;
const ge_sat_record *ge_epoch_record_sat(const ge_epoch_record *e, const char *id, size_t n);

typedef struct {
    ge_string name;
    ge_net_role role;
    ge_string obs;
    double lat_deg, lon_deg, h_m;
    double ecef[3];
    double east_km, north_km, arp_h_m;
    uint64_t receiver_seed;
    bool moving;
    ge_epoch_record *epochs;
    size_t n_epochs;
} ge_receiver_truth;
/* `plane_km(atmosphere, k)` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_receiver_truth_plane_km(const ge_receiver_truth *r, const ge_atmosphere *a, size_t k, double *east,
                                             double *north);

typedef struct {
    double lat_deg, lon_deg, h_m;
} ge_net_center;

typedef struct {
    ge_string format, start_utc;
    int64_t start_gps_week;
    double start_gps_tow, duration_s, interval_s;
    uint64_t seed;
    bool orbit_errors;
    double noise_code_m, noise_phase_m;
    ge_net_center center;
    double plane_radius_km;
    ge_atmosphere atmosphere;
    ge_string nav;
    ge_receiver_truth *receivers;
    size_t n_receivers;
} ge_network_truth;
void ge_network_truth_free(ge_network_truth *t);
[[nodiscard]] int ge_network_truth_from_run(const ge_simnet_config *c, const ge_network_run *run, ge_network_truth *out);
/* `to_json` (une ligne, « \n » final). */
[[nodiscard]] int ge_network_truth_to_json(const ge_network_truth *t, ge_string *out);
/* `from_json` : GC_OK, ou GC_ERR_DOMAIN (texte de l'erreur dans *err s'il est fourni ; ce texte
 * n'est pas celui de serde_json, seul le refus est comparé). */
[[nodiscard]] int ge_network_truth_from_json(const uint8_t *b, size_t n, ge_network_truth *out, ge_string *err);
const ge_receiver_truth *ge_network_truth_receiver(const ge_network_truth *t, const char *name, size_t n);

#endif
