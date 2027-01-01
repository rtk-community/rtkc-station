/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Service du calcul de position (station-position/README.md) : attend la journée de mesures, télécharge les
 * données précises, lance le calcul à part, fait vérifier le résultat par PRIDE, et garde l'état. Il n'ouvre
 * aucun fichier reçu : ce sont les processus à part qui les lisent. Il n'applique aucune position. */
#ifndef ST_SERVICE_H
#define ST_SERVICE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "station/st_json.h"
#include "station/st_mouvement.h"
#include "station/st_produits.h"

/* L'état (st_suivi.h) et le calcul (st_calcul.h) restent derrière ce fichier : l'API de la Station a d'autres
 * noms « verdict ». */
struct event_base;

/* Niveau de promesse (protocole du levé, § 9) : 3, résultat à lire seulement, aucun bouton et aucune
 * application par l'API ; 2, applicable au clic. Seul un commit qui cite les résultats de l'épreuve le change. */
#ifndef ST_LEVE_NIVEAU
#define ST_LEVE_NIVEAU 2
#endif
/* Interrupteur unique. À 1 : épreuve du seuil PRIDE réussie (docs/pride/epreuve-seuil.md, 10 mm à plat et
 * 20 mm en hauteur). */
#ifndef ST_PRIDE_EPROUVE
#define ST_PRIDE_EPROUVE 1
#endif
/* Les deux vont ensemble : le niveau 2 écrit « Vérifiée par PRIDE », ce que seul un seuil éprouvé permet ; et un
 * seuil éprouvé dit « d'accord » au hub, ce que la page doit dire aussi. */
static_assert((ST_LEVE_NIVEAU <= 2) == (ST_PRIDE_EPROUVE != 0),
              "deux interrupteurs à basculer ensemble : ST_LEVE_NIVEAU et ST_PRIDE_EPROUVE");

/* Ce que la Station dit de sa diffusion, maintenant. */
typedef struct {
    bool retard;      /* mesures en retard ou arrêtées */
    uint64_t perdues; /* trames perdues en sortie, total */
} st_svc_diffusion;

typedef struct {
    void (*diffusion)(void *ctx, st_svc_diffusion *d);
    /* Dossier de la sortie RINEX quotidienne à 30 s de la chaîne ; faux : elle n'en a pas. */
    bool (*dossier_rinex)(void *ctx, const char *pipeline, ge_ds *dossier);
    void *ctx;
    const char *programme;                 /* celui qu'on relance pour le calcul */
    const char *pride_moteur, *pride_echange, *pride_sortie;
    /* Seuil d'accord avec PRIDE éprouvé (ST_PRIDE_EPROUVE dans le produit). Sinon le hub reçoit les écarts
     * mesurés sans « d'accord » ni « pas d'accord » (contrat 24). */
    bool seuil_eprouve;
    /* Essais seulement : adresses et certificat des téléchargements (voir st_prod_essai). */
    const st_prod_essai *produits;
    /* Un autre calcul de la Station est-il en train de télécharger ou de calculer ? nul : jamais. */
    bool (*occupe)(void *ctx);
    /* Essais : heure (ms Unix) et cadence ; 0 ou nul : réelles. */
    int64_t (*maintenant)(void *ctx);
    unsigned tic_ms;
} st_svc_env;

typedef struct st_svc st_svc;

/* `dossier` : celui du calcul (<STATION_BASE_DIR>/position). N'empêche jamais la Station de démarrer : nul
 * seulement sans mémoire. */
[[nodiscard]] st_svc *st_svc_new(struct event_base *base, const char *dossier, const st_svc_env *env);
/* Arrêt propre : processus tué et attendu, essai non compté. */
void st_svc_free(st_svc *s);
/* Un tour. La minuterie l'appelle ; les essais aussi. */
void st_svc_tic(st_svc *s);

/* L'état gardé, en JSON (etat.json) ; faux : mémoire. */
[[nodiscard]] bool st_svc_json(const st_svc *s, ge_ds *out);
/* Phrase de la dernière raison (attente, panne) ; nul : aucune, ou raison du jugement. */
const char *st_svc_raison(const st_svc *s, bool anglais);
/* Raisons du jugement sur le dernier résultat (refus ou à confirmer), en une phrase ; faux : aucune. */
[[nodiscard]] bool st_svc_jugement(const st_svc *s, bool anglais, ge_ds *out);
/* Dossier utilisable ? Faux : ne pas calculer. */
[[nodiscard]] bool st_svc_possible(const st_svc *s);
/* Avancement du téléchargement. */
void st_svc_avancement(const st_svc *s, st_prod_avance *a);

