/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/*
 * Levé absolu d'une base, parties communes au hub et à la Station (port de crates/hub/src/survey.rs) : jours
 * couverts, familles de produits IGS/CODE, décompression, deux PPP statiques (GPS + Galileo, GPS seul) par la
 * commande `post`, et résultat en ITRF2020 et ETRF2000 (ARP, repère, centre de phase L1). Ni base de données,
 * ni réseau, ni processus : téléchargement, recherche des produits et lancement restent dans survey.c.
 *
 * Les instants sont ceux d'horodate : secondes depuis 1970 et nanosecondes (0 à 999 999 999).
 */
#ifndef MH_LEVE_CALCUL_H
#define MH_LEVE_CALCUL_H

#include <jansson.h>
#include <stddef.h>
#include <stdint.h>

#include "buf.h"
#include "compat.h"
#include "leve_controle.h"

typedef struct {
	int64_t secs;
	int32_t nanos;
} mh_hdate;

/* Jour civil UTC : année, jour de l'année, semaine GPS de son minuit. */
typedef struct {
	int32_t year;
	uint32_t doy;
	int64_t week;
} mh_survey_day;

/* Dossier des levés (`SURVEY_DIR`, sinon /var/lib/hub/surveys) : chaîne allouée. */
NODISCARD char *mh_survey_dir(void);
/* PathBuf::join : `base` puis `name` (sans doubler le séparateur) ; chaîne allouée. */
NODISCARD char *mh_path_join(const char *base, const char *name);
/* file_name : dernier composant d'un chemin, ou nullptr (« / », « .. »). */
const char *mh_path_file_name(const char *p);
/* create_dir_all : 0, ou -1 et le message d'io::Error. */
NODISCARD int mh_mkdir_all(const char *path, char *err, size_t el);
/* Jour de l'instant `t` (Day::of). */
mh_survey_day mh_survey_day_of(mh_hdate t);
/* days(a, b) : jours UTC de [a, b] ; tableau alloué (*n jours), nullptr si mémoire épuisée. */
NODISCARD mh_survey_day *mh_survey_days(mh_hdate a, mh_hdate b, size_t *n);
/* Day::fill : {yyyy}, {ddd}, {wwww} remplacés ; ajouté à `out`. */
void mh_survey_fill(const mh_survey_day *d, const char *tpl, mh_buf *out);

/* Famille de produits d'un centre d'analyse (modèles d'URL). */
typedef struct {
	const char *name, *kind;
	const char *const *orbit;
	size_t n_orbit;
	const char *const *clock;
	size_t n_clock;
	const char *const *bias;
	size_t n_bias;
} mh_survey_family;

/* Les familles du Rust (FAMILIES), dans l'ordre. */
const mh_survey_family *mh_survey_families(size_t *n);

typedef struct {
	char **v;
	size_t n, cap;
} mh_paths;

/* Produits trouvés (Products) : chemins alloués. `family` et `kind` sont statiques (ou dans
 * `own`, pour les familles d'un essai). */
typedef struct {
	const char *family, *kind;
	mh_paths sp3, clk, bia;
} mh_survey_products;

void mh_survey_products_free(mh_survey_products *p);
NODISCARD int mh_paths_push(mh_paths *p, const char *s);
void mh_paths_free(mh_paths *p);

/* MultiGzDecoder::new(corps).read_to_end (flate2) : 0 et le contenu ajouté à `out`, ou -1 et le
 * message d'io::Error de flate2 (`*e`, statique). */
NODISCARD int mh_survey_gunzip(const uint8_t *p, size_t n, mh_buf *out, const char **e);
/* SurveyInput. */
typedef struct {
	const char *tag;
	const char *const *source;
	size_t n_source;
	mh_hdate starts_at, ends_at;
	const char *antenna; /* nullptr : None */
	bool has_arp_height;
	double arp_height_m;
	/* Règle N (leve_controle.h) : mesurer aussi ce qu'elle juge, avec les deux moitiés de la session. Le reste de la
	 * structure ne sert qu'à elle. `controles` faux : ni calcul de plus, ni « mesures_n » dans le résultat. */
	bool controles;
	mh_leve_reponse antenne_confirmee; /* N2 : l'antenne déclarée était déjà en place pendant les mesures */
	mh_leve_reponse voisine;	   /* N12 */
	mh_leve_reponse autonome;	   /* N13 : MH_LEVE_SANS_OBJET, ou MH_LEVE_OUI si autonome_ecef est connue */
	double autonome_ecef[3];
} mh_survey_input;

