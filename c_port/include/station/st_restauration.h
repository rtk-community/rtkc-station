/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Réglages gardés dans un fichier (propre au C, sans équivalent Rust) : composer le fichier à télécharger,
 * reconnaître un fichier de la Station ou un settings.conf de RTKBase, en faire l'aperçu, l'appliquer.
 * Sans HTTP : les routes sont dans st_api_vigie.inc, communes à la Station en service et à l'assistant.
 *
 * Règles tenues ici :
 *  - un chemin écrit dans le fichier n'est jamais ouvert : il sert seulement à retrouver une valeur ;
 *  - toute clé `*_file` ou `*_env` du fichier est réécrite vers un nom neuf `secrets/r-<hexa>-<n>`, ou retirée ;
 *  - station.toml est écrit en dernier : une coupure laisse l'ancien état ou le nouveau, jamais un mélange. */
#ifndef ST_RESTAURATION_H
#define ST_RESTAURATION_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_config.h"
#include "station/st_json.h"

#define ST_RESTO_FORMAT "rtkc-station-reglages"
#define ST_RESTO_VERSION 2u
#define ST_RESTO_MAX ((size_t)160 << 10) /* taille d'un fichier, une fois décodé */
/* À côté de station.toml : préférences de la page et OSNMA à écrire au prochain démarrage. */
#define ST_RESTO_ATTENTE "restauration-en-cours.json"

/* Refus : `code` traduit par la page, `detail` jamais montré seul et sans secret. */
typedef struct {
    const char *code;
    ge_ds detail;
    ge_ds liste;      /* secret_illisible : ce qui n'a pas pu être lu */
    char version[48]; /* fichier_plus_recent */
    char champ[96];   /* réponse en cause (« base/0 », « s1 »), ou vide */
} st_resto_refus;
void st_resto_refus_free(st_resto_refus *e);
/* Statut HTTP d'un code de refus. */
int st_resto_statut(const char *code);

/* Fichier à télécharger (JSON), et son nom. Rien n'est écrit sur le boîtier. `out` contient des secrets si
 * `mots_de_passe` : à libérer par st_secret_free. */
[[nodiscard]] bool st_resto_export(const char *config_path, bool mots_de_passe, int64_t now_ms, ge_ds *out, ge_ds *nom,
                                   st_resto_refus *e);

/* Station où le fichier se restaure. */
typedef struct {
    const char *config_path;
    bool neuf;          /* assistant : pas encore de station.toml */
    const char *listen; /* assistant : écoute de la page */
    uint64_t effacer_sous; /* place libre sous laquelle le choix « effacer » agit (st_place_effacement) ; 0 : inconnue */
    const sj *ports;    /* ports branchés : [{path, label, device}], ou nullptr */
} st_resto_lieu;

/* Aperçu (objet possédé, aucun secret dedans) ; nullptr et *e sinon. N'écrit rien. */
[[nodiscard]] sj *st_resto_apercu(const st_resto_lieu *l, const char *fichier, size_t n, st_resto_refus *e);

typedef struct {
    ge_ds copie; /* chemin de la copie de l'ancien station.toml (vide sur une Station neuve) */
    bool sorties_arretees, hub_non_remis, mots_de_passe;
    bool hub_maj; /* le hub du fichier garde son droit de mise à jour, coché par l'utilisateur */
} st_resto_bilan;
/* Application : `apercu` est le jeton rendu par l'aperçu, `choix` les réponses de l'exploitant. Faux et *e :
 * rien n'a changé. L'appelant tient la porte des écritures et redémarre la Station. */
[[nodiscard]] bool st_resto_appliquer(const st_resto_lieu *l, const char *fichier, size_t n, const char *apercu,
                                      const sj *choix, st_resto_bilan *b, st_resto_refus *e);

/* Au démarrage, avant de lire vigie.json et osnma.json : finit une restauration si station.toml est bien celui
 * qu'elle a écrit, puis efface restauration-en-cours.json. */
void st_resto_reprise(const char *config_path);

/* Efface les chaînes d'une valeur JSON de la mémoire, puis la libère. */
void st_resto_json_efface(sj *v);

/* Essais seulement : appelé après chaque écriture sur le disque, pour simuler une coupure. */
void st_resto_etape_essai(void (*fn)(void));

#endif
