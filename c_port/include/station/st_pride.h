/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Second calcul de la position par PRIDE PPP-AR, programme extérieur et facultatif (station-pride/README.md).
 * PRIDE n'est ni dans ce dépôt ni dans nos paquets : « sudo rtkc-pride installer » le prend chez son éditeur,
 * et ce module le lance comme un programme à part. Le second calcul sert de contrôle : il n'assouplit jamais
 * notre règle, ne refuse rien et n'adopte rien. */
#ifndef ST_PRIDE_H
#define ST_PRIDE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#include "c_port/compat.h"
#include "station/st_json.h"

#define ST_PRIDE_MOTEUR "/opt/pride-pppar"
#define ST_PRIDE_ECHANGE "/var/lib/rtkc-station/pride" /* écrit par la Station */
#define ST_PRIDE_SORTIE "/var/lib/rtkc-pride/resultat" /* écrit par le compte rtkc-pride */

typedef enum {
    ST_PRIDE_OK = 0,
    ST_PRIDE_ABSENT,     /* PRIDE n'est pas installé */
    ST_PRIDE_MOTEUR_INCOMPLET,
    ST_PRIDE_DEMANDE,    /* demande illisible, ou qui ne correspond pas aux mesures */
    ST_PRIDE_ANTENNE,    /* antenne sans étalonnage */
    ST_PRIDE_PRODUIT_ABSENT,
    ST_PRIDE_PRODUIT,    /* fichier précis abîmé, d'un autre jour ou d'un autre centre */
    ST_PRIDE_MESURES,    /* RINEX refusé */
    ST_PRIDE_COURT,      /* trop peu d'époques */
    ST_PRIDE_MEMOIRE,
    ST_PRIDE_DISQUE,
    ST_PRIDE_ISOLEMENT,  /* compte non séparé, ou réseau encore ouvert */
    ST_PRIDE_OCCUPE,     /* un autre calcul est en cours */
    ST_PRIDE_DUREE,
    ST_PRIDE_ARRET,      /* arrêt demandé (diffusion en retard, service arrêté) */
    ST_PRIDE_ECHEC,      /* PRIDE n'a pas rendu de résultat */
    ST_PRIDE_REFUS,      /* résultat rendu, mais refusé par nos contrôles */
    ST_PRIDE_PANNE,      /* erreur de lecture, d'écriture ou de lancement */
    ST_PRIDE_N
} st_pride_err;

/* Code stable et phrase pour la page (sans point final). */
const char *st_pride_code(st_pride_err e);
const char *st_pride_texte(st_pride_err e, bool anglais);

/* ==== Lecture du fichier « pos_ » de PRIDE (pr_pos.c) ========================================== */
#define ST_PRIDE_POS_MAX ((size_t)64 << 10)
enum { ST_PRIDE_G, ST_PRIDE_E, ST_PRIDE_SYS }; /* GPS, Galileo : les seuls demandés */

typedef struct {
    char station[5];
    char mode[13];
    double debut_mjd, fin_mjd; /* première et dernière époque, temps GPS */
    double pas_s;
    char orbites[61], horloges[61], biais[61], rotation[61];
    char antenne[21];          /* type et radôme, 20 caractères */
    double enh_m[3];           /* décalage est, nord, haut de l'antenne */
    double pco_mm[ST_PRIDE_SYS][2][3]; /* est, nord, haut ; bandes 1 et 2 (GPS), 1 et 5 (Galileo) */
    bool pco_lu[ST_PRIDE_SYS][2];
    char table[21];            /* édition de la table d'antennes */
    bool maree_solide, maree_pole, maree_ocean;
    bool ambiguites;           /* « YES » */
    unsigned fixees[ST_PRIDE_SYS];
    double mjd;
    double ecef_m[3];          /* repère au sol */
    unsigned long mesures;     /* Nobs */
} st_pride_pos;

/* Vrai seulement si l'en-tête est complet, sans champ en double, et suivi d'une seule position plausible.
 * Ne juge pas le calcul : voir st_pride_verifier. */
[[nodiscard]] bool st_pride_pos_lire(const char *t, size_t n, st_pride_pos *p);

/* ==== Entrées (pr_entrees.c) =================================================================== */
#define ST_PRIDE_MIN_EPOQUES 240 /* 2 h à 30 s */
#define ST_PRIDE_ID 64

typedef enum {
    ST_PRIDE_F_MESURES, ST_PRIDE_F_EPHEMERIDES, ST_PRIDE_F_ORBITES, ST_PRIDE_F_HORLOGES, ST_PRIDE_F_BIAIS,
    ST_PRIDE_F_ROTATION, ST_PRIDE_F_ANTENNES, ST_PRIDE_F_MAREE, ST_PRIDE_F_N
} st_pride_fichier;
/* Nom fixe dans le dossier de la demande. La marée (BLQ) est le seul fichier facultatif. */
const char *st_pride_fichier_nom(st_pride_fichier f);

