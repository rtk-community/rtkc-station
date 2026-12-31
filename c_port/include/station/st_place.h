/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Place des enregistrements (sorties `file` et `rinex`), propre au C. La durée de conservation ne suffit pas sur
 * une petite carte. Quand le disque des enregistrements est presque plein, l'administrateur a deux choix
 * (réglage `enregistrements_plein` de vigie-ajouts.json) :
 *   - « pause » : aucun jour n'est effacé pour faire de la place.
 *   - « effacer » : au seuil (`enregistrements_max_pct`, 95 % d'origine), ou un peu avant que la réserve soit
 *     touchée, les jours les plus anciens sont effacés, toutes sorties de ce disque réunies, jusqu'à repasser
 *     dessous. Les jours jamais envoyés au dépôt partent en dernier.
 * RÉSERVE (st_place_reserve), dans les deux cas : place que les enregistrements ne prennent jamais, pour le système,
 * la diffusion, les réglages, les journaux et une mise à jour. Dès qu'il reste moins, tous les enregistrements de ce
 * disque sont en pause ; ils reprennent seuls un quart plus haut (st_place_reprise). Entre deux passages, chaque
 * écriture se retire de la marge restante (st_place_prendre). Un gros fichier ne s'écrit que s'il laisse la réserve
 * entière (st_place_peut).
 * Dans les deux cas les jours au-delà de `keep_days` sont effacés par leur sortie, comme toujours, et la
 * diffusion ne dépend jamais de la pause. Avec « effacer » :
 *   - Un avertissement précède toujours : rien n'est effacé avant qu'il ait duré ST_PLACE_DELAI_MS de marche. Sa
 *     durée est gardée dans chaque dossier d'enregistrement (ST_PLACE_MARQUE, un octet par heure) : un
 *     redémarrage ne la remet pas à zéro ; faire ce choix ou baisser le seuil, si.
 *   - Cet avertissement est celui de chaque dossier. Repris après un arrêt, ajouté ou revenu, un dossier entre tout de suite
 *     dans ce qui est annoncé, mais ses jours ne partent, et ne comptent pour dire que cela suffit, qu'après ses propres
 *     ST_PLACE_DELAI_MS.
 *   - Rien n'est effacé pour rien : si les anciens jours ne suffisent pas pour repasser sous le seuil (la
 *     place est prise par d'autres fichiers), ils restent. Quand la réserve est proche, le strict nécessaire est
 *     effacé pour s'en éloigner, si cela suffit.
 *   - Seul ce que la Station a écrit s'efface : un jour est un dossier plat, au nom d'une vraie date, dont chaque
 *     fichier porte un nom à elle (st_rinex_day_file_ours). Un seul autre fichier, un sous-dossier ou un lien : le jour
 *     reste entier et ne compte pas.
 *   - Un enregistrement arrêté ou suspendu (st_place_arret) garde tous ses jours et ne compte pour rien ici :
 *     ni effacement, ni avertissement, ni pause.
 *   - Le jour UTC en cours, la veille et les jours sur lesquels une sortie RINEX travaille (reprise, envoi)
 *     ne sont pas effacés.
 * DISQUE ABSENT : un enregistrement réglé sur un autre disque que celui du système ne s'écrit jamais à sa place. Le
 * disque de chaque dossier est noté (ST_PLACE_DISQUES, dans le dossier d'état). Dossier revenu sur le disque du système :
 * enregistrement en pause, jusqu'au retour du disque, ou jusqu'à ce que l'administrateur l'accepte
 * (st_place_accepter). Noté ou non, un montage prévu dans fstab et pas fait donne la même pause. Un dossier choisi sur
 * le disque du système, un dossier neuf et un autre disque externe s'utilisent sans question.
 * Les passages se suivent (jamais deux à la fois), dans un fil de travail ; st_place_pause et
 * st_place_lire se lisent de partout. */
#ifndef ST_PLACE_H
#define ST_PLACE_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_config.h"

/* Que faire quand le disque des enregistrements est presque plein ? */
typedef enum { ST_PLACE_PAUSER, ST_PLACE_EFFACER } st_place_choix;
/* CHOIX D'ORIGINE, à cet endroit seulement : ce que fait une Station, neuve ou mise à jour, tant que personne
 * n'a choisi, ou si le réglage est absent, illisible ou inconnu. Pour l'inverser : ST_PLACE_EFFACER (puis
 * CHANGELOG.md et docs/station/INSTALLATION.md). */
#define ST_PLACE_CHOIX_ORIGINE ST_PLACE_PAUSER

#define ST_PLACE_SEUIL_MIN 50u
#define ST_PLACE_SEUIL_MAX 95u
#define ST_PLACE_SEUIL_DEFAUT 95u
#define ST_PLACE_AVANCE 5u
#define ST_PLACE_DELAI_MS 86400000LL
#define ST_PLACE_MARQUE ".avertissement-place"
#define ST_PLACE_DISQUES "enregistrements-disques.json"
/* LA RÉSERVE, à cet endroit seulement. Disque du système (celui des réglages de la Station) : 5 %, 1 Go au moins, 2 Go au
 * plus, jamais plus de 20 % du disque. Ce minimum couvre réglages et journaux (200 Mo), une mise à jour de la Station
 * (20 Mo) et du système (500 Mo), et une marge. Disque réservé aux enregistrements : 5 %, 512 Mo au plus. */
#define ST_PLACE_RESERVE_MIN 1000000000ull
#define ST_PLACE_RESERVE_MAX 2000000000ull
#define ST_PLACE_RESERVE_AUTRE 512000000ull
#define ST_PLACE_RESERVE_FICHIERS 10000u /* fichiers encore possibles sur le disque, 1 % au plus */
#define ST_PLACE_PASSE_S 10
/* Prévenir en jours restants : à ST_PLACE_JOURS_AVERTIR, puis à ST_PLACE_JOURS_ALERTER. */
#define ST_PLACE_JOURS_AVERTIR 7u
#define ST_PLACE_JOURS_ALERTER 2u
#define ST_PLACE_JOURS_MAX 3650u /* au-delà, ou durée de conservation qui suffit : aucune limite en vue */

/* Réserve d'un disque de `taille` octets ; `systeme` : celui du système. Place à retrouver pour reprendre après une pause ;
 * place à garder en effaçant les jours les plus anciens : un peu plus, pour que la pause n'arrive pas avant. */
uint64_t st_place_reserve(uint64_t taille, bool systeme);
uint64_t st_place_reprise(uint64_t reserve);
uint64_t st_place_effacement(uint64_t reserve);

/* Motif d'une sortie d'enregistrement en pause (`last_error`, état « error ») : le même pour toutes. */
#define ST_PLACE_MOTIF "enregistrement en pause : "
#define ST_PLACE_MOTIF_PLEIN ST_PLACE_MOTIF "disque presque plein"
#define ST_PLACE_MOTIF_ABSENT ST_PLACE_MOTIF "disque absent, rien n'est écrit à sa place"
/* Erreur d'un enregistrement dont le disque ne rend plus ni réponse ni erreur (station-chaines/src/st_enreg.h). */
#define ST_PLACE_MUET "disque des enregistrements qui ne répond plus : les mesures attendent en mémoire"

typedef struct st_place st_place;

/* Réglages en vigueur. L'avertissement ne vaut que pour eux : le moindre changement le fait repartir. `tour` change
 * chaque fois que le choix « effacer » est fait ; `choisi` : date (ms) du dernier changement, reprise d'un fichier de
 * réglages comprise, gardée avec les réglages. */
typedef struct {
    st_place_choix choix;
    uint32_t seuil;
    uint32_t tour;
    uint64_t choisi;
} st_place_reglage;
#define ST_PLACE_REGLAGE_ORIGINE ((st_place_reglage){.choix = ST_PLACE_CHOIX_ORIGINE, .seuil = ST_PLACE_SEUIL_DEFAUT})
/* « pause », « effacer » ; st_place_choix_de : faux si le texte n'est ni l'un ni l'autre. */
const char *st_place_choix_nom(st_place_choix c);
bool st_place_choix_de(const char *s, st_place_choix *c);

/* Remplissage du disque qui porte `dir` ; faux s'il ne se lit pas. `disque` : numéro du disque. */
typedef struct {
    uint64_t disque;
    double pct;     /* place prise, comme `df` (réserve de root comptée comme prise) */
    uint64_t libre; /* octets */
    uint64_t taille; /* octets, réserve de root non comptée */
    uint64_t identite; /* reconnaît le système de fichiers, d'un branchement ou d'un démarrage à l'autre */
    uint64_t fichiers, fichiers_libres; /* nombre maximal de fichiers (0 : sans limite), et ce qu'il en reste */
    bool manquant; /* le dossier n'existe pas encore : mesure du disque où il serait créé */
    bool systeme;  /* disque du système : celui des réglages de la Station, ou de la racine */
} st_place_mesure;
typedef bool (*st_place_mesurer_fn)(void *arg, const char *dir, st_place_mesure *m);
typedef struct {
    st_place_mesurer_fn mesurer; /* nullptr : statvfs */
    void *arg;
    uint64_t reserve; /* 0 : st_place_reserve */
    const char *fstab;    /* nullptr : /etc/fstab */
    const char *montages; /* nullptr : /proc/self/mounts */
} st_place_opts;

/* Un jour effacé, dans l'ordre. */
typedef struct {
    char *pipeline;
    size_t index;
    char day[9];
    uint64_t octets;
    bool partiel;  /* effacement interrompu : `octets` sont ceux qui sont partis, le reste du jour est toujours là */
    char *attente; /* noms jamais envoyés au dépôt ; nullptr : aucun */
} st_place_jour;

/* Dossiers d'enregistrement de `cfg` (chemins relatifs à `base`) ; rien n'est gardé de `cfg`. */
[[nodiscard]] st_place *st_place_new(const st_config *cfg, const char *base, const st_place_opts *o);
void st_place_free(st_place *p);
/* Un passage. `mono_ms` : horloge monotone. `heure_sure` faux : les deux jours les plus récents de chaque
 * dossier sont gardés en plus. Rend les jours effacés (tableau possédé, *n ; nullptr et 0 : aucun). */
st_place_jour *st_place_passe(st_place *p, int64_t now_ms, int64_t mono_ms, const st_place_reglage *r,
                              bool heure_sure, size_t *n);
void st_place_jours_free(st_place_jour *v, size_t n);
/* Nombre de dates effacées en entier : un même jour de deux enregistrements ne compte qu'une fois. */
size_t st_place_dates(const st_place_jour *v, size_t n);
/* À tout moment, même pendant un passage : jours (« AAAAMMJJ », vide : aucun) sur lesquels cette sortie travaille ; `tout` :
 * elle relit tout son dossier. Laissés de côté dès cet appel. */
void st_place_occupe(st_place *p, const char *pipeline, size_t index, const char jours[2][9], bool tout);
/* Enregistrement arrêté par quelqu'un, ou repris. À tout moment, même pendant un passage : ses jours restent dès
 * cet appel. Au départ, d'après la configuration. */
void st_place_arret(st_place *p, const char *pipeline, size_t index, bool arrete);
/* Réglages en vigueur, à tout moment : un passage commencé avec d'autres n'efface plus rien dès cet appel. */
void st_place_vouloir(st_place *p, const st_place_reglage *r);
/* Enregistrement en pause, faute de place ou de disque ? Faux pour un enregistrement arrêté. */
bool st_place_pause(const st_place *p, const char *pipeline, size_t index);
/* Motif de cette pause (ST_PLACE_MOTIF_…) ; nullptr : pas en pause. */
const char *st_place_motif(const st_place *p, const char *pipeline, size_t index);

/* Dernière place libre publiée pour cette sortie, en octets. Sans mesure fiable, laisse la valeur intacte. */
bool st_place_libre(const st_place *p, const char *pipeline, size_t index, uint64_t *libre);
/* Le disque de cet enregistrement manque-t-il en ce moment ? Mesure le disque, comme st_place_peut. */
bool st_place_absent(const st_place *p, const char *pipeline, size_t index);
/* Lecture seule, dans le fil disque. Même volume et même réserve que la pause.
 * pipeline nul : volume des journaux de la Station. Aucune identité persistante. */
typedef struct {
    uint64_t disque, libre, reserve, engage;
    bool systeme, actif, depot;
} st_place_volume;
[[nodiscard]] bool st_place_prevision(st_place *p, const char *pipeline, size_t index, st_place_volume *v);
/* Enregistrer désormais sur le disque du système, pour chaque dossier dont le disque est absent en ce moment. Pris en
 * compte au passage suivant. */
void st_place_accepter(st_place *p);

/* Avant d'écrire `octets` dans cet enregistrement, sans toucher au disque : faux s'il est en pause, arrêté ou pas
 * encore mesuré, ou si la réserve serait touchée ; il est alors en pause dès cet appel. Disque illisible : vrai, l'écriture
 * dira pourquoi elle échoue. */
bool st_place_prendre(st_place *p, const char *pipeline, size_t index, uint64_t octets);

/* Règle unique des gros fichiers (relecture d'une attente, clôture, reprise, réécriture), avant et pendant leur
 * écriture : place libre mesurée maintenant, moins `octets`, au moins égale à la réserve ? Refusé : remis à plus tard,
 * rien n'est perdu. Mesure le disque : dans un fil, ou là où ce fichier s'ouvre de toute façon. */
bool st_place_peut(const st_place *p, const char *pipeline, size_t index, uint64_t octets);
/* La même règle pour une grosse écriture qui n'est pas un enregistrement (sauvegarde) : `octets` de plus dans `dir`
 * laissent-ils la réserve entière ? `base` : dossier d'état. Pas mesurable : vrai. */
bool st_place_laisse(const char *base, const char *dir, uint64_t octets);
/* Place que cet enregistrement devra encore prendre pour publier ce qu'il a déjà reçu : retirée de la marge du disque, pour
 * que la clôture d'une période puisse toujours se faire, et rendre alors la place de son tampon. */
void st_place_engager(st_place *p, const char *pipeline, size_t index, uint64_t octets);

/* État du disque d'enregistrement le plus rempli (dernier passage). */
typedef enum {
    ST_PLACE_BIEN,
    ST_PLACE_PROCHE,  /* avertissement : bientôt en pause, ou des jours bientôt effacés, selon le choix */
    ST_PLACE_EFFACE,  /* des jours viennent d'être effacés */
    ST_PLACE_REMPLI,  /* au-dessus du seuil, effacer les anciens jours ne suffirait pas : rien n'est effacé */
    ST_PLACE_EN_PAUSE,
    ST_PLACE_ABSENT /* disque d'enregistrement absent : en pause, rien n'est écrit à sa place */
} st_place_niveau;
/* « bien », « proche », « efface », « rempli », « pause », « absent ». */
const char *st_place_niveau_nom(st_place_niveau n);
/* La place des jours effacés revient-elle ? Attendue : rien de plus n'est effacé pendant une heure, puis un seul jour ; nulle :
 * plus rien jusqu'à un nouveau choix ou un redémarrage. */
typedef enum { ST_PLACE_GAIN_NORMAL, ST_PLACE_GAIN_ATTENDU, ST_PLACE_GAIN_NUL } st_place_gain;
const char *st_place_gain_nom(st_place_gain g); /* « normal », « attendu », « nul » */
typedef struct {
    bool connu;
    st_place_niveau niveau;
    st_place_gain gain;
    double pct;
    uint64_t libre, reserve; /* octets */
    uint64_t engage;         /* place promise aux fichiers RINEX à finir, en plus de la réserve */
    uint32_t seuil;
    uint64_t jours; /* jours (dates) effacés faute de place depuis le démarrage */
    /* Débit mesuré sur les jours complets des sept derniers jours ; faux : pas encore de jour complet, ou heure pas sûre. */
    bool debit_connu;
    uint64_t par_jour;  /* octets par jour, tous enregistrements en marche de ce disque */
    uint32_t restants;  /* jours avant la réserve (ou avant d'effacer), ce que la durée de conservation libère compris */
    uint32_t possibles; /* jours que ce disque peut garder en tout, réserve à part */
    uint32_t demandes;  /* plus longue durée de conservation réglée sur ce disque */
    bool alerter;       /* `restants` au plus à ST_PLACE_JOURS_ALERTER */
    int64_t depuis;     /* début de la pause (ms Unix) ; 0 : pas en pause, ou heure pas sûre */
    char absent[256]; /* dossier dont le disque est absent ; vide : aucun */
    char dernier[9]; /* le dernier, « AAAAMMJJ » ; vide : aucun */
    st_place_choix choix;
    bool lien;          /* un dossier d'enregistrement est un lien, ou ne s'ouvre pas : rien n'y est effacé */
    uint64_t etrangers; /* anciens jours laissés entiers : ils portent un fichier que la Station n'a pas écrit */
    /* Ce que le choix « effacer » ferait perdre maintenant (fait ou non), tous disques réunis. */
    struct {
        uint64_t jours, octets, attente; /* `jours` : dates ; `attente` : celles avec des fichiers jamais envoyés au dépôt */
        char premier[9], dernier[9];
    } prevu;
} st_place_etat;
void st_place_lire(const st_place *p, st_place_etat *e);
/* Débit mesuré d'un enregistrement, et place qu'il occupe ; faux : inconnu. */
bool st_place_debit(const st_place *p, const char *pipeline, size_t index, uint64_t *par_jour, uint64_t *octets);
/* Alerte à montrer (texte possédé), nullptr si tout va bien ; *grave : enregistrements en pause. */
[[nodiscard]] char *st_place_alerte(const st_place_etat *e, bool *grave);

#endif
