/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/monitor.rs (lot A, tranche 2) : lecture de /proc (`parse_stat`,
 * `parse_meminfo`, `parse_net_dev`, `decode_throttled`), conditions et alertes avec hystérésis
 * (`conditions`, `update_alerts`), vue JSON de `GET /api/monitor` (`current`) et historique en
 * colonnes (`history_of`). Le relevé de la machine (`sample_host`) et la boucle de 10 s sont
 * dans st_monitor_run.c.
 *
 * Les structures d'entrée (Host, PipeNow, OutNow) EMPRUNTENT leurs chaînes et tableaux
 * (nullptr = None) ; les conditions et alertes calculées sont possédées. */
#ifndef ST_MONITOR_H
#define ST_MONITOR_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "gnss_engine/ge_rxhealth.h"
#include "station/st_json.h"

#define ST_MON_STEP_S 10
#define ST_MON_HISTORY (24 * 3600 / ST_MON_STEP_S)
#define ST_MON_RX_HEALTH_FRESH_MS 120000
#define ST_MON_RX_TEMP_WARN_C 75.0
#define ST_MON_RX_TEMP_CRIT_C 85.0
#define ST_MON_POSITION_OFFSET_M 0.30
/* Propres au C : silence du récepteur, puis des mesures, avant l'alerte (secondes). */
#define ST_MON_SILENCE_S 30.0f
#define ST_MON_SANS_MESURE_S 40.0f

/* ---- /proc ------------------------------------------------------------------------------- */
/* `parse_stat` : faux pour None. Sommes en arithmétique modulaire (comme la version optimisée
 * du Rust, voir « Défauts tranche 2 »). */
bool st_mon_parse_stat(const char *s, size_t n, uint64_t *busy, uint64_t *total, size_t *cpus);
typedef struct {
    bool has;
    float v;
} st_of32;
/* `parse_meminfo` : (total Mo, % utilisé, % d'échange). */
void st_mon_parse_meminfo(const char *s, size_t n, st_of32 out[3]);
typedef struct {
    char *name; /* possédé */
    uint64_t rx, tx;
} st_mon_netdev;
/* `parse_net_dev` : interfaces triées par nom (BTreeMap), tableau possédé ; faux si mémoire. */
[[nodiscard]] bool st_mon_parse_net_dev(const char *s, size_t n, st_mon_netdev **out, size_t *nout);
void st_mon_netdev_free(st_mon_netdev *v, size_t n);
/* `decode_throttled` : au plus 8 noms (chaînes statiques). */
size_t st_mon_decode_throttled(uint32_t w, const char *out[8]);

/* ---- Host, PipeNow, OutNow --------------------------------------------------------------- */
typedef struct {
    const char *name;
    float rx_bps, tx_bps;
    uint64_t rx_bytes, tx_bytes;
} st_mon_netif;

typedef struct {
    const char *hostname, *model, *kernel;
    size_t cpus;
    st_of32 cpu_pct;
    float load[3];
    st_of32 cpu_freq_mhz, temp_c, mem_total_mb, mem_used_pct, swap_used_pct;
    const char *disk_path;
    st_of32 disk_total_gb, disk_used_pct;
    bool has_uptime_s;
    uint64_t uptime_s;
    const st_mon_netif *net;
    size_t n_net;
    bool has_throttled;
    uint32_t throttled;
    const char *const *power;
    size_t n_power;
    bool power_measured;
    bool has_clock_synced, clock_synced;
    st_of32 station_rss_mb;
} st_mon_host;

typedef struct {
    const char *kind, *label, *name, *state;
    float bps;
    uint64_t bytes, reconnects_step;
    st_of32 connected_for_s;
    const char *last_error;
} st_mon_out;

