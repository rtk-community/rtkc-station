/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Position de la base calculée par la Station (station-position/README.md). Limites du processus de calcul
 * (sp_limites.c), lecture, contrôle et réduction des fichiers reçus (sp_prepare.c), demande reçue et
 * résultat rendu (sp_echange.c), et l'ensemble (sp_calcul.c). Le calcul et son jugement sont les sources
 * communes au hub et à la Station (c_port/leve). */
#ifndef ST_CALCUL_H
#define ST_CALCUL_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_json.h"

/* ==== Limites (sp_limites.c) ================================================================== */
#define ST_CALC_MEMOIRE ((uint64_t)320 << 20)       /* espace d'adresses du calcul */
#define ST_CALC_MEMOIRE_LIBRE ((uint64_t)256 << 20) /* exigée au départ ; à confirmer sur Raspberry Pi */
#define ST_CALC_FICHIER ((uint64_t)256 << 20)       /* plus gros fichier écrit */

/* Réglages que le système a refusés : le calcul continue, l'appelant les note. */
enum {
    ST_CALC_SANS_NICE = 1,     /* priorité 19 */
    ST_CALC_SANS_IDLE = 2,     /* SCHED_IDLE */
    ST_CALC_SANS_DISQUE = 4,   /* disque « idle » */
    ST_CALC_SANS_OOM = 8,      /* oom_score_adj 1000 */
    ST_CALC_SANS_CORE = 16,    /* aucun fichier « core » */
    ST_CALC_SANS_FICHIER = 32, /* taille des fichiers écrits */
};

/* À appeler une fois, par le processus de calcul, avant tout fil et toute lecture : tout y devient
 * définitif. Une écriture trop grosse rend ensuite une erreur au lieu d'arrêter le processus.
 * Faux : la mémoire n'a pas pu être bornée à `memoire` octets, le calcul ne doit pas partir. */
[[nodiscard]] bool st_calc_limites(uint64_t memoire, unsigned *manques);

/* « MemAvailable » d'un texte de la forme de /proc/meminfo, en octets ; faux si absente ou illisible. */
[[nodiscard]] bool st_calc_meminfo(const char *texte, size_t n, uint64_t *octets);
/* Chemin du groupe v2 (ligne « 0:: ») d'un texte de la forme de /proc/self/cgroup ; faux s'il n'y en a
 * pas, s'il ne tient pas dans `out` ou s'il contient « .. » (groupe hors de vue). */
[[nodiscard]] bool st_calc_groupe_chemin(const char *texte, size_t n, char *out, size_t cap);
/* Contenu de memory.max ou de memory.current ; « max » (sans limite) rend UINT64_MAX. */
[[nodiscard]] bool st_calc_groupe_valeur(const char *texte, size_t n, uint64_t *octets);
/* « inactive_file » de memory.stat : cache de fichiers que le noyau rend sans peine. */
[[nodiscard]] bool st_calc_groupe_inactif(const char *texte, size_t n, uint64_t *octets);
/* Mémoire libre : « MemAvailable » de `meminfo` ou, si elle est plus petite, la place restante du groupe
 * v2 nommé par `cgroup` et de chacun de ses parents sous `montage` (memory.max moins memory.current, dont
 * on retire « inactive_file » s'il se lit). Un groupe illisible ne compte pas ;
 * faux seulement si `meminfo` ne se lit pas. */
[[nodiscard]] bool st_calc_memoire_libre_de(const char *meminfo, const char *cgroup, const char *montage, uint64_t *octets);
/* Celle de ce processus (/proc/meminfo, /proc/self/cgroup, /sys/fs/cgroup). */
[[nodiscard]] bool st_calc_memoire_libre(uint64_t *octets);

/* ==== Préparation (sp_prepare.c) ============================================================== */
typedef enum {
    ST_PREP_OK = 0,
    ST_PREP_MEMOIRE,
    ST_PREP_LECTURE,    /* fichier absent ou illisible sur le disque */
    ST_PREP_ECRITURE,
    ST_PREP_PLACE,      /* carte pleine */
    ST_PREP_TROP_GROS,
    ST_PREP_INCOMPLET,  /* P1 : fichier coupé, ou dates manquantes */
    ST_PREP_FORMAT,     /* pas le fichier attendu, ou abîmé */
    ST_PREP_JOUR,       /* P2 : dates d'un autre jour */
    ST_PREP_CENTRE,     /* P2 : fichiers de centres différents, ou centre non dit */
    ST_PREP_SATELLITES, /* P3 : trop peu de satellites */
    ST_PREP_TABLE,      /* P4 : trop de satellites absents de la table d'antennes : la reprendre */
    ST_PREP_ANTENNE,    /* antenne vide, « NULLANTENNA » ou absente de la table */
    ST_PREP_N
} st_prep_err;

