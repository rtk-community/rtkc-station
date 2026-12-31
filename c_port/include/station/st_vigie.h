/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Données de la maquette Vigie, propres à la Station C (sans équivalent Rust, décision du
 * propriétaire du 13/12/2026 : « on construit tout », en C23 seulement).
 *
 * - Réglages propres au C : fichier `vigie.json` du dossier de la configuration, jamais
 *   `station.toml` (le Rust le lit avec `deny_unknown_fields` : une clé de plus l'empêcherait de
 *   redémarrer après un retour arrière). Les réglages ajoutés depuis la 1.0.0-rc.2 vont dans
 *   `vigie-ajouts.json`, à côté : cette version refuse tout `vigie.json` qui porte une clé
 *   qu'elle ne connaît pas. Lus par `GET /api/vigie/settings`, changés par
 *   `POST /api/vigie/settings` (mot de passe de la Station), chaque changement noté au journal
 *   des états.
 * - Historiques gardés 182 jours : dossier `historiques/` du dossier de la configuration, un
 *   fichier JSONL par série, un objet par ligne avec `t` (ms Unix). Les lignes s'écrivent par lots
 *   (un seau de 5 minutes complet à la fois, jamais toutes les secondes) ; purge à 182 jours au
 *   démarrage puis une fois par jour ; taille bornée par fichier (ST_HISTO_MAX_BYTES). Un seau
 *   n'est écrit que s'il est complet (au moins ST_VIGIE_MIN_SAMPLES relevés) : les 5 premières
 *   minutes après un démarrage ne sont pas gardées.
 * - Aucune donnée nouvelle dans les réponses comparées au Rust : routes nouvelles seulement. */
#ifndef ST_VIGIE_H
#define ST_VIGIE_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_config.h"
#include "station/st_hub_run.h"
#include "station/st_json.h"
#include "station/st_place.h"
#include "station/st_rover_gga.h"
#include "station/st_state.h"

/* ---- Fichiers d'historique (JSONL borné) ----------------------------------------------------- */
#define ST_HISTO_DIR "historiques"
#define ST_HISTO_KEEP_DAYS 182
#define ST_HISTO_KEEP_MS ((int64_t)ST_HISTO_KEEP_DAYS * 86400000)
#define ST_HISTO_MAX_BYTES ((size_t)16 << 20)

/* Ajoute `n` octets (lignes complètes, chacune finie par '\n') à `<dir>/historiques/<name>` ; le
 * dossier est créé au besoin (0755). Liens refusés (dossier et fichier). Au-delà de `max_bytes`
 * après l'ajout, le fichier est réduit (lignes les plus anciennes ôtées jusqu'aux trois quarts). */
[[nodiscard]] bool st_histo_append(const char *dir, const char *name, const char *lines, size_t n, size_t max_bytes);
/* Réécrit le fichier sans les lignes dont `t` < now - keep_ms (ni les lignes illisibles), puis le
 * réduit aux trois quarts de `max_bytes` s'il les dépasse ; *removed : lignes ôtées (facultatif).
 * Fichier absent : vrai, rien à faire. */
[[nodiscard]] bool st_histo_purge(const char *dir, const char *name, int64_t now_ms, int64_t keep_ms, size_t max_bytes,
                                  size_t *removed);
/* Purge de tous les fichiers `*.jsonl` de `<dir>/historiques`. */
void st_histo_purge_all(const char *dir, int64_t now_ms);
/* Même purge avec les durées données (historiques, journal des accès), en millisecondes. */
void st_histo_purge_all_keep(const char *dir, int64_t now_ms, int64_t keep_ms, int64_t access_keep_ms);
/* Efface tous les historiques (fichiers puis dossier) ; vrai si plus rien ne reste. */
[[nodiscard]] bool st_histo_erase(const char *dir);
/* Même effacement en gardant le fichier `keep` (nullptr : aucun) ; le dossier reste s'il le garde. */
[[nodiscard]] bool st_histo_erase_except(const char *dir, const char *keep);
/* Lignes de `t` ≥ since_ms (tableau JSON possédé, dans l'ordre du fichier) ; `keep` (facultatif)
 * filtre chaque ligne. Fichier absent : tableau vide. nullptr : mémoire épuisée. */
