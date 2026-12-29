/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Station qui a déjà des secrets : choisir son premier mot de passe demande d'en retaper un (propre au C).
 * Aucune valeur n'est gardée, seulement son empreinte. */
#ifndef ST_PREUVE_H
#define ST_PREUVE_H

#include <stdint.h>

#include "station/st_config.h"
#include "station/st_json.h"

/* Plus long secret accepté en réponse (un certificat ou une clé ne se retape pas). */
#define ST_PREUVE_MAX 1024

typedef struct {
    /* « source » (entrée NTRIP), « caster », « local_caster », « ntfy », « ntfy_token », « webhook »,
     * « webhook_token », « telegram », « email », « snmp », « hub », « old » (fichier que la configuration
     * ne cite plus). */
    const char *genre;
    char *hote, *montage; /* où il sert, ou nullptr ; « old » : nom du fichier dans hote */
    bool saisissable;     /* faux : lecture impossible, seule la commande de la machine reste */
    uint8_t empreinte[32];
} st_preuve;

typedef struct {
    st_preuve *v;
    size_t n;
    bool oom; /* liste incomplète : aucun essai n'est accepté */
} st_preuves;

/* Secrets de la configuration, sinon ceux restés dans `base`/secrets. Les mots de passe publics des casters
 * ouverts ne comptent pas ; ceux que l'on partage (caster local, SNMP) ne servent que s'il n'y a rien d'autre. */
void st_preuves_lire(st_preuves *p, const st_config *cfg, const char *base);
void st_preuves_free(st_preuves *p);
bool st_preuves_requises(const st_preuves *p);
/* Toutes les empreintes sont comparées, à temps constant. */
[[nodiscard]] bool st_preuves_verifier(const st_preuves *p, const char *s, size_t n);
/* [{"kind", "host", "mountpoint", "typeable"}] ; nullptr : mémoire. */
[[nodiscard]] sj *st_preuves_json(const st_preuves *p);
/* Les deux configurations envoient-elles les mêmes secrets aux mêmes endroits ? L'ordre, la chaîne et la mise en
 * pause ne comptent pas. */
[[nodiscard]] bool st_preuves_memes_acces(const st_config *a, const st_config *b);

/* Essais pour toute la Station : ST_PREUVE_LIBRES d'abord, puis un seul par ST_PREUVE_PAUSE_S. Le compte est gardé
 * dans `base` ; la pause repart au démarrage, sans dépendre de l'horloge. `now` en nanosecondes monotones. */
#define ST_PREUVE_LIBRES 5u
#define ST_PREUVE_PAUSE_S 30u
typedef struct {
    unsigned essais;
    uint64_t depuis;
} st_preuve_essais;
void st_preuve_essais_lire(st_preuve_essais *e, const char *base, uint64_t now);
/* Secondes à attendre, 0 si un essai est possible. */
[[nodiscard]] uint64_t st_preuve_essais_attente(const st_preuve_essais *e, uint64_t now);
/* À appeler avant de vérifier ; faux si le compte n'a pas pu être écrit. Au plus ST_PREUVE_LIBRES écritures. */
[[nodiscard]] bool st_preuve_essais_compter(st_preuve_essais *e, const char *base, uint64_t now);
void st_preuve_essais_effacer(st_preuve_essais *e, const char *base);

#endif
