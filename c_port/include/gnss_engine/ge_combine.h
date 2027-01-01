/*
 * Combinaison de plusieurs flux SSR en un seul (port de crates/gnss-engine/src/combine.rs) :
 * états absolus par fournisseur, alignement des datums d'horloge par constellation (médiane
 * itérée), moyenne pondérée robuste par satellite, observateurs (poids ≤ 0), biais de code
 * combinés, biais de phase repris d'un fournisseur, ré-expression en messages IGS SSR découpés
 * pour tenir dans une trame RTCM.
 *
 * Mémoire : résultats alloués, chacun avec sa fonction de libération (idempotente).
 */
#ifndef GE_COMBINE_H
#define GE_COMBINE_H

#include "gnss_engine/ge_rinexqc.h"
#include "gnss_engine/ge_ssr.h"

/* Écart (s) entre les deux instants où chaque source est évaluée, pour les vitesses des corrections. */
#define GE_RATE_DT 10.0

/* Âge maximal d'une correction que la combinaison emploie : elle doit rester valable au second instant. `max_age` :
 * limite du magasin (ge_ssr_options). Le choix des sources (choix_ssr.h) suit la même limite. */
static inline double ge_combine_max_age(double max_age) { return max_age - GE_RATE_DT; }

typedef struct {
    double max_clock_dev_m, max_orbit_dev_m;
    size_t min_providers;
    bool has_phase_bias_from;
    size_t phase_bias_from;
    double update_interval_s;
    uint16_t provider_id;
    uint8_t solution_id;
} ge_combine_config;

void ge_combine_config_default(ge_combine_config *c);

/* `ProviderInput` : nom (UTF-8, emprunté), magasin (emprunté), poids. */
typedef struct {
    const char *name;
    size_t name_len;
    const ge_ssr_store *store;
    double weight;
} ge_provider_input;

typedef struct {
    gc_constellation sys;
    double value;
} ge_sys_value;

typedef struct {
    ge_string name; /* copie */
    size_t n_sats, n_used, n_rejected, n_compared;
    ge_sys_value *clock_offset_m;
    size_t n_clock_offset;
    double rms[4];
} ge_provider_stat;

typedef struct {
    gc_sat sat;
    double pos[3];
    double clk;
    double pos2[3];
    double clk2;
    size_t n_providers;
    double spread_orbit, spread_clock;
    uint32_t iode;
} ge_combined_sat;

typedef struct {
    ge_epoch t;
    ge_combined_sat *sats;
    size_t n_sats;
    ge_provider_stat *providers;
    size_t n_providers;
} ge_combine_result;

void ge_combine_result_free(ge_combine_result *r);

/* `corrections_from_state(brdc, precise)` : δO (RAC, m) et δC (m). */
void ge_corrections_from_state(const ge_sat_state *brdc, const ge_sat_state *precise, double d[3], double *dc);

/* `combine(t, nav, inputs, cfg)`. GC_ERR_NOMEM possible. */
[[nodiscard]] int ge_combine(ge_epoch t, const ge_nav_store *nav, const ge_provider_input *inputs, size_t n_inputs,
                             const ge_combine_config *cfg, ge_combine_result *out);
/* `CombineResult::to_store(nav, cfg)` : magasin initialisé ici (options par défaut). */
[[nodiscard]] int ge_combine_result_to_store(const ge_combine_result *r, const ge_nav_store *nav,
                                             const ge_combine_config *cfg, ge_ssr_store *out);

/* Biais de code combinés (`HashMap<(Sat, Signal), f64>`), triés par (satellite, signal). */
typedef struct {
    gc_sat sat;
    gc_signal sig;
    double bias;
} ge_code_bias_value;
typedef struct {
    ge_code_bias_value *v;
    size_t n;
} ge_code_biases;
/* Biais de phase repris : (satellite, entrée) ; `e.biases` alloué. */
typedef struct {
    gc_sat sat;
    gc_phase_bias_entry e;
} ge_sat_phase_entry;
typedef struct {
    ge_sat_phase_entry *v;
    size_t n;
} ge_phase_entries;

void ge_code_biases_free(ge_code_biases *c);
void ge_phase_entries_free(ge_phase_entries *p);

/* `combine_biases(t, inputs, cfg, max_dev_m)`. */
[[nodiscard]] int ge_combine_biases(ge_epoch t, const ge_provider_input *inputs, size_t n_inputs,
                                    const ge_combine_config *cfg, double max_dev_m, ge_code_biases *code,
                                    ge_phase_entries *phase);

/* `header(kind, c, t, cfg, iod_ssr)` (c = GC_CONST_NONE pour None). */
void ge_combine_header(gc_ssr_kind kind, gc_constellation c, ge_epoch t, const ge_combine_config *cfg,
                       uint8_t iod_ssr, gc_ssr_header *out);

typedef struct {
    gc_ssr_message *v;
    size_t n, cap;
} ge_ssr_messages;
void ge_ssr_messages_free(ge_ssr_messages *m);

/* `to_messages(res, nav, code, phase, cfg, iod_ssr)` : messages IGS SSR (corps alloués). */
[[nodiscard]] int ge_combine_to_messages(const ge_combine_result *res, const ge_nav_store *nav,
                                         const ge_code_biases *code, const ge_phase_entries *phase,
                                         const ge_combine_config *cfg, uint8_t iod_ssr, ge_ssr_messages *out);

#endif