/* Code stable (minuscules), et phrase sans point final. */
const char *st_prep_code(st_prep_err e);
const char *st_prep_texte(st_prep_err e, bool anglais);

/* Seuils P1, P3 et P4 (P3 à confirmer avant la sortie). */
#define ST_PREP_ORBITES_POUR_CENT 97
#define ST_PREP_HORLOGES_FIN_S 86370.0 /* 23:59:30 */
#define ST_PREP_MIN_GPS 24
#define ST_PREP_MIN_GAL 20
#define ST_PREP_MAX_ECARTES 2

/* Ensemble de satellites : bit n pour le satellite n (1 à 63). */
typedef struct {
    uint64_t gps, gal;
} st_prep_sats;

/* Jour demandé : jours depuis le 1er janvier 1970, dans l'échelle de temps GPS (celle des fichiers).
 * Faux si la date n'existe pas. */
[[nodiscard]] bool st_prep_jour(int annee, unsigned mois, unsigned jour, int64_t *j);

/* Chaque fonction lit `de` (compressé ou non par gzip, reconnu à son contenu) et écrit `vers`, qui
 * n'existe qu'en cas de succès. Mémoire constante, sauf RINEX compressé Hatanaka. */

/* RINEX 3 ou 4 d'observations, Hatanaka compris (CRINEX 3.0). Le fichier de la Station va de 0 h à 0 h en
 * UTC, les données précises en temps GPS : les époques hors du jour demandé (GPS), donc sans horloge,
 * sont retirées. Les observations sont limitées à GPS et Galileo. ST_PREP_INCOMPLET s'il n'en reste aucune. */
[[nodiscard]] st_prep_err st_prep_rinex(const char *de, const char *vers, int64_t jour);

/* Table d'antennes réduite à ce que le moteur peut prendre : satellites GPS et Galileo, et antenne
 * déclarée avec son radôme et sans radôme (« NONE », le repli du moteur), toutes séries. */
typedef struct {
    st_prep_sats sats;  /* satellites étalonnés pendant tout le jour demandé */
    bool sans_radome;   /* étalonnage de l'antenne pris sans son radôme */
    bool l1, l2, l5;    /* étalonnage de l'antenne en G01, en G02, en G05 ou E05 */
    double l1_neu_m[3]; /* centre de phase G01 (nord, est, haut), si l1 */
} st_prep_table;
/* `nom` : « type » ou « type radôme », comme dans la table ; `serie` peut être nul. */
[[nodiscard]] st_prep_err st_prep_antennes(const char *de, const char *vers, const char *nom, const char *serie,
                                           int64_t jour, st_prep_table *t);

typedef struct {
    char centre[8];       /* en majuscules ; AIUB est écrit COD (même centre) ; vide : non dit */
    st_prep_sats sats;    /* biais : satellites qui ont des biais de phase sur au moins deux bandes */
    uint16_t bandes_gps, bandes_gal; /* biais : bit n si la bande RINEX n a un biais de phase */
    st_prep_sats ecartes; /* horloges : satellites sans antenne dans la table, absents de `sats` */
    uint32_t epoques;     /* dates différentes dans le jour */
    double derniere_s;    /* dernière date, en secondes depuis le début du jour */
} st_prep_fichier;

/* SP3 : recopié entier. */
[[nodiscard]] st_prep_err st_prep_orbites(const char *de, const char *vers, int64_t jour, st_prep_fichier *f);
/* Horloges : en-tête et satellites GPS et Galileo. Ceux qui manquent à `antennes` (nul : aucun) sont
 * seulement comptés : le calcul les écarte lui-même et donne leurs noms. */
[[nodiscard]] st_prep_err st_prep_horloges(const char *de, const char *vers, int64_t jour,
                                           const st_prep_sats *antennes, st_prep_fichier *f);
/* Biais SINEX : recopié entier. */
[[nodiscard]] st_prep_err st_prep_biais(const char *de, const char *vers, int64_t jour, st_prep_fichier *f);

typedef enum { ST_PREP_F_ANTENNES, ST_PREP_F_ORBITES, ST_PREP_F_HORLOGES, ST_PREP_F_BIAIS, ST_PREP_F_RINEX, ST_PREP_F_N } st_prep_quoi;

typedef struct {
    st_prep_table table;
    st_prep_fichier orbites, horloges, biais;
    bool hauteur_lue;
    double hauteur_m;
    char serie[21];
    st_prep_quoi quoi; /* fichier en cause si la préparation échoue ; ST_PREP_F_N : les trois ensemble */
} st_prep_bilan;