typedef bool (*st_histo_keep_fn)(const sj *line, void *arg);
/* Relevés de cinq minutes de chaque chaîne (« dernières 24 heures »). */
#define ST_VIGIE_24H "dernieres-24h.jsonl"
[[nodiscard]] sj *st_histo_read(const char *dir, const char *name, int64_t since_ms, st_histo_keep_fn keep, void *arg);

/* ---- Réglages propres au C (`vigie.json`) ---------------------------------------------------- */
#define ST_VIGIE_FILE "vigie.json"
/* Réglages ajoutés depuis la 1.0.0-rc.2, et clés inconnues trouvées dans l'un ou l'autre fichier. */
#define ST_VIGIE_AJOUTS "vigie-ajouts.json"

#define ST_VIGIE_CODE_MAX 9
#define ST_VIGIE_ID_MAX 63
#define ST_VIGIE_LABEL_MAX 40
#define ST_VIGIE_LABELS_MAX 8
#define ST_VIGIE_PLACE_MAX 64
/* Nombre maximal de récepteurs du mode pro (AGENTS.md § 1) : donné à la page, pas imposé ici (la
 * configuration reste celle que le Rust accepte). */
#define ST_VIGIE_MAX_RECEIVERS 4
/* Longueur maximale d'une version annoncée par le hub (contrat 17), gardée avec l'accord. */
#define ST_VIGIE_MAJ_VERSION_MAX 63
/* Âge maximal des données d'une sortie réseau ou série (constat N1 ; bornes de ST_CHAINES_MAX_AGE_*). */
#define ST_VIGIE_AGE_MAX_DEFAUT 10
#define ST_VIGIE_AGE_MAX_MIN 2
#define ST_VIGIE_AGE_MAX_MAX 600
/* Durée de conservation des journaux : 0 (sans limite) ou de 7 à 3650 jours. */
#define ST_VIGIE_JOURNAUX_MIN 7
#define ST_VIGIE_JOURNAUX_MAX 3650

