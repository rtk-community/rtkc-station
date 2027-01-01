/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Règle N du levé absolu : voir leve_controle.h. */
#include "leve_controle.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chrono.h"
#include "leve_outils.h"
#include "text.h"

#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_station.h"
#include "gnss_engine/ge_frames.h"

#include "mh_common.h"

/* ------------------------------------------------------------------ décision */

mh_leve_mesures mh_leve_mesures_vides(void)
{
	return (mh_leve_mesures){.satellites_ecartes = NAN, .epoques = NAN, .duree_h = NAN, .trou_h = NAN, .duree_calcul_h = NAN, .trou_calcul_h = NAN,
				 .part_calculee = NAN, .pas_calcul_s = NAN, .part_5gps = NAN, .part_4gal = NAN, .part_4gal_calcul = NAN,
				 .ecart_plan_m = NAN, .ecart_haut_m = NAN, .moyenne_plan_m = NAN, .moyenne_haut_m = NAN,
				 .moities_plan_m = NAN, .moities_haut_m = NAN, .c_plan_m = NAN, .c_haut_m = NAN,
				 .fin_plan_m = NAN, .fin_haut_m = NAN, .sigma_plan_m = NAN, .sigma_haut_m = NAN, .autonome_plan_m = NAN, .fixees = NAN,
				 .total = NAN,
				 .base = {.hauteur_leve_m = NAN, .hauteur_base_m = NAN, .reference_m = NAN, .annoncee_m = NAN}};
}

/* Ni négative ni NaN ; l'infini est au-delà de tout seuil. */
static bool mesure(double v)
{
	return v >= 0.0;
}

/* Une part : de 0 à 1. */
static bool part(double v)
{
	return v >= 0.0 && v <= 1.0;
}

typedef enum { BON, AU_DELA, TROP } niveau;

static niveau depasse(double plan, double haut, double s_plan, double s_haut)
{
	return plan > MH_LEVE_REFUS_M || haut > MH_LEVE_REFUS_M ? TROP : plan > s_plan || haut > s_haut ? AU_DELA : BON;
}

void mh_leve_seuil_c(const mh_leve_mesures *m, double *plan, double *haut)
{
	double p = isnan(m->c_plan_m) ? MH_LEVE_C_PLAN_M : m->c_plan_m, h = isnan(m->c_haut_m) ? MH_LEVE_C_HAUT_M : m->c_haut_m;
	*plan = p >= MH_LEVE_PLAN_M && p <= MH_LEVE_C_PLAN_MAX_M ? p : MH_LEVE_PLAN_M;
	*haut = h >= MH_LEVE_HAUT_M && h <= MH_LEVE_C_HAUT_MAX_M ? h : MH_LEVE_HAUT_M;
}

static bool jours_egaux(const mh_leve_jours *a, const mh_leve_jours *b)
{
	return a->n > 0 && a->n <= MH_LEVE_JOURS_MAX && a->n == b->n && !memcmp(a->j, b->j, a->n * sizeof a->j[0]);
}

static bool autre_jour(const mh_leve_jours *produit, const mh_leve_jours *jour)
{
	return !produit->sans_objet && !jours_egaux(produit, jour);
}

/* Deux familles différentes parmi celles qui sont connues. */
static bool familles_melangees(const mh_leve_mesures *m)
{
	const mh_leve_famille f[3] = {m->famille_orbites, m->famille_horloges, m->famille_biais};
	bool vue[4] = {false};
	for (size_t i = 0; i < 3; i++)
		vue[(unsigned)f[i] < 4 ? f[i] : MH_LEVE_FAMILLE_INCONNUE] = true;
	return vue[MH_LEVE_MELANGE] || (vue[MH_LEVE_RAPIDE] && vue[MH_LEVE_FINAL]);
}

/* Le calcul ne se tait pas : durée ou trou inconnu d'un côté, rien ne les remplace, sauf pour un ancien levé. */
double mh_leve_duree(const mh_leve_mesures *m)
{
	if (m->ancien_calcul)
		return m->duree_h;
	double court = fmin(m->duree_h, m->duree_calcul_h), longue = fmax(m->duree_h, m->duree_calcul_h);
	return mesure(m->duree_h) && mesure(m->duree_calcul_h) && !isinf(longue) ? court : (double)NAN;
}

double mh_leve_trou(const mh_leve_mesures *m)
{
	if (m->ancien_calcul)
		return m->trou_h;
	return mesure(m->trou_h) && mesure(m->trou_calcul_h) ? fmax(m->trou_h, m->trou_calcul_h) : (double)NAN;
}

