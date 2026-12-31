/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/*
 * Règle N : un levé absolu est accepté, à confirmer ou refusé. PROPRE AU HUB C ET À LA STATION.
 * Seule fonction de décision du hub, de la Station et de l'épreuve de mesure. Les règles et leurs seuils sont
 * décrits dans docs/hub-c/adoption-leve.md.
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
#define MH_LEVE_PART_CALCULEE 0.95	/* N4 : part des époques présentes qui ont une solution */
#define MH_LEVE_PAS_MAX_S 60.0		/* N4 : pas du calcul au-delà duquel la cadence de la base ne convient pas */
#define MH_LEVE_HEURE_S 0.5		/* écart admis entre l'heure d'une époque et celle de son pas */
#define MH_LEVE_N_GPS 5			/* N6 : satellites GPS à deux fréquences */
#define MH_LEVE_PART_GPS 0.95
#define MH_LEVE_PART_GPS_REFUS 0.80
#define MH_LEVE_N_GALILEO 4		/* N7 : satellites Galileo à deux bandes ayant un biais de phase */
#define MH_LEVE_PART_GALILEO 0.80
/* N1 : satellites écartés du calcul, faute d'antenne dans la table. PROVISOIRE : jusqu'à trois, des satellites lancés depuis
 * la table (Galileo par deux, GPS un par un) ; au-delà, la table est trop vieille ou incomplète. Seul endroit à changer. */
#define MH_LEVE_ECARTES_MAX 3
#define MH_LEVE_AUTONOME_M 10.0		/* N13 */
/* N9, seuil c : à régler par l'épreuve entre 1 et 2 cm en plan, 2 et 3 cm en hauteur.
 * PROVISOIRE : l'épreuve n'a pas encore eu lieu, c'est la borne basse, la plus sévère. Seul endroit à changer. */
#define MH_LEVE_C_PLAN_M 0.01
#define MH_LEVE_C_HAUT_M 0.02
#define MH_LEVE_C_PLAN_MAX_M 0.02
#define MH_LEVE_C_HAUT_MAX_M 0.03
/* N9, fin des mesures : les MH_LEVE_FIN_H dernières heures calculées seules, contre la position retenue ; en plan comme en
 * hauteur. PROVISOIRE : choisi sur des ciels fabriqués, plus calmes que le vrai (docs/hub-c/adoption-leve.md), à régler sur
 * des jours de réglage. Seul endroit à changer. */
#define MH_LEVE_FIN_H 4.0
#define MH_LEVE_FIN_M 0.02
/* Hub : distance entre le levé et ce que le hub sait de la base (référence actuelle, dernière 1005).
 * À confirmer au-delà de 10 m : la distance de N13, plus que l'erreur d'une position grossière posée par le récepteur seul.
 * Refus au-delà de 50 km, et seulement si TOUT ce que le hub sait est aussi loin : une position d'appairage arrondie au
 * centième de degré est fausse de 1 km au plus, au dixième de 10 km ; au-delà, le levé n'est pas celui de cette base. */
#define MH_LEVE_LOIN_M 10.0
#define MH_LEVE_TRES_LOIN_M 50000.0
/* Produits : trou admis entre deux époques, et aux bords d'une journée (le plus long pas des centres, 15 min, plus une
 * époque de mesures). */
#define MH_LEVE_PRODUIT_PAS_S 930.0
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

/* Hub : la base au moment de l'adoption. `connue` faux (Station, épreuve) : la question n'est pas posée, aucun effet. */
typedef struct {
	bool connue, archivee;
	bool repere;		    /* point « marker » : le repère au sol, calculé avec la hauteur d'antenne du levé */
	bool antenne_autre;	    /* autre modèle que celui du levé */
	bool hauteur_changee;
	double hauteur_leve_m, hauteur_base_m; /* NaN : non déclarée */
	const char *deplacee_le;    /* date de la dernière déclaration d'antenne déplacée ou remplacée après le début du levé */
	bool remplacee;
	double reference_m, annoncee_m; /* distance à la référence et à la dernière 1005 ; NaN : inconnue */
} mh_leve_base;

/*
 * Ce que juge la règle N. À partir de mh_leve_mesures_vides : un champ laissé tel quel est inconnu (nombre NaN,
 * réponse MH_LEVE_INCONNU). Une valeur inconnue, négative ou absurde compte comme la pire valeur possible, sauf là
 * où la règle demande seulement une confirmation : N7, N9, N10 et N13.
 */