typedef struct {
    bool historiques; /* historiques 182 jours (vrai par défaut : rien de personnel) */
    bool journal_acces; /* journal des accès à la page avec l'adresse IP (faux par défaut : donnée
                         * personnelle ; 30 jours au plus ; le désactiver l'efface) */
    char code[ST_VIGIE_CODE_MAX + 1]; /* code court (vide : premier point de montage) */
    struct {
        char id[ST_VIGIE_ID_MAX + 1];
        char label[ST_VIGIE_LABEL_MAX + 1];
    } labels[ST_VIGIE_LABELS_MAX]; /* libellé lisible de chaque récepteur (chaîne) */
    size_t n_labels;
    struct { char instance[512]; int64_t seq; } read_hub[16];
    size_t n_read_hub;
    /* Propre à la page Réglages (groupe reglages) : commune et pays de la station (texte libre,
     * 64 octets au plus, vide par défaut) ; durée de conservation des historiques et du journal
     * des accès, en jours (1 à ST_HISTO_KEEP_DAYS, défaut ST_HISTO_KEEP_DAYS ; le journal des
     * accès garde au plus ST_VIGIE_ACCESS_KEEP_DAYS). */
    char commune[ST_VIGIE_PLACE_MAX + 1];
    char pays[ST_VIGIE_PLACE_MAX + 1];
    uint32_t duree_jours;
    /* Groupe « systeme » (suites) : préférences des mises à jour proposées par le hub et durée de
     * conservation des journaux de la Station. Écart voulu au Rust (nouveauté du C désactivée par
     * défaut, REGLES.md § 7) : par défaut aucune offre du hub ne s'installe sans l'accord de
     * l'administrateur ; l'installation automatique est un choix (« correctifs » ou « toutes »).
     * Journaux bornés en taille seulement. */
    bool update_check_daily;
    char maj_canal[8];  /* "" (aucun choix : ce que le hub propose), "stable" ou "essai" */
    char maj_auto[12];  /* "jamais" (défaut : l'offre attend l'accord), "correctifs" ou "toutes" */
    int maj_creneau;    /* minute locale du créneau de nuit (60, 180, 300) ; -1 : fenêtre du hub */
    int64_t maj_accord_id;    /* accord donné à cette offre du hub (update_id) ; 0 : aucun */
    char maj_accord_version[ST_VIGIE_MAJ_VERSION_MAX + 1];
    int maj_accord_minute;    /* -1 : installer dès que possible ; sinon minute locale programmée */
    uint32_t journaux_jours;  /* durée de conservation des journaux (jours) ; 0 : sans limite de durée */
    /* Récepteurs expérimentaux (propre au C, faux par défaut ; REGLES.md § 7) : reconnaissance du
     * module Quectel LG290P (st_rx_exp.h), montrée par `GET /api/vigie` (clé `experimental` de
     * chaque chaîne, présente seulement si le réglage est activé). Lecture seule : aucune commande
     * n'est envoyée au récepteur. */
    bool recepteurs_experimentaux;
    /* Âge maximal, en secondes, des données d'une sortie réseau (source NTRIP, serveur TCP, caster
     * local ; propre au C, correction du constat N1, active par défaut à 10 s) : au-delà, les
     * trames sont écartées et une connexion qui reste en retard est coupée puis reprise. Vaut aussi
     * pour une sortie série (trames écartées, port jamais refermé).
     * ST_VIGIE_AGE_MAX_MIN à ST_VIGIE_AGE_MAX_MAX ; pris en compte tout de suite. */
    uint32_t age_max_s;
    /* Place des enregistrements (st_place.h) : que faire quand leur disque est presque plein (« pause » ou
     * « effacer »), et le remplissage, en %, à partir duquel « effacer » agit (ST_PLACE_SEUIL_MIN à
     * ST_PLACE_SEUIL_MAX). Gardés dans `vigie-ajouts.json`, seulement si quelqu'un les a changés. */
    st_place_choix enregistrements_plein;
    bool enregistrements_plein_choisi; /* choix fait par quelqu'un, même si c'est celui d'origine */
    uint32_t enregistrements_max_pct;
    /* Date (ms) du dernier changement des deux, reprise d'un fichier de réglages comprise ; 0 : jamais.
     * L'avertissement avant effacement ne vaut que pour cette date. Écrite avec eux, jamais montrée ni exportée. */
    uint64_t enregistrements_choisi_ms;
} st_vigie_settings;

/* Libellé de la chaîne (emprunté), nullptr si aucun. */
const char *st_vigie_label(const st_vigie_settings *s, const char *chain);

void st_vigie_settings_default(st_vigie_settings *s);
/* Lecture de `<dir>/vigie.json` et de `<dir>/vigie-ajouts.json` : défauts pour un fichier absent. Une clé
 * inconnue ou une valeur refusée est ignorée et notée dans *err, les autres réglages sont gardés. Faux
 * si `vigie.json` lui-même est illisible : `s` porte alors les ajouts lisibles et, pour le reste, les
 * défauts. */
[[nodiscard]] bool st_vigie_settings_load(const char *dir, st_vigie_settings *s, ge_ds *err);
/* Applique un objet JSON partiel (`{"historiques": false}`) : faux et *err (clé inconnue, type) ;
 * rien n'est changé dans ce cas. */
[[nodiscard]] bool st_vigie_settings_patch(st_vigie_settings *s, const sj *patch, ge_ds *err);
[[nodiscard]] sj *st_vigie_settings_json(const st_vigie_settings *s);
/* Ce qui s'écrit, dans les fichiers de la Station ou dans un fichier gardé ailleurs : sans la place des
 * enregistrements si personne n'y a touché. Au retour d'un fichier gardé ailleurs, st_vigie_place_origine
 * d'abord : une valeur absente est celle d'origine. */
[[nodiscard]] sj *st_vigie_settings_export(const st_vigie_settings *s);
void st_vigie_place_origine(st_vigie_settings *s);
/* Choix ou seuil posé maintenant : nouvelle date, jamais une date déjà donnée. */
void st_vigie_place_dater(st_vigie_settings *s, int64_t now_ms);
/* Écriture atomique de chaque fichier (fichier temporaire puis renommage, 0644). `vigie.json` ne reçoit que
 * les clés que la 1.0.0-rc.2 sait lire ; les autres, et les clés inconnues déjà sur le disque, vont dans
 * `vigie-ajouts.json`. Un fichier en place illisible, même en partie, est d'abord gardé sous
 * `…-mis-de-cote-<date>.json` ; si c'est impossible, rien n'est écrit et la réponse est faux. */
