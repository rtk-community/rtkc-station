/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Démarrage quand station.toml est refusé (propre au C). La Station garde à côté de lui la dernière
 * configuration avec laquelle elle a marché une minute (« .station.toml.derniere-bonne », 0600) :
 *   - elle existe et reste valable : la Station tourne avec elle et continue de diffuser ;
 *   - sinon : aucune chaîne, la page seule s'ouvre et propose les copies valables. Elle garde l'adresse et le
 *     mot de passe du fichier refusé ; s'ils ne peuvent pas être lus, elle reste sur la machine.
 * Si le fichier refusé donne une autre position, hauteur ou antenne que la configuration qui tourne, la chaîne concernée ne
 * diffuse plus (quarantaine, « .station.toml.quarantaine »), jusqu'à ce que le fichier soit accepté ou qu'une personne
 * confirme l'ancienne position. Si la position ne s'y lit pas, la diffusion continue avec une alerte critique.
 * Dans les deux cas, station.toml n'est jamais réécrit sans une demande faite dans la page. */
#ifndef ST_SECOURS_H
#define ST_SECOURS_H

#include "station/st_json.h"
#include "station/st_mode.h"

typedef enum { ST_SECOURS_NON = 0, ST_SECOURS_BONNE, ST_SECOURS_REPARATION } st_secours_mode;

/* st_mode_load, puis les secours ci-dessus. `err` : raison du refus de station.toml. Faux seulement si la
 * mémoire manque. `out` est à libérer (st_config_free). */
[[nodiscard]] bool st_secours_charger(const char *path, const char *base, st_mode edition_mode, st_config *out,
                                      st_secours_mode *mode, ge_ds *err);
/* La page seule reste sur la machine : son adresse ou son mot de passe n'ont pas pu être lus. */
bool st_secours_locale(void);
/* La Station marche avec station.toml : il devient la dernière configuration bonne. */
void st_secours_retenir(const char *path);
/* Une copie est gardée à côté de `path` : la Station a déjà été réglée, ce n'est pas un premier démarrage. */
bool st_secours_existe(const char *path);
/* La configuration en place est de nouveau acceptée. */
bool st_secours_repare(const char *path, const char *base, st_mode edition_mode);
/* Le fichier, toujours refusé, donne maintenant une autre position : une chaîne de plus est à taire (relance). */
bool st_secours_position_change(const char *path);
/* L'ancienne position de cette chaîne est la bonne : elle diffuse de nouveau au prochain démarrage. */
[[nodiscard]] bool st_secours_confirmer(const char *path, const char *pipeline, ge_ds *err);
/* Remet une copie valable à la place de station.toml, gardé sous « station.toml.refusee-<date> ». */
[[nodiscard]] bool st_secours_remettre(const char *path, const char *base, st_mode edition_mode, const char *copie, ge_ds *err);

/* Page ouverte ailleurs que demandé : `ouverte` nullptr si elle ne l'est nulle part ; `demandee` nullptr
 * quand tout est rentré dans l'ordre. `cause` : port_pris, adresse_absente ou autre (traduit par la page). */
void st_secours_page(const char *demandee, const char *ouverte, const char *cause);

/* Pour /api/status : nullptr quand il n'y a rien à dire. `detail` : visiteur autorisé (raison, copies). */
sj *st_secours_json(bool detail);
/* Condition de surveillance, 0 à 2 : clé, niveau et message, valables jusqu'au prochain appel du module. */
typedef struct {
    const char *key, *level, *message;
} st_secours_cond;
size_t st_secours_conditions(st_secours_cond out[2]);
void st_secours_clear(void);

#endif
