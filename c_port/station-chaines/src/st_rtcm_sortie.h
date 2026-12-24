/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Page Liaisons. Une chaîne produit des trames, chaque sortie NTRIP a son propre écrivain. */
#ifndef ST_RTCM_SORTIE_H
#define ST_RTCM_SORTIE_H

#include "station/st_config.h"
#include "station/st_json.h"

/* Identifiant RTCM sur 12 bits. Un ensemble occupe 512 octets. */
typedef struct {
    uint64_t bits[64];
} st_rtcm_types;

void st_rtcm_mark(st_rtcm_types *set, uint16_t type);

typedef enum { ST_RTCM_WRITTEN, ST_RTCM_FAILED, ST_RTCM_OSNMA } st_rtcm_result;
typedef struct {
    uint16_t type;
    st_rtcm_result result;
    uint64_t sent;
    int64_t last_ms; /* heure murale, pour l'affichage */
    int64_t mono_ms; /* même instant, horloge monotone, pour les durées */
} st_rtcm_stat;

typedef struct {
    st_rtcm_stat *stats; /* triées, une entrée par type rencontré sur cette sortie */
    size_t n, cap;
    uint16_t current; /* trame en cours seulement quand l'écrivain est actif */
    bool incomplete;
} st_rtcm_tx;

void st_rtcm_missed(st_rtcm_tx *tx, uint16_t type, st_rtcm_result reason);
/* Vrai une seule fois à la fin de l'écriture complète, même en plusieurs appels. */
bool st_rtcm_drained(st_rtcm_tx *tx, bool *writing, size_t remaining, int64_t now, int64_t mono);
[[nodiscard]] sj *st_rtcm_output(const st_rtcm_tx *tx, const st_pipeline *p, size_t index,
                                 const st_rtcm_types *produced, const st_rtcm_types *pending);

/* Position de la base (1005 ou 1006) sur une sortie NTRIP : envoyée ou non, et pourquoi.
 * Lecture seule des réglages et du relevé des écritures ; ne change aucun flux.
 * Toutes les durées se comptent en horloge monotone. */
#define ST_RTCM_POS_LIVE_MS 30000   /* au-delà, le récepteur est muet, ou sans observations */
#define ST_RTCM_POS_START_MS 60000  /* délai laissé à la première position après les premières observations */
#define ST_RTCM_POS_FRESH_MS 120000 /* délai minimal avant de dire que la position ne part plus */
#define ST_RTCM_POS_ONCE_MS 900000  /* même délai tant qu'une seule position est venue : rythme inconnu */
#define ST_RTCM_POS_MISSED 3        /* même délai, en nombre d'envois manqués, quand le rythme est connu */

/* Rythme d'un des deux types à la sortie de la chaîne. */
typedef struct {
    int64_t last_ms;   /* dernière sortie */
    int64_t gap_ms;    /* intervalle habituel, 0 tant qu'il est inconnu */
    int64_t gap_at_ms; /* heure où cet intervalle a été vu pour la dernière fois */
    int64_t late_ms;   /* fin du dernier intervalle trop long pour être retenu aussitôt */
} st_rtcm_rhythm;
/* Ce que la chaîne a vu passer ; heures monotones, 0 : jamais. */
typedef struct {
    st_rtcm_types received; /* types reçus de l'entrée active, avant le filtre de la chaîne */
    int64_t heard_ms;       /* dernière trame reçue d'une entrée « récepteur » */
    int64_t first_ms;       /* début de la suite de trames, sans trou de plus de ST_RTCM_POS_LIVE_MS */
    int64_t obs_ms;         /* dernière observation reçue d'une telle entrée */
    int64_t since_ms;       /* début de la suite d'observations, sans trou de plus de ST_RTCM_POS_LIVE_MS */
    st_rtcm_rhythm pos[2];  /* 1005 et 1006 sorties de la chaîne */
} st_rtcm_chain;
void st_rtcm_heard(st_rtcm_chain *c, bool observation, int64_t now);
void st_rtcm_made(st_rtcm_chain *c, uint16_t type, int64_t now);

typedef struct {
    bool sent;
    const char *reason; /* nullptr si envoyée ; sinon l'un des codes de st_rtcm_sortie.c */
    uint16_t type;      /* type en cause (1005 ou 1006), 0 si aucun des deux n'est attendu */
    uint64_t count;     /* écritures complètes du type en cause */
    int64_t last_ms;    /* dernière écriture complète (heure murale), 0 si aucune */
    int64_t age_ms;     /* temps écoulé depuis cette écriture ; sans objet si count vaut 0 */
} st_rtcm_pos;
/* Ce que la Station sait au moment du verdict (lecture seule). */
typedef struct {
    const st_rtcm_types *produced;     /* types sortis de la chaîne (après filtre et réécritures) */
    const st_rtcm_types *pending;      /* types qui attendent leur écriture sur cette sortie */
    const st_rtcm_chain *seen;
    const st_station_rewrite *station; /* déclaration appliquée au flux, ou nullptr */
    bool borrowed;                     /* l'entrée est une autre chaîne, `station` est la sienne */
    bool linked;                       /* sortie reliée à son caster, ou en repos faute de trames */
    int64_t linked_ms;                 /* début de la dernière session, 0 si aucune */
} st_rtcm_pos_ctx;
st_rtcm_pos st_rtcm_position(const st_rtcm_tx *tx, const st_pipeline *p, size_t index, const st_rtcm_pos_ctx *c,
                             int64_t now);
/* Vrai quand la cause est un réglage (filtre de la sortie ou de la chaîne) : seul cas porté par
 * `/api/status`. */
bool st_rtcm_pos_setting(const st_rtcm_pos *v);
[[nodiscard]] sj *st_rtcm_pos_json(const st_rtcm_pos *v);

#endif
