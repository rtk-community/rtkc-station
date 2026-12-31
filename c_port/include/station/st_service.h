/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Service du calcul de position (station-position/README.md) : attend la journée de mesures, télécharge les
 * données précises, lance le calcul à part, fait vérifier le résultat par PRIDE, et garde l'état. Il n'ouvre
 * aucun fichier reçu : ce sont les processus à part qui les lisent. Il n'applique aucune position. */
#ifndef ST_SERVICE_H
#define ST_SERVICE_H

#include <stddef.h>
#include <stdint.h>

#include "station/st_suivi.h"

struct event_base;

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
    /* Essais seulement : adresses et certificat des téléchargements (voir st_prod_essai). */
    const st_prod_essai *produits;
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

const st_suivi *st_svc_etat(const st_svc *s);
/* Dossier utilisable ? Faux : ne pas calculer. */
[[nodiscard]] bool st_svc_possible(const st_svc *s);
/* Avancement du téléchargement. */
void st_svc_avancement(const st_svc *s, st_prod_avance *a);

typedef enum { ST_SVC_OK, ST_SVC_EN_COURS, ST_SVC_INVALIDE, ST_SVC_PANNE } st_svc_issue;
/* Clic « Calculer » : `d->id` est posé ici s'il est nul. */
[[nodiscard]] st_svc_issue st_svc_lancer(st_svc *s, const st_suivi_demande *d);
/* « Arrêter » : sans effet s'il n'y a rien à arrêter. */
void st_svc_arreter(st_svc *s);
/* Note une position appliquée, ou remise : à appeler AVANT d'écrire station.toml. */
[[nodiscard]] bool st_svc_appliquer(st_svc *s, bool final, const st_suivi_position *apres, const st_suivi_position *avant);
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