[[nodiscard]] bool st_vigie_settings_save(const char *dir, const st_vigie_settings *s);

/* ---- Collecteur ------------------------------------------------------------------------------- */
#define ST_VIGIE_STEP_MS 10000
#define ST_VIGIE_BUCKET_MS 300000
#define ST_VIGIE_MIN_SAMPLES 25

typedef struct st_vigie st_vigie;

[[nodiscard]] st_vigie *st_vigie_new(const char *dir);
/* Écrit ce qui est complet, puis libère. */
void st_vigie_free(st_vigie *v);
const st_vigie_settings *st_vigie_get_settings(const st_vigie *v);
/* Place des enregistrements en vigueur, pour st_place_passe. */
st_place_reglage st_vigie_place(const st_vigie *v);
bool st_vigie_place_temporaire(const st_vigie *v);
/* Change les réglages (patch JSON) ; enregistre `vigie.json`, note le changement au journal des
 * états, efface les historiques quand `historiques` passe à faux. Faux et *err si refusé. */
[[nodiscard]] bool st_vigie_apply(st_vigie *v, const sj *patch, int64_t now_ms, ge_ds *err);

/* Relevé de 10 s : état du contrôle de position (`GET /api/pilier`, emprunté, peut être nullptr),
 * statuts des chaînes, temps de réponse du hub depuis le relevé précédent (`st_hub_rtt_take` ;
 * nullptr : aucune liaison). Écrit les seaux de 5 min terminés, purge une fois par jour. */
void st_vigie_sample(st_vigie *v, int64_t now_ms, const sj *pilier, const st_pipeline_status *ps, size_t n,
                     const st_hub_rtt *hub);

/* L'heure murale a sauté de `saut_ms` depuis le relevé précédent (st_horloge_saut ; C seulement) :
 * les instants gardés pour mesurer une coupure (dernier relevé reçu de chaque chaîne) sont décalés
 * d'autant, la durée d'une coupure reste celle de l'horloge monotone et le saut n'est pas compté
 * comme coupure dans la disponibilité. */
void st_vigie_clock_step(st_vigie *v, int64_t saut_ms);

/* `GET /api/pilier/history?chain=&hours=` : séries de l'écart de position, `hours` borné à
 * [1, 182 × 24]. `chain` nullptr : toutes les chaînes. Deux précisions selon `src` de chaque point :
 * « pilier » = contrôle de position (millimètre) ; « spp » = calcul autonome (mètre), qui ne montre
 * jamais un mouvement de l'antenne. */
[[nodiscard]] sj *st_vigie_pilier_history(const st_vigie *v, const char *chain, uint64_t hours, int64_t now_ms);

/* `GET /api/hub/history?hours=` : temps de réponse moyen et maximal du hub par 5 min, échanges sans
 * réponse ; `rtt_ms` (moyenne des 10 derniers échanges, `recent_ms` donné, négatif : aucun),
 * `usual_ms` (médiane des moyennes des 7 derniers jours). */
[[nodiscard]] sj *st_vigie_hub_history(const st_vigie *v, uint64_t hours, int64_t now_ms, double recent_ms);
/* `GET /api/flux/disponibilite?days=30` : disponibilité par chaîne sur `days` jours UTC (1 à 182,
 * jour en cours compris, en mémoire), une ligne par chaîne et par jour dans
 * `historiques/disponibilite.jsonl` (écrite à minuit UTC et à l'arrêt, au moins une heure de
 * relevés ; plusieurs lignes d'un jour se fusionnent, l'arrêt entre deux compte comme coupure).
 * Critère de fluxhist : une chaîne est disponible pendant un pas si son entrée a reçu des octets ;
 * coupure : plus de 40 s sans réception. */