/* P4 : satellites qui ont orbite et horloge, mais pas d'antenne dans la table. Le calcul se fait sans
 * eux, et le résultat donne leur nombre. */
unsigned st_prep_sans_antenne(const st_prep_bilan *b);
/* Accord des trois fichiers entre eux et avec la table : P2 (centre), P3 et P4. `table_reprise` : la
 * table vient d'être reprise, trop de satellites sans antenne n'arrête plus. */
[[nodiscard]] st_prep_err st_prep_accord(const st_prep_bilan *b, bool table_reprise);

typedef struct {
    const char *source[ST_PREP_F_N];
    const char *dossier; /* reçoit antennes.atx, orbites.sp3, horloges.clk, biais.bia et mesures.rnx */
    const char *antenne, *serie;
    int64_t jour;
    bool table_reprise; /* voir st_prep_accord */
} st_prep_demande;
/* Nom fixe du fichier préparé dans `dossier`. */
const char *st_prep_nom(st_prep_quoi q);
/* Tout, dans l'ordre utile : une mauvaise antenne se voit avant la lecture des gros fichiers. */
[[nodiscard]] st_prep_err st_prep_tout(const st_prep_demande *d, st_prep_bilan *b);

/* ==== Demande et résultat (sp_echange.c) ====================================================== */
/* Codes de sortie du processus de calcul. */
typedef enum {
    ST_SORTIE_VERDICT = 0,  /* verdict rendu, refus compris */
    ST_SORTIE_PANNE = 1,
    ST_SORTIE_DEMANDE = 2,  /* demande ou fichier illisible */
    ST_SORTIE_PRODUITS = 3, /* produits inutilisables : à reprendre */
    ST_SORTIE_LIMITE = 4,   /* limite, mémoire ou stockage pendant le calcul */
} st_calc_sortie;

/* Sortie qui convient à un échec de la préparation. ST_PREP_ANTENNE donne ST_SORTIE_VERDICT : ce n'est pas
 * une panne, l'appelant doit alors écrire un résultat refusé. */
st_calc_sortie st_calc_sortie_prep(st_prep_err e, st_prep_quoi q);

#define ST_CALC_DEMANDE "demande.json"
#define ST_CALC_RESULTAT "resultat.json"
#define ST_CALC_DEMANDE_MAX ((size_t)16 << 10)
#define ST_CALC_RESULTAT_MAX ((size_t)64 << 10)
#define ST_CALC_ID 64
#define ST_CALC_NOM 128

typedef struct {
    char id[ST_CALC_ID + 1]; /* lettres, chiffres, « . », « _ » et « - » */
    int64_t jour;            /* comme st_prep_jour */
    char jour_texte[11];     /* AAAA-MM-JJ */
    bool final;              /* produits finals, sinon rapides */
    char antenne[21], radome[21], serie[21]; /* vides : non déclarés ; ASCII, type et radôme en un mot */
    double hauteur_m;
    bool antenne_confirmee, voisine;
    bool table_reprise;      /* voir st_prep_accord */
    bool autonome;           /* position autonome connue */
    double autonome_ecef_m[3];
    char fichiers[ST_PREP_F_N][ST_CALC_NOM + 1]; /* noms simples, tous différents */
} st_calc_demande;

/* Lit <dossier>/demande.json : toutes les clés du contrat, aucune autre, aucune en double. Rend
 * ST_SORTIE_VERDICT si elle est bonne, sinon le code de sortie et une ligne dans `err`, qui ne cite
 * jamais le contenu de la demande. */
[[nodiscard]] st_calc_sortie st_calc_demande_lire(const char *dossier, st_calc_demande *d, ge_ds *err);
[[nodiscard]] st_calc_sortie st_calc_demande_texte(const char *texte, size_t n, st_calc_demande *d, ge_ds *err);
/* Ligne d'erreur du processus, sans fin de ligne : « mot : texte ». Ni valeur reçue, ni chemin. */
void st_calc_ligne_erreur(ge_ds *out, const char *mot, const char *texte);
/* Celle d'un échec de la préparation : st_prep_code et st_prep_texte en français. */
void st_calc_ligne_prep(ge_ds *out, st_prep_err e);
/* Nom complet de l'antenne, écrit comme dans la table de l'IGS (« NONE » sans radôme) ; vide si aucune. */
void st_calc_antenne_nom(const st_calc_demande *d, char out[48]);
/* Demande de préparation : `source` (chemins des fichiers, rangés comme `d->fichiers`), `dossier` et `nom`
 * (rempli ici) doivent durer autant que *p, comme `d`. */
void st_calc_demande_prep(const st_calc_demande *d, const char *const source[ST_PREP_F_N], const char *dossier, char nom[48],
                          st_prep_demande *p);