typedef struct {
    char id[ST_PRIDE_ID + 1]; /* lettres, chiffres, « . », « _ » et « - » */
    int annee;
    unsigned mois, jour;      /* jour GPS */
    bool final;               /* produits finals, sinon rapides */
    char antenne[17], radome[5]; /* radôme vide : NONE */
    double hauteur_m;         /* du repère au sol au bas de l'antenne */
    unsigned gps_utc_s;       /* écart GPS - UTC annoncé par les satellites */
    char maree[25];           /* station du fichier BLQ ; vide : la seule qu'il contient */
} st_pride_demande;

[[nodiscard]] bool st_pride_demande_lire(const char *t, size_t n, st_pride_demande *d);
[[nodiscard]] bool st_pride_demande_ecrire(const st_pride_demande *d, ge_ds *out);
/* Jour julien modifié ; faux si la date n'existe pas. */
[[nodiscard]] bool st_pride_mjd(int annee, unsigned mois, unsigned jour, long *mjd);

/* Ce que la préparation apprend des fichiers. */
typedef struct {
    double approx_m[3];
    unsigned long epoques;
    double debut_mjd, fin_mjd;
    bool galileo;             /* E1 et E5a présents ; sinon GPS seul */
    bool sans_radome;         /* étalonnage pris sans le radôme */
    char antenne[21];         /* nom employé */
    double pco_mm[ST_PRIDE_SYS][2][3]; /* est, nord, haut, lus dans la table */
    bool pco_lu[ST_PRIDE_SYS][2];
    char table[21];           /* édition demandée par les horloges, « IGS20_2447 » */
    char table_lue[11];       /* édition que la table d'antennes annonce : PRIDE écrit celle-ci */
    bool maree;
    double maree_amp_m[3][11], maree_phase_deg[3][11];
} st_pride_bilan;

/* Chaque fonction lit `de`, écrit dans `vers` une version nettoyée (GPS et Galileo, ASCII, tailles
 * bornées), et refuse le reste : PRIDE ne lit aucun fichier que nous n'avons pas réécrit. */
[[nodiscard]] st_pride_err st_pride_net_mesures(FILE *de, FILE *vers, const st_pride_demande *d, st_pride_bilan *b);
[[nodiscard]] st_pride_err st_pride_net_ephemerides(FILE *de, FILE *vers, const st_pride_demande *d);
[[nodiscard]] st_pride_err st_pride_net_orbites(FILE *de, FILE *vers, const st_pride_demande *d);
[[nodiscard]] st_pride_err st_pride_net_horloges(FILE *de, FILE *vers, const st_pride_demande *d, st_pride_bilan *b);
[[nodiscard]] st_pride_err st_pride_net_biais(FILE *de, FILE *vers, const st_pride_demande *d);
[[nodiscard]] st_pride_err st_pride_net_rotation(FILE *de, FILE *vers, const st_pride_demande *d);
[[nodiscard]] st_pride_err st_pride_net_antennes(FILE *de, FILE *vers, const st_pride_demande *d, st_pride_bilan *b);
/* Marée océanique : BLQ fourni, sinon point de la table de PRIDE à 10 km au plus. Sans l'un ni l'autre,
 * `b->maree` reste faux et le calcul se fait sans elle. */
[[nodiscard]] st_pride_err st_pride_maree_blq(const char *t, size_t n, const char *station, st_pride_bilan *b);
void st_pride_maree_table(FILE *table, st_pride_bilan *b);
/* Fichier « oceanload » d'un seul point, sans aucun zéro (PRIDE ignore tout le bloc s'il en trouve un). */
[[nodiscard]] bool st_pride_maree_ecrire(FILE *vers, const st_pride_bilan *b);

/* ==== Lancement isolé (pr_lanceur.c) ============================================================ */
typedef struct {
    const char *dossier;       /* dossier de travail, courant du programme */
    char *const *argv;         /* argv[0] : chemin absolu */
    char *const *envp;
    const char *journal;       /* sorties du programme */
    int arret_fd;              /* dossier où un fichier « arret » demande l'arrêt ; -1 : aucun */
    double duree_s;
    uint64_t memoire;          /* octets occupés par tout le groupe */
    uint64_t adresses, fichier; /* octets, par processus */
    uint64_t disque_min;       /* octets qui doivent rester libres */
} st_pride_lancement;

/* Vrai si ce processus n'a que l'interface locale (texte de la forme de /proc/net/dev). */
[[nodiscard]] bool st_pride_reseau_ferme(const char *t, size_t n);
/* Compte à part : ni root, ni un compte qui lit les réglages de la Station. */
[[nodiscard]] bool st_pride_compte_separe(uid_t uid, const char *reglages);
/* Lance, surveille, et rend ST_PRIDE_OK quand le programme est fini, quel que soit son code de sortie (celui de
 * PRIDE ne veut rien dire). Au retour, plus aucun processus du groupe ne vit. */