/* Hub : ce que la base est devenue depuis le levé. */
static void controler_base(const mh_leve_base *b, bool r[MH_LEVE_N_RAISONS])
{
	r[MH_LEVE_BASE_ARCHIVEE] = b->archivee;
	r[MH_LEVE_ANTENNE_AUTRE] = b->antenne_autre;
	r[MH_LEVE_REPERE_HAUTEUR] = b->repere && b->hauteur_changee;
	/* Hauteur donnée après un levé fait sans elle : une déclaration, pas un changement. */
	r[MH_LEVE_HAUTEUR] = !b->repere && b->hauteur_changee && !isnan(b->hauteur_leve_m);
	r[MH_LEVE_DEPLACEE] = b->deplacee_le != nullptr;
	/* fmin et fmax ignorent la distance inconnue. */
	double proche = fmin(b->reference_m, b->annoncee_m), loin = fmax(b->reference_m, b->annoncee_m);
	r[MH_LEVE_TRES_LOIN] = proche > MH_LEVE_TRES_LOIN_M;
	r[MH_LEVE_LOIN] = !r[MH_LEVE_TRES_LOIN] && loin > MH_LEVE_LOIN_M;
}

mh_leve_decision mh_leve_controler(const mh_leve_mesures *m)
{
	bool r[MH_LEVE_N_RAISONS] = {false};
	/* N1 */
	bool muet = m->ancien && m->antenne_dans_table == MH_LEVE_SANS_OBJET;
	bool nommee = !muet && m->antenne && !mh_survey_is_null_antenna(m->antenne, strlen(m->antenne));
	r[MH_LEVE_ANTENNE_ABSENTE] = !nommee && !muet;
	r[MH_LEVE_ANTENNE_INCONNUE] = nommee && m->antenne_dans_table != MH_LEVE_OUI;
	if (m->ancien)
		r[MH_LEVE_ANCIEN] = true;
	else {
		r[MH_LEVE_SANS_SATELLITES] = m->satellites_dans_table != MH_LEVE_OUI && m->satellites_dans_table != MH_LEVE_SANS_OBJET;
		r[MH_LEVE_ECARTES] = !mesure(m->satellites_ecartes) || m->satellites_ecartes > MH_LEVE_ECARTES_MAX;
		/* N2 */
		r[MH_LEVE_MATERIEL_CHANGE] = m->changement != MH_LEVE_NON;
		r[MH_LEVE_REGLAGE_DIFFERENT] =
		    m->reglage_differe != MH_LEVE_NON && m->reglage_differe != MH_LEVE_SANS_OBJET && m->antenne_confirmee != MH_LEVE_OUI;
		/* N3 */
		r[MH_LEVE_PRODUITS_JOUR] = autre_jour(&m->jour_orbites, &m->jour) || autre_jour(&m->jour_horloges, &m->jour) ||
					   autre_jour(&m->jour_biais, &m->jour);
		r[MH_LEVE_PRODUITS_FAMILLES] = familles_melangees(m);
		/* N4 : le pire des mesures et du calcul. Ce que le calcul n'a pas fait est dit à part. */
		double h = mh_leve_duree(m), trou = mh_leve_trou(m);
		bool duree = mesure(h) && !isinf(h);
		r[MH_LEVE_CADENCE] = m->pas_calcul_s > MH_LEVE_PAS_MAX_S + MH_LEVE_HEURE_S;
		if (m->ancien_calcul)
			r[MH_LEVE_ANCIEN] = true;
		else
			r[MH_LEVE_INCOMPLET] = !part(m->part_calculee) || m->part_calculee < MH_LEVE_PART_CALCULEE;
		r[MH_LEVE_DUREE_REFUS] = !duree || h < MH_LEVE_DUREE_REFUS_H;
		r[MH_LEVE_DUREE] = duree && !r[MH_LEVE_DUREE_REFUS] && h < MH_LEVE_DUREE_H;
		/* N5 */
		r[MH_LEVE_TROU] = !mesure(trou) || trou > MH_LEVE_TROU_H;
		/* N6 */
		r[MH_LEVE_GPS_REFUS] = !part(m->part_5gps) || m->part_5gps < MH_LEVE_PART_GPS_REFUS;
		r[MH_LEVE_GPS] = !r[MH_LEVE_GPS_REFUS] && m->part_5gps < MH_LEVE_PART_GPS;
		/* N9 */
		bool moities = mesure(m->moities_plan_m) && mesure(m->moities_haut_m);
		double c_plan, c_haut;
		mh_leve_seuil_c(m, &c_plan, &c_haut);
		niveau n9 = moities ? depasse(m->moities_plan_m, m->moities_haut_m, c_plan, c_haut) : BON;
		r[MH_LEVE_MOITIES_REFUS] = n9 == TROP;
		r[MH_LEVE_MOITIES] = n9 == AU_DELA;
		r[MH_LEVE_SANS_MOITIE] = !moities;
		/* N9, fin des mesures : jamais un refus à elle seule. */
		bool fin = mesure(m->fin_plan_m) && mesure(m->fin_haut_m);
		r[MH_LEVE_FIN] = fin && (m->fin_plan_m > MH_LEVE_FIN_M || m->fin_haut_m > MH_LEVE_FIN_M);
		r[MH_LEVE_SANS_FIN] = !fin && !m->ancien_calcul;
	}
	/* N7. Deux positions exactement égales : le même calcul fait deux fois, donc pas de second avis. */
	bool ecart = mesure(m->ecart_plan_m) && mesure(m->ecart_haut_m);
	niveau n7 = ecart ? depasse(m->ecart_plan_m, m->ecart_haut_m, MH_LEVE_PLAN_M, MH_LEVE_HAUT_M) : BON;
	r[MH_LEVE_ECART_REFUS] = n7 == TROP;
	r[MH_LEVE_ECART] = n7 == AU_DELA;
	/* Galileo observé ne suffit pas : sans orbite, horloge ou antenne, il n'a pas servi. */
	bool observe = part(m->part_4gal) && m->part_4gal >= MH_LEVE_PART_GALILEO;
	bool employe = m->ancien_calcul || (part(m->part_4gal_calcul) && m->part_4gal_calcul >= MH_LEVE_PART_GALILEO);
	r[MH_LEVE_SANS_CONTROLE] = !ecart || !observe || !employe ||
				   !(m->ecart_plan_m > 0.0 || m->ecart_haut_m > 0.0);
	/* N8 */
	if (m->moyenne_retenue != MH_LEVE_NON && !(m->ancien && m->moyenne_retenue == MH_LEVE_INCONNU)) {
		niveau n8 = mesure(m->moyenne_plan_m) && mesure(m->moyenne_haut_m)
				? depasse(m->moyenne_plan_m, m->moyenne_haut_m, MH_LEVE_PLAN_M, MH_LEVE_HAUT_M)
				: TROP;
		r[MH_LEVE_MOYENNE_REFUS] = n8 == TROP;
		r[MH_LEVE_MOYENNE] = n8 == AU_DELA;
	}
	/* N10 */
	bool sigma = mesure(m->sigma_plan_m) && mesure(m->sigma_haut_m);
	niveau n10 = sigma ? depasse(m->sigma_plan_m, m->sigma_haut_m, MH_LEVE_PLAN_M, MH_LEVE_HAUT_M) : BON;
	r[MH_LEVE_SIGMA_REFUS] = n10 == TROP;
	r[MH_LEVE_SIGMA] = n10 == AU_DELA;
	r[MH_LEVE_SANS_SIGMA] = !sigma;
	/* N11 : rien à dire de plus d'une antenne déjà refusée. */
	if (nommee && !r[MH_LEVE_ANTENNE_INCONNUE]) {
		r[MH_LEVE_SANS_RADOME] = m->radome_exact != MH_LEVE_OUI;
		r[MH_LEVE_SANS_BANDE] = m->etalonnage_l1 != MH_LEVE_OUI || m->etalonnage_l2 != MH_LEVE_OUI;
	}
	/* N12, N13 */
	r[MH_LEVE_VOISINE] = m->voisine != MH_LEVE_NON && m->voisine != MH_LEVE_SANS_OBJET;
	if (m->autonome != MH_LEVE_SANS_OBJET) {
		r[MH_LEVE_AUTONOME_INCONNUE] = !mesure(m->autonome_plan_m);
		r[MH_LEVE_AUTONOME] = m->autonome_plan_m > MH_LEVE_AUTONOME_M;
	}
	if (m->base.connue)
		controler_base(&m->base, r);
	mh_leve_decision d = {.verdict = MH_LEVE_ACCEPTE};
	for (int i = 0; i < MH_LEVE_N_RAISONS; i++)
		if (r[i]) {
			mh_leve_verdict v = mh_leve_raison_verdict((mh_leve_raison)i);
			d.raisons[d.n++] = (mh_leve_raison)i;
			if (v > d.verdict)
				d.verdict = v;
		}
	return d;
}

