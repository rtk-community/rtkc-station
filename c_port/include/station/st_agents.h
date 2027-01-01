/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/agents.rs, agents/coordinate.rs et agents/observation.rs (lot A,
 * tranche 2, point 6) : six agents internes (signal, flux, matériel, position, enregistrements,
 * coordinateur), apprentissage du ciel par créneau de jour sidéral, hystérésis des diagnostics,
 * rapport de `GET /api/agents`, résumé pour la télémétrie du hub, mémoire `agents.json`.
 *
 * Le moteur (`Engine`) est pur : un pas prend une observation (`Obs`) et rend constats,
 * diagnostics actifs et événements. La tâche (`run`) lit l'état partagé et la surveillance toutes
 * les 30 s (STATION_AGENTS_STEP_S) sur la boucle libevent. */
#ifndef ST_AGENTS_H
#define ST_AGENTS_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_json.h"
#include "station/st_place.h"
#include "station/st_state.h"

#define ST_AG_STEP_S 30
#define ST_AG_LEARNED_FILE "agents.json"
#define ST_AG_SIDEREAL_DAY_S 86164.0905
#define ST_AG_SLOTS 96
#define ST_AG_SLOT_READY_DAYS 3u

/* ---- Observation ------------------------------------------------------------------------- */
typedef struct {
    bool has_temp, has_disk, has_cpu, has_rss, has_clock;
    float temp_c, disk_used_pct, cpu_pct, rss_mb;
    bool clock_synced;
    const char *const *power;
    size_t n_power;
} st_ag_host;

typedef struct {
    const char *key; /* constellation ou bande */
    double v;        /* nombre de satellites (entier) ou C/N0 */
} st_ag_kv;

typedef struct {
    const char *kind, *label, *host /* nullable */, *state, *last_error /* nullable */;
} st_ag_out;

typedef struct {
    const char *id, *group /* nullable */;
    bool suspended;
    const char *input_state; /* nullable */
    uint64_t input_connections;
    bool has_age;
    double last_frame_age_s;
    const st_ag_kv *sats; /* triés par clé (BTreeMap) */
    size_t n_sats;
    const st_ag_kv *cn0; /* triés par clé */
    size_t n_cn0;
    bool has_latency;
    int64_t latency_ms;
    bool has_offset;
    double receiver_offset_m;
    bool has_auto;
    st_auto_view autonomous;
    /* Propre au C : contrôle de position (st_pilier.h) ; 0 : rien à dire, 1 : la position mesurée s'écarte, 2 : saut. */
    int ecart;
    double ecart_enu[3];
    const char *ecart_ref;
    const st_ag_out *outputs;
    size_t n_outputs;
    bool muette; /* propre au C : chaîne en service qui ne diffuse plus rien (st_mon_pipe_muette) */
} st_ag_chain;

typedef struct {
    const char *family, *label, *cause, *since_utc /* nullable */;
    uint32_t count, total;
    bool includes_you;
} st_ag_fleet_event;

typedef struct {
    uint32_t reporting;
    const st_ag_fleet_event *events;
    size_t n_events;
} st_ag_fleet;

typedef struct {
    bool configured, has_linked, linked;
    const st_ag_fleet *fleet;     /* nullable */
    const sj *notices, *unknown;
    const char *important;
    const char *position_verdict; /* nullable */
} st_ag_hub;

typedef struct {
    int64_t t_ms;
    st_ag_host host;
    const st_ag_chain *chains;
    size_t n_chains;
    st_ag_hub hub;
    const st_place_etat *place; /* propre au C : place des enregistrements ; nullptr : rien à dire */
    const char *config, *config_niveau; /* propre au C : réglages refusés (st_secours.h) ; nullptr : acceptés */
    const char *maj; /* propre au C : pourquoi les mises à jour sont suspendues (st_upd_suspension) ; nullptr : non */
} st_ag_obs;

