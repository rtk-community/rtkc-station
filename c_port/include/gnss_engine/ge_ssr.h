/*
 * Application des corrections SSR aux éphémérides radiodiffusées (port de
 * crates/gnss-engine/src/ssr.rs) : magasin des dernières corrections par satellite (orbite,
 * horloge, horloge haute cadence, biais de code et de phase, lacet, URA, VTEC), refus des
 * messages périmés ou datés du futur, doublons et contradictions, position et horloge précises.
 * Les messages viennent du décodeur de gnss-codec (gc_ssr.h).
 */
#ifndef GE_SSR_H
#define GE_SSR_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_ssr.h"
#include "gnss_engine/ge_eph.h"

/* En-tête commun d'une correction datée (`Timed<T>` sans la valeur). */
typedef struct {
    ge_epoch t0, epoch;
    double update_interval_s;
    uint8_t iod_ssr;
    ge_epoch received;
    uint16_t provider;
    uint8_t solution;
    bool contradicted;
} ge_ssr_stamp;

typedef struct {
    bool has;
    ge_ssr_stamp s;
    gc_orbit_corr v;
    bool igs; /* reçue en IGS SSR : `v.iod` suit IDF012 */
} ge_timed_orbit;
typedef struct {
    bool has;
    ge_ssr_stamp s;
    gc_clock_corr v;
} ge_timed_clock;
typedef struct {
    bool has;
    ge_ssr_stamp s;
    double v;
} ge_timed_f64;
typedef struct {
    bool has;
    ge_ssr_stamp s;
    double yaw_deg, yaw_rate_deg_s;
} ge_timed_yaw;
typedef struct {
    gc_signal sig;
    ge_ssr_stamp s;
    double v;
} ge_timed_code_bias;
typedef struct {
    gc_signal sig;
    ge_ssr_stamp s;
    gc_phase_bias v;
} ge_timed_phase_bias;

/* `SsrSat`. */
typedef struct {
    gc_sat sat;
    ge_timed_orbit orbit;
    ge_timed_clock clock;
    ge_timed_f64 hr_clock;
    ge_timed_code_bias *code_bias;
    size_t n_code_bias, cap_code_bias;
    ge_timed_phase_bias *phase_bias;
    size_t n_phase_bias, cap_phase_bias;
    ge_timed_yaw yaw;
    ge_timed_f64 ura_m;
} ge_ssr_sat;

/* `SsrOptions` (ge_ssr_options_default : t0 au milieu de l'intervalle, époque BeiDou en BDT,
 * âges 120/60/10/1 800 s, relativité GLONASS). */
typedef struct {
    bool half_interval, bds_epoch_is_bdt;
    double max_age_orbit_s, max_age_clock_s, max_age_hr_clock_s, max_age_bias_s;
    bool glonass_relativity;
} ge_ssr_options;

/* `SsrStore`. */
typedef struct {
    ge_ssr_sat *sats;
    size_t n_sats, cap_sats;
    bool has_vtec;
    ge_ssr_stamp vtec_stamp;
    gc_vtec vtec; /* copie profonde */
    ge_ssr_options opts;
    bool has_provider_id, has_solution_id;
    uint16_t provider_id;
    uint8_t solution_id;
    uint64_t messages, stale_rejected, future_rejected, older_ignored, contradictions;
} ge_ssr_store;

void ge_ssr_options_default(ge_ssr_options *o);
void ge_ssr_store_init(ge_ssr_store *s, const ge_ssr_options *opts);
void ge_ssr_store_free(ge_ssr_store *s);
/* `epoch_of(m, received)`. */
ge_epoch ge_ssr_epoch_of(const ge_ssr_store *s, const gc_ssr_header *h, ge_epoch received);
/* `ingest(m, received)` : *n_updated = entrées mises à jour. GC_ERR_NOMEM possible (le magasin
 * reste cohérent, la correction en cours est perdue). */
[[nodiscard]] int ge_ssr_ingest(ge_ssr_store *s, const gc_ssr_message *m, ge_epoch received, size_t *n_updated);
/* Satellite du magasin (nullptr s'il est inconnu). */
const ge_ssr_sat *ge_ssr_store_sat(const ge_ssr_store *s, gc_sat sat);
/* `code_bias` / `phase_bias` / `orbit_age` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_ssr_code_bias(const ge_ssr_store *s, gc_sat sat, gc_signal sig, ge_epoch t, double *out);
[[nodiscard]] int ge_ssr_phase_bias(const ge_ssr_store *s, gc_sat sat, gc_signal sig, ge_epoch t,
                                    const gc_phase_bias **out);
[[nodiscard]] int ge_ssr_orbit_age(const ge_ssr_store *s, gc_sat sat, ge_epoch t, double *out);
/* `iod_candidates(eph)` : 1 à 3 valeurs dans out, rend leur nombre. */
size_t ge_ssr_iod_candidates(const ge_ephemeris *e, uint32_t out[3]);
/* Numéro IGS SSR de cette éphéméride (gc_igs_iod). */
[[nodiscard]] size_t ge_ssr_igs_iod(const ge_ephemeris *e, uint32_t out[3]);
/* `matching_eph(nav, sat, iod, t)` : nullptr si aucune. `igs` : numéro au sens de la norme IGS SSR seulement. */
const ge_ephemeris *ge_ssr_matching_eph(const ge_nav_store *nav, gc_sat sat, uint32_t iod, bool igs, ge_epoch t);
/* ---- Lot 2c : écriture directe dans le magasin (`store.sats.entry(sat)`, simulateur, flux
 * combiné) ---------------------------------------------------------------------------------- */
/* Entrée du satellite (créée vide si absente) ; nullptr si la mémoire est épuisée. */
ge_ssr_sat *ge_ssr_store_entry(ge_ssr_store *s, gc_sat sat);
/* `code_bias.insert(sig, Timed{..})` / `phase_bias.insert(..)` : remplace une valeur existante. */
[[nodiscard]] int ge_ssr_sat_put_code_bias(ge_ssr_sat *e, gc_signal sig, const ge_ssr_stamp *st, double v);
[[nodiscard]] int ge_ssr_sat_put_phase_bias(ge_ssr_sat *e, gc_signal sig, const ge_ssr_stamp *st,
                                            const gc_phase_bias *v);

/* `precise_state(nav, sat, t)` : GC_OK ou GC_NONE. */
[[nodiscard]] int ge_ssr_precise_state(const ge_ssr_store *s, const ge_nav_store *nav, gc_sat sat, ge_epoch t,
                                       ge_sat_state *out);

#endif
