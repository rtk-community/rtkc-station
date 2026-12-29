/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/*
 * Règle N : un levé absolu est accepté, à confirmer ou refusé. PROPRE AU HUB C ET À LA STATION.
 * Seule fonction de décision du hub, de la Station et du script de jugement de l'épreuve. Les règles et leurs
 * seuils viennent de docs/reel/protocole-leve-absolu.md (§ 6.2 et § 12) : un seuil se change là-bas d'abord.
 *
 * Trois parties, sans base de données, réseau, fichier ni horloge :
 *   mesures   ce qui se lit dans les fichiers d'entrée (N1 à N6, N11, part de Galileo pour N7) ;
 *   écarts    entre les positions calculées (N7 à N10, N13) ;
 *   décision  mh_leve_controler.
 */
#ifndef MH_LEVE_CONTROLE_H
#define MH_LEVE_CONTROLE_H

#include <stddef.h>
#include <stdint.h>

#include "compat.h"
#include "leve_adoption.h"

#include "gnss_engine/ge_obs.h"
#include "gnss_engine/ge_products.h"

/* « 1 cm / 2 cm » : plan / hauteur. « 5 cm » : l'un ou l'autre. Une valeur exactement au seuil est du bon côté. */
#define MH_LEVE_PLAN_M 0.01
#define MH_LEVE_HAUT_M 0.02
#define MH_LEVE_REFUS_M 0.05
#define MH_LEVE_DUREE_H 23.0		/* N4 */
#define MH_LEVE_DUREE_REFUS_H 12.0
#define MH_LEVE_TROU_H 2.0		/* N5 */
#define MH_LEVE_N_GPS 5			/* N6 : satellites GPS à deux fréquences */
#define MH_LEVE_PART_GPS 0.95
#define MH_LEVE_PART_GPS_REFUS 0.80
#define MH_LEVE_N_GALILEO 4		/* N7 : satellites Galileo à deux bandes ayant un biais de phase */
#define MH_LEVE_PART_GALILEO 0.80
#define MH_LEVE_AUTONOME_M 10.0		/* N13 */
/* N9, seuil c : réglé par l'épreuve (protocole, § 6.3) entre 1 et 2 cm en plan, 2 et 3 cm en hauteur.
 * PROVISOIRE : l'épreuve n'a pas encore eu lieu, c'est la borne basse, la plus sévère. Seul endroit à changer. */
#define MH_LEVE_C_PLAN_M 0.01
#define MH_LEVE_C_HAUT_M 0.02
#define MH_LEVE_C_PLAN_MAX_M 0.02
#define MH_LEVE_C_HAUT_MAX_M 0.03
/* Une époque toutes les 30 s (N4 à N6). */
#define MH_LEVE_PAS_S 30.0

/* MH_LEVE_SANS_OBJET : la question ne se pose pas à celui qui demande (N12 et N13 au hub) ; aucun effet. */
typedef enum { MH_LEVE_INCONNU, MH_LEVE_NON, MH_LEVE_OUI, MH_LEVE_SANS_OBJET } mh_leve_reponse;
typedef enum { MH_LEVE_FAMILLE_INCONNUE, MH_LEVE_RAPIDE, MH_LEVE_FINAL, MH_LEVE_MELANGE } mh_leve_famille;

/* Jours (année × 1000 + jour de l'année), croissants et sans doublon. Aucun : date inconnue. */
#define MH_LEVE_JOURS_MAX 12
typedef struct {
	size_t n;
	int32_t j[MH_LEVE_JOURS_MAX];
	bool sans_objet; /* aucun fichier de ce genre n'a servi */
} mh_leve_jours;

/*
 * Ce que juge la règle N. À partir de mh_leve_mesures_vides : un champ laissé tel quel est inconnu (nombre NaN,
 * réponse MH_LEVE_INCONNU). Une valeur inconnue, négative ou absurde compte comme la pire valeur possible, sauf là
 * où le protocole demande seulement une confirmation : N7, N9, N10 et N13.
 */