/* ------------------------------------------------------------------ époques (N4 à N7) */

/* Une bande par chiffre RINEX (1 à 9) : code et phase du même signal, tous deux présents (0 vaut « absent »). */
static size_t bandes(const mh_leve_compte *c, const ge_sat_obs *s, ge_epoch t, bool avec_biais)
{
	uint32_t vues = 0;
	for (size_t i = 0; i < s->n_signals; i++) {
		const ge_obs_signal *o = &s->signals[i];
		if (!o->has_code || !o->has_phase || !isfinite(o->code) || !isfinite(o->phase) || !(o->code > 0.0 || o->code < 0.0) ||
		    !(o->phase > 0.0 || o->phase < 0.0) || o->sig.band > 9 || (vues & (1u << o->sig.band)))
			continue;
		bool ok = !avec_biais;
		for (size_t k = 0; c->biais && !ok && k < c->biais->n; k++) {
			const ge_osb_series *b = &c->biais->osb[k];
			if (!b->phase || b->sat.sys != s->sat.sys || b->sat.prn != s->sat.prn || !gc_signal_eq(b->sig, o->sig))
				continue;
			/* Période de CODE : de 0 h du jour à 0 h du lendemain, comprise. */
			for (size_t q = 0; q < b->n && !ok; q++)
				ok = ge_epoch_diff(t, b->v[q].start) >= 0.0 && ge_epoch_diff(t, b->v[q].end) <= 0.0;
		}
		if (ok)
			vues |= 1u << o->sig.band;
	}
	size_t n = 0;
	for (; vues; vues &= vues - 1)
		n++;
	return n;
}

