/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/settings.rs, settings/apply.rs et settings/view.rs : changements
 * nommés demandés par la page (`Change`, lus du JSON comme serde : étiquette interne `op`, champs
 * inconnus refusés, valeurs par défaut, forme en séquence), appliqués au document TOML
 * (st_tedit) en gardant les commentaires, vérifiés (`Config::validate`), écrits avec copie
 * gardée et secrets à part (0600), journal `reglages.jsonl`, copies de station.toml (liste,
 * différences ligne à ligne), contrôles « base SSR », vue des réglages sans secret.
 * Lot A, tranche 1. */
#ifndef ST_SETTINGS_H
#define ST_SETTINGS_H

#include <stdint.h>

#include "station/st_appairage.h"
#include "station/st_config.h"
#include "station/st_files.h"
#include "station/st_keyrot.h"
#include "station/st_json.h"
#include "station/st_tedit.h"

#define ST_SETTINGS_JOURNAL "reglages.jsonl"

typedef enum {
    ST_CH_CASTER_SET,
    ST_CH_CASTER_REMOVE,
    ST_CH_RECEIVER_ADD,
    ST_CH_RECEIVER_REMOVE,
    ST_CH_STATION_NAME,
    ST_CH_POSITION_SET,
    ST_CH_LOCAL_SET,
    ST_CH_OUTPUT_ENABLE,
    ST_CH_PIPELINE_ENABLE,
    ST_CH_INPUT_BAUD,
    ST_CH_RECORDING_SET,
    ST_CH_NOTIFY_SET,
    ST_CH_NOTIFY_REMOVE,
    ST_CH_UI_PASSWORD_SET,
    ST_CH_UI_READ_PROTECT,
    ST_CH_ANTENNA_SET,
    ST_CH_OUTPUT_MOVE,
    ST_CH_SECOURS_SET,
    ST_CH_COMPLETE_SET,
    ST_CH_EXPERIMENTAL_ADD,
    ST_CH_MONITOR_SET,
    ST_CH_NEIGHBOR_ADD,
    ST_CH_ANTENNA_GROUP_SET,
    ST_CH_MODEL,
    ST_CH_HUB_SET,
    ST_CH_HUB_REMOVE,
    ST_CH_HUB_STATION_UPDATES,
    ST_CH_CONFIG_RESTORE,
    /* Propre au programme unique (refusé ailleurs, comme le Rust qui ne le connaît pas) : clé
     * `mode` de station.toml, « auto » (clé retirée), « simple » ou « pro ». */
    ST_CH_MODE_SET,
    ST_CH_UPDATE_SIGNING_KEY,
    ST_CH__N,
} st_change_op;

/* Valeur d'un champ (selon son type ; `has` pour les Option). */
typedef struct {
    bool has;
    char *s;
    uint64_t u;
    double f;
    bool b;
    double a3[3];
    uint16_t *v16;
    char **vs;
    size_t n;
    /* SetupInput */
    bool serial;
    char *device, *address;
    bool has_baud;
    uint32_t baud;
} st_fval;

#define ST_CH_MAXF 20
typedef struct {
    st_change_op op;
    st_fval f[ST_CH_MAXF];
    /* Posé par la page quand la demande n'a pas de session (Station sans mot de passe) : un mot de passe ou un
     * jeton déjà enregistré ne suit pas une adresse changée, le courriel des alertes reste le même, et une
     * Station qui a déjà des secrets n'en reçoit, n'en perd et n'en déplace aucun. */
    bool sans_session;
} st_change;
/* Rendu dans ce cas par st_settings_apply et les st_settings_rewrite… : rien n'est écrit, *err dit quoi faire. */
#define ST_SETTINGS_SESSION (-4)

/* `serde_json::from_value::<Change>` : vrai et *out (st_change_free), faux si refusé. */
[[nodiscard]] bool st_change_from_json(const sj *v, st_change *out);
void st_change_free(st_change *c);
/* Champ nommé du changement (nullptr si le variant ne l'a pas). */
const st_fval *st_change_field(const st_change *c, const char *name);

