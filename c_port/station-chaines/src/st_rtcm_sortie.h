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
    int64_t last_ms;
} st_rtcm_stat;

typedef struct {
    st_rtcm_stat *stats; /* triées, une entrée par type rencontré sur cette sortie */
    size_t n, cap;
    uint16_t current; /* trame en cours seulement quand l'écrivain est actif */
    bool incomplete;
} st_rtcm_tx;

void st_rtcm_missed(st_rtcm_tx *tx, uint16_t type, st_rtcm_result reason);
/* Vrai une seule fois à la fin de l'écriture complète, même en plusieurs appels. */
bool st_rtcm_drained(st_rtcm_tx *tx, bool *writing, size_t remaining, int64_t now);
[[nodiscard]] sj *st_rtcm_output(const st_rtcm_tx *tx, const st_pipeline *p, size_t index,
                                 const st_rtcm_types *produced, const st_rtcm_types *pending);

/* Position de la base (1005 ou 1006) sur une sortie NTRIP : envoyée ou non, et pourquoi.
 * Lecture seule des réglages et du relevé des écritures ; ne change aucun flux. */
#define ST_RTCM_POS_FRESH_MS 120000 /* au-delà, la dernière écriture ne prouve plus rien */
#define ST_RTCM_POS_LIVE_MS 30000   /* la sortie écrit encore si un type est plus récent */
typedef struct {
    bool sent;
    const char *reason; /* nullptr si envoyée ; sinon l'un des codes de st_rtcm_sortie.c */
    uint16_t type;      /* type en cause (1005 ou 1006), 0 si aucun des deux n'est attendu */
    uint64_t count;     /* écritures complètes du type en cause */
    int64_t last_ms;    /* dernière écriture complète, 0 si aucune */
} st_rtcm_pos;
/* Ce que la chaîne sait au moment du verdict (lecture seule). */
typedef struct {
    const st_rtcm_types *produced; /* types sortis de la chaîne (après filtre et réécritures) */
    const st_rtcm_types *pending;  /* types qui attendent leur écriture sur cette sortie */
    const st_rtcm_types *received; /* types reçus du récepteur, avant le filtre de la chaîne */
    int64_t made_ms;               /* dernière trame sortie de la chaîne, 0 si aucune */
    int64_t pos_ms;                /* dernière 1005 ou 1006 sortie de la chaîne, 0 si aucune */
} st_rtcm_pos_ctx;
st_rtcm_pos st_rtcm_position(const st_rtcm_tx *tx, const st_pipeline *p, size_t index, const st_rtcm_pos_ctx *c,
                             int64_t now);
/* Vrai quand la cause est un réglage (filtre de la sortie ou de la chaîne) : seul cas porté par
 * `/api/status`. */
bool st_rtcm_pos_setting(const st_rtcm_pos *v);
[[nodiscard]] sj *st_rtcm_pos_json(const st_rtcm_pos *v);

#endif