[[nodiscard]] sj *st_vigie_dispo(const st_vigie *v, uint64_t days, int64_t now_ms);
/* `GET /api/flux/constellations?chain=&hours=24` : C/N0 moyen par constellation (G, R, E, C, J, I,
 * S…) par 5 min : à chaque relevé, meilleur signal de chaque satellite au-dessus de 15°, moyenne
 * par constellation ; `sats` : nombre moyen de satellites comptés. */
[[nodiscard]] sj *st_vigie_constellations(const st_vigie *v, const char *chain, uint64_t hours, int64_t now_ms);
/* `GET /api/vigie/24h?chain=` : dernières 24 heures par 5 min (`historiques/dernieres-24h.jsonl`) :
 * `up_pct` (part des relevés où l'entrée a reçu des octets, critère de la disponibilité), `out_bps`
 * (octets envoyés par seconde, toutes sorties), `sats` (satellites suivis, nombre moyen), `cn0`
 * (signal moyen : meilleur C/N0 de chaque satellite, moyenne). `chain` nullptr : toutes. */
[[nodiscard]] sj *st_vigie_24h(const st_vigie *v, const char *chain, int64_t now_ms);
/* `GET /api/flux/skymap?chain=&hours=24` (mémoire, 1 à 24 h) ou `&days=N` (1 à 182, un résumé par
 * jour dans `historiques/ciel.jsonl` + le jour en cours) : C/N0 moyen par case de 10° × 10°
 * (`az`, `el` : bord inférieur de la case), meilleur signal de chaque satellite à chaque relevé.
 * `days` = 0 : par heures. `chain` nullptr : toutes les chaînes. */
[[nodiscard]] sj *st_vigie_skymap(const st_vigie *v, const char *chain, uint64_t hours, uint64_t days, int64_t now_ms);
/* Numéro de série du boîtier (`/proc/device-tree/serial-number` sur Raspberry Pi) : caractères
 * visibles seulement ; nullptr si absent. */
[[nodiscard]] char *st_vigie_read_serial(const char *path);
/* `GET /api/vigie` : code court (réglage, sinon premier point de montage), nombre de récepteurs et
 * maximum, libellé, point de montage et matériel annoncé (1033) de chaque chaîne, numéro de série.
 * Le serveur ajoute `place` : état du disque des enregistrements au dernier passage (st_place.h). */
[[nodiscard]] sj *st_vigie_identity(const st_vigie *v, const st_config *cfg, const st_pipeline_status *ps, size_t np,
                                    const char *serial);

/* Envois RINEX : lecture de `push.jsonl` (une ligne par fichier envoyé, écrite par
 * st_rinex_push_journal_rotate) de chaque sortie rinex, complétée par la fin du journal précédent
 * (`push.jsonl.1`) quand il est court. Seule la fin de chaque fichier est lue (au plus
 * ST_VIGIE_PUSH_TAIL octets) ; `recent` donne au plus `limit` envois, les plus récents d'abord. */
#define ST_VIGIE_PUSH_TAIL (512 * 1024)
#define ST_VIGIE_PUSH_LIMIT 500
/* Résumé d'un morceau de journal (`cut` : la première ligne peut être coupée). */
[[nodiscard]] sj *st_vigie_push_parse(const char *buf, size_t n, bool cut, size_t limit);
/* `GET /api/records/push` : `outputs[]` {`pipeline`, `index`, `push`, `journal`, `report`}. */
[[nodiscard]] sj *st_vigie_push_report(const st_config *cfg, const char *base, size_t limit);

/* Sauvegardes : lecture de `backups.jsonl` (dossier d'état, écrit par la sauvegarde automatique),
 * fin du fichier seulement ; `backups[]` les plus récentes d'abord (au plus `limit`, champs de
 * l'état de la sauvegarde seulement). */
[[nodiscard]] sj *st_vigie_backup_parse(const char *buf, size_t n, bool cut, size_t limit);
/* `GET /api/backup` : réglage (`configured`, `every_h`, `keep`, `local`, `remote`), `running`,
 * `journal`, `report`. */
[[nodiscard]] sj *st_vigie_backup_report(const st_config *cfg, const char *state_dir, bool busy, size_t limit);