int mh_leve_compter(mh_leve_compte *c, const ge_epoch_obs *e)
{
	double pas = c->pas_s > 0.0 ? c->pas_s : MH_LEVE_PAS_S;
	double dt = ge_epoch_diff(e->t, c->debut), q = round(dt / pas);
	if (!(q >= 0.0 && q < (double)c->max) || !(fabs(dt - q * pas) < MH_LEVE_HEURE_S) || e->n_sats == 0)
		return 0;
	size_t gps = 0, galileo = 0;
	for (size_t i = 0; i < e->n_sats; i++) {
		const ge_sat_obs *s = &e->sats[i];
		if (s->sat.sys == GC_GPS)
			gps += bandes(c, s, e->t, false) >= 2;
		else if (s->sat.sys == GC_GALILEO)
			galileo += bandes(c, s, e->t, true) >= 2;
	}
	mh_leve_rang r = {(int64_t)q, c->vues++, gps >= MH_LEVE_N_GPS, galileo >= MH_LEVE_N_GALILEO};
	if (c->n && c->v[c->n - 1].rang == r.rang) {
		c->v[c->n - 1] = r;
		return 0;
	}
	if (c->n == c->cap) {
		size_t cap = c->cap ? c->cap * 2 : 1024;
		mh_leve_rang *v = realloc(c->v, cap * sizeof *v);
		if (!v)
			return -1;
		c->v = v;
		c->cap = cap;
	}
	c->v[c->n++] = r;
	return 0;
}

static int cmp_rang(const void *a, const void *b)
{
	const mh_leve_rang *x = a, *y = b;
	return x->rang != y->rang ? (x->rang > y->rang) - (x->rang < y->rang) : (x->ordre > y->ordre) - (x->ordre < y->ordre);
}

void mh_leve_compte_bilan(mh_leve_compte *c, mh_leve_mesures *m)
{
	double pas = c->pas_s > 0.0 ? c->pas_s : MH_LEVE_PAS_S;
	if (c->n > 1)
		qsort(c->v, c->n, sizeof *c->v, cmp_rang);
	size_t n = 0, gps = 0, galileo = 0;
	int64_t trou = 0, avant = 0;
	for (size_t i = 0; i < c->n; i++) {
		if (i + 1 < c->n && c->v[i + 1].rang == c->v[i].rang)
			continue;
		if (n && c->v[i].rang - avant - 1 > trou)
			trou = c->v[i].rang - avant - 1;
		avant = c->v[i].rang;
		n++;
		gps += c->v[i].gps;
		galileo += c->v[i].galileo;
	}
	m->epoques = (double)n;
	m->duree_h = (double)n * pas / 3600.0;
	m->trou_h = (double)trou * pas / 3600.0;
	m->part_5gps = n ? (double)gps / (double)n : 0.0;
	m->part_4gal = n ? (double)galileo / (double)n : 0.0;
}

void mh_leve_compte_free(mh_leve_compte *c)
{
	free(c->v);
	c->v = nullptr;
	c->n = c->cap = 0;
}

/* ------------------------------------------------------------------ matériel annoncé (N2) */

/* Mots séparés par un seul espace. */
static void espaces_simples(const char *s, size_t n, char *out, size_t cap)
{
	size_t k = 0;
	bool attente = false;
	for (size_t i = 0; i < n && k + 2 < cap; i++) {
		bool blanc = s[i] == ' ' || (s[i] >= '\t' && s[i] <= '\r') || s[i] == '\0';
		if (blanc) {
			attente = k > 0;
			continue;
		}
		if (attente)
			out[k++] = ' ';
		attente = false;
		out[k++] = s[i];
	}
	out[k] = '\0';
}

/* « Sans radôme » s'écrit « NONE » ou rien : la même antenne. `s` : mots séparés par un seul espace. */
static void sans_none(char *s)
{
	size_t n = strlen(s);
	if (n > 5 && !strcmp(s + n - 5, " NONE"))
		s[n - 5] = '\0';
}

bool mh_leve_meme_antenne(const char *a, const char *b)
{
	char x[64], y[64];
	espaces_simples(a ? a : "", a ? strlen(a) : 0, x, sizeof x);
	espaces_simples(b ? b : "", b ? strlen(b) : 0, y, sizeof y);
	sans_none(x);
	sans_none(y);
	return !strcmp(x, y);
}

/* `reference` : cette valeur devient celle à laquelle les suivantes sont comparées, si aucune ne l'est encore. */
static void annonce(mh_leve_materiel *m, int champ, const char *s, size_t n, bool reference)
{
	char v[132];
	espaces_simples(s, n, v, sizeof v);
	if (champ == MH_LEVE_CH_ANTENNE)
		sans_none(v);
	if (reference && !m->vu[champ]) {
		m->vu[champ] = true;
		memcpy(m->v[champ], v, sizeof v);
	} else if (strcmp(m->v[champ], v) != 0)
		m->change = true;
}

static bool ligne_suivante(const char *t, size_t n, size_t *pos, const char **l, size_t *ll)
{
	if (*pos >= n)
		return false;
	const char *f = memchr(t + *pos, '\n', n - *pos);
	*l = t + *pos;
	*ll = f ? (size_t)(f - *l) : n - *pos;
	*pos += *ll + (f ? 1 : 0);
	if (*ll && (*l)[*ll - 1] == '\r')
		(*ll)--;
	return true;
}

