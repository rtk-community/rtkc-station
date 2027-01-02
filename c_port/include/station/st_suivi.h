/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Suivi du calcul de position (station-position/README.md) : ce que la Station garde dans
 * <dossier>/etat.json, les passages d'une étape à l'autre et l'heure des essais. Toutes les fonctions de
 * passage sont pures : elles changent la structure, jamais le disque ni l'heure. L'appelant enregistre
 * (st_suivi_ecrire) avant d'agir. */
#ifndef ST_SUIVI_H
#define ST_SUIVI_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_calcul.h"
#include "station/st_json.h"
#include "station/st_produits.h"

#define ST_SUIVI_ETAT "etat.json"
#define ST_SUIVI_ILLISIBLE "etat.illisible.json"
#define ST_SUIVI_MESURES "mesures.rnx.gz"
#define ST_SUIVI_MAX ((size_t)64 << 10)          /* etat.json */
#define ST_SUIVI_RESULTAT_MAX ((size_t)20 << 10) /* chacun des deux résultats, pour que l'état tienne */

typedef enum {
    ST_ETAPE_INACTIF = 0,
    ST_ETAPE_ATTENTE_FICHIER,
    ST_ETAPE_ATTENTE_PRODUITS,
    ST_ETAPE_TELECHARGEMENT,
    ST_ETAPE_CALCUL,
    ST_ETAPE_CONTROLE, /* contrôle par un moteur extérieur ; jamais atteinte pour l'instant */
    ST_ETAPE_PRET,
    ST_ETAPE_REFUSE,
    ST_ETAPE_ECHEC,
    ST_ETAPE_N
} st_suivi_etape;

typedef enum { ST_CTRL_ABSENT = 0, ST_CTRL_EN_COURS, ST_CTRL_ACCORD, ST_CTRL_ECART, ST_CTRL_ECHEC, ST_CTRL_N } st_suivi_ctrl;
#define ST_CTRL_PLAT_M 0.01 /* accord : au plus 1 cm à plat et 2 cm en hauteur */
#define ST_CTRL_HAUT_M 0.02

typedef struct {
    st_suivi_ctrl etat;
    double plat_m, haut_m; /* écarts, positifs ; seulement pour « accord » et « ecart » */
} st_suivi_controle;

typedef struct {
    char antenne[21], radome[21], serie[21]; /* comme dans st_calc_demande */
    double hauteur_m;
    char recepteur[129];
    bool antenne_confirmee; /* « déjà en place ce jour-là » */
} st_suivi_saisie;

typedef enum { ST_VOISINE_INCONNU = 0, ST_VOISINE_NON, ST_VOISINE_OUI } st_suivi_voisine;
typedef struct {
    st_suivi_voisine voisine; /* le fichier contient-il des mesures d'une base voisine ? */
    bool autonome;
    double autonome_ecef_m[3];
} st_suivi_provenance;

/* Une position telle que station.toml la porte. */
typedef struct {
    double ecef_m[3];
    char repere[129], origine[641];
    bool pco; /* antenna_pco_l1_neu_mm présent */
    double pco_mm[3];
} st_suivi_position;

typedef struct {
    bool est;
    int64_t date_ms;
    char id[ST_CALC_ID + 1];
    bool final;
    st_suivi_position apres;
    bool a_avant; /* une position était déclarée */
    st_suivi_position avant;
} st_suivi_applique;

enum { ST_RAPIDE = 0, ST_FINAL = 1 };

typedef struct {
    char id[ST_CALC_ID + 1]; /* vide : inactif */
    char pipeline[33];
    int64_t jour; /* comme st_prep_jour */
    st_suivi_etape etape;
    int64_t depuis_ms;
    int64_t prochain_ms;  /* prochain essai ; 0 : aucun de prévu */
    bool vise_final;      /* produits du prochain essai (ou de celui en cours) : finals, sinon rapides */
    uint32_t essais;      /* calculs lancés et pas finis proprement, de suite */
    uint32_t remises;     /* calculs remis parce que la diffusion passait d'abord */
    uint32_t refus;       /* 403 ou 429 reçus depuis le dernier lot complet */
    bool produits_repris; /* un lot refusé par le calcul vient d'être redemandé */
    bool table_reprise;   /* la table d'antennes a déjà été reprise pour ce calcul */
    int64_t retenu_ms;    /* depuis quand le calcul attend la mémoire ou une diffusion sans retard ; 0 : non */
    char raison[65];      /* code de la dernière panne, du refus ou de l'attente ; vide : aucune */
    struct {
        bool final;         /* affiner avec les produits finals */
        bool arreter_apres; /* arrêter l'enregistrement une fois la journée copiée */
        char sortie[129];   /* lequel */
    } options;
    st_suivi_saisie saisie;
    st_suivi_provenance provenance;
    st_prod_fichier table;                /* survit d'un calcul à l'autre */
    st_prod_fichier produits[2][ST_PROD_LOT]; /* [ST_RAPIDE], [ST_FINAL] ; noms vides : pas de lot */
    sj *resultat[2];                      /* st_calc_resultat.o ; refusés : sans coordonnées */
    st_suivi_controle controle[2];
    char raison_pride[2][65];            /* pourquoi PRIDE n'a pas vérifié : code ; vide sinon */
    st_suivi_applique applique;           /* survit d'un calcul à l'autre */
} st_suivi;

