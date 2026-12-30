/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/state.rs (état des chaînes : types, JSON serde, `unplugged`,
 * `overall_health`, `note_switch`, `switches_last_hour`), autonomous.rs (fenêtre du contrôle
 * autonome), de la vue `SatView` de sky.rs et de crosscheck.rs (contrôle croisé des récepteurs
 * d'une même antenne). `Shared::snapshot` (hub, sauvegarde, horloge) est à la tranche 2.
 *
 * Chaînes et tableaux des structures d'état sont EMPRUNTÉS (nullptr = None) : l'appelant en garde
 * la propriété ; seuls les résultats calculés (constats, explication du voyant) sont possédés. */
#ifndef ST_STATE_H
#define ST_STATE_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "gnss_engine/ge_rxhealth.h"
#include "station/st_osnma.h"
#include "../../engine/src/ge_text.h"

/* ---- sky::SatView ------------------------------------------------------------------------ */
typedef struct {
    const char *sig; /* "1C", "2W"… */
    double cnr;
} st_cnr;

typedef struct {
    const char *sat; /* "G05" */
    const char *sys; /* "G" */
    bool has_az, has_el;
    double az, el;
    const st_cnr *cnr; /* triés par signal (BTreeMap) */
    size_t n_cnr;
} st_sat_view;

/* ---- autonomous.rs ----------------------------------------------------------------------- */
typedef struct {
    double median_enu_m[3];
    size_t n_solutions;
    int64_t last_solution_ms;
} st_auto_view;

bool st_auto_view_warning(const st_auto_view *v);

#define ST_AUTO_MAX 120
typedef struct {
    int64_t t[ST_AUTO_MAX];
    double enu[ST_AUTO_MAX][3];
    size_t head, n; /* file circulaire */
    bool has_last_attempt, has_last_now;
    int64_t last_attempt, last_now;
} st_auto_window;

void st_auto_window_init(st_auto_window *w);
bool st_auto_window_due(st_auto_window *w, int64_t now);
void st_auto_window_push(st_auto_window *w, int64_t now, const double enu[3]);
bool st_auto_window_view(st_auto_window *w, int64_t now, st_auto_view *out);

/* ---- state.rs ---------------------------------------------------------------------------- */
typedef struct {
    uint16_t type;
    uint64_t count;
    int64_t last_ms;
} st_type_stat;

typedef struct {
    const char *label;
    const char *state; /* connecting, receiving, silent, error, absent, disabled, maintenance… */
    uint64_t bytes, frames, crc_errors, discarded_bytes;
    bool has_last_frame_ms, has_state_since_ms;
    int64_t last_frame_ms, state_since_ms;
    uint64_t connections;
    const char *last_error;
    bool ubx, sbf;
    bool has_rx_health, has_rx_health_ms;
    ge_rx_health rx_health;
    int64_t rx_health_ms;
    bool antenna_seen_ok;
    st_osnma_view osnma; /* propre au C (OSNMA en lecture seule, st_osnma.h) : rien tant que le réglage est éteint */
    /* C seulement (pas dans le JSON) : instant de la dernière trame sur l'horloge monotone
     * (st_mono_ms), pour mesurer silences et trous de flux sans compter un saut de l'heure murale
     * (heure remise à l'heure par chrony après une coupure de courant). */
    bool has_last_frame_mono;
    int64_t last_frame_mono_ms;
    /* Dernière ouverture de cette entrée seulement, y compris en secours. */
    bool serial_data, serial_observations;
} st_input_status;

typedef struct {
    const char *label;
    const char *kind;
    const char *name;
    const char *antenna;
    const char *state;
    bool has_connected_since_ms, has_next_retry_ms;
    int64_t connected_since_ms, next_retry_ms;
    uint64_t bytes_sent, frames_sent, sessions;
    const char *last_error;
    bool conflict_hint;
    uint64_t lagged_frames;
    size_t clients;
} st_output_status;

typedef struct {
    const char *key;
    size_t n;
} st_count_entry;

typedef struct {
    const char *key;
    const char *const *bands;
    size_t n;
} st_bands_entry;

typedef struct {
    const st_count_entry *satellites; /* triés par clé */
    size_t n_satellites;
    const st_bands_entry *bands; /* triés par clé */
    size_t n_bands;
    bool has_latency_ms, has_station_id, has_receiver_offset_m;
    int64_t latency_ms;
    uint16_t station_id;
    const char *position_source;
    double receiver_offset_m;
    bool hardware_declared;
} st_obs_summary;

typedef struct {
    const char *const *from;
    size_t n_from;
    const uint32_t *missing; /* caractères */
    size_t n_missing;
    uint64_t added;
} st_complete_status;

#define ST_SWITCH_WINDOW_MS 3600000

/* Matériel annoncé par le récepteur lui-même (dernier 1033 reçu, avant toute réécriture) : propre
 * au C (données Vigie), jamais écrit dans les réponses comparées au Rust. Textes visibles
 * seulement (caractères de contrôle ôtés), tronqués à ST_RCV_TXT - 1 octets. */
#define ST_RCV_TXT 96
typedef struct {
    bool has;
    int64_t at_ms; /* réception du dernier 1033 */
    char receiver[ST_RCV_TXT], firmware[ST_RCV_TXT], receiver_serial[ST_RCV_TXT], antenna[ST_RCV_TXT],
        antenna_serial[ST_RCV_TXT];
} st_rcv_announced;

typedef struct {
    const char *id;
    bool position_declared;
    bool has_active_input;
    size_t active_input;
    const st_input_status *inputs;
    size_t n_inputs;
    const st_output_status *outputs;
    size_t n_outputs;
    uint64_t frames_out, filtered, rewritten, injected, standby_frames, switches;
    int64_t *switch_times_ms; /* possédé par l'appelant, capacité ≥ 201 (note_switch) */
    size_t n_switch_times;
    const st_type_stat *types; /* triés par type */
    size_t n_types;
    st_obs_summary obs;
    const st_sat_view *sky;
    size_t n_sky;
    const char *sky_position;
    bool has_msm_station_id;
    uint16_t msm_station_id;
    bool has_autonomous;
    st_auto_view autonomous_position;
    const char *antenna_group;
    bool has_complete;
    st_complete_status complete;
    st_rcv_announced announced; /* propre au C (données Vigie) */
    /* propre au C : blocage OSNMA en option (st_osnma_bloc.h), écrit par le fil des sorties ; bit i : E(i+1) */
    uint64_t osnma_blocked, osnma_dropped_msgs, osnma_rewritten_msgs, osnma_dropped_sats;
    /* propre au C (pas dans le JSON) : dernière observation diffusée par la chaîne, horloge monotone (st_mono_ms) */
    bool has_last_obs_mono;
    int64_t last_obs_mono_ms;
} st_pipeline_status;

/* Entrée dont on lit l'état OSNMA (propre au C) : l'entrée active ; sinon, celle qui a donné un état
 * OSNMA le plus récemment ; sinon la première ; nullptr sans entrée. */
static inline const st_input_status *st_osnma_input_of(const st_pipeline_status *p)
{
    if (p->has_active_input && p->active_input < p->n_inputs) return &p->inputs[p->active_input];
    const st_input_status *best = p->n_inputs ? &p->inputs[0] : nullptr;
    for (size_t i = 1; i < p->n_inputs; i++)
        if (p->inputs[i].osnma.seen && (!best->osnma.seen || p->inputs[i].osnma.last_ms > best->osnma.last_ms)) best = &p->inputs[i];
    return best;
}

void st_pipeline_note_switch(st_pipeline_status *p, int64_t now);
size_t st_pipeline_switches_last_hour(const st_pipeline_status *p, int64_t now);
bool st_unplugged(const st_pipeline_status *p);

typedef struct {
    const char *level; /* "ok", "warn", "error" */
    char *why;         /* possédé */
} st_health;
[[nodiscard]] bool st_overall_health(const st_pipeline_status *pipes, size_t n, int64_t now, st_health *out);

/* JSON serde des structures (`serde_json::to_string`). */
void st_sat_view_json(ge_ds *d, const st_sat_view *s);
void st_pipeline_json(ge_ds *d, const st_pipeline_status *p);

/* ---- crosscheck.rs ----------------------------------------------------------------------- */
#define ST_SAME_MIN_COMMON 30
#define ST_SAME_MIN_EQUAL 0.9
#define ST_WEAK_DB 5.0
#define ST_WEAK_MIN_SIGNALS 5
#define ST_MISSING_RATIO 0.75
#define ST_MIN_ELEVATION 15.0

typedef struct {
    const char *level; /* "warn" */
    char *group;
    char *pipeline;
    const char *kind; /* same_receiver, weak_band, missing_satellites */
    char *message;
} st_finding;

void st_crosscheck_overlap(const st_sat_view *a, size_t na, const st_sat_view *b, size_t nb, size_t *common,
                           size_t *equal);
/* Constats (tableau possédé, *n éléments) ; faux si mémoire épuisée. */
[[nodiscard]] bool st_crosscheck(const st_pipeline_status *pipes, size_t n, st_finding **out, size_t *nout);
void st_findings_free(st_finding *f, size_t n);
void st_findings_json(ge_ds *d, const st_finding *f, size_t n);

#endif