/* Pas moyen (s) des solutions d'un calcul (`epochs` de « post »), lacunes ignorées. Faux : moins de trois solutions, ou
 * cadence irrégulière. */
NODISCARD bool mh_survey_step(const json_t *epochs, double *step);
/* assemble(sum, j, p) : résultat, ou nullptr (None). */
NODISCARD json_t *mh_survey_assemble(const json_t *sum, const mh_survey_input *j, const mh_survey_products *p);
/* Exécute la commande argv[0], « post » ou « mesures » : argv[argc] est nullptr. 0 : calcul fait ; 1 : calcul en
 * échec, dernière ligne de ses erreurs (« Error: … ») ajoutée à `raison` ; -1 : lancement impossible, message
 * dans `err`. Le hub lance un programme à part (mh_survey_post_programme, survey.h), qui n'hérite de rien. */
typedef int mh_survey_post_fn(void *ctx, int argc, char *const argv[], mh_buf *raison, char *err, size_t el);
/* La même chose dans le processus appelant (ctx : nullptr). */
NODISCARD int mh_survey_post_direct(void *ctx, int argc, char *const argv[], mh_buf *raison, char *err, size_t el);
/* compute(inp, p) : 0, *result et *primary (à libérer), ou -1 et le message. Champs propres au C dans *result, en plus de ceux du
 * Rust : check_retained_enu, check_retained_minus_last_enu et mesures_n (mh_survey_sans_propres les retire). */
NODISCARD int mh_survey_compute(mh_survey_post_fn *post, void *ctx, const mh_survey_input *inp,
				const mh_survey_products *p, json_t **result, json_t **primary, char *err, size_t el);
void mh_survey_sans_propres(json_t *result);
/* antex_files() : chemins (PPP_ANTEX d'abord, puis les autres .atx de son dossier, triés). */
NODISCARD int mh_survey_antex_files(mh_paths *out);
/* Display de f64 (Rust), pour --arp-height. */
void mh_survey_f64_display(double v, mh_buf *out);
/* Display de Horodate : « 2026-11-25 12:34:56.123 UTC ». */
void mh_hdate_display(mh_hdate t, mh_buf *out);
/* (b - a).whole_minutes() as f64 / 60.0. */
double mh_survey_hours(mh_hdate a, mh_hdate b);

/* ---- Règle N : lecture des fichiers d'un levé ---- */

typedef struct {
	const char *const *obs; /* RINEX 3, ou un seul flux RTCM */
	size_t n_obs;
	const char *rtcm;
	bool has_near;
	ge_epoch near;
	const mh_paths *sp3, *clk, *bia, *atx;
	const char *antenne;	/* déclarée ; nullptr : aucune */
	bool has_debut;		/* faux : la première époque lue */
	ge_epoch debut;
	double pas_s;		/* 0 : 30 s */
	int64_t max;		/* nombre de pas de la session */
} mh_leve_entrees;
/* Remplit N1 à N6, N11 et la part de Galileo de *m, à partir des seuls fichiers d'entrée : aucun calcul de position.
 * 0, ou -1 et le message. */
NODISCARD int mh_leve_mesurer(const mh_leve_entrees *e, mh_leve_mesures *m, char *err, size_t el);
/* Commande `mesures` de mh-ppp : les options de `post` qu'elle connaît, --pas et --json ; écrit {"measures": …}. */
NODISCARD int mh_leve_mesures_commande(int argc, char **argv, char *err, size_t el);
/* Position d'un calcul d'après son résumé (« summary » de `post`). */
mh_leve_position mh_leve_position_lire(const json_t *resume);

#endif
