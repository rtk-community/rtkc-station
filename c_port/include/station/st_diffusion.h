/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Propre au C : une mise à jour de la Station n'est confirmée que si la base diffuse comme avant.
 * L'état d'avant vient de la surveillance (chaîne en service, muette ou non : st_monitor_run.h) ; après une
 * version qui ne le retenait pas, des relevés de cinq minutes de la page (« dernières 24 heures »). */
#ifndef ST_DIFFUSION_H
#define ST_DIFFUSION_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_state.h"

typedef struct st_diffusion st_diffusion;

/* À prendre au démarrage, avant le premier relevé de la surveillance. `applied_ms` : instant de la mise
 * à jour (ms Unix). Une chaîne qui diffusait est notée en service : son silence lève aussi l'alerte. */
[[nodiscard]] st_diffusion *st_diffusion_new(const char *state_dir, const char *config_dir,
                                             const st_pipeline_status *ps, size_t n, int64_t applied_ms);
void st_diffusion_free(st_diffusion *d);
/* Vrai si chaque chaîne qui diffusait avant diffuse encore : mesures récentes et, si elle en envoyait, une
 * sortie reliée. Une chaîne coupée dans les réglages ou en maintenance ne compte pas. */
bool st_diffusion_comme_avant(const st_diffusion *d, const st_pipeline_status *ps, size_t n, int64_t mono_ms);
/* Vrai si chaque chaîne a une sortie reliée. N'en a pas besoin une chaîne coupée dans les réglages, muette avant,
 * ou qui n'envoyait déjà rien. `d` nullptr : pas de mise à jour en attente, l'état retenu de la chaîne compte. */
bool st_diffusion_sorties(const st_diffusion *d, const char *state_dir, const st_pipeline_status *ps, size_t n);
/* Vrai si l'on sait qu'aucune chaîne ne diffusait avant : récepteur absent, muet ou à régler. */
bool st_diffusion_deja_muette(const st_diffusion *d);

#endif