/* Étiquette d'une ligne d'en-tête (colonne 61). */
static bool etiquette(const char *l, size_t n, const char *nom)
{
	size_t a = 60, k = strlen(nom);
	while (a < n && l[a] == ' ')
		a++;
	while (n > a && (l[n - 1] == ' ' || l[n - 1] == '\r'))
		n--;
	return n - a == k && n > a && !memcmp(l + a, nom, k);
}

static void ligne_materiel(mh_leve_materiel *m, const char *l, size_t n, bool reference)
{
	static const struct {
		const char *nom;
		int champ;
		size_t largeur; /* une nouvelle version du logiciel du récepteur n'est pas un autre récepteur */
	} LIGNES[] = {{"ANT # / TYPE", MH_LEVE_CH_ANTENNE, 60},
		      {"REC # / TYPE / VERS", MH_LEVE_CH_RECEPTEUR, 40},
		      {"ANTENNA: DELTA H/E/N", MH_LEVE_CH_HAUTEUR, 60},
		      {"MARKER NAME", MH_LEVE_CH_STATION, 60},
		      {"MARKER NUMBER", MH_LEVE_CH_NUMERO, 60}};
	if (n <= 60)
		return;
	for (size_t i = 0; i < sizeof LIGNES / sizeof *LIGNES; i++)
		if (etiquette(l, n, LIGNES[i].nom)) {
			annonce(m, LIGNES[i].champ, l, LIGNES[i].largeur, reference);
			if (reference && LIGNES[i].champ == MH_LEVE_CH_ANTENNE && !m->antenne[0])
				espaces_simples(l + 20, 20, m->antenne, sizeof m->antenne);
			return;
		}
}

static size_t entier(const char *l, size_t n, size_t a, size_t largeur)
{
	size_t v = 0;
	for (size_t i = a; i < a + largeur && i < n; i++)
		if (l[i] >= '0' && l[i] <= '9')
			v = v * 10 + (size_t)(l[i] - '0');
		else if (l[i] != ' ')
			return 0;
	return v;
}

void mh_leve_materiel_rinex(mh_leve_materiel *m, const char *t, size_t n)
{
	size_t pos = 0, ll;
	const char *l;
	bool premier = m->fichiers++ == 0;
	/* En-tête : la première ligne de chaque sorte compte. Fichiers suivants : comparés au premier. */
	while (ligne_suivante(t, n, &pos, &l, &ll) && !etiquette(l, ll, "END OF HEADER")) {
		bool change = m->change;
		ligne_materiel(m, l, ll, premier);
		if (premier)
			m->change = change;
	}
	/* Épisodes (drapeau 2 à 6) : leurs lignes sont des lignes d'en-tête. */
	while (ligne_suivante(t, n, &pos, &l, &ll)) {
		if (!ll || l[0] != '>')
			continue;
		size_t drapeau = entier(l, ll, 31, 1), k = entier(l, ll, 32, 3);
		while (k-- && ligne_suivante(t, n, &pos, &l, &ll))
			if (drapeau > 1)
				ligne_materiel(m, l, ll, false);
	}
}

/* Charge de 1007 ou 1008 : numéro de station, texte, réglage, puis numéro de série (1008). */
static void message_1008(mh_leve_materiel *m, const uint8_t *p, size_t n)
{
	if (n < 5 || (size_t)p[3] + 5 > n)
		return;
	const char *nom = (const char *)p + 4;
	size_t k = p[3];
	char v[128];
	char serie[64] = "";
	if (gc_msg_type(p, n) == 1008 && 6 + k <= n && 6 + k + p[5 + k] <= n)
		espaces_simples((const char *)p + 6 + k, p[5 + k], serie, sizeof serie);
	char type[60];
	espaces_simples(nom, k, type, sizeof type);
	sans_none(type);
	int l = snprintf(v, sizeof v, "%s / %s", type, serie);
	annonce(m, MH_LEVE_CH_1008, v, l > 0 ? strlen(v) : 0, true);
	if (!m->antenne[0])
		espaces_simples(nom, k, m->antenne, sizeof m->antenne);
}

static void message_1033(mh_leve_materiel *m, const uint8_t *p, size_t n)
{
	gc_receiver_info i;
	if (gc_decode_1033(p, n, &i) != GC_OK)
		return;
	annonce(m, MH_LEVE_CH_ANTENNE, i.antenna.s, i.antenna.len, true);
	annonce(m, MH_LEVE_CH_NUMERO, i.antenna_serial.s, i.antenna_serial.len, true);
	annonce(m, MH_LEVE_CH_RECEPTEUR, i.receiver.s, i.receiver.len, true);
	annonce(m, MH_LEVE_CH_STATION, i.receiver_serial.s, i.receiver_serial.len, true);
	if (!m->antenne[0])
		espaces_simples(i.antenna.s, i.antenna.len, m->antenne, sizeof m->antenne);
}