typedef struct {
	const char *antenne; /* N1 : nom et radôme déclarés ; nullptr ou vide : rien de déclaré */
	mh_leve_reponse antenne_dans_table;
	mh_leve_reponse satellites_dans_table; /* N1 : la table a l'antenne d'un satellite employé au moins */
	double satellites_ecartes;	       /* pour information : ceux qu'elle n'a pas (contrat, P4) */
	mh_leve_reponse changement, reglage_differe, antenne_confirmee;	  /* N2 */
	mh_leve_jours jour, jour_orbites, jour_horloges, jour_biais;	  /* N3 */
	mh_leve_famille famille_orbites, famille_horloges, famille_biais; /* N3 */
	double epoques;							  /* pour information */
	double duree_h, trou_h, part_5gps;				  /* N4, N5, N6 */
	double part_4gal, ecart_plan_m, ecart_haut_m;			  /* N7 */
	mh_leve_reponse moyenne_retenue;				  /* N8 */
	double moyenne_plan_m, moyenne_haut_m;
	double moities_plan_m, moities_haut_m, c_plan_m, c_haut_m;	  /* N9 */
	double sigma_plan_m, sigma_haut_m;				  /* N10 */
	mh_leve_reponse radome_exact, etalonnage_l1, etalonnage_l2;	  /* N11 */
	mh_leve_reponse voisine;					  /* N12 */
	mh_leve_reponse autonome;	/* N13 : MH_LEVE_SANS_OBJET, ou autre valeur sans effet */
	double autonome_plan_m;
	double fixees, total; /* époques fixées : affichées, jamais jugées */
	/* Hub : levé d'une version qui ne mesurait pas N2 à N6 ni N9. Avec antenne_dans_table à MH_LEVE_SANS_OBJET, il ne
	 * dit rien non plus de l'antenne. */
	bool ancien;
} mh_leve_mesures;

mh_leve_mesures mh_leve_mesures_vides(void);
mh_leve_decision mh_leve_controler(const mh_leve_mesures *m);

/* ---- Mesures ------------------------------------------------------------------------------------------------- */

/* Époques présentes, une par pas depuis `debut` ; une époque compte à moins d'une demi-seconde du pas. */
typedef struct {
	int64_t rang;
	size_t ordre;
	bool gps, galileo;
} mh_leve_rang;
typedef struct {
	ge_epoch debut;
	double pas_s;
	int64_t max;		   /* nombre de pas de la session ; au-delà, rien n'est compté */
	const ge_bias_file *biais; /* nullptr : aucun biais de phase */
	mh_leve_rang *v;
	size_t n, cap, vues;
} mh_leve_compte;

/* Une époque de mesures : 0, ou -1 si la mémoire manque. La dernière d'un même pas compte. */
NODISCARD int mh_leve_compter(mh_leve_compte *c, const ge_epoch_obs *e);
/* Durée, trou (sans les bords) et parts dans *m ; aucune époque : durée et parts nulles. */
void mh_leve_compte_bilan(mh_leve_compte *c, mh_leve_mesures *m);
void mh_leve_compte_free(mh_leve_compte *c);

/* Matériel annoncé (N2) : première valeur vue de chaque champ, et si l'une d'elles a changé ensuite. */
enum { MH_LEVE_CH_ANTENNE, MH_LEVE_CH_RECEPTEUR, MH_LEVE_CH_HAUTEUR, MH_LEVE_CH_STATION, MH_LEVE_CH_NUMERO, MH_LEVE_CH_1008,
       MH_LEVE_CH_1006, MH_LEVE_N_CH };