typedef struct {
    const char *id;
    bool suspended, unplugged;
    bool has_active_input;
    size_t active_input;
    const char *input_label, *input_state;
    float in_bps, in_fps;
    st_of32 last_frame_age_s;
    uint64_t crc_errors_step;
    size_t satellites;
    bool has_latency_ms;
    int64_t latency_ms;
    bool has_receiver_offset_m;
    double receiver_offset_m;
    bool has_rx_health;
    ge_rx_health rx_health;
    bool antenna_seen_ok;
    const st_mon_out *outputs;
    size_t n_outputs;
    /* Propres au C (pas dans le JSON, à zéro dans la comparaison au Rust). `connue` : cette chaîne a déjà
     * diffusé des mesures, ou reçu son récepteur, depuis l'installation ; elle ne se tait donc plus sans
     * alerte. `mesure_age_s` : âge de sa dernière observation diffusée, ou temps écoulé depuis le démarrage. */
    bool connue;
    st_of32 mesure_age_s;
    /* Récepteur d'une entrée retiré pendant qu'une autre entrée assure la diffusion (nullptr : aucun). */
    const char *entree_absente;
} st_mon_pipe;

/* Vrai si une chaîne connue ne diffuse plus rien : ses alertes ne peuvent pas être dites résolues. */
bool st_mon_pipe_muette(const st_mon_pipe *p);

/* ---- Alertes ----------------------------------------------------------------------------- */
typedef struct {
    char *key;
    const char *level; /* "warning" ou "critical" (statique) */
    char *message;
} st_mon_cond;

typedef struct {
    char *key, *level, *message; /* possédés */
    int64_t since_ms;
} st_mon_alert;

typedef struct {
    st_mon_alert *v;
    size_t n, cap;
} st_mon_alerts;

void st_mon_alerts_free(st_mon_alerts *a);
void st_mon_conds_free(st_mon_cond *c, size_t n);

/* `conditions(h, pipes, active)` ; `extra` (conditions de pilier.rs, empruntées, recopiées)
 * prend la place de `crate::pilier::conditions()`. Tableau possédé ; faux si mémoire. */
[[nodiscard]] bool st_mon_conditions(const st_mon_host *h, const st_mon_pipe *pipes, size_t np,
                                     const st_mon_alerts *active, const st_mon_cond *extra, size_t nextra,
                                     st_mon_cond **out, size_t *nout);
/* `update_alerts(active, conds, now)` : conds consommées (libérées) ; les événements (objets JSON)
 * sont ajoutés au tableau `events`. Faux si mémoire. */
[[nodiscard]] bool st_mon_update_alerts(st_mon_alerts *active, st_mon_cond *conds, size_t n, int64_t now,
                                        sj *events);
/* `DateTime::from_timestamp_millis(ms).unwrap_or_default().to_rfc3339_opts(Secs, true)`. */
void st_mon_rfc3339_secs_z(ge_ds *d, int64_t ms);

/* ---- JSON (`json!`, f32 élargis en f64) -------------------------------------------------- */
[[nodiscard]] sj *st_mon_host_json(const st_mon_host *h);
[[nodiscard]] sj *st_mon_pipe_json(const st_mon_pipe *p);
[[nodiscard]] sj *st_mon_alerts_json(const st_mon_alerts *a);

/* ---- Historique -------------------------------------------------------------------------- */
typedef struct {
    float in_bps;
    uint16_t sats;
    bool has_latency_ms;
    int32_t latency_ms;
    const float *out_bps;
    size_t n_out_bps;
    const bool *out_ok;
    size_t n_out_ok;
} st_mon_pipe_sample;

typedef struct {
    int64_t t;
    st_of32 cpu, temp, mem, disk;
    float load1, rx_bps, tx_bps;
    const st_mon_pipe_sample *pipes;
    size_t n_pipes;
} st_mon_sample;

typedef struct {
    const char *id;
    const char *const *outs;
    size_t n_outs;
} st_mon_layout;

/* `history_of(pts, layout, max_points)`. */
[[nodiscard]] sj *st_mon_history_of(const st_mon_sample *const *pts, size_t n, const st_mon_layout *layout,
                                    size_t nl, size_t max_points);

#endif