/* `POST /api/records/purge` (« Faire de la place ») : supprime les dossiers de jour (AAAAMMJJ) des
 * sorties file et rinex antérieurs à aujourd'hui (UTC) moins `older_than_days` - 1, soit les jours
 * entièrement plus vieux que `older_than_days` jours ; le jour en cours n'est jamais touché ; liens
 * ignorés. `deleted[]` {`pipeline`, `index`, `day`, `bytes`, `error`}, `bytes`, `before_day`. */
[[nodiscard]] sj *st_vigie_records_purge(const st_config *cfg, const char *base, uint64_t older_than_days,
                                         int64_t now_ms, uint64_t *freed_total, ge_ds *err);

/* Journal des accès à la page (réglage `journal_acces`, désactivé par défaut) : une ligne par
 * adresse IP et par heure dans `historiques/acces.jsonl`, écrite quand l'heure est finie, gardée
 * 30 jours. Le désactiver l'efface ; désactiver `historiques` n'y touche pas (chaque réglage
 * n'efface que ses propres données). */
#define ST_VIGIE_ACCESS_FILE "acces.jsonl"
#define ST_VIGIE_ACCESS_KEEP_DAYS 30
#define ST_VIGIE_ACCESS_KEEP_MS (30LL * 86400000LL)
#define ST_VIGIE_ACCESS_MEM 256
/* Une requête de `ip` (`session` : connectée ; `relayed` : passée par un relais). Rien si le
 * réglage est désactivé. */
void st_vigie_access_note(st_vigie *v, const char *ip, bool session, bool relayed, int64_t now_ms);
/* Pages Diagnostics : mot de passe accepté (connexion ouverte) ou refusé depuis `ip`,
 * compté dans l'entrée de l'heure ; rien si le réglage est désactivé. */
void st_vigie_access_login(st_vigie *v, const char *ip, bool accepted, int64_t now_ms);
/* `GET /api/vigie/access?days=30` (mot de passe) : `enabled`, `days`, `keep_days`, `dropped`,
 * `entries[]` {`t` (heure), `ip`, `first_ms`, `last_ms`, `requests`, `session`, `relayed`, `logins`,
 * `refused`} ; `logins` et `refused` manquent dans les lignes écrites avant leur ajout (16/12/2026). */
[[nodiscard]] sj *st_vigie_access(const st_vigie *v, uint64_t days, int64_t now_ms);

/* ---- Groupe « flux » (pages Flux) ------------------------------------------------------------ */
/* `GET /api/flux/compteurs` : par chaîne, compteurs en mémoire depuis le démarrage (`since_ms`), par
 * seau de 5 min sur 24 heures : `lost_24h` (trames abîmées reçues du récepteur, `crc_errors` des
 * entrées, plus trames non envoyées à un client trop lent, `lagged_frames` des sorties) et
 * `bytes_today` (octets envoyés par les sorties de diffusion, toutes sauf `file` et `rinex`, depuis
 * `day_start_ms`, minuit à l'heure de l'appareil, donné par l'appelant). Indépendant du réglage
 * `historiques` : rien n'est écrit sur le disque. */
[[nodiscard]] sj *st_vigie_flux_counters(const st_vigie *v, int64_t now_ms, int64_t day_start_ms);
/* `GET /api/flux/coupures?days=30` : coupures de chaque chaîne sur `days` jours UTC (1 à 182), les
 * plus récentes d'abord, au plus 500 (`total` : toutes) : `cause` `reception` (l'entrée n'a rien
 * reçu pendant plus de 40 s, critère de la disponibilité) ou `station` (aucun relevé de la Station
 * entre deux plages : programme arrêté, ou plage de moins d'une heure non gardée) ; `ongoing` : en
 * cours. D'après `historiques/disponibilite.jsonl` et le jour en cours ; vide si les historiques
 * sont désactivés (`enabled` faux). */
[[nodiscard]] sj *st_vigie_outages(const st_vigie *v, uint64_t days, int64_t now_ms);

/* ---- Vigie, groupe « état » (pages État › Liaisons et État › Position) ------------------------ */
/* Rover servi par un caster local (st_chaines_rovers), avec la position de la base de sa chaîne
 * (déclarée) si elle est connue. */
