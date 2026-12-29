/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port du cœur des chaînes de station-core (lot A, tranche 2, moteur des chaînes) :
 *   - lib.rs : `is_observation`, `closes_epoch`, `Selector` (choix de l'entrée active, secours,
 *     hystérésis, bascule en fin d'époque), `EphSeen` (complément d'éphémérides), `chain_processor`,
 *     et le corps de la boucle `route` (trames des entrées, complément de constellations, échéance,
 *     tic d'une seconde) ;
 *   - complete.rs : `Completer` (complément de constellations époque par époque).
 * Tout est sans réseau, l'instant est donné : st_chaines.c y branche les entrées, les sorties et
 * l'horloge. L'état de la chaîne (`PipelineStatus`) est tenu ici et écrit dans le
 * st_pipeline_status de l'état partagé. */
#ifndef ST_ROUTE_H
#define ST_ROUTE_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_sbf.h"
#include "gnss_engine/ge_ubx.h"
#include "station/st_config.h"
#include "station/st_pipeline.h"
#include "station/st_sky.h"
#include "station/st_state.h"

bool st_is_observation(uint16_t t);
bool st_closes_epoch(const uint8_t *payload, size_t n);

/* ---- Selector ----------------------------------------------------------------------------- */
typedef enum { ST_ROUTE_EMIT, ST_ROUTE_STANDBY } st_route_kind;
typedef struct {
    int64_t failover_ms;
    struct st_progress *progress; /* par récepteur, sans effet en l’absence de secours frais */
    int64_t *last_obs, *alive_since;
    size_t n;
    bool has_active, has_pending, has_await;
    size_t active, pending;
    int64_t pending_since, await_since;
    struct st_boundary *boundaries; /* facultatif, suivi par entrée dans le routeur */
} st_selector;
[[nodiscard]] bool st_selector_init(st_selector *s, size_t n, int64_t failover_ms);
void st_selector_free(st_selector *s);
/* `on_frame(idx, t, end_of_epoch, now)` : route et bascule. */
st_route_kind st_selector_on_frame(st_selector *s, size_t idx, uint16_t t, bool end_of_epoch, int64_t now,
                                   bool *switched);
bool st_selector_on_tick(st_selector *s, int64_t now);

/* ---- EphSeen ------------------------------------------------------------------------------ */
typedef struct {
    uint16_t t;
    char sys;
    uint8_t prn;
    uint32_t issue;
    int64_t at;
} st_eph_seen_e;
typedef struct {
    st_eph_seen_e *v;
    size_t n, cap;
} st_eph_seen;
void st_eph_seen_free(st_eph_seen *e);
void st_eph_seen_clear(st_eph_seen *e);
[[nodiscard]] bool st_eph_seen_note_receiver(st_eph_seen *e, const uint8_t *raw, size_t n, int64_t now);
/* -1 : mémoire. */
[[nodiscard]] int st_eph_seen_admit(st_eph_seen *e, const uint8_t *raw, size_t n, int64_t now);

/* ---- Completer (complete.rs) -------------------------------------------------------------- */
#define ST_COMPLETE_MISSING_AFTER_MS 5000
#define ST_COMPLETE_HOLD_MS 300
int32_t st_complete_constellation_of(uint16_t t); /* lettre, ou 0 */
int64_t st_complete_epoch_key(const gc_msm_epoch *e);

typedef struct {
    uint8_t *p;
    size_t n;
} st_frame;
typedef struct {
    st_frame *v;
    size_t n, cap;
} st_frames;
void st_frames_free(st_frames *f);
[[nodiscard]] bool st_frames_push(st_frames *f, const uint8_t *p, size_t n);
[[nodiscard]] bool st_frames_push_own(st_frames *f, uint8_t *p, size_t n);

typedef struct {
    int64_t e, at;
    uint8_t *p;
    size_t n;
} st_complete_pending;
typedef struct {
    bool has_own_obs[128], has_own_eph[128];
    int64_t own_obs[128], own_eph[128];
    size_t n_own_obs;
    bool has_station_id;
    uint16_t station_id;
    st_complete_pending *pending;
    size_t n_pending, cap_pending;
    int64_t *closed_other;
    size_t n_closed, cap_closed;
    bool has_held;
    int64_t held_e, held_since;
    uint8_t *held_p;
    size_t held_n;
    bool has_released;
    int64_t released;
    bool active_recently;
    int64_t last_other_ms;
    uint64_t added;
} st_completer;
void st_completer_init(st_completer *c);
void st_completer_free(st_completer *c);
void st_completer_reset_source(st_completer *c);
/* `missing(now, seen_other)` : lettres dans out (capacité ≥ n). */
size_t st_completer_missing(const st_completer *c, int64_t now, const uint32_t *seen, size_t n, uint32_t *out);
bool st_completer_deadline(const st_completer *c, int64_t *d);
/* Trames rendues ajoutées à out (possédées) ; faux si mémoire épuisée. La trame d'entrée est
 * recopiée. */
[[nodiscard]] bool st_completer_own(st_completer *c, const uint8_t *raw, size_t n, int64_t now, st_frames *out);
[[nodiscard]] bool st_completer_other(st_completer *c, const uint8_t *raw, size_t n, int64_t now, st_frames *out);
/* Libère tout de suite la trame de fin d'époque retenue, s'il y en a une. */
[[nodiscard]] bool st_completer_flush(st_completer *c, st_frames *out);
[[nodiscard]] bool st_completer_on_timeout(st_completer *c, int64_t now, st_frames *out);

/* ---- Sink (input.rs) ---------------------------------------------------------------------- */
typedef struct {
    gc_framer framer;
    ge_ubx_converter ubx;
    ge_sbf_converter sbf;
    ge_msm7_encoder msm7;
    int64_t native_obs_ms, native_eph_ms, rebroadcast_ms;
    uint64_t connection;
    st_osnma_tap osnma; /* propre au C : lecture OSNMA, seulement si le réglage est actif */
} st_sink;
void st_sink_init(st_sink *s, uint64_t connection);
void st_sink_free(st_sink *s);
/* `push(data)` sans l'envoi : trames extraites puis converties (UBX, SBF) ajoutées à `out`,
 * compteurs de l'entrée `i` (octets, trames, CRC, octets écartés, ubx, sbf, santé du récepteur
 * datée de `now`). L'état « receiving » et la date de la dernière trame restent à l'appelant.
 * Faux si la mémoire manque. */
[[nodiscard]] bool st_sink_push(st_sink *s, const uint8_t *data, size_t n, int64_t now, st_input_status *i,
                                st_frames *out);

/* ---- route ------------------------------------------------------------------------------- */
typedef void (*st_route_out_fn)(void *arg, const uint8_t *frame, size_t n);
/* Écart voulu avec la Station Rust : jamais les mesures de deux antennes sous un même identifiant.
 *   1. Le complément est à l'arrêt tant que l'entrée active est le secours d'une chaîne qui n'a pas le
 *      même groupe d'antenne, ou un secours lu directement (son antenne n'est pas déclarée). Le Rust
 *      continue d'ajouter les constellations qui manquent.
 *   2. Quand aucune entrée n'était active, la première trame d'une entrée prise sur une autre chaîne
 *      part déjà avec la position et l'identifiant de cette entrée (le Rust l'envoie avec ceux de la
 *      chaîne).
 *   3. À une bascule, la fin d'époque que le complément retenait part avant la nouvelle entrée, avec la
 *      position et l'identifiant de l'ancienne (le Rust l'efface).
 *   4. Sans identifiant imposé par la chaîne, les mesures de deux récepteurs ne partent jamais sous le
 *      même : le premier entendu prend le sien (numéro annoncé + rang), l'autre le suivant s'il est
 *      pris (le Rust ajoute seulement le rang : 8 et 7 donnent deux fois 8).
 * `st_mode_herite_set(true)` (essais de parité seulement) rend le comportement du Rust ; l'essai de
 * parité conserve la double comparaison historique ci-dessus. Il compare aussi chaque sortie
 * du C courant au modèle des décisions supplémentaires (h_chaines.c). */
typedef struct st_router st_router;
/* Chaîne `p` de la configuration `cfg` (empruntées). `ps` : état de la chaîne (st_shared), mis à
 * jour par le routeur ; `emit` : trame traitée vers les sorties (`btx`) ; `raw` : trame brute du
 * récepteur actif vers les autres chaînes (`raw_tx`). */
[[nodiscard]] st_router *st_router_new(const st_config *cfg, const st_pipeline *p, st_pipeline_status *ps,
                                       st_route_out_fn emit, st_route_out_fn raw, void *arg);
void st_router_free(st_router *r);
/* Trame de l'entrée `idx` (connexion `connection`). Faux si mémoire épuisée. */
[[nodiscard]] bool st_router_input_mono(st_router *r, size_t idx, uint64_t connection, const uint8_t *raw, size_t n, int64_t now, int64_t mono);
[[nodiscard]] bool st_router_input(st_router *r, size_t idx, uint64_t connection, const uint8_t *raw, size_t n,
                                   int64_t now);
/* Trame brute d'une chaîne `from` du complément. */
[[nodiscard]] bool st_router_other(st_router *r, const uint8_t *raw, size_t n, int64_t now);
/* Échéance de la clôture retenue par le complément. */
bool st_router_deadline(const st_router *r, int64_t *d);
[[nodiscard]] bool st_router_timeout(st_router *r, int64_t now);
/* Tic d'une seconde. */
[[nodiscard]] bool st_router_tick_mono(st_router *r, int64_t now, int64_t mono);
[[nodiscard]] bool st_router_tick(st_router *r, int64_t now);
/* Dernière référence traitée, seulement pour la source active. Empruntée. */
enum { ST_REFERENCES = 4 };
void st_router_prime(st_router *r, int64_t now);
const gc_frame *st_router_reference(const st_router *r, size_t index, int64_t now);

bool st_router_has_complete(const st_router *r);
/* Lecture seule (propre au C) : déclaration de station appliquée au flux de l'entrée active, ou de la
 * première entrée tant qu'aucune n'est active ; nullptr si aucune. `*borrowed` : c'est celle d'une
 * autre chaîne, dont l'entrée est prise. */
const st_station_rewrite *st_router_station(const st_router *r, bool *borrowed);
/* Dans le rappel d'émission (propre au C) : déclaration de la base voisine dont vient la trame, nullptr si elle
 * vient de l'antenne de la chaîne. La dernière trame d'un secours est encore de la base voisine, alors que
 * l'entrée active est déjà la suivante. */
const st_station_rewrite *st_router_voisine(const st_router *r);

#endif