int mh_leve_materiel_rtcm(mh_leve_materiel *m, const uint8_t *octets, size_t n)
{
	gc_framer f;
	gc_framer_init(&f);
	int rc = 0;
	for (size_t a = 0; a < n && rc == 0; a += 4096) {
		if (gc_framer_push(&f, octets + a, n - a < 4096 ? n - a : 4096) != GC_OK) {
			rc = -1;
			break;
		}
		gc_frame t;
		while (gc_framer_next_frame(&f, &t) == GC_OK) {
			size_t d, l;
			gc_frame_payload(t.raw, t.len, &d, &l);
			const uint8_t *p = t.raw + d;
			uint16_t type = gc_msg_type(p, l);
			if (type == 1007 || type == 1008)
				message_1008(m, p, l);
			else if (type == 1033)
				message_1033(m, p, l);
			else if (type == 1006 && l >= 21) {
				char h[24];
				snprintf(h, sizeof h, "%u", (unsigned)p[19] << 8 | p[20]); /* hauteur, 0,1 mm */
				annonce(m, MH_LEVE_CH_1006, h, strlen(h), true);
			}
		}
	}
	gc_framer_free(&f);
	return rc;
}

/* ------------------------------------------------------------------ produits (N3) */

void mh_leve_jours_ajouter(mh_leve_jours *l, int32_t jour)
{
	size_t k = 0;
	if (l->n > MH_LEVE_JOURS_MAX)
		return;
	while (k < l->n && l->j[k] < jour)
		k++;
	if (k < l->n && l->j[k] == jour)
		return;
	if (l->n == MH_LEVE_JOURS_MAX) {
		l->n = MH_LEVE_JOURS_MAX + 1; /* trop : jamais égal à une autre liste */
		return;
	}
	memmove(l->j + k + 1, l->j + k, (l->n - k) * sizeof l->j[0]);
	l->j[k] = jour;
	l->n++;
}

void mh_leve_jours_ecrire(const mh_leve_jours *l, char *out, size_t cap)
{
	size_t k = 0, n = l->n < MH_LEVE_JOURS_MAX ? l->n : MH_LEVE_JOURS_MAX;
	if (!n)
		snprintf(out, cap, "inconnu");
	for (size_t i = 0; i < n && k < cap; i++) {
		int w = snprintf(out + k, cap - k, "%s%04d-%03d", i ? "," : "", (int)(l->j[i] / 1000), (int)(l->j[i] % 1000));
		k += w > 0 ? (size_t)w : 0;
	}
}

bool mh_leve_jours_lire(const char *s, mh_leve_jours *l)
{
	*l = (mh_leve_jours){0};
	if (!strcmp(s, "inconnu"))
		return true;
	if (!strcmp(s, "sans_objet")) {
		l->sans_objet = true;
		return true;
	}
	for (;; s++) {
		int32_t v = 0;
		for (int i = 0; i < 8; i++, s++) {
			if (i == 4 ? *s != '-' : !(*s >= '0' && *s <= '9'))
				return false;
			if (i != 4)
				v = v * 10 + (*s - '0');
		}
		if (v % 1000 < 1 || v % 1000 > 366)
			return false;
		mh_leve_jours_ajouter(l, v);
		if (!*s)
			return true;
		if (*s != ',')
			return false;
	}
}

const char *mh_leve_famille_nom(mh_leve_famille f)
{
	return f == MH_LEVE_RAPIDE ? "rapide" : f == MH_LEVE_FINAL ? "final" : f == MH_LEVE_MELANGE ? "melange" : "inconnue";
}

/* Champs entiers puis secondes d'une date « AAAA MM JJ hh mm ss.s », en secondes depuis 1970 sans saut. */
static bool date_civile(const char *s, size_t n, double *t)
{
	double v[6];
	size_t pos = 0, a, l;
	for (int i = 0; i < 6; i++)
		if (!mh_next_word(s, n, &pos, &a, &l) || mh_parse_f64(s + a, l, &v[i]) || !(v[i] >= 0.0 && v[i] < 10000.0) ||
		    (i < 5 && v[i] != floor(v[i])))
			return false;
	if (v[0] < 1980.0 || v[1] < 1.0 || v[1] > 12.0 || v[2] < 1.0 || v[2] > 31.0 || v[3] > 24.0 || v[4] > 59.0 || v[5] > 60.0)
		return false;
	*t = (double)mh_days_from_civil((int64_t)v[0], (int64_t)v[1], (int64_t)v[2]) * 86400.0 + v[3] * 3600.0 + v[4] * 60.0 + v[5];
	return true;
}

/* « AAAA:JJJ:SSSSS », ou « AA:JJJ:SSSSS » (jusqu'à 50 : années 2000). Date ouverte (zéros) : illisible. */
static bool date_sinex(const char *s, size_t n, double *t)
{
	double v[3];
	size_t a = 0, k = 0;
	for (size_t i = 0; i <= n; i++) {
		if (i < n && s[i] != ':')
			continue;
		if (k == 3 || mh_parse_f64(s + a, i - a, &v[k]) || !(v[k] >= 0.0 && v[k] <= 86400.0) || v[k] != floor(v[k]))
			return false;
		k++;
		a = i + 1;
	}
	if (k != 3 || v[1] < 1.0 || v[1] > 366.0)
		return false;
	double an = v[0] >= 100.0 ? v[0] : v[0] <= 50.0 ? v[0] + 2000.0 : v[0] + 1900.0;
	if (an < 1980.0 || an > 9999.0)
		return false;
	*t = (double)(mh_days_from_civil((int64_t)an, 1, 1) + (int64_t)v[1] - 1) * 86400.0 + v[2];
	return true;
}

