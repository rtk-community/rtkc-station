/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Codes des verdicts et des raisons d'un levé absolu : voir leve_adoption.h. */
#include "leve_adoption.h"

#define CONFIRMER MH_LEVE_A_CONFIRMER
#define REFUSER	  MH_LEVE_REFUSE

static const struct {
	const char *code, *controle;
	mh_leve_verdict verdict;
} RAISONS[MH_LEVE_N_RAISONS] = {
#define LEVE_RAISON(nom, code, controle, verdict) [nom] = {code, #controle, verdict},
#define LEVE_RAISON_HUB(nom, code, verdict)	  [nom] = {code, "", verdict},
#include "leve_controle_raisons.def"
};

static bool connue(mh_leve_raison r)
{
	return (unsigned)r < MH_LEVE_N_RAISONS;
}

const char *mh_leve_verdict_code(mh_leve_verdict v)
{
	return v == MH_LEVE_ACCEPTE ? "ok" : v == MH_LEVE_A_CONFIRMER ? "confirm" : "refused";
}

const char *mh_leve_raison_code(mh_leve_raison r)
{
	return connue(r) ? RAISONS[r].code : "unknown";
}

const char *mh_leve_raison_controle(mh_leve_raison r)
{
	return connue(r) ? RAISONS[r].controle : "";
}

mh_leve_verdict mh_leve_raison_verdict(mh_leve_raison r)
{
	return connue(r) ? RAISONS[r].verdict : MH_LEVE_REFUSE;
}
