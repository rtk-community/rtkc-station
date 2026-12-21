/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* OSNMA en lecture seule (Galileo Open Service Navigation Message Authentication), fonction propre
 * au C, sans équivalent Rust (décision du propriétaire : lire l'état que le récepteur calcule
 * lui-même, l'afficher, le transmettre au hub ; le Galileo HAS est rejeté).
 *
 * Rien n'est calculé ici : la Station lit le bloc d'état OSNMA que le récepteur Septentrio
 * (mosaic-X5) écrit dans son flux SBF, et le rend tel quel. Aucune commande n'est envoyée au
 * récepteur, aucun micrologiciel n'est touché. Un récepteur qui n'offre pas OSNMA (u-blox, flux
 * RTCM seul, Septentrio non réglé pour émettre le bloc) donne l'état « non_disponible », sans
 * erreur.
 *
 * FORMAT DU BLOC : les numéros et les champs ci-dessous viennent de la mémoire de leur auteur sur
 * la documentation publique de Septentrio (guide de référence du mosaic-X5), PAS d'un récepteur ni
 * du texte officiel : voir docs/guides/osnma.md, section « Ce qui n'est pas vérifié ». Tout le
 * format est dans ce fichier et dans st_osnma_parse() : le corriger après un essai réel ne touche
 * que ces deux endroits.
 *
 * Réglages (`osnma.json`, dossier de la configuration, jamais `station.toml`) : désactivés par
 * défaut. Aucune donnée personnelle : seulement un état et des numéros de satellites. */
#ifndef ST_OSNMA_H
#define ST_OSNMA_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "gnss_engine/ge_sbf.h"
#include "station/st_json.h"

/* ---- Format supposé du bloc SBF « OSNMAStatus » (voir l'avertissement ci-dessus) ------------- */
#define ST_OSNMA_SBF_ID 4268 /* numéro du bloc : à vérifier */
/* Corps (après l'en-tête de 8 octets) : TOW u4 (ms), WNc u2, état u2 (bits 0 à 2 : code), écart de
 * l'heure de confiance f4 (s ; -2e10 = absent), satellites Galileo authentifiés u8 (bit i : E(i+1)),
 * satellites Galileo refusés u8 (bit i : E(i+1)) ; les champs de fin peuvent manquer. */
#define ST_OSNMA_DNU_F4 (-2.0e10f)

/* Code d'état lu dans le bloc (supposé). */
enum {
    ST_OSNMA_C_OFF = 0,    /* désactivé dans le récepteur */
    ST_OSNMA_C_INIT = 1,   /* initialisation (chaîne de confiance en cours de lecture) */
    ST_OSNMA_C_TIME = 2,   /* attente d'une heure de confiance */
    ST_OSNMA_C_ACTIVE = 3, /* en service : des données sont authentifiées */
    ST_OSNMA_C_FAILED = 4, /* échec (chaîne de confiance ou signature rejetée) */
};

/* Un état lu (ou rien). Remis à zéro : « jamais vu ». */
typedef struct {
    bool seen;                /* un bloc a été lu depuis le début de l'entrée */
    uint8_t code;             /* ST_OSNMA_C_* ou autre valeur du récepteur */
    bool has_time_delta;
    float time_delta_s;
    bool has_auth, has_spoof; /* masques présents dans le bloc */
    uint64_t auth_mask, spoof_mask; /* bit i : satellite E(i+1) */
    int64_t last_ms;          /* date (ms Unix) du dernier bloc */
    int64_t code_since_ms;    /* depuis quand le code est celui-ci */
    uint64_t blocks;
} st_osnma_view;

/* Lit un bloc SBF entier (en-tête compris, CRC déjà vérifié) ; faux si ce n'est pas un bloc OSNMA
 * ou s'il est trop court. N'écrit dans *v que le contenu du bloc (pas `last_ms`, `blocks`). */
[[nodiscard]] bool st_osnma_parse(const uint8_t *blk, size_t n, st_osnma_view *v);

/* Prise sur le flux d'une entrée : son propre déframeur SBF, indépendant du convertisseur. */
typedef struct {
    ge_sbf_deframer d;
    st_osnma_view v;
    bool oom;
} st_osnma_tap;

/* Réglages en vigueur pour tout le programme (entrées, lien au hub) : publiés par l'API quand ils
 * changent, lus par les autres. Tout éteint au départ. */
typedef struct st_osnma_settings st_osnma_settings;
void st_osnma_publish(const st_osnma_settings *s);
void st_osnma_current(st_osnma_settings *out);
bool st_osnma_enabled(void);

/* Données lues de `data` (n octets) à l'instant now_ms. Faux si la mémoire manque. */
[[nodiscard]] bool st_osnma_tap_push(st_osnma_tap *t, const uint8_t *data, size_t n, int64_t now_ms);
/* Libère et remet à zéro (réglage désactivé, fin de session, libération de l'entrée). */
void st_osnma_tap_free(st_osnma_tap *t);

/* ---- Présentation et alerte ------------------------------------------------------------------ */
#define ST_OSNMA_STALE_MS 30000 /* bloc plus vieux : état « perime » */
#define ST_OSNMA_DELAY_DEFAULT_S 600
#define ST_OSNMA_DELAY_MIN_S 30
#define ST_OSNMA_DELAY_MAX_S 86400
#define ST_OSNMA_PREV_MAX 16 /* chaînes dont l'alerte est suivie au journal */
#define ST_OSNMA_FILE "osnma.json"

struct st_osnma_settings {
    bool actif;     /* lire et afficher l'état OSNMA (faux par défaut) */
    bool alerte;    /* lever une alerte (faux par défaut) : jamais une commande au récepteur */
    uint32_t delai_s; /* durée sans authentification avant l'alerte (et avant le blocage) */
    bool bloquer;   /* option de blocage (faux par défaut) : voir st_osnma_bloc.h ; ne touche que la copie
                     * sortante des données, jamais le récepteur */
};

/* Nom d'état affiché : non_disponible, desactive, initialisation, attente_heure, en_service,
 * echec, inconnu, perime. */
const char *st_osnma_state_name(const st_osnma_view *v, int64_t now_ms);

typedef struct {
    bool active;
    const char *reason; /* null si inactive : echec, usurpation, non_authentifie */
} st_osnma_alert;
/* Alerte déduite de la vue (indépendante de `actif`) : voir docs/guides/osnma.md. `now_ms` sert à
 * « non_authentifie » (état autre qu'en_service depuis plus de `delai_s`) ; le récepteur sans
 * OSNMA (jamais vu) ne lève jamais d'alerte. */
[[nodiscard]] st_osnma_alert st_osnma_alert_of(const st_osnma_view *v, const st_osnma_settings *s, int64_t now_ms);

/* Objet JSON d'une entrée : state, code, age_s, authenticated_sats, spoofed_sats, time_delta_s,
 * alert {active, reason}. Les satellites sont « E01 »… « E36 » (jusqu'à 64 bits lus, E01 à E64). */
[[nodiscard]] sj *st_osnma_view_json(const st_osnma_view *v, const st_osnma_settings *s, int64_t now_ms);

/* ---- Réglages ---------------------------------------------------------------------------------- */
void st_osnma_settings_default(st_osnma_settings *s);
[[nodiscard]] bool st_osnma_settings_patch(st_osnma_settings *s, const sj *patch, ge_ds *err);
[[nodiscard]] sj *st_osnma_settings_json(const st_osnma_settings *s);
[[nodiscard]] bool st_osnma_settings_load(const char *dir, st_osnma_settings *s, ge_ds *err);
[[nodiscard]] bool st_osnma_settings_save(const char *dir, const st_osnma_settings *s);

#endif