static bool commence(const char *l, size_t n, const char *s)
{
	size_t k = strlen(s);
	return n >= k && !memcmp(l, s, k);
}

static bool lettre(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* Mot entier, sans égard à la casse (`mot` en minuscules). */
static bool contient_mot(const char *l, size_t n, const char *mot)
{
	size_t k = strlen(mot);
	for (size_t i = 0; i + k <= n; i++) {
		size_t j = 0;
		while (j < k && (l[i + j] | 32) == mot[j])
			j++;
		if (j == k && (i == 0 || !lettre(l[i - 1])) && (i + k == n || !lettre(l[i + k])))
			return true;
	}
	return false;
}

/* Dates d'une ligne de produit : aucune (*nd nul), une époque (SP3, CLK), ou un début et une fin (BIA). Faux : illisible. */
static bool dates_produit(mh_leve_genre genre, const char *l, size_t ll, double d[2], size_t *nd)
{
	bool lisible = true;
	*nd = 0;
	if (genre == MH_LEVE_SP3 && commence(l, ll, "* ")) {
		lisible = date_civile(l + 1, ll - 1, &d[0]);
		*nd = 1;
	} else if (genre == MH_LEVE_CLK && commence(l, ll, "AS ")) {
		lisible = ll > 8 && date_civile(l + 8, ll - 8, &d[0]);
		*nd = 1;
	} else if (genre == MH_LEVE_BIA && commence(l, ll, " OSB ")) {
		size_t q = 35, a, k;
		for (; *nd < 2 && lisible; (*nd)++)
			lisible = mh_next_word(l, ll < 64 ? ll : 64, &q, &a, &k) && date_sinex(l + a, k, &d[*nd]);
	}
	return lisible;
}

bool mh_leve_produit_couvre(mh_leve_genre genre, const char *t, size_t n, double a, double b, double *jusqu_a)
{
	/* `atteint` : jusqu'où le produit va sans trou. Lignes dans l'ordre du temps, comme dans tout produit. */
	double atteint = NAN;
	size_t pos = 0, ll;
	const char *l;
	while (ligne_suivante(t, n, &pos, &l, &ll)) {
		double d[2];
		size_t nd;
		if (!dates_produit(genre, l, ll, d, &nd) || !nd || d[nd - 1] < a - MH_LEVE_PRODUIT_PAS_S)
			continue;
		if (d[0] <= (isnan(atteint) ? a : atteint) + MH_LEVE_PRODUIT_PAS_S)
			atteint = fmax(atteint, d[nd - 1]);
	}
	*jusqu_a = fmax(atteint, a);
	return atteint >= b - MH_LEVE_PRODUIT_PAS_S;
}

void mh_leve_produit_lire(mh_leve_produit *p, mh_leve_genre genre, const char *t, size_t n)
{
	double premier = INFINITY, dernier = -INFINITY;
	bool rapide = false, final = false;
	size_t pos = 0, ll, no = 0;
	const char *l;
	while (ligne_suivante(t, n, &pos, &l, &ll)) {
		if (no++ < 200) {
			rapide = rapide || contient_mot(l, ll, "rapid");
			final = final || contient_mot(l, ll, "final");
		}
		double d[2];
		size_t nd;
		bool lisible = dates_produit(genre, l, ll, d, &nd);
		if (!lisible)
			p->illisible = true;
		for (size_t i = 0; lisible && i < nd; i++) {
			premier = fmin(premier, d[i]);
			dernier = fmax(dernier, d[i]);
		}
	}
	/* Un jour au moins ; minuit de fin compte pour la veille. */
	for (double j = floor(premier / 86400.0); isfinite(premier) && p->jours.n <= MH_LEVE_JOURS_MAX; j += 1.0) {
		int64_t y, m, jm;
		mh_civil_from_days((int64_t)j, &y, &m, &jm);
		mh_leve_jours_ajouter(&p->jours, (int32_t)(y * 1000 + (int64_t)j - mh_days_from_civil(y, 1, 1) + 1));
		if (!((j + 1.0) * 86400.0 < dernier))
			break;
	}
	if (!isfinite(premier))
		p->illisible = true;
	mh_leve_famille f = rapide == final ? MH_LEVE_FAMILLE_INCONNUE : rapide ? MH_LEVE_RAPIDE : MH_LEVE_FINAL;
	if (!p->lu || p->famille == MH_LEVE_FAMILLE_INCONNUE)
		p->famille = f;
	else if (f != MH_LEVE_FAMILLE_INCONNUE && f != p->famille)
		p->famille = MH_LEVE_MELANGE;
	p->lu = true;
}

void mh_leve_produit_bilan(const mh_leve_produit *p, mh_leve_jours *jours, mh_leve_famille *famille)
{
	*jours = p->lu && !p->illisible ? p->jours : (mh_leve_jours){.sans_objet = !p->lu};
	*famille = p->famille;
}

/* ------------------------------------------------------------------ antennes (N1, N11) */

void mh_leve_antenne_mesurer(const ge_antex *atx, const char *antenne, mh_leve_mesures *m)
{
	ge_antenna_match how = GE_ANTENNA_MATCH_EXACT;
	const ge_antenna_model *a = nullptr;
	if (atx && antenne && !mh_survey_is_null_antenna(antenne, strlen(antenne)))
		a = ge_antex_receiver_or_no_radome(atx, antenne, strlen(antenne), "", 0, &how);
	m->antenne_dans_table = a ? MH_LEVE_OUI : MH_LEVE_NON;
	m->radome_exact = a && how == GE_ANTENNA_MATCH_EXACT ? MH_LEVE_OUI : MH_LEVE_NON;
	m->etalonnage_l1 = a && ge_antenna_pco(a, (ge_ant_key){'G', 1}) ? MH_LEVE_OUI : MH_LEVE_NON;
	m->etalonnage_l2 = a && ge_antenna_pco(a, (ge_ant_key){'G', 2}) ? MH_LEVE_OUI : MH_LEVE_NON;
}

size_t mh_leve_satellites_sans_antenne(const ge_sp3 *sp3, const ge_clock_file *clk, const ge_antex *atx, ge_epoch t,
				       gc_sat *out, size_t cap)
{
	size_t n = 0;
	for (size_t i = 0; i < sp3->n_sats; i++) {
		gc_sat s = sp3->sats[i].sat;
		if ((s.sys != GC_GPS && s.sys != GC_GALILEO) || !sp3->sats[i].n)
			continue;
		const ge_clk_series *c = ge_clk_series_of(clk, s);
		if ((clk && (!c || !c->n)) || ge_antex_satellite_utile(atx, s, t))
			continue;
		if (n < cap)
			out[n] = s;
		n++;
	}
	return n;
}

/* ------------------------------------------------------------------ écarts (N7 à N9) */

bool mh_leve_position_retenue(const mh_leve_position *p, double pos[3], bool *moyenne)
{
	*moyenne = false;
	if (!p || !p->solution)
		return false;
	*moyenne = p->moyenne && p->solutions > 0.0 && p->fixees / p->solutions >= 0.5;
	memcpy(pos, *moyenne ? p->fixee : p->derniere, 3 * sizeof *pos);
	return true;
}

void mh_leve_ecart(const double a[3], const double b[3], double *plan, double *haut)
{
	double enu[3];
	mh_ppp_offset_enu(a, b, enu);
	*plan = hypot(enu[0], enu[1]);
	*haut = fabs(enu[2]);
}

static void ecart_retenues(const mh_leve_position *a, const mh_leve_position *b, double *plan, double *haut)
{
	double x[3], y[3];
	bool m;
	*plan = *haut = NAN;
	if (mh_leve_position_retenue(a, x, &m) && mh_leve_position_retenue(b, y, &m))
		mh_leve_ecart(x, y, plan, haut);
}

void mh_leve_galileo_bilan(double pas_galileo, double pas_couverts, mh_leve_mesures *m)
{
	m->part_4gal_calcul = mesure(pas_galileo) && pas_couverts > 0.0 ? fmin(pas_galileo / pas_couverts, 1.0) : (double)NAN;
}

void mh_leve_fin_ecart(const mh_leve_position *retenu, const mh_leve_position *fin, mh_leve_mesures *m)
{
	ecart_retenues(fin, retenu, &m->fin_plan_m, &m->fin_haut_m);
}

void mh_leve_calcul_bilan(double pas_couverts, double intervalle_s, double pas_s, double epoques, mh_leve_mesures *m)
{
	double pas = pas_s > 0.0 ? pas_s : MH_LEVE_PAS_S;
	m->duree_calcul_h = mesure(pas_couverts) ? pas_couverts * pas / 3600.0 : (double)NAN;
	m->trou_calcul_h = mesure(intervalle_s) ? fmax(round(intervalle_s / pas) - 1.0, 0.0) * pas / 3600.0 : (double)NAN;
	m->part_calculee = mesure(pas_couverts) && epoques > 0.0 ? fmin(pas_couverts / epoques, 1.0) : (double)NAN;
}

void mh_leve_ecarts(const mh_leve_position *ge, const mh_leve_position *g, bool gps_seul, const mh_leve_position *moitie1,
		    const mh_leve_position *moitie2, mh_leve_mesures *m)
{
	const mh_leve_position *p = gps_seul ? g : ge;
	double x[3];
	bool moyenne;
	ecart_retenues(ge, g, &m->ecart_plan_m, &m->ecart_haut_m);
	ecart_retenues(moitie1, moitie2, &m->moities_plan_m, &m->moities_haut_m);
	(void)!mh_leve_position_retenue(p, x, &moyenne);
	m->moyenne_retenue = moyenne ? MH_LEVE_OUI : MH_LEVE_NON;
	m->moyenne_plan_m = m->moyenne_haut_m = NAN;
	if (p && p->solution && p->moyenne)
		mh_leve_ecart(p->fixee, p->derniere, &m->moyenne_plan_m, &m->moyenne_haut_m);
}