/* Ce que le clic « Calculer » fige. */
typedef struct {
    const char *pipeline;
    int64_t jour; /* jours depuis 1970 */
    bool final;   /* affiner avec les données définitives */
    const char *antenne, *radome, *serie, *recepteur;
    double hauteur_m;
    bool antenne_en_place; /* « cette antenne était déjà là ce jour-là » */
    bool definitives;      /* données définitives d'emblée (surveillance) */
} st_svc_demande;

typedef enum { ST_SVC_OK, ST_SVC_EN_COURS, ST_SVC_INVALIDE, ST_SVC_PANNE } st_svc_issue;
[[nodiscard]] st_svc_issue st_svc_lancer(st_svc *s, const st_svc_demande *d);
/* « Arrêter » : sans effet s'il n'y a rien à arrêter. */
void st_svc_arreter(st_svc *s);

/* Revient à « inactif » (surveillance : résultat noté, ou suite repartie de zéro). La table reste. */
void st_svc_oublier(st_svc *s);
/* Lien dur, sinon copie (dossiers sur deux volumes) ; `vers` est remplacé. */
[[nodiscard]] bool st_svc_poser(const char *de, const char *vers);
/* Téléchargement, calcul ou contrôle en cours. */
[[nodiscard]] bool st_svc_travaille(const st_svc *s);

/* Ce qu'un calcul terminé a donné. */
typedef enum { ST_SVC_RIEN, ST_SVC_ATTEND, ST_SVC_PRET, ST_SVC_REFUSE, ST_SVC_ECHEC } st_svc_fin;
typedef struct {
    st_svc_fin fin;
    int64_t jour;
    double itrf_m[3], etrf_m[3], sigma_m[3];
    bool etrf;            /* etrf_m rempli (zone européenne) */
    const char *pride;    /* « agreed », « not_checked » ou « disagreed » */
    const char *raison;   /* code de la panne ou du refus ; vide : aucune. Vaut jusqu'au prochain tour. */
} st_svc_bilan;
void st_svc_resume(const st_svc *s, st_svc_bilan *b);

/* Ce calcul, avec les champs du contrat d'envoi au hub (docs/station/contrat-24-position-calculee.md) qui
 * viennent de lui ; nul : rien à envoyer. */
[[nodiscard]] sj *st_svc_envoi(const st_svc *s, bool final);

/* ---- Surveillance : la position de chaque journée (sp_veille.c) ------------------------------------ */
/* Allumée d'origine seulement dans une version dont le calcul a réussi son épreuve. */
#define ST_VEILLE_DEFAUT (ST_LEVE_NIVEAU <= 2)
#define ST_VEILLE_EXTRAITS 30  /* journées mises de côté, au plus, et leur âge en jours */
#define ST_VEILLE_OCTETS (200ull << 20) /* et au plus */
#define ST_VEILLE_SUITE 120    /* journées gardées dans la suite */

/* Ce que la surveillance conclut de sa suite (st_mouvement.h) : « not_enough », « stable »,
 * « moved_suspected » ou « plate_unknown ». */
typedef struct st_veille st_veille;
typedef struct {
    /* La chaîne surveillée et son antenne ; nul si tout est là, sinon le code de ce qui manque. */
    const char *(*chaine)(void *ctx, st_svc_demande *d, ge_ds *dossier_rinex);
    /* La réserve de la carte pleine permet-elle `octets` de plus ? nul : toujours. */
    bool (*place)(void *ctx, const char *pipeline, uint64_t octets);
    /* Le service du calcul lancé à la main : il passe devant. */
    bool (*manuel_occupe)(void *ctx);
    /* Une journée vient d'entrer dans la suite ; `retenues` : journées gardées avec une position ; `etat` :
     * ce que la suite dit du mouvement. nul : rien. */
    void (*calculee)(void *ctx, const st_svc *svc, const st_svc_demande *d, unsigned retenues, const char *etat);
    /* Seuils du protocole (docs/pride/seuils-surveillance.json) ; nul tant qu'ils ne sont pas choisis et
     * éprouvés : aucun mouvement n'est alors jugé. */
    const st_mv_seuils *seuils;
    /* La position diffusée, en Europe (ETRF2000) ; faux : aucune à comparer. nul : jamais. */
    bool (*diffusee)(void *ctx, double etrf[3]);
    void *ctx;
} st_veille_env;
/* `dossier` : <calcul>/surveillance. `service` : environnement du calcul (mêmes programmes et serveurs). */
[[nodiscard]] st_veille *st_veille_new(struct event_base *base, const char *dossier, const st_svc_env *service,
                                       const st_veille_env *env);