typedef struct {
    const char *pipeline, *mountpoint, *peer;
    int64_t since_ms;
    const char *gga; /* dernière phrase GGA du rover, nullptr : aucune */
    size_t gga_n;
    int64_t gga_ms;
    bool wrote_obs; /* au moins une observation écrite sur cette connexion */
    uint64_t obs_age_ms;
    bool has_base;
    double base_lat, base_lon;
} st_vigie_rover_in;
/* `GET /api/vigie/rovers`, une ligne : `chain`, `mountpoint`, `id` (masqué : hachage de l'adresse
 * avec `salt`, jamais l'adresse), `since_ms`, `solution` (none, single, dgnss, fixed, float, other ;
 * null sans GGA lisible), `quality`, `dist_km` (à 0,1 km, null sans position du rover ou de la
 * base), `gga_age_s`, `differential_age_s` (champ 13, sinon null),
 * `observation_age_ms` (dernière écriture d’observation sur la connexion, sinon null).
 * Aucune position n'est rendue ni gardée. */
[[nodiscard]] sj *st_vigie_rover(const st_vigie_rover_in *r, uint64_t salt, int64_t now_ms);

/* Historique de la référence (position déclarée de chaque chaîne) : `references.jsonl` du dossier
 * de la configuration, une ligne par référence vue (`t` : premier relevé par ce programme, `chain`,
 * `llh`, `frame`, `origin`, `antenna_height_m`), au plus ST_VIGIE_REFS_KEEP lignes. La position
 * déclarée ne change qu'au redémarrage : le relevé fait 5 min après le démarrage (comme les seaux des
 * historiques) date le changement, à 5 min près. */
#define ST_VIGIE_REFS_FILE "references.jsonl"
#define ST_VIGIE_REFS_KEEP 200
#define ST_VIGIE_REFS_MAX_BYTES ((size_t)256 << 10)
/* Note les références déclarées de `view` (`GET /api/position` en précis) qui diffèrent de la
 * dernière ligne de leur chaîne ; écriture atomique. Faux si l'écriture échoue. */
[[nodiscard]] bool st_vigie_refs_note(const char *dir, const sj *view, int64_t now_ms);
/* `GET /api/vigie/references?chain=` : `entries[]` du plus récent au plus ancien, `current` (en
 * service : dernière de sa chaîne) ; `llh` seulement si `precise` (utilisateur connecté). `view`
 * (facultatif, GET /api/position en précis) : une référence déclarée pas encore relevée (moins de
 * 5 min de marche) est rendue en tête, en service, avec `t` null. */
[[nodiscard]] sj *st_vigie_refs(const char *dir, const char *chain, bool precise, const sj *view);
/* Même lecture sur un contenu donné (fuzz). */
[[nodiscard]] sj *st_vigie_refs_parse(const char *buf, size_t n, const char *chain, bool precise, const sj *view);

/* ==== Groupe « systeme » (pages Vigie Système) ==== */
/* `POST /api/records/purge` avec `"preview": true` : même choix que st_vigie_records_purge, rien
 * n'est supprimé ; chaque jour de `deleted[]` donne `bytes` et `files` (ce qui serait supprimé),
 * `bytes` le total, `preview` vrai. */
[[nodiscard]] sj *st_vigie_records_purge_preview(const st_config *cfg, const char *base, uint64_t older_than_days,
                                                 int64_t now_ms, uint64_t *bytes_total, ge_ds *err);

/* `POST /api/vigie/sauvegarde` {"why": "…"} (« Créer une sauvegarde ») : copie privée (0600) du
 * fichier de réglages à côté de lui, `<fichier>.sauvegarde-<AAAAMMJJTHHMMSSZ>-<16 hex>` (même famille
 * que les copies faites avant chaque changement : listée par /api/settings `copies`, remise par
 * `config_restore`, comparée par /api/settings/copy-diff), notée au journal des réglages. Refus 507
 * si moins de `min_free` octets restent libres (rien n'est écrit), 422 si la raison est refusée.
 * `status` : 201 (et l'objet {`name`, `size`, `at_utc`, `what`, `free_bytes`}), sinon le code
 * d'erreur et le texte dans err. */