/* `*e = (st_suivi){0}` est l'état inactif. */
void st_suivi_liberer(st_suivi *e);
const char *st_suivi_etape_nom(st_suivi_etape e);
const char *st_suivi_ctrl_nom(st_suivi_ctrl c);
/* Phrase courte pour un code posé par ce fichier ou par les téléchargements ; nullptr pour un autre code
 * (raisons du jugement : textes partagés avec le hub). */
const char *st_suivi_raison_texte(const char *code, bool anglais);
const char *st_suivi_issue_code(st_prod_issue i);
/* Résultat présent et pas refusé, final ou rapide. */
[[nodiscard]] bool st_suivi_accepte(const st_suivi *e, int quel);

/* ---- Heures des essais (ms Unix, UTC). `hasard` : tirage uniforme sur 32 bits, une fois par appel ---- */
/* Premier essai : rapide, le lendemain à 16 h 30 plus 0 à 90 min ; final, le 6e jour, plus 0 à 90 min. */
int64_t st_suivi_premier_ms(int64_t jour, bool final, uint32_t hasard);
/* Fin du 21e jour : au-delà, plus aucun essai. */
int64_t st_suivi_limite_ms(int64_t jour);
/* Essai qui suit un échec : 3 h plus tard (rapide) ou le lendemain (final), jamais avant ce que demande le
 * serveur, ni avant 24 h après un 403 ou un 429. Des produits rapides encore absents (ou refusés par le
 * calcul) au 6e jour font passer aux finals (*final). Rend 0 s'il faut abandonner. */
int64_t st_suivi_prochain_ms(int64_t jour, bool *final, int64_t maintenant, uint32_t hasard, const st_prod_fin *f);

/* ---- Passages d'étape : faux si l'étape ne le permet pas, et rien ne change ------------------------- */
typedef struct {
    const char *id, *pipeline;
    int64_t jour;
    bool final, arreter_apres;
    const char *sortie; /* nullptr si arreter_apres est faux */
    st_suivi_saisie saisie;
    st_suivi_provenance provenance;
    bool fichier_pret; /* la journée est déjà copiée dans ST_SUIVI_MESURES */
    bool definitives;  /* calculer tout de suite avec les données définitives, sans passer par les rapides */
} st_suivi_demande;
/* Clic : depuis inactif, pret, refuse ou echec. Les anciens résultats partent ; `applique` et la table restent. */
[[nodiscard]] bool st_suivi_lancer(st_suivi *e, const st_suivi_demande *d, int64_t maintenant, uint32_t hasard);
/* Journée close et copiée. `p` : ce que l'on sait de ce fichier. */
[[nodiscard]] bool st_suivi_fichier_pret(st_suivi *e, const st_suivi_provenance *p, int64_t maintenant, uint32_t hasard);
/* L'heure est-elle venue de télécharger ? Aussi depuis « pret », pour l'affinage. */
[[nodiscard]] bool st_suivi_heure_venue(const st_suivi *e, int64_t maintenant);
[[nodiscard]] bool st_suivi_telecharger(st_suivi *e, int64_t maintenant);
/* Fin du lot. Reçu : il est noté et l'étape reste « telechargement », jusqu'à st_suivi_calculer. Sinon :
 * attente, passage aux finals ou échec. */
[[nodiscard]] bool st_suivi_lot_fini(st_suivi *e, int64_t maintenant, uint32_t hasard, const st_prod_fin *f);
/* Table reçue : notée à toute étape. Une table qui n'arrive pas ne change rien (l'appelant décide). */
void st_suivi_table_recue(st_suivi *e, const st_prod_fichier *f);
/* Faut-il la redemander ? Absente, reçue il y a 60 jours, ou d'une date future. */
[[nodiscard]] bool st_suivi_table_perimee(const st_suivi *e, int64_t maintenant);
/* Lot et table là : « calcul », et un essai de plus. À enregistrer AVANT de lancer le processus. */
[[nodiscard]] bool st_suivi_calculer(st_suivi *e, int64_t maintenant);
/* Verdict rendu (code 0). Prend r->o. `controle` : un contrôle extérieur va suivre. Faux aussi si le
 * résultat ne tient pas dans l'état : l'appelant appelle alors st_suivi_echouer. */