void st_veille_free(st_veille *v);
void st_veille_tic(st_veille *v);
[[nodiscard]] bool st_veille_travaille(const st_veille *v);
/* Le calcul à la main commence : la surveillance s'arrête et reprendra plus tard. */
void st_veille_ceder(st_veille *v);
[[nodiscard]] bool st_veille_regler(st_veille *v, bool allumee, bool rapide);
/* L'avis « la surveillance est allumée » a été lu. Choisir sur l'interrupteur le lit aussi. */
[[nodiscard]] bool st_veille_avis_lu(st_veille *v);
/* {"allumee","rapide","avis","manque","extraits","etat","jours":[…]} ; nul : mémoire. */
[[nodiscard]] sj *st_veille_vue(const st_veille *v);

/* « …<motif>SSS_MO.rnx|crx[.gz] » : des observations dont le pas divise 30 s. */
[[nodiscard]] bool st_svc_observations(const char *nom, const char *motif);

/* ---- Extrait à 30 s d'une journée (sp_extrait.c), dans un processus à part --------------------------- */
/* `source` (RINEX, gzip ou Hatanaka), lu au fil de l'eau, écrit à 30 s et compressé dans `vers`, pertes de
 * verrouillage reportées. Autre que « fait » : rien n'est écrit. `max` : octets en clair lus au plus (0 : le
 * plafond ordinaire). La valeur est le code de sortie de la commande. */
typedef enum { ST_EXTRAIT_FAIT = 0, ST_EXTRAIT_RATE = 1, ST_EXTRAIT_TROP_GROS = 3 } st_extrait_issue;
[[nodiscard]] st_extrait_issue st_extrait_faire(const char *source, const char *vers, unsigned long long max);
/* « rtkc-station --extraire-journee <source> <vers> [<mébioctets>] ». */
int st_extrait_commande(const char *source, const char *vers, unsigned long long max);

/* Un processus à part de ce programme : entrée et sortie sur /dev/null, erreurs dans le fichier neuf `erreur`
 * (nul : /dev/null), aucun autre descripteur, aucune variable d'environnement, aucun signal bloqué, et tué par
 * le noyau avant la diffusion. Son numéro, ou -1. */
pid_t st_svc_processus(const char *erreur, char *const argv[]);

/* ---- Appliquer, au clic seulement ------------------------------------------------------------------ */
typedef struct {
    double ecef_m[3];
    char repere[129], origine[641];
    bool pco;          /* antenna_pco_l1_neu_mm présent */
    double pco_mm[3];
} st_svc_position;

/* Ce que l'application d'un résultat demande de savoir. */
typedef struct {
    char id[65], pipeline[33];
    bool confirmer;    /* verdict à confirmer */
    bool desaccord;    /* PRIDE ne trouve pas la même position : ni appliquée ni envoyée */
    bool pco;          /* l'étalonnage a le centre de phase L1 */
    st_svc_position apres;
    double pco_neu_mm[3];
    char antenne[21], radome[21], serie[21]; /* saisie figée au lancement */
    double hauteur_m;
} st_svc_choix;

/* Faux : aucun résultat applicable (absent, refusé, ou étape non « prêt »). */
[[nodiscard]] bool st_svc_choisir(const st_svc *s, bool final, st_svc_choix *c);
/* Note la position appliquée et celle d'avant (nul : aucune) : à appeler AVANT d'écrire station.toml. */
[[nodiscard]] bool st_svc_appliquer(st_svc *s, bool final, const st_svc_position *apres, const st_svc_position *avant);
/* L'ancienne position peut-elle être remise sur la chaîne *pipeline ? Faux si celle en service n'est plus la
 * nôtre. */
[[nodiscard]] bool st_svc_remise(const st_svc *s, const char *id, const st_svc_position *en_service, st_svc_position *avant);
[[nodiscard]] bool st_svc_remise_faite(st_svc *s);

/* ---- Contrôle par PRIDE ---------------------------------------------------------------------------- */
/* Allumé d'origine ; le choix est gardé dans <dossier>/reglages.json. */
[[nodiscard]] bool st_svc_pride_allume(const st_svc *s);
[[nodiscard]] bool st_svc_pride_regler(st_svc *s, bool allume);
[[nodiscard]] bool st_svc_pride_installe(const st_svc *s);

/* ---- Processus à part : fichiers pour PRIDE (sp_second.c) ------------------------------------------ */
#define ST_SECOND_DOSSIER "second"
#define ST_SECOND_SESSION "session.json"
enum { ST_SECOND_N = 7 }; /* mesures, éphémérides, orbites, horloges, biais, rotation, antennes */
/* Décompresse les fichiers `noms` de `dossier` dans <dossier>/second aux noms attendus par PRIDE et écrit
 * session.json (première et dernière époque, écart GPS-UTC). Faux : rien d'utilisable. */
[[nodiscard]] bool st_second_preparer(const char *dossier, const char *const noms[ST_SECOND_N]);
/* « rtkc-station --preparer-second <dossier> <7 noms> ». */
int st_second_commande(int argc, char **argv);

#endif