/* ---- Fonctions pures --------------------------------------------------------------------- */
/* `family_of(class)` (chaîne possédée dans d). */
void st_ag_family_of(ge_ds *d, const char *class_);
bool st_ag_notified(const char *class_);
const char *st_ag_band_name(const char *b);
const char *st_ag_sys_name(const char *s);
/* `sidereal(t_ms)` : (jour, créneau). */
void st_ag_sidereal(int64_t t_ms, int64_t *day, size_t *slot);

/* ---- Mémoire ----------------------------------------------------------------------------- */
typedef struct {
    uint32_t days;
    double mean, var;
} st_ag_slot;

typedef struct {
    st_ag_slot *slots; /* ST_AG_SLOTS ou 0 */
    size_t n_slots;
    bool has_cur;
    size_t cur_k;
    int64_t cur_day;
    double cur_sum;
    uint32_t cur_n;
} st_ag_bank;
[[nodiscard]] bool st_ag_bank_push(st_ag_bank *b, int64_t t_ms, double x);
bool st_ag_bank_expected(const st_ag_bank *b, int64_t t_ms, st_ag_slot *out);
double st_ag_bank_ready_ratio(const st_ag_bank *b);

typedef struct {
    int64_t *t;
    double *x;
    size_t head, n, cap;
} st_ag_window;
[[nodiscard]] bool st_ag_window_push(st_ag_window *w, int64_t t, double x, int64_t keep_ms);
bool st_ag_window_mean(const st_ag_window *w, int64_t a, int64_t b, size_t min_n, double *out);
bool st_ag_window_median(const st_ag_window *w, int64_t a, int64_t b, size_t min_n, double *out);
bool st_ag_window_slope(const st_ag_window *w, int64_t a, int64_t b, size_t min_n, double *k, double *r2);
int64_t st_ag_window_span(const st_ag_window *w);
void st_ag_window_free(st_ag_window *w);

/* `Learned` : banques par indicateur, triées par clé. */
typedef struct {
    uint32_t version;
    char **keys;
    st_ag_bank *banks;
    size_t n, cap;
    char *saved_utc; /* nullable */
} st_ag_learned;
void st_ag_learned_free(st_ag_learned *l);
/* `serde_json::from_str::<Learned>` ; faux (l inchangé, vide) si refusé. */
[[nodiscard]] bool st_ag_learned_parse(const char *s, size_t n, st_ag_learned *l);
/* `serde_json::to_string(&Learned)` (ordre des champs de la structure). */
void st_ag_learned_json(ge_ds *d, const st_ag_learned *l);
/* `load(path)`, `save(path, l)` (version 1, date de l'enregistrement). */
void st_ag_learned_load(const char *path, st_ag_learned *l);
void st_ag_learned_save(const char *path, st_ag_learned *l);

/* ---- Constats, diagnostics --------------------------------------------------------------- */
typedef struct {
    const char *agent; /* statique */
    char *class_;
    char *chain; /* nullable */
    const char *level; /* statique */
    char *text;
} st_ag_finding;

typedef struct {
    char *key, *class_, *family, *title, *cause;
    const char *level;
    double confidence;
    const char **agents;
    size_t n_agents;
    char **chains;
    size_t n_chains;
    char **evidence;
    size_t n_evidence;
    char **actions;
    size_t n_actions;
    const char *scope;
    char *fleet, *since_utc; /* nullable */
} st_ag_diag;

void st_ag_findings_free(st_ag_finding *f, size_t n);
void st_ag_diags_free(st_ag_diag *d, size_t n);
[[nodiscard]] sj *st_ag_finding_json(const st_ag_finding *f);
[[nodiscard]] sj *st_ag_diag_json(const st_ag_diag *d);
/* `coordinate(o, f)` : diagnostics (tableau alloué). */
[[nodiscard]] bool st_ag_coordinate(const st_ag_obs *o, const st_ag_finding *f, size_t nf, st_ag_diag **out,
                                    size_t *n);

