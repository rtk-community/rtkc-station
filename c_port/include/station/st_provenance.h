/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Propre au C (une seule Station, AGENTS.md § 1) : un seul programme pour les deux anciennes
 * éditions. L'édition d'origine (« provenance ») n'est plus compilée dans le programme : elle se
 * lit au démarrage ; Master dès qu'une de ces traces le dit, dans cet ordre :
 *   1. `<base>/mode-transition/legacy-edition` (« station\n » ou « master\n », écrit une fois
 *      par `mode::load` de toute version Rust ou C depuis la PR #34, puis par le programme
 *      unique) ; « station » ne l'emporte pas sur les deux traces suivantes (fichier écrit avant
 *      un passage de l'édition Station à l'édition Master) ;
 *   2. le nom d'appel du programme : `rtkc-station-master` (ancien service, essai d'une
 *      mise à jour par une ancienne Master) ;
 *   3. sous systemd seulement (variable INVOCATION_ID présente) : le service en place
 *      (`/etc/systemd/system/rtkc-station.service`, ou STATION_UNIT_FILE) dont une ligne
 *      `ExecStart=` nomme `rtkc-station-master` (ancienne Master mise à jour en A/B, sans
 *      fichier de provenance) ;
 *   4. sinon : Station (mode simple par défaut).
 * La provenance ne change rien au fichier station.toml : elle donne seulement l'édition que le
 * Rust aurait eue (mode par défaut, contrôles), donc le même comportement que l'ancien programme. */
#ifndef ST_PROVENANCE_H
#define ST_PROVENANCE_H

#include <stddef.h>

#include "c_port/compat.h"

typedef enum {
    ST_PROV_FICHIER = 0, /* mode-transition/legacy-edition */
    ST_PROV_NOM,         /* nom d'appel rtkc-station-master */
    ST_PROV_SERVICE,     /* service systemd en place */
    ST_PROV_DEFAUT,      /* rien trouvé : Station */
} st_prov_source;

/* Nom de l'ancien programme Master, gardé pour la compatibilité seulement. */
#define ST_PROV_NOM_MASTER "rtkc-station-master"
/* Nouveau nom d'appel (renommage rtkc, docs/renommage-rtkc.md) : lien vers rtkc-station posé
 * par install.sh ; même programme, même provenance, aide et --version au nouveau nom. */
#define ST_PROV_NOM_RTKC "rtkc-station"
/* Service systemd lu par défaut (règle 3). */
#define ST_PROV_UNITE "/etc/systemd/system/rtkc-station.service"

/* Contenu de `legacy-edition` : 1 (master), 0 (station), -1 (autre chose : ignoré). */
int st_prov_parse_file(const char *s, size_t n);
/* Texte d'un service systemd : vrai si une ligne `ExecStart=` (espaces de tête permis, sans
 * commentaire) nomme rtkc-station-master comme mot entier de chemin. */
bool st_prov_parse_unit(const char *s, size_t n);
/* Nom d'appel (argv[0]) dont le dernier composant est rtkc-station-master. */
bool st_prov_argv0_master(const char *argv0);
/* Nom d'appel (argv[0]) dont le dernier composant est rtkc-station. */
bool st_prov_argv0_rtkc(const char *argv0);
/* Dossier de base du programme pour un chemin de configuration : STATION_BASE_DIR, sinon le
 * dossier de la configuration (comme `serve`). Chaîne possédée, nullptr si mémoire épuisée. */
char *st_prov_base_dir(const char *config_path, const char *env_base);
/* Provenance : `base` (dossier de base, peut être nul), `argv0` (peut être nul), `unit_path`
 * (nullptr : règle 3 sautée). *master reçoit le résultat. */
st_prov_source st_provenance(const char *base, const char *argv0, const char *unit_path, bool *master);
/* Provenance de l'exécutable : base calculée depuis config_path et STATION_BASE_DIR ; service lu
 * seulement si INVOCATION_ID est présent (STATION_UNIT_FILE, sinon ST_PROV_UNITE). */
st_prov_source st_provenance_env(const char *config_path, const char *argv0, bool *master);
const char *st_prov_source_text(st_prov_source s);

/* Programme unique en marche (posé une fois par l'exécutable, au démarrage ; jamais par les essais
 * de parité, qui gardent ainsi le comportement exact du Rust de chaque édition). */
void st_prov_unique_set(bool on);
bool st_prov_unique(void);
/* Mises à jour signées du programme unique : édition de manifeste acceptée par une Station de
 * cette provenance. Une Station accepte toujours son édition d'origine ; une ancienne Master
 * accepte aussi « station » (le programme unique publié sous ce nom). Le manifeste reste signé,
 * et son architecture, sa taille, son empreinte et sa version restent contrôlées. Rend l'édition
 * à employer (« station » ou « master ») pour `manifest_edition`, ou nullptr si elle n'est pas
 * acceptée (le contrôle d'origine rend alors son propre refus). */
const char *st_prov_update_edition(bool master, const char *manifest_edition, size_t n);

/* Nom affiché : « RTKC Station » pour le programme unique, quelle que soit l'origine (règle du nom
 * servi, 17/12/2026 : plus d'ancien nom du produit dans ce que sert la Station) ; le nom exact du
 * Rust de chaque édition sinon (parité : les essais de parité ne posent pas le programme unique). Le code d'édition lu par le hub (« station »/« master ») ne
 * passe pas par ici : il garde l'origine (décision D2 de docs/migration-c/inventaire-station.md). */
const char *st_prov_nom(bool master);
/* Texte d'un message : `unique` pour le programme unique (« mode pro » au lieu de « Station
 * Master »), `edition` sinon (texte exact du Rust). */
const char *st_prov_texte(const char *edition, const char *unique);

#endif
