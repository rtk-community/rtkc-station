/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/rinex.rs, parties synchrones (lot A, tranche 1) : noms IGS longs,
 * marqueur, jours, tampon RTCM d'une période sur disque (`open_spool`, `finish_spool`),
 * relecture en deux passes (types d'observation et canaux, puis écriture au fil de l'eau ; même
 * empreinte SHA-256 exigée), publication RINEX 3.04/3.05/4.02 (Hatanaka, gzip) par les
 * écrivains `ge_*` de gnss-engine, `write_period` en mémoire, fichiers d'une période, journal
 * des envois, reprise des tampons laissés (`recovery_start`, `recovery_inventory_after`,
 * `publish_closed`, `recover_one`) et fenêtre d'amorçage (`EpochFrames`).
 * Écarts voulus avec le Rust, dans la relecture (contrôles : station-rinex/tests/c_contenu.c ; aucun
 * cas des corpus ni des bancs ne les montre) : dates GLONASS d'un tampon journalier suivies d'une
 * époque à l'autre (veille reconnue en tête d'un flux GLONASS seul, que la tâche n'y met plus ;
 * éphémérides 1020 vieilles de plusieurs heures), pertes de verrouillage marquées (LLI), canaux GLONASS déjà connus de la tâche, ou
 * appris plus loin dans le tampon, donnés au décodeur.
 * Tranche 2 (st_rinex_run.h) : envoi rclone (`push_files`), rapports d'état, boucle `run`.
 *
 * Codes : 0 ; -1 erreur (texte dans err, `{:#}` d'anyhow) ; -2 mémoire épuisée ; -3 erreur
 * système (`std::io::Error`, texte « … (os error N) » ou message dans err). */
#ifndef ST_RINEX_H
#define ST_RINEX_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_stream.h"
#include "station/st_config.h"
#include "station/st_json.h"

typedef struct {
    const char *dir;
    double version;
    st_rinex_period period;
    double interval_s;
    uint32_t keep_days;
    bool gzip, hatanaka;
    const char *push;                  /* nullptr : aucun envoi */
    const char *marker;
    const st_station_rewrite *station; /* nullptr : aucune */
    bool voisine; /* propre au C : `station` est celle d'une base voisine, prise en secours */
    unsigned part;                     /* partie de la période (propre au C, voir plus bas) ; 0 ou 1 : première */
    /* Propre au C : `octets` de plus dans `dir`, sans toucher à la réserve du disque (st_place_peut) ? Demandé avant chaque
     * fichier publié, avec sa taille prévue (st_rinex_taille_prevue), puis pendant son écriture. Faux : l'écriture est
     * remise, rien n'est publié et le tampon reste. nullptr : jamais refusé. */
    bool (*place)(void *arg, uint64_t octets);
    void *place_arg;
    /* Propre au C : les jours sur lesquels la tâche travaille viennent de changer (st_rinex_task_busy_days). nullable ;
     * même `place_arg`. */
    void (*jours)(void *arg);
} st_rinex_settings;
/* Texte de l'erreur quand `place` refuse. */
/* Taille prévue du fichier d'observations d'un tampon de `len` octets : 5 fois en texte, 1,5 avec gzip, 2 en Hatanaka,
 * 0,5 avec les deux (mesuré : 3,85, 1 et 0,32), divisée par le pas. */
uint64_t st_rinex_taille_prevue(const st_rinex_settings *c, uint64_t len);
#define ST_RINEX_SANS_PLACE "place insuffisante : fichier remis à plus tard, mesures gardées"

/* ---- Parties d'une période (écart voulu avec le Rust) --------------------------------------- *
 * Le Rust n'a qu'un tampon et qu'un fichier par période : il remplace le fichier déjà publié, ne
 * publie rien si le numéro de station change en route, et réécrit tout le fichier avec la dernière
 * antenne déclarée. Ici une période peut avoir plusieurs parties, chacune avec son tampon
 * (« .spool-<début>-<n>.rtcm ») et ses fichiers (« …_01H-<n>_… ») à partir de la deuxième ; la première
 * garde les noms du Rust. Une partie commence :
 *   - quand un fichier du même nom est déjà publié et que son tampon n'est plus là ;
 *   - quand le numéro de station du flux change ;
 *   - quand l'antenne déclarée (type, numéro de série, hauteur) change ;
 *   - quand la chaîne passe à une base voisine en secours, ou en revient (`voisine`).
 * L'antenne d'un tampon est gardée à côté (« .spool-….meta », JSON, seulement si une antenne est
 * déclarée) : la partie close est publiée avec elle. Une antenne déclarée pour la première fois ne coupe
 * rien : elle complète la partie ouverte, qui la garde à partir de là. La déclaration d'une base voisine,
 * position comprise, est toujours gardée avec le tampon, même vide, et toujours reprise. */
#define ST_RINEX_PARTS_MAX 999u

/* `marker_from(id)`. */
void st_marker_from(ge_ds *d, const char *id, size_t n);
/* `file_names(marker, start, period, interval_s)`. */
void st_rinex_file_names(const char *marker, int64_t start, st_rinex_period period, double interval_s, ge_ds *obs,
                         ge_ds *nav);
void st_rinex_obs_file_name(const st_rinex_settings *c, int64_t start, ge_ds *out);
/* `day_of(start)` : « AAAAMMJJ » (format chrono, année signée hors 0..=9999). */
void st_rinex_day_of(int64_t start, ge_ds *out);
void st_rinex_spool_path(const st_rinex_settings *c, int64_t start, ge_ds *out);
int64_t st_rinex_period_start(ge_epoch t, st_rinex_period period);
bool st_rinex_keep(const st_rinex_settings *c, const ge_epoch_obs *e, const ge_epoch *last);
/* `expected_period_files` / `published_period_files` (2 chemins au plus) / `period_files`
 * (fichiers ordinaires existants). */
void st_rinex_published_files(const st_rinex_settings *c, int64_t start, bool navigation, ge_ds *day, ge_ds files[2],
                              size_t *n);
void st_rinex_period_files(const st_rinex_settings *c, int64_t start, ge_ds *day, ge_ds files[2], size_t *n);
/* `recovery_start(name, day, now, period)`. */
bool st_rinex_recovery_start(const char *name, const char *day, int64_t now, st_rinex_period period, int64_t *out);

typedef struct {
    uint64_t bytes;
    bool navigation;
    bool retained; /* tampon gardé pour un envoi (Linux, `push`) */
    bool empty;    /* propre au C : tampon vide, aucune époque à garder (pas, période), ou partie 2 et suivantes
                    * sans aucune trame de mesures ; rien n'est publié */
} st_rinex_published;

/* `write_period_spool(cfg, spool, start, live)`. */
[[nodiscard]] int st_rinex_write_period_spool(const st_rinex_settings *c, const char *spool, int64_t start,
                                              const ge_nav_store *live, uint64_t *bytes, ge_ds *err);
/* `write_period(cfg, feeder, start, epochs)` (navigation : `nav`, celle du décodeur). */
[[nodiscard]] int st_rinex_write_period(const st_rinex_settings *c, const ge_nav_store *nav, int64_t start,
                                        const ge_epoch_obs *epochs, size_t n, uint64_t *bytes, ge_ds *err);
/* `append_push_journal(dir, line)` : erreur système seulement (-3, texte de std::io::Error). */
[[nodiscard]] int st_rinex_push_journal(const char *dir, const sj *line, ge_ds *err);
/* Propre au C (écart voulu : le Rust refuse la ligne quand le journal est plein) : même ligne, mais
 * un journal arrivé à 8 Mio devient d'abord `push.jsonl.1` (l'ancien `.1` est remplacé). */
#define ST_RINEX_PUSH_JOURNAL_OLD "push.jsonl.1"
[[nodiscard]] int st_rinex_push_journal_rotate(const char *dir, const sj *line, ge_ds *err);
/* Propre au C : fichiers du jour `day` (dossier ouvert `parent`) jamais arrivés au dépôt. Le tampon
 * d'une période n'est effacé qu'après son envoi réussi : tout tampon non vide encore là compte, même
 * publié sous un ancien nom de station, avec un autre découpage, ou jamais publié. Rend leur nombre, et
 * dans `names` (« a, b ») le fichier publié sous les réglages actuels, à défaut le nom du tampon. */
size_t st_rinex_day_unsent(const st_rinex_settings *c, int parent, const char *day, ge_ds *names);

typedef struct {
    int directory; /* descripteur du dossier du jour (partagé : compte de références) */
    int *refs;
    char *name;
    int64_t start;
    unsigned part;
} st_rinex_candidate;
void st_rinex_candidates_free(st_rinex_candidate *v, size_t n);
/* `recovery_inventory_after(cfg, now, entries, candidates, after)` : candidats triés. */
[[nodiscard]] int st_rinex_inventory(const st_rinex_settings *c, int64_t now, size_t entries, size_t candidates,
                                     int64_t after, st_rinex_candidate **out, size_t *n, bool *partial, ge_ds *err);
/* `recover_one(cfg, candidate)` (le candidat reste à libérer). */
[[nodiscard]] int st_rinex_recover_one(const st_rinex_settings *c, const st_rinex_candidate *cand,
                                       st_rinex_published *out, ge_ds *err);

/* Tampon retenu pour l'envoi (`PublishedPeriod::retained`, Linux) : descripteurs du fichier et
 * de son dossier, nom et taille publiée. file = -1 : aucun. */
typedef struct {
    int file, dir;
    char *name;
    uint64_t len;
} st_rinex_held;
void st_rinex_held_free(st_rinex_held *h);
/* `recover_one` avec le tampon retenu (si `push`) dans *held (initialisé à {-1, -1}). */
[[nodiscard]] int st_rinex_recover_one_held(const st_rinex_settings *c, const st_rinex_candidate *cand,
                                            st_rinex_published *out, st_rinex_held *held, ge_ds *err);
/* `write_closed_bg` (partie bloquante) : tampon fermé `fd` (repris et fermé), publié depuis le
 * dossier du jour avec la navigation `nav` ; *held comme ci-dessus. */
[[nodiscard]] int st_rinex_write_closed(const st_rinex_settings *c, int fd, int64_t start, const ge_nav_store *nav,
                                        st_rinex_published *out, st_rinex_held *held, ge_ds *err);

/* ---- Durées de la clôture d'une période (propre au C, sans équivalent Rust) ---------------- *
 * Étapes chronométrées sur une horloge monotone : `reprise` (inventaire de la passe de reprise),
 * `snapshot` (tampon fermé, dossier du jour, identité du tampon vérifiée), `ecriture` (relecture
 * du tampon, RINEX écrit et compressé), `publication` (fichiers temporaires créés, fsync,
 * renommage, seconde vérification du tampon), `envoi` (rclone), `nettoyage` (tampon effacé).
 * Les autres valeurs ne sont pas chronométrées : elles nomment l'étape d'une erreur (`occupee` :
 * clôture refusée, publication précédente encore en cours ; `tampon` : ouverture ou écriture du
 * tampon de la période ouverte). */
typedef enum {
    ST_RXP_REPRISE,
    ST_RXP_SNAPSHOT,
    ST_RXP_ECRITURE,
    ST_RXP_PUBLICATION,
    ST_RXP_ENVOI,
    ST_RXP_NETTOYAGE,
    ST_RXP_TIMED, /* nombre d'étapes chronométrées */
    ST_RXP_OCCUPEE = ST_RXP_TIMED,
    ST_RXP_TAMPON,
    ST_RXP_COUNT,
    ST_RXP_NONE = -1
} st_rinex_phase;
/* Nom de l'étape (« snapshot »…), nullptr hors de l'énumération. */
const char *st_rinex_phase_name(int phase);
/* Horloge monotone injectable (ns) ; appelée depuis la boucle et depuis le fil de publication. */
typedef int64_t (*st_rinex_mono)(void *arg);
int64_t st_rinex_mono_default(void *arg);
typedef struct {
    st_rinex_mono mono; /* nullptr : CLOCK_MONOTONIC */
    void *mono_arg;
    int64_t t0, mark, extra_ns; /* extra_ns : durée comptée avant t0 (inventaire d'une reprise) */
    int cur;                    /* étape en cours (ST_RXP_NONE : aucune) */
    int64_t ns[ST_RXP_TIMED];
    bool seen[ST_RXP_TIMED];
    bool stopped;
    int64_t total_ns;
} st_rinex_timing;
/* Départ du chronomètre, dans l'étape `phase`. */
void st_rinex_timing_start(st_rinex_timing *t, st_rinex_mono mono, void *arg, int phase);
/* Ferme l'étape en cours et ouvre `phase` (sans effet si t est nullptr ou arrêté). */
void st_rinex_timing_enter(st_rinex_timing *t, int phase);
/* Ferme l'étape en cours (qui reste l'étape d'une éventuelle erreur) ; total en ns. */
int64_t st_rinex_timing_stop(st_rinex_timing *t);
/* `recover_one_held` et `write_closed` chronométrés (tm peut être nullptr : mêmes effets). */
[[nodiscard]] int st_rinex_recover_one_held_timed(const st_rinex_settings *c, const st_rinex_candidate *cand,
                                                  st_rinex_published *out, st_rinex_held *held, st_rinex_timing *tm,
                                                  ge_ds *err);
[[nodiscard]] int st_rinex_write_closed_timed(const st_rinex_settings *c, int fd, int64_t start,
                                              const ge_nav_store *nav, st_rinex_published *out, st_rinex_held *held,
                                              st_rinex_timing *tm, ge_ds *err);

/* `open_spool(cfg, start, frames)` : descripteur (ajout) du tampon, trames écrites. */
[[nodiscard]] int st_rinex_open_spool(const st_rinex_settings *c, int64_t start, const ge_sv *frames, size_t n,
                                      int *fd, ge_ds *err);
/* Tampon où écrire la période `start`, pour un flux de numéro `id` (nullptr : pas encore connu).
 * from = 1 : le dernier tampon laissé est repris s'il a ce numéro et l'antenne déclarée ; sinon, et
 * toujours si from > 1, première partie libre à partir de `from`. *part : partie choisie. */
[[nodiscard]] int st_rinex_open_part(const st_rinex_settings *c, int64_t start, const uint16_t *id, unsigned from,
                                     const ge_sv *frames, size_t n, int *fd, unsigned *part, ge_ds *err);
/* Même antenne : type, numéro de série, hauteur (au dixième de millimètre du RINEX) ; nullptr : aucune. */
bool st_rinex_same_antenna(const st_station_rewrite *a, const st_station_rewrite *b);
/* Changement qui coupe la période : une antenne était déclarée, et ce n'est plus la même. */
bool st_rinex_antenna_changed(const st_station_rewrite *was, const st_station_rewrite *now);
/* Même antenne, même récepteur et même position. */
bool st_rinex_same_station(const st_station_rewrite *a, const st_station_rewrite *b);
/* Antenne, récepteur et position en JSON (contenu du « .meta »), et leur relecture dans *m, à rendre par
 * st_rinex_antenna_free. `voisine` : déclaration d'une base voisine prise en secours. Faux : mémoire, ou
 * texte illisible (*m vide). */
[[nodiscard]] bool st_rinex_antenna_text(const st_station_rewrite *s, bool voisine, ge_ds *d);
[[nodiscard]] bool st_rinex_antenna_parse(const char *b, size_t n, st_station_rewrite *m, bool *voisine);
void st_rinex_antenna_free(st_station_rewrite *m);
/* Format chrono "%Y%m%d" accepté par `NaiveDate::parse_from_str` : 8 chiffres, date valide. */
bool st_ymd8_valid(const char *s, size_t n);
/* `nom` est-il un fichier que la Station écrit dans le dossier du jour `day` (« AAAAMMJJ ») ? RTCM brut, RINEX de la
 * station `marker` daté de ce jour, tampon et son antenne, mesures d'heure inconnue, temporaire. Dans le doute : faux. */
bool st_rinex_day_file_ours(const char *nom, const char *day, const char *marker);
/* Écrit l'antenne déclarée de `c` à côté du tampon de la partie c->part. */
void st_rinex_antenna_note(const st_rinex_settings *c, int64_t start);
/* Efface le tampon `name` du dossier `dirfd` et son fichier d'antenne : 0 ou -errno. */
[[nodiscard]] int st_rinex_spool_unlink(int dirfd, const char *name);
/* `finish_spool(writer, healthy)` : 0, ou -3 (« tampon ayant subi une erreur d'ecriture
 * conserve ») ; le descripteur reste à fermer. */
[[nodiscard]] int st_rinex_finish_spool(int fd, bool healthy, ge_ds *err);

/* `EpochFrames` : fenêtre d'amorçage bornée. */
typedef struct {
    ge_sv *frames; /* copies possédées */
    size_t n, cap;
    size_t bytes;
    bool valid;
    size_t max_bytes, max_frames;
} st_epoch_frames;
void st_epoch_frames_new(st_epoch_frames *f, size_t max_bytes, size_t max_frames);
void st_epoch_frames_free(st_epoch_frames *f);
/* `push(frame)` : vrai au premier dépassement ; -2 (mémoire) dans *oom. */
bool st_epoch_frames_push(st_epoch_frames *f, const void *p, size_t n, bool *oom);
/* `rotate()` : vrai et *out (trames possédées, à libérer par st_epoch_frames_free) si la
 * fenêtre était valide. */
bool st_epoch_frames_rotate(st_epoch_frames *f, st_epoch_frames *out);

#endif