typedef struct {
	bool vu[MH_LEVE_N_CH];
	char v[MH_LEVE_N_CH][132];
	char antenne[64]; /* nom et radôme annoncés, espaces simples ; vide : rien d'annoncé */
	bool change;
	size_t fichiers;
} mh_leve_materiel;
/* Fichier RINEX 3, à la suite des précédents : en-tête, et lignes d'en-tête placées entre les époques. */
void mh_leve_materiel_rinex(mh_leve_materiel *m, const char *texte, size_t n);
/* Flux RTCM : 1006, 1007, 1008 et 1033. 0, ou -1 si la mémoire manque. */
NODISCARD int mh_leve_materiel_rtcm(mh_leve_materiel *m, const uint8_t *octets, size_t n);
/* Le nom et le radôme déclarés sont-ils ceux annoncés ? Espaces simples des deux côtés. */
bool mh_leve_meme_antenne(const char *a, const char *b);

/* Jours et famille lus DANS un produit (N3), ajoutés à ceux déjà lus. La dernière date à 0 h appartient au jour qui
 * finit : CODE ferme ses orbites et ses biais à 0 h du lendemain, compris. Une date illisible : jours inconnus. */
typedef enum { MH_LEVE_SP3, MH_LEVE_CLK, MH_LEVE_BIA } mh_leve_genre;
typedef struct {
	bool lu, illisible;
	mh_leve_jours jours;
	mh_leve_famille famille;
} mh_leve_produit;
void mh_leve_produit_lire(mh_leve_produit *p, mh_leve_genre genre, const char *texte, size_t n);
/* *jours et *famille : aucun fichier lu, « sans objet ». */
void mh_leve_produit_bilan(const mh_leve_produit *p, mh_leve_jours *jours, mh_leve_famille *famille);
/* Ajoute un jour ; au-delà de MH_LEVE_JOURS_MAX, la liste ne peut plus être égale à une autre. */
void mh_leve_jours_ajouter(mh_leve_jours *l, int32_t jour);
/* « 2026-348,2026-349 », ou « inconnu » ; et sa lecture (faux : illisible). */
void mh_leve_jours_ecrire(const mh_leve_jours *l, char *out, size_t cap);
NODISCARD bool mh_leve_jours_lire(const char *s, mh_leve_jours *l);
const char *mh_leve_famille_nom(mh_leve_famille f);

/* N1 et N11 : l'étalonnage que le calcul emploie pour cette antenne, repli sans radôme compris. */
void mh_leve_antenne_mesurer(const ge_antex *atx, const char *antenne, mh_leve_mesures *m);
/* Satellites GPS et Galileo qui ont orbite ET horloge, mais pas d'antenne dans la table à l'instant t (contrat, P4) :
 * nombre, et les `cap` premiers dans `out`. `clk` nullptr : horloges des orbites. */
size_t mh_leve_satellites_sans_antenne(const ge_sp3 *sp3, const ge_clock_file *clk, const ge_antex *atx, ge_epoch t,
				       gc_sat *out, size_t cap);

/* ---- Écarts entre positions ---------------------------------------------------------------------------------- */

typedef struct {
	bool solution;	      /* une dernière solution existe */
	double derniere[3];   /* ECEF, m */
	bool moyenne;	      /* une moyenne des solutions fixées existe */
	double fixee[3];
	double solutions, fixees;
} mh_leve_position;
/* La position qu'un calcul retient : la moyenne si la moitié au moins des solutions sont fixées, sinon la dernière.
 * Faux : aucune. */
bool mh_leve_position_retenue(const mh_leve_position *p, double pos[3], bool *moyenne);
/* a - b (ECEF) vu en b : distance à plat et hauteur sans signe. */
void mh_leve_ecart(const double a[3], const double b[3], double *plan, double *haut);
/* N7 à N9. `gps_seul` : le calcul retenu est GPS seul (`g`), sinon GPS + Galileo (`ge`) ; `moitie1` et `moitie2` sont
 * les demi-journées du calcul retenu. Un calcul absent (nullptr ou sans solution) : écart inconnu, jamais nul. */
void mh_leve_ecarts(const mh_leve_position *ge, const mh_leve_position *g, bool gps_seul, const mh_leve_position *moitie1,
		    const mh_leve_position *moitie2, mh_leve_mesures *m);

#endif
