/*
 * Résolution des ambiguïtés en PPP et en ligne de base, avec validation (port de
 * crates/gnss-engine/src/ar.rs) : simples différences entre satellites, LAMBDA, fixation
 * partielle par taux de réussite, test du ratio, cohérence flottant/entier et identification du
 * satellite en cause, contrôle des résidus, position déterminée et précise, maintien (fix and
 * hold) avec retour arrière. Chaque refus est motivé (`ArRefusal`, texte `Display` exact).
 */
#ifndef GE_AR_H
#define GE_AR_H

#include "gnss_codec/gc_sat.h"
#include "gnss_engine/ge_rinexqc.h"

#define GE_AR_MAX_SYS 8

typedef struct {
    bool enabled;
    double ratio_threshold, min_success_rate, consistency_alpha, consistency_tolerance_cycles, max_resid_sigma;
    size_t max_exclusions, max_search_iter;
    double min_elevation_deg;
    uint32_t min_arc_epochs;
    double min_arc_step_s; /* secondes que vaut une époque pour min_arc_epochs (0 : ignoré) */
    size_t min_amb;
    double max_pos_var_ratio, max_pos_sigma_h_m, max_pos_sigma_u_m, max_var_cycles2;
    bool hold;
    uint32_t hold_min_epochs;
    double hold_sigma_cycles;
    gc_constellation systems[GE_AR_MAX_SYS];
    size_t n_systems;
} ge_ar_config;

void ge_ar_config_default(ge_ar_config *c);

typedef enum {
    GE_AR_NO_PHASE_BIAS = 0,
    GE_AR_TOO_FEW_CANDIDATES,
    GE_AR_NUMERICAL,
    GE_AR_SEARCH_INCOMPLETE,
    GE_AR_SINGLE_CANDIDATE,
    GE_AR_SUCCESS_RATE,
    GE_AR_RATIO,
    GE_AR_INCONSISTENT,
    GE_AR_RESIDUAL,
    GE_AR_POSITION_NOT_FIXED,
    GE_AR_POSITION_IMPRECISE,
    GE_AR_HOLD_RELEASED
} ge_ar_refusal_kind;

/* `ArRefusal` : champs selon la variante. */
typedef struct {
    ge_ar_refusal_kind kind;
    size_t n, min_n;         /* TooFewCandidates (n, min), SuccessRate / Inconsistent / Position* (n) */
    double p, min;           /* SuccessRate */
    double ratio, threshold; /* Ratio ; Inconsistent (distance = ratio, threshold) ; PositionNotFixed (ratio, max = min) */
    bool has_sat;
    gc_sat sat;              /* Inconsistent (facultatif), Residual, HoldReleased */
    uint8_t band;            /* Residual, HoldReleased */
    double sigma;            /* Residual */
    size_t n_fixed;          /* Position* */
    double sigma_h_m, sigma_u_m, max_h_m, max_u_m; /* PositionImprecise */
    char detail[400];        /* HoldReleased (UTF-8) */
} ge_ar_refusal;

/* `Display` d'un refus (UTF-8) : même convention que snprintf. */
size_t ge_ar_refusal_format(const ge_ar_refusal *r, char *out, size_t cap);
/* `band_label(sys, band)` : « L1 », « E5 »… */
size_t ge_band_label(gc_constellation sys, uint8_t band, char *out, size_t cap);

typedef struct {
    gc_sat sat;
    ge_string why;
} ge_ar_excluded;

typedef struct {
    bool fixed;
    double ratio, success_rate;
    size_t n_candidates, n_fixed, n_held;
    double max_resid_sigma, consistency, pos_var_ratio;
    ge_ar_excluded *excluded;
    size_t n_excluded;
    bool has_refusal;
    ge_ar_refusal refusal;
    ge_string reason; /* vide si pas de refus */
} ge_ar_summary;

void ge_ar_summary_free(ge_ar_summary *s);
[[nodiscard]] int ge_ar_summary_clone(ge_ar_summary *dst, const ge_ar_summary *src);

typedef struct {
    gc_sat sat;
    uint8_t band;
    gc_sat ref;
    int64_t n;
} ge_fixed_sd;

typedef struct {
    bool fixed, constrained;
    double ratio, success_rate;
    size_t n_fixed, n_candidates;
    double pos[3];
    double cov[3][3];
    ge_fixed_sd *fixed_sd;
    size_t n_fixed_sd;
    bool has_refusal;
    ge_ar_refusal refusal;
    ge_ar_excluded *excluded;
    size_t n_excluded;
    double max_resid_sigma, consistency, pos_var_ratio;
    size_t n_held;
} ge_ar_result;

void ge_ar_result_free(ge_ar_result *r);
/* `summary()`. */
[[nodiscard]] int ge_ar_result_summary(const ge_ar_result *r, ge_ar_summary *out);

typedef struct {
    gc_sat sat;
    uint8_t band;
    size_t idx;
    double el_deg;
    uint32_t arc_epochs;
    double arc_span_s; /* secondes depuis le début de l'arc */
    uint32_t arc_id;
    bool bias_ok;
} ge_amb_info;

typedef struct {
    size_t i;
    double h;
} ge_hcoef;

typedef struct {
    gc_sat sat;
    uint8_t band;
    ge_hcoef *h;
    size_t n_h;
    double post, r;
    bool active;
} ge_phase_row;

typedef struct {
    gc_constellation sys;
    uint8_t band;
    gc_sat sat;
} ge_ar_ref;

typedef struct {
    gc_sat sat;
    uint8_t band;
    gc_sat ref;
    int64_t n;
    uint32_t count; /* série (streak) */
    uint32_t arc_sat, arc_ref; /* maintien (held) */
} ge_ar_sd_entry;

/* `ArMemory`. */
typedef struct {
    ge_ar_ref *refs;
    size_t n_refs, cap_refs;
    ge_ar_sd_entry *streak;
    size_t n_streak, cap_streak;
    ge_ar_sd_entry *held;
    size_t n_held, cap_held;
    uint32_t cooldown;
    uint64_t releases;
} ge_ar_memory;

void ge_ar_memory_free(ge_ar_memory *m);
/* `held()` : simples différences maintenues, triées ; tableau alloué. */
[[nodiscard]] int ge_ar_memory_held(const ge_ar_memory *m, ge_fixed_sd **out, size_t *n);

struct ge_ppp;
/* `resolve(ppp, cfg, ambs, rows)`. GC_ERR_NOMEM possible (le filtre reste cohérent). */
[[nodiscard]] int ge_ar_resolve(struct ge_ppp *ppp, const ge_ar_config *cfg, const ge_amb_info *ambs, size_t n_ambs,
                                const ge_phase_row *rows, size_t n_rows, ge_ar_result *out);

#endif