typedef struct {
	const char *antenne; /* N1 : nom et radôme déclarés ; nullptr ou vide : rien de déclaré */
	mh_leve_reponse antenne_dans_table;
	mh_leve_reponse satellites_dans_table; /* N1 : la table a l'antenne d'un satellite employé au moins */
	double satellites_ecartes;	       /* N1 : ceux qu'elle n'a pas, écartés du calcul */
	mh_leve_reponse changement, reglage_differe, antenne_confirmee;	  /* N2 */
	mh_leve_jours jour, jour_orbites, jour_horloges, jour_biais;	  /* N3 */
	mh_leve_famille famille_orbites, famille_horloges, famille_biais; /* N3 */
	double epoques;							  /* pour information */
	double duree_h, trou_h, part_5gps;				  /* N4, N5, N6 */
	double duree_calcul_h, trou_calcul_h, part_calculee;		  /* N4, N5 : les mêmes, dans le calcul retenu */
	double pas_calcul_s; /* N4 : pas moyen des solutions ; NaN : irrégulier ou inconnu, sans effet */
	double part_4gal, ecart_plan_m, ecart_haut_m;			  /* N7 */
	double part_4gal_calcul; /* N7 : part des époques calculées où GPS + Galileo a employé MH_LEVE_N_GALILEO Galileo */
	mh_leve_reponse moyenne_retenue;				  /* N8 */
	double moyenne_plan_m, moyenne_haut_m;
	double moities_plan_m, moities_haut_m, c_plan_m, c_haut_m;	  /* N9 */
	double fin_plan_m, fin_haut_m;					  /* N9 : dernières heures seules contre position retenue */
	double sigma_plan_m, sigma_haut_m;				  /* N10 */
	mh_leve_reponse radome_exact, etalonnage_l1, etalonnage_l2;	  /* N11 */
	mh_leve_reponse voisine;					  /* N12 */
	mh_leve_reponse autonome;	/* N13 : MH_LEVE_SANS_OBJET, ou autre valeur sans effet */
	double autonome_plan_m;
	double fixees, total; /* époques fixées : affichées, jamais jugées */
	/* Hub : levé d'une version qui ne mesurait pas N2 à N6 ni N9. Avec antenne_dans_table à MH_LEVE_SANS_OBJET, il ne
	 * dit rien non plus de l'antenne. */
	bool ancien;
	/* Levé dont les « mesures_n » ne disent rien du calcul lui-même (version de passage) : le reste est jugé, et il est à
	 * confirmer comme un ancien levé. */
	bool ancien_calcul;
	mh_leve_base base;
} mh_leve_mesures;

mh_leve_mesures mh_leve_mesures_vides(void);
/* Seuil c employé : celui de *m, à défaut le provisoire ; hors de ses bornes, la borne la plus sévère. */
void mh_leve_seuil_c(const mh_leve_mesures *m, double *plan, double *haut);
/* Durée (N4) et plus grand trou (N5) jugés : le pire des mesures et du calcul ; NaN si l'un des deux est inconnu. */
double mh_leve_duree(const mh_leve_mesures *m);
double mh_leve_trou(const mh_leve_mesures *m);
mh_leve_decision mh_leve_controler(const mh_leve_mesures *m);

/* ---- Mesures ------------------------------------------------------------------------------------------------- */

/* Époques présentes, une par pas depuis `debut` ; une époque compte à moins de MH_LEVE_HEURE_S du pas, comme dans `post`. */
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
/* Le produit va-t-il de `a` à `b` (secondes depuis 1970) sans trou de plus de MH_LEVE_PRODUIT_PAS_S ? *jusqu_a : la fin de
 * ce qu'il couvre depuis `a`. */
NODISCARD bool mh_leve_produit_couvre(mh_leve_genre genre, const char *texte, size_t n, double a, double b, double *jusqu_a);
/* Ajoute un jour ; au-delà de MH_LEVE_JOURS_MAX, la liste ne peut plus être égale à une autre. */
void mh_leve_jours_ajouter(mh_leve_jours *l, int32_t jour);
/* « 2026-348,2026-349 », ou « inconnu » ; et sa lecture (faux : illisible). */
void mh_leve_jours_ecrire(const mh_leve_jours *l, char *out, size_t cap);
NODISCARD bool mh_leve_jours_lire(const char *s, mh_leve_jours *l);
const char *mh_leve_famille_nom(mh_leve_famille f);

/* N1 et N11 : l'étalonnage que le calcul emploie pour cette antenne, repli sans radôme compris. */
void mh_leve_antenne_mesurer(const ge_antex *atx, const char *antenne, mh_leve_mesures *m);
/* Satellites GPS et Galileo qui ont orbite ET horloge, mais pas d'antenne dans la table à l'instant t :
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
/* N7 : `pas_galileo` est « galileo_steps » du calcul GPS + Galileo, `pas_couverts` « steps » du calcul retenu (NaN : inconnu). */
void mh_leve_galileo_bilan(double pas_galileo, double pas_couverts, mh_leve_mesures *m);
/* N9 : `fin` est le calcul des dernières heures seules, `retenu` le calcul retenu, avec les mêmes satellites. */
void mh_leve_fin_ecart(const mh_leve_position *retenu, const mh_leve_position *fin, mh_leve_mesures *m);
/* N4 et N5 dans le calcul retenu : `pas_couverts` et `intervalle_s` sont « steps » et « longest_gap_s » de `post` (NaN :
 * inconnu), `pas_s` le pas compté (0 : 30 s), `epoques` les époques présentes dans les mesures. */
void mh_leve_calcul_bilan(double pas_couverts, double intervalle_s, double pas_s, double epoques, mh_leve_mesures *m);
void mh_leve_ecarts(const mh_leve_position *ge, const mh_leve_position *g, bool gps_seul, const mh_leve_position *moitie1,
		    const mh_leve_position *moitie2, mh_leve_mesures *m);

#endif