typedef struct {
    ge_ds what;
    size_t n;
    char **rel; /* chemins relatifs au dossier de station.toml */
    char **val;
} st_applied;
void st_applied_free(st_applied *a);

/* `apply(doc, change, current)` : 0 (a rempli), -1 et err, -2 mémoire, -3 hors de la tranche
 * (hub_set, notify_set, modèle ssr : analyse d'URL, à venir). */
[[nodiscard]] int st_settings_apply(st_te_doc *doc, const st_change *c, const st_config *current, st_applied *a,
                                    ge_ds *err);
/* `rewrite(path, edition, change)` : 0 (copie gardée et description), -1 et err, -2 mémoire, -3
 * hors tranche (ci-dessus, ou validation d'une section [hub]/[backup]/[notify]/[snmp]). */
[[nodiscard]] int st_settings_rewrite(const char *path, st_mode edition_mode, const st_change *c, ge_ds *backup,
                                      ge_ds *what, ge_ds *err);
/* `rewrite(path, edition, Change::HubPaired)` (liaison remise par le hub, appairage ou
 * inscription) : mêmes retours que st_settings_rewrite. */
[[nodiscard]] int st_settings_rewrite_paired(const char *path, st_mode edition_mode, const st_hub_paired *p,
                                             ge_ds *backup, ge_ds *what, ge_ds *err);
/* `rewrite(path, edition, Change::HubRotate { pipeline, expected_config, chain })`, à l'instant now. */
[[nodiscard]] int st_settings_rewrite_rotate(const char *path, st_mode edition_mode, const char *pipeline,
                                             const char *expected, const sj *chain, st_utc now, ge_ds *backup,
                                             ge_ds *what, ge_ds *err);
/* `journal` (at_utc_s < 0 : horloge) ; `read_journal` : st_read_journal(base, ST_SETTINGS_JOURNAL). */
void st_settings_journal_at(const char *base, const char *what, const char *backup, int64_t at_utc_s);
/* `copy_diff(path, name)` : 0 et les lignes (tableau JSON de paires [signe, ligne]), -1 et err. */
[[nodiscard]] int st_settings_copy_diff(const char *path, const char *name, sj **out, ge_ds *err);
/* `copies(path)` : tableau JSON (nullptr : mémoire). */
[[nodiscard]] sj *st_settings_copies(const char *path);
/* `ssr_hub_checks(cfg, b)` : tableau JSON de chaînes. */
[[nodiscard]] sj *st_settings_ssr_hub_checks(const st_config *cfg, const char *b);
/* `view(cfg, edition, base)` ; les parties qui lisent le système ou l'état partagé
 * (`setup::serial_candidates`, `hotplug::detected`, `devices::list`, `notify::status`) sont
 * données par l'appelant (tranche 2). */
[[nodiscard]] sj *st_settings_view(const st_config *cfg, st_mode edition_mode, bool master, const char *base,
                                   const sj *serial_candidates, const sj *detected, const sj *devices,
                                   const sj *notify_status);

/* `WritePermit::acquire` (faux : redémarrage en attente ou écriture en cours) ; release : refus
 * (la porte se rouvre). Une écriture réussie ne relâche pas. */
bool st_write_permit_acquire(void);
void st_write_permit_release(void);
bool st_write_permit_taken(void);
/* Propre au C (écart voulu : le Rust relance la Station même pendant l'écriture) : une seule garde
 * « écriture du firmware d'un récepteur en cours », lue par tous les chemins de relance. Elle et la
 * porte ci-dessus s'excluent : `begin` est faux si un changement ou une relance est en attente, et
 * la porte ne s'ouvre pas pendant l'écriture. Une sortie du programme demandée pendant l'écriture
 * attend sa fin (st_sd_exit, st_sd_stop) ; elle ferme la garde (`close`) : aucune autre écriture ne
 * commence avant la sortie. Boucle principale seulement. */
