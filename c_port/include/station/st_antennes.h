/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Liste des antennes de l'IGS téléchargée par la Station C (propre au C, sans équivalent Rust ;
 * c_port/station-antennes/README.md).
 *
 * - Réglages : fichier `antennes.toml` du dossier de la configuration, jamais `station.toml` (le
 *   Rust le lit avec `deny_unknown_fields` : une clé de plus l'empêcherait de redémarrer après un
 *   retour arrière). Deux clés : `telechargement` (faux par défaut : aucun contact extérieur) et
 *   `adresse` (défaut ST_ANT_ADRESSE_DEFAUT). Écrit par l'installeur, modifiable à la main ou par
 *   la page de réglages.
 * - Fichier téléchargé : jamais gardé tel quel ; sa liste (noms et décalages G01), son édition,
 *   sa version ANTEX, sa taille et son empreinte SHA-256 vont dans `antennes-igs.json`, écrit
 *   d'un coup (fichier temporaire puis renommage) seulement si le fichier est reconnu.
 * - Téléchargement : à la demande (page), à l'activation et au démarrage s'il n'y a encore aucune
 *   liste ; un seul à la fois ; HTTP ou HTTPS (certificat vérifié), au plus 5 redirections (jamais
 *   de HTTPS vers HTTP), 64 Mio au plus, corps complet exigé, format ANTEX contrôlé. */
#ifndef ST_ANTENNES_H
#define ST_ANTENNES_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "c_port/compat.h"
#include "station/st_antex.h"
#include "station/st_json.h"
#include "../../engine/src/ge_text.h"

#define ST_ANT_REGLAGES "antennes.toml"
#define ST_ANT_ETAT "antennes-igs.json"
#define ST_ANT_ADRESSE_DEFAUT "https://files.igs.org/pub/station/general/igs20.atx"
#define ST_ANT_ADRESSE_MAX 512
/* Délai total d'un téléchargement (igs20.atx : environ 20 Mio). */
#define ST_ANT_DELAI_S 600
#define ST_ANT_REDIRECTIONS 5
/* Taille maximale de antennes-igs.json relu au démarrage. */
#define ST_ANT_ETAT_MAX ((size_t)8 * 1024 * 1024)

typedef struct {
    bool telechargement;
    char adresse[ST_ANT_ADRESSE_MAX + 1];
} st_ant_reglages;

void st_ant_reglages_defaut(st_ant_reglages *r);
/* Adresse saisie : http:// ou https:// seulement, 512 octets au plus, ASCII imprimable sans
 * espace, hôte présent, ni identifiant ni mot de passe, ni fragment ; analysée comme une URL
 * (st_url.h). Vrai et *norm (forme normalisée) ; sinon faux et *err (texte français). */
[[nodiscard]] bool st_ant_adresse_valide(const char *s, size_t n, ge_ds *norm, ge_ds *err);
/* Lecture du texte de antennes.toml : clés inconnues, types et adresse refusés (faux, *err). */
[[nodiscard]] bool st_ant_reglages_texte_lire(const char *t, size_t n, st_ant_reglages *r, ge_ds *err);
/* Texte de antennes.toml (commenté). */
void st_ant_reglages_texte(ge_ds *d, const st_ant_reglages *r);
/* `<dir>/antennes.toml` : défauts si absent (vrai) ; faux et défauts s'il est illisible. */
[[nodiscard]] bool st_ant_reglages_lire(const char *dir, st_ant_reglages *r, ge_ds *err);
[[nodiscard]] bool st_ant_reglages_ecrire(const char *dir, const st_ant_reglages *r);

typedef struct st_antennes st_antennes;

/* Lit les réglages et la liste déjà téléchargée ; si le téléchargement est allumé et qu'aucune
 * liste n'est là, le lance 2 s après le démarrage. nullptr si mémoire épuisée. */
[[nodiscard]] st_antennes *st_antennes_new(struct event_base *base, const char *dir);
/* Libère ; un téléchargement en cours est abandonné (son résultat est ignoré). */
void st_antennes_free(st_antennes *a);
/* `GET /api/antennes` : réglages, source, fichier (édition, version, empreinte, taille, date,
 * adresse, nombre de noms) ou null, téléchargement en cours, dernière erreur. */
[[nodiscard]] sj *st_antennes_vue(const st_antennes *a);
/* `GET /api/antennes/liste` : {"antennes": {nom: [n, e, h] ou null}} ; nullptr si aucune liste. */
[[nodiscard]] sj *st_antennes_liste(const st_antennes *a);
/* `POST /api/antennes/reglages` : objet {telechargement?: bool, adresse?: texte,
 * adresse_defaut?: true}. Enregistre antennes.toml, note le changement au journal des états ;
 * lance le téléchargement s'il vient d'être allumé et qu'aucune liste n'est là. Faux et *err si
 * refusé (rien n'est changé). */
[[nodiscard]] bool st_antennes_appliquer(st_antennes *a, const sj *patch, ge_ds *err);
typedef enum { ST_ANT_LANCE = 0, ST_ANT_ETEINT, ST_ANT_EN_COURS, ST_ANT_ECHEC } st_ant_lancer;
/* `POST /api/antennes/mettre-a-jour` : lance un téléchargement. */
[[nodiscard]] st_ant_lancer st_antennes_lancer(st_antennes *a);
/* Traite un fichier reçu (exposé pour les essais et le fuzz) : contrôle, empreinte, liste ;
 * enregistre antennes-igs.json si `ecrire`. Vrai si accepté ; sinon *err. `adresse` : adresse
 * finale (après redirections), dont l'édition est tirée si l'en-tête n'en nomme pas. */
[[nodiscard]] bool st_antennes_traiter(st_antennes *a, const char *adresse, const uint8_t *p, size_t n, bool ecrire,
                                       ge_ds *err);
/* Relit antennes-igs.json (texte) : vrai si reconnu (exposé pour les essais et le fuzz). */
[[nodiscard]] bool st_antennes_etat_lire_texte(st_antennes *a, const char *t, size_t n);

#endif