typedef enum { ST_VERDICT_OK, ST_VERDICT_CONFIRM, ST_VERDICT_REFUSE } st_calc_verdict;

/* Ajoute des membres à l'objet `o` ; faux : échec, rien n'est écrit. */
typedef bool (*st_calc_champs)(void *ctx, sj *o);

/* Ce que le calcul et son jugement donnent au résultat : cette partie du dépôt n'en fixe ni les noms ni
 * les valeurs. */
typedef struct {
    st_calc_verdict verdict;
    const char *const *raisons; /* codes du jugement ; aucune pour « ok », une au moins sinon */
    size_t n_raisons;
    unsigned sans_antenne;      /* st_prep_sans_antenne */
    bool galileo_non_utilise;   /* information, pas une raison : par exemple une base en E1/E5b, calculée en GPS seul */
    const st_prep_bilan *entete;
    bool hauteur_differe, serie_differe;
    st_calc_champs mesures;     /* membres de « mesures_n », sans coordonnées ; nul : aucun */
    st_calc_champs calcul;      /* positions, repères, satellites, contrôles… ; jamais appelée si refusé */
    void *ctx;
} st_calc_avis;

/* Écrit <dossier>/resultat.json d'un coup (fichier à côté, fsync, renommage). Un échec laisse un
 * ancien résultat tel quel. Rend ST_SORTIE_VERDICT, ST_SORTIE_PANNE ou ST_SORTIE_LIMITE. */
[[nodiscard]] st_calc_sortie st_calc_resultat_ecrire(const char *dossier, const st_calc_demande *d, const st_calc_avis *a);

/* Vrai si le code est dans la liste fermée du jugement (sources partagées avec le hub). */
typedef bool (*st_calc_raison_connue)(const char *code);

typedef struct {
    st_calc_verdict verdict;
    bool raison_inconnue; /* refusé pour cela, quel que soit le verdict écrit */
    sj *o;                /* le résultat ; refusé, seulement ses membres sans coordonnées. À rendre par sj_free */
} st_calc_resultat;

/* Lit <dossier>/resultat.json et vérifie l’identifiant et le jour contre demande.json. Une raison inconnue vaut un refus ; `connue` nul : elles
 * le sont toutes. Faux, et rien n'est rendu, si le résultat est absent, abîmé ou d'une autre demande. */
[[nodiscard]] bool st_calc_resultat_lire(const char *dossier, const char *id, st_calc_raison_connue connue, st_calc_resultat *r);
[[nodiscard]] bool st_calc_resultat_texte(const char *texte, size_t n, const char *id, st_calc_raison_connue connue,
                                          st_calc_resultat *r);

/* Mots qui commencent une ligne d'erreur : liste fermée, ceux de st_prep_code et ceux-ci. */
#define ST_MOT_DEMANDE "demande_invalide"
#define ST_MOT_LIMITE "limite_refusee"
#define ST_MOT_CALCUL "calcul_impossible"
#define ST_MOT_FAMILLE "famille_produits"
#define ST_MOT_RESULTAT "resultat_non_ecrit"
bool st_calc_mot_connu(const char *mot);

/* ==== Calcul (sp_calcul.c) ==================================================================== */
/* Raison de la règle commune au hub et à la Station (c_port/leve/leve_controle_raisons.def), celles
 * propres au hub exceptées : à donner à st_calc_resultat_lire. */
bool st_calc_raison_regle(const char *code);

typedef enum { ST_ZONE_MONDE, ST_ZONE_EUROPE, ST_ZONE_FRANCE } st_calc_zone;
/* Zone d'un point (degrés). France : métropole et Corse. Contours simplifiés, un peu en deçà des
 * frontières : un point douteux reçoit le nom le plus large, qui reste vrai. */
st_calc_zone st_calc_zone_de(double lat, double lon);
/* Nom du repère proposé dans cette zone, à la date des mesures. */
const char *st_calc_repere(st_calc_zone z);

/* De <dossier>/demande.json à <dossier>/resultat.json : limites, préparation, calcul, jugement. À appeler
 * dans un processus à part, avant tout fil : les limites sont définitives, et la sortie d'erreur est coupée
 * pendant le calcul. Rend le code de sortie ; si ce n'est pas ST_SORTIE_VERDICT, une ligne dans `err`. */
[[nodiscard]] st_calc_sortie st_calc_executer(const char *dossier, uint64_t memoire, ge_ds *err);
/* Texte de cette ligne ; si la mémoire a manqué pour l'écrire, celle qui le dit. */
const char *st_calc_ligne(const ge_ds *err);
/* « rtkc-station --calculer-position <dossier> ». */
int st_calc_commande(const char *dossier);

#endif