/* ---- Moteur ------------------------------------------------------------------------------ */
typedef struct st_ag_engine st_ag_engine;
/* `Engine::with_learned(learned)` : la mémoire est prise. */
[[nodiscard]] st_ag_engine *st_ag_engine_new(st_ag_learned *learned);
void st_ag_engine_free(st_ag_engine *e);
typedef struct {
    st_ag_finding *findings;
    size_t n_findings;
    st_ag_diag *active;
    size_t n_active;
    sj *events; /* tableau */
} st_ag_step;
void st_ag_step_free(st_ag_step *s);
[[nodiscard]] bool st_ag_engine_step(st_ag_engine *e, const st_ag_obs *o, st_ag_step *out);
/* `learning()`. */
[[nodiscard]] sj *st_ag_engine_learning(const st_ag_engine *e);
st_ag_learned *st_ag_engine_learned(st_ag_engine *e);
uint64_t st_ag_engine_steps(const st_ag_engine *e);
/* `events` gardés (200 au plus), du plus ancien au plus récent (emprunté). */
const sj *st_ag_engine_events(const st_ag_engine *e);

/* ---- Rapport ----------------------------------------------------------------------------- */
typedef struct {
    int64_t at_ms;
    st_ag_diag *active;
    size_t n_active;
    st_ag_finding *findings;
    size_t n_findings;
    sj *events;   /* tableau (nullptr : vide) */
    sj *learning; /* nullptr : null */
    sj *fleet;    /* nullptr : null (FleetContext sérialisé) */
    bool hub_configured;
    uint64_t steps;
    bool running;
} st_ag_report;
void st_ag_report_free(st_ag_report *r);
/* `report_json()` d'un rapport. */
[[nodiscard]] sj *st_ag_report_json(const st_ag_report *r);
/* `telemetry_summary()` : nullptr (None) ou objet. */
[[nodiscard]] sj *st_ag_telemetry_summary(const st_ag_report *r);
/* `FleetContext` sérialisé. */
[[nodiscard]] sj *st_ag_fleet_json(const st_ag_fleet *f);
/* `serde_json::from_value::<FleetContext>(v)` (champs `reporting`, `events` par défaut, champs
 * inconnus ignorés, forme objet ou tableau) : vrai et *out (événements et textes possédés, à
 * rendre par st_ag_fleet_clear), ou faux (*out vide). Écart voulu : un texte qui porte un octet
 * NUL est refusé (contexte ignoré) au lieu d'être gardé. */
[[nodiscard]] bool st_ag_fleet_parse(const sj *v, st_ag_fleet *out);
void st_ag_fleet_clear(st_ag_fleet *f);

/* ---- Observation (observation.rs) -------------------------------------------------------- */
/* `cn0_by_band(sky)` : bandes triées (clés possédées dans out, à libérer par free). */
[[nodiscard]] bool st_ag_cn0_by_band(const st_sat_view *sky, size_t n, st_ag_kv **out, size_t *nout);
/* `out_kind_host(label)` : nature statique, hôte (possédé, nullptr si aucun). */
const char *st_ag_out_kind_host(const char *label, char **host);

/* ---- Tâche ------------------------------------------------------------------------------- */
/* Rapport tenu par la tâche (global, comme `REPORT`). */
const st_ag_report *st_agents_report(void);
/* `run(shared, base)` : `collect` lit les chaînes (`pipes`) et la surveillance (`host`) par le
 * rappel donné, à chaque pas. */
typedef bool (*st_ag_collect_fn)(void *ctx, int64_t now_ms, st_ag_obs *o, void **scratch);
typedef void (*st_ag_release_fn)(void *ctx, void *scratch);
typedef struct st_ag_task st_ag_task;
[[nodiscard]] st_ag_task *st_agents_start(struct event_base *base, const char *state_dir, bool hub_configured,
                                          st_ag_collect_fn collect, st_ag_release_fn release, void *ctx);
void st_agents_stop(st_ag_task *t);

#endif