[[nodiscard]] bool st_firmware_begin(void);
void st_firmware_end(void);
bool st_firmware_writing(void);
void st_firmware_close(bool closed);
bool st_firmware_closed(void);

/* ---- Propre au C : page Vigie « Réglages » (groupe reglages) ---------------------------------- */
#define ST_SETTINGS_MANY_MAX 16u
/* Plusieurs changements (1 à ST_SETTINGS_MANY_MAX) appliqués dans l'ordre puis écrits en une fois
 * (une seule copie, un seul contrôle) ; mot de passe, modèle et retour à une copie refusés (ils
 * passent seuls par st_settings_rewrite). Mêmes retours que st_settings_rewrite. */
/* Changements propres à la page, sans équivalent dans /api/settings/apply :
 *   {"op":"input_set","pipeline":…,"index":0,"device":"/dev/ttyACM0"} ou {…,"address":"hôte:port"}
 *     (entrée série ou TCP du récepteur : port série gardé avec sa vitesse, ou adresse TCP) ;
 *   {"op":"station_id_set","pipeline":…,"station_id":0..4095} (identifiant de station RTCM). */
typedef enum { ST_VX_INPUT_SET = 1, ST_VX_STATION_ID_SET } st_vx_kind;
typedef struct {
    st_vx_kind kind;
    char *pipeline, *device, *address;
    size_t index;
    uint16_t station_id;
} st_settings_extra;
/* 1 : changement propre à la page lu dans *x ; 0 : autre « op » (forme de /api/settings/apply) ;
 * -1 : changement propre à la page illisible (*err). */
[[nodiscard]] int st_settings_extra_from_json(const sj *v, st_settings_extra *x, ge_ds *err);
void st_settings_extra_free(st_settings_extra *x);
/* Les changements `cs` puis les changements propres `xs`, écrits en une fois ; n + nx entre 1 et
 * ST_SETTINGS_MANY_MAX. */
[[nodiscard]] int st_settings_rewrite_many(const char *path, st_mode edition_mode, const st_change *cs, size_t n,
                                           const st_settings_extra *xs, size_t nx, ge_ds *backup, ge_ds *what,
                                           ge_ds *err);
/* Dans la boucle HTTP, la vérification d'identité des dossiers doit passer par le fil disque.
 * ST_SETTINGS_DISQUE rend une préparation à terminer dans la boucle après la lecture.
 * Annuler libère immédiatement le verrou et les secrets, même pendant la lecture. */
typedef struct st_preparation st_preparation;
#define ST_SETTINGS_DISQUE 1
[[nodiscard]] int st_settings_preparer(const char *path, st_mode mode, bool lot, const st_change *cs, size_t n,
                                       const st_settings_extra *xs, size_t nx, ge_ds *backup, ge_ds *what,
                                       ge_ds *err, st_preparation **suite);
void st_settings_examiner(st_preparation *p);
[[nodiscard]] int st_settings_terminer(st_preparation *p, const char *path, ge_ds *backup, ge_ds *what, ge_ds *err);
void st_settings_annuler(st_preparation *p);
void st_preparation_free(st_preparation *p);

/* Réglages d'usine : nom « Ma base », [api] listen gardé, première chaîne avec son premier
 * récepteur (port série ou TCP) seulement ; faux et *err sinon. */
[[nodiscard]] bool st_settings_factory_text(const st_config *cur, ge_ds *out, ge_ds *err);
[[nodiscard]] int st_settings_rewrite_factory(const char *path, st_mode edition_mode, const st_config *cur,
                                              ge_ds *backup, ge_ds *what, ge_ds *err);

/* Aides partagées : `slug`, `clean` (trim Unicode), `url_host`. */
void st_settings_slug(ge_ds *d, const char *s);

#endif