[[nodiscard]] bool st_suivi_verdict(st_suivi *e, int64_t maintenant, uint32_t hasard, st_calc_resultat *r, bool controle);
/* Contrôle fini : écarts mesurés (jugés ici), ou `rendu` faux s'il a échoué. */
[[nodiscard]] bool st_suivi_controle_fini(st_suivi *e, int64_t maintenant, bool rendu, double plat_m, double haut_m);
/* Produits inutilisables (code 3) : redemandés une fois tout de suite, puis au mieux le lendemain. */
[[nodiscard]] bool st_suivi_produits_mauvais(st_suivi *e, int64_t maintenant, uint32_t hasard);
/* Code 3 avec « table_antennes_ancienne » : table à reprendre, une seule fois par calcul. */
[[nodiscard]] bool st_suivi_table_ancienne(st_suivi *e, int64_t maintenant, uint32_t hasard);
/* La machine ne permet pas de calculer (« memoire », « diffusion ») : nouvel essai 30 min plus tard, échec
 * au bout de 24 h. À demander avant de télécharger autant que possible : le lot est à reprendre. */
[[nodiscard]] bool st_suivi_retenir(st_suivi *e, int64_t maintenant, const char *raison);
/* Calcul arrêté pour laisser passer la diffusion : 6 h plus tard ; échec après 3 remises. */
[[nodiscard]] bool st_suivi_remettre_plus_tard(st_suivi *e, int64_t maintenant);
/* Panne : « echec », ou « pret » si un premier résultat est là (l'affinage est alors abandonné). */
[[nodiscard]] bool st_suivi_echouer(st_suivi *e, int64_t maintenant, const char *raison);
/* Refus sans calcul (antenne absente de la table, base voisine…). */
[[nodiscard]] bool st_suivi_refuser(st_suivi *e, int64_t maintenant, const char *raison);
/* « Arrêter » de la page : inactif, ou « pret » sans affinage si un résultat est là. Vrai si l'état a changé. */
bool st_suivi_arreter(st_suivi *e, int64_t maintenant);
/* Arrêt propre du service, une fois le processus de calcul arrêté : l'essai en cours ne compte pas. */
bool st_suivi_arret_service(st_suivi *e, int64_t maintenant);
/* Démarrage : ce qui était en cours revient en attente ; deux calculs coupés de suite : plus d'essai
 * automatique. Vrai si l'état a changé. */
bool st_suivi_reprise(st_suivi *e, int64_t maintenant);
/* Position écrite dans station.toml ; à enregistrer AVANT de l'écrire. `avant` nul : aucune n'était déclarée. */
[[nodiscard]] bool st_suivi_appliquer(st_suivi *e, int64_t maintenant, bool final, const st_suivi_position *apres,
                                      const st_suivi_position *avant);
/* L'ancienne position peut-elle être remise ? Non si la position en service (nullptr : aucune) n'est plus
 * celle appliquée. */
[[nodiscard]] bool st_suivi_remise_possible(const st_suivi *e, const st_suivi_position *en_service);
void st_suivi_remise_faite(st_suivi *e);
/* Garder ST_SUIVI_MESURES : un calcul peut encore s'en servir, 25 jours au plus après la journée. */
[[nodiscard]] bool st_suivi_mesures_utiles(const st_suivi *e, int64_t maintenant);

/* ---- Disque ------------------------------------------------------------------------------------------ */
/* Lecture stricte : toutes les clés, aucune autre, aucune en double, étape et contenu d'accord entre eux.
 * `connue` : codes du jugement ; un résultat dont une raison est inconnue est relu comme refusé. Faux :
 * *e est l'état inactif. */
[[nodiscard]] bool st_suivi_texte(const char *t, size_t n, st_calc_raison_connue connue, st_suivi *e);
/* Texte d'etat.json ; faux si l'état ne se tient pas, est trop long ou si la mémoire manque. */
[[nodiscard]] bool st_suivi_json(const st_suivi *e, ge_ds *out);
/* D'un coup : fichier à côté, fsync, renommage. Un échec laisse l'ancien. */
[[nodiscard]] bool st_suivi_ecrire(const char *dossier, const st_suivi *e);

typedef enum {
    ST_SUIVI_ABSENT,   /* aucun état : inactif */
    ST_SUIVI_LU,
    ST_SUIVI_REPRIS,   /* lu, puis changé par st_suivi_reprise */
    ST_SUIVI_DE_COTE,  /* illisible, gardé sous ST_SUIVI_ILLISIBLE : inactif. À dire au journal */
    ST_SUIVI_PANNE,    /* dossier ou fichier inutilisable (disque, droits, mémoire) : inactif, à dire ; ne pas calculer */
} st_suivi_ouverture;
/* Démarrage du service. Crée `dossier` (0700) et son « travail », vide ce dernier, lit l'état et applique
 * st_suivi_reprise (déjà enregistrée au retour). N'empêche jamais la Station de démarrer. */
[[nodiscard]] st_suivi_ouverture st_suivi_ouvrir(const char *dossier, int64_t maintenant, st_calc_raison_connue connue,
                                                 st_suivi *e);
/* Vide <dossier>/travail, sans suivre aucun lien ; après chaque calcul. */
[[nodiscard]] bool st_suivi_vider_travail(const char *dossier);

#endif
