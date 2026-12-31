/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/*
 * Adoption d'un levé absolu : verdicts et raisons, avec leurs codes stables. PROPRE AU HUB C ET À LA STATION.
 * La décision elle-même est dans leve_controle.h ; la liste des raisons, dans leve_controle_raisons.def.
 */
#ifndef MH_LEVE_ADOPTION_H
#define MH_LEVE_ADOPTION_H

#include <stddef.h>

typedef enum { MH_LEVE_ACCEPTE, MH_LEVE_A_CONFIRMER, MH_LEVE_REFUSE } mh_leve_verdict;

typedef enum {
#define LEVE_RAISON(nom, code, controle, verdict) nom,
#define LEVE_RAISON_HUB(nom, code, verdict)	  nom,
#include "leve_controle_raisons.def"
#undef LEVE_RAISON
#undef LEVE_RAISON_HUB
	MH_LEVE_N_RAISONS
} mh_leve_raison;

typedef struct {
	mh_leve_verdict verdict;
	size_t n;
	mh_leve_raison raisons[MH_LEVE_N_RAISONS]; /* dans l'ordre de l'énumération, sans doublon */
} mh_leve_decision;

/* Codes stables : contrat de l'API, à ne pas renommer. */
const char *mh_leve_verdict_code(mh_leve_verdict v);
const char *mh_leve_raison_code(mh_leve_raison r);
/* Contrôle de la règle N (« N7 »), ou "" pour une raison propre au hub. */
const char *mh_leve_raison_controle(mh_leve_raison r);
/* Verdict que cette raison impose à elle seule. */
mh_leve_verdict mh_leve_raison_verdict(mh_leve_raison r);

#endif
