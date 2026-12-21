/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Horloge de la Station (C seulement, sans équivalent Rust) : sur un Raspberry Pi sans pile
 * d'horloge, l'heure repart après une coupure de courant de la dernière heure sauvegardée, puis le
 * service de temps (chrony, systemd-timesyncd) la remet à l'heure d'un coup. Trois outils :
 *   - st_mono_ms : horloge monotone, pour mesurer les durées (trou de flux, silence d'une entrée)
 *     sans compter le saut de l'heure murale ;
 *   - st_horloge_saut : repère que l'heure murale a sauté par rapport à l'horloge monotone (heure
 *     corrigée de N secondes) ;
 *   - st_horloge_attendre : attente bornée de la synchronisation de l'heure avant le démarrage du
 *     service (ExecStartPre de rtkc-station.service), jamais indéfinie. */
#ifndef ST_HORLOGE_H
#define ST_HORLOGE_H

#include <stdint.h>

/* Écart minimal entre deux relevés pour parler d'un saut de l'heure (ms). */
#define ST_HORLOGE_SEUIL_MS 2000
/* Attente de la synchronisation par défaut et bornes acceptées (s). */
#define ST_HORLOGE_ATTENTE_S 90
#define ST_HORLOGE_ATTENTE_MAX_S 600

/* CLOCK_MONOTONIC en ms : la même horloge que st_mono_ns (station-reseau) et le diagnostic. */
int64_t st_mono_ms(void);

/* Durée entre deux instants : sur l'horloge monotone si les deux bornes y sont connues
 * (has_mono), sinon sur l'heure murale (anciens relevés, essais de parité avec le Rust). */
int64_t st_horloge_duree_ms(int64_t mur_debut, int64_t mur_fin, bool has_mono, int64_t mono_debut, int64_t mono_fin);

typedef struct {
    bool has;
    int64_t ecart_ms; /* heure murale - horloge monotone au relevé précédent */
} st_horloge_veille;

void st_horloge_veille_init(st_horloge_veille *v);
/* Saut de l'heure murale depuis le relevé précédent (ms, positif : heure avancée), 0 au premier
 * relevé ou sous le seuil (|saut| <= seuil_ms). La référence suit chaque relevé : une dérive lente
 * (ajustement progressif de chrony) ne s'accumule pas en faux saut. */
int64_t st_horloge_saut(st_horloge_veille *v, int64_t mur_ms, int64_t mono_ms, int64_t seuil_ms);

/* Message « heure corrigée de +N s » (à libérer), nullptr si mémoire épuisée. */
char *st_horloge_message_saut(int64_t saut_ms);

typedef enum {
    ST_HORLOGE_INCONNUE = -1, /* état du noyau illisible : on n'attend pas */
    ST_HORLOGE_NON_SYNCHRO = 0,
    ST_HORLOGE_SYNCHRO = 1,
} st_horloge_etat;

/* État de synchronisation vu par le noyau (adjtimex en lecture : TIME_ERROR = non synchronisée),
 * celui que chrony et systemd-timesyncd tiennent à jour. ST_HORLOGE_ETAT=synchro|non|inconnu le
 * remplace pour les essais. */
st_horloge_etat st_horloge_etat_noyau(void);

typedef st_horloge_etat (*st_horloge_sonde)(void *ctx);
typedef void (*st_horloge_dormir)(void *ctx, unsigned ms);

typedef enum {
    ST_HORLOGE_ATTENTE_SYNCHRO,  /* heure synchronisée (tout de suite ou après attente) */
    ST_HORLOGE_ATTENTE_DEPASSEE, /* délai dépassé : démarrage quand même */
    ST_HORLOGE_ATTENTE_INCONNUE, /* état illisible : démarrage sans attendre */
} st_horloge_attente;

/* Interroge `sonde` toutes les secondes, au plus max_s secondes ; *attendu_s reçoit le temps
 * attendu. Jamais plus de max_s : le service démarre toujours. */
st_horloge_attente st_horloge_attendre(unsigned max_s, st_horloge_sonde sonde, st_horloge_dormir dormir, void *ctx,
                                       unsigned *attendu_s);

/* Commande `rtkc-station --attendre-heure SECONDES` (ExecStartPre du service) : attend,
 * écrit une ligne sur la sortie d'erreur (journal du service) et rend toujours 0, sauf argument
 * invalide (2). */
int st_horloge_commande(const char *secondes);

#endif