#define ST_VIGIE_SAUVEGARDE_WHY 200
#define ST_VIGIE_SAUVEGARDE_MIN_FREE (10ULL * 1000ULL * 1000ULL)
[[nodiscard]] sj *st_vigie_sauvegarde(const char *config_path, const char *why, size_t why_n, int64_t now_ms,
                                      uint64_t min_free, int *status, ge_ds *err);

/* `GET /api/vigie/maj` : historique des mises à jour du programme (`<base>/bin/history`, écrit par
 * la mise à jour : `<id>-pending.json` installée et confirmée, `<id>-rollback.json` annulée), les
 * plus récentes d'abord (date du fichier). `entries[]` {`file`, `kind` (installed, rolled_back),
 * `archived_utc`, `readable`, `version`, `applied_at_utc`, `reason`, `origin`, `update_id`},
 * `partial`, `error`. Au plus ST_VIGIE_MAJ_SCAN noms lus, marqueurs de 64 Kio au plus. */
#define ST_VIGIE_MAJ_SCAN 4096
#define ST_VIGIE_MAJ_LIMIT 50
#define ST_VIGIE_MAJ_MARKER_MAX (64 * 1024)
[[nodiscard]] sj *st_vigie_maj_history(const char *base_dir, size_t limit);

/* ==== Groupe « systeme » (suites) : accord aux mises à jour, conservation des journaux ==== */
/* Décision pure : l'offre `update_id` (version `version`) du hub peut-elle s'installer maintenant,
 * vu les préférences et l'accord de `s`, la version en service `running` et la minute locale
 * `minute` (0 à 1439) ? Vrai si oui ; sinon faux et la raison dans *why (texte pour la page).
 * Règles : un accord « maintenant » pour cette offre passe toujours ; sans accord, le canal Stable
 * refuse une version de pré-publication (« 2.9.0-rc.1 »), « jamais » attend l'accord, « correctifs »
 * ne prend qu'une version de même majeure et mineure plus récente ; le créneau (celui de l'accord
 * programmé, sinon celui des réglages) limite l'heure de départ à [créneau, créneau + 60 min). */
[[nodiscard]] bool st_vigie_maj_decide(const st_vigie_settings *s, int64_t update_id, const char *version,
                                       const char *running, int minute, ge_ds *why);
/* Rappel de la mise à jour (st_upd_set_consent) : `arg` est le st_vigie ; minute locale lue sur
 * l'horloge. */
bool st_vigie_maj_consent(void *arg, int64_t update_id, const char *version, const char *running, ge_ds *why);
/* Créneau « HH:MM » : 01:00, 03:00 ou 05:00 → minute ; -1 sinon. */
int st_vigie_creneau_minute(const char *p, size_t n);

/* Journaux de la Station purgés selon `journaux_jours` (lignes datées `at_utc` plus vieilles que la
 * durée ; une ligne sans date lisible est gardée) : journal des états, des réglages, des conseils
 * appliqués, des corrections, du micrologiciel. Les journaux du système (journald) n'en sont pas. */
#define ST_VIGIE_JOURNAUX_N 5
extern const char *const ST_VIGIE_JOURNAUX[ST_VIGIE_JOURNAUX_N];
/* Purge des journaux de `dir` à `days` jours (0 : rien) ; *removed : lignes ôtées (facultatif).
 * Faux si un fichier n'a pas pu être réécrit. */
[[nodiscard]] bool st_vigie_journaux_purge(const char *dir, uint32_t days, int64_t now_ms, size_t *removed);
/* Réécriture d'un morceau de journal en mémoire (pour l'essai et le fuzz) : garde les lignes dont
 * `at_utc` ≥ cutoff_ms ou illisible ; rend la longueur gardée dans `out` (même tampon possible). */
size_t st_vigie_journal_filter(const char *in, size_t n, int64_t cutoff_ms, char *out, size_t *removed);
/* GET /api/records?campaign=1 : complète une liste fraîche dans le fil disque, sans écrire. */
[[nodiscard]] bool st_vigie_campagne(sj *liste, st_place *place, const char *dir, int64_t now_ms);

#endif