[[nodiscard]] st_pride_err st_pride_lancer(const st_pride_lancement *l);

/* ==== Calcul entier (pr_calcul.c) =============================================================== */
typedef struct {
    st_pride_err err;
    char fichier[24];          /* fichier en cause, ou "" */
    const char *controle;      /* contrôle non passé (ST_PRIDE_REFUS), ou nul */
    st_pride_demande demande;
    st_pride_bilan bilan;
    st_pride_pos pos;          /* si ST_PRIDE_OK */
} st_pride_resultat;

/* Contrôles du résultat rendu ; nul s'ils passent tous, sinon le nom du contrôle. */
const char *st_pride_verifier(const st_pride_pos *p, const st_pride_demande *d, const st_pride_bilan *b);
/* `entree` : demande.json et fichiers aux noms fixes, écrits par la Station. `sortie` reçoit resultat.json et
 * journal.txt ; le travail se fait dans un dossier neuf, à côté, effacé à la fin. */
void st_pride_calculer(const char *moteur, const char *entree, const char *sortie, st_pride_resultat *r);
[[nodiscard]] sj *st_pride_resultat_json(const st_pride_resultat *r);

/* ==== Côté Station (pr_echange.c) =============================================================== */
bool st_pride_installe(const char *moteur);
/* Dépose une demande complète dans `<echange>/demande`, puis signale le départ. `sources` : chemins des
 * fichiers, nul pour une marée absente. */
[[nodiscard]] st_pride_err st_pride_deposer(const char *echange, const st_pride_demande *d,
                                            const char *const sources[ST_PRIDE_F_N]);
/* Demande l'arrêt du calcul en cours. */
[[nodiscard]] bool st_pride_arreter(const char *echange);

typedef enum { ST_PRIDE_ATTENTE, ST_PRIDE_FAIT, ST_PRIDE_ILLISIBLE } st_pride_etat;
typedef struct {
    st_pride_err err;
    char id[ST_PRIDE_ID + 1];
    int annee;
    unsigned mois, jour;
    char antenne[21];
    double hauteur_m;
    double ecef_m[3];          /* repère au sol, ITRF2020 à la date des mesures ; nul si err */
    double debut_mjd, fin_mjd;
    bool gps_seul, sans_maree, sans_radome;
} st_pride_second;
/* Relit `<sortie>/resultat.json` sans suivre de lien. ST_PRIDE_ATTENTE : pas encore de réponse à `id`. */
[[nodiscard]] st_pride_etat st_pride_relire(const char *sortie, const char *id, st_pride_second *s);
[[nodiscard]] bool st_pride_second_lire(const char *t, size_t n, st_pride_second *s);

/* ==== Comparaison avec notre calcul (pr_compare.c) ============================================== */
typedef enum { ST_PRIDE_NOUS_ACCEPTE, ST_PRIDE_NOUS_CONFIRMER, ST_PRIDE_NOUS_REFUSE } st_pride_verdict;
typedef enum {
    ST_PRIDE_AVIS_REFUSE,     /* notre refus reste, quel que soit PRIDE */
    ST_PRIDE_AVIS_SEUL,       /* PRIDE absent, en échec ou non comparable : notre règle seule */
    ST_PRIDE_AVIS_ACCORD,     /* 1 cm à plat et 2 cm en hauteur au plus */
    ST_PRIDE_AVIS_EXAMINER,   /* au-delà : une personne confirme */
} st_pride_avis;

typedef struct {
    st_pride_verdict verdict;
    int annee;
    unsigned mois, jour;
    double debut_mjd, fin_mjd;
    char antenne[21];
    double hauteur_m;
    double ecef_m[3];
    bool bas_antenne;          /* vrai : bas de l'antenne ; faux : repère au sol */
    bool itrf2020;             /* à la date des mesures ; sinon la comparaison est refusée */
} st_pride_nous;

typedef struct {
    st_pride_avis avis;
    st_pride_verdict verdict;  /* jamais plus favorable que le nôtre, jamais un refus ajouté */
    bool mesure;               /* les écarts sont remplis */
    double plat_mm, haut_mm;   /* haut : PRIDE moins nous */
    bool grand;                /* plus de 5 cm */
    const char *different;     /* ce qui empêche la comparaison, ou nul */
} st_pride_comparaison;
/* `s` nul : PRIDE absent. */
st_pride_comparaison st_pride_comparer(const st_pride_nous *nous, const st_pride_second *s);
const char *st_pride_avis_code(st_pride_avis a);
/* Phrase de la page. */
void st_pride_phrase(ge_ds *out, const st_pride_comparaison *c, const st_pride_second *s, bool anglais);

/* `rtkc-station --second-calcul ...` : commande d'essai et programme du service rtkc-pride. */
int st_pride_commande(int argc, char **argv);

#endif
