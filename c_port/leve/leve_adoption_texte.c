/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Valeurs de la règle N et textes de la décision : voir leve_adoption_texte.h. */
#include "leve_adoption_texte.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "leve_outils.h"
#include "text.h"

/* ------------------------------------------------------------------ clés */

typedef enum { TEXTE, REPONSE, JOURS, FAMILLE, NOMBRE, ENTIER } genre;

#define CLE(champ, genre, groupes) {#champ, genre, offsetof(mh_leve_mesures, champ), groupes}
#define N MH_LEVE_CLES_N
#define M MH_LEVE_CLES_MESURES
#define E MH_LEVE_CLES_ECARTS
static const struct {
	const char *nom;
	genre genre;
	size_t champ;
	unsigned groupes;
} CLES[] = {
    CLE(antenne, TEXTE, N),
    CLE(antenne_dans_table, REPONSE, N | M),
    CLE(satellites_dans_table, REPONSE, N),
    CLE(satellites_ecartes, ENTIER, N),
    CLE(changement, REPONSE, N | M),
    CLE(reglage_differe, REPONSE, N | M),
    CLE(antenne_confirmee, REPONSE, N),
    CLE(jour, JOURS, N),
    CLE(jour_orbites, JOURS, N | M),
    CLE(jour_horloges, JOURS, N | M),
    CLE(jour_biais, JOURS, N | M),
    CLE(famille_orbites, FAMILLE, N | M),
    CLE(famille_horloges, FAMILLE, N | M),
    CLE(famille_biais, FAMILLE, N | M),
    CLE(epoques, ENTIER, M),
    CLE(duree_h, NOMBRE, N | M),
    CLE(trou_h, NOMBRE, N | M),
    CLE(part_5gps, NOMBRE, N | M),
    CLE(part_4gal, NOMBRE, N | M),
    CLE(ecart_plan_m, NOMBRE, N | E),
    CLE(ecart_haut_m, NOMBRE, N | E),
    CLE(moyenne_retenue, REPONSE, N | E),
    CLE(moyenne_plan_m, NOMBRE, N | E),
    CLE(moyenne_haut_m, NOMBRE, N | E),
    CLE(moities_plan_m, NOMBRE, N | E),
    CLE(moities_haut_m, NOMBRE, N | E),
    CLE(c_plan_m, NOMBRE, N),
    CLE(c_haut_m, NOMBRE, N),
    CLE(sigma_plan_m, NOMBRE, N | E),
    CLE(sigma_haut_m, NOMBRE, N | E),
    CLE(radome_exact, REPONSE, N | M),
    CLE(etalonnage_l1, REPONSE, N | M),
    CLE(etalonnage_l2, REPONSE, N | M),
    CLE(voisine, REPONSE, N),
    CLE(autonome_plan_m, NOMBRE, N | E),
};
#undef N
#undef M
#undef E
#undef CLE
#define N_CLES (sizeof CLES / sizeof *CLES)
#define SANS_OBJET "sans_objet"

int mh_leve_cle(const char *cle, size_t n, unsigned groupe)
{
	for (size_t i = 0; i < N_CLES; i++)
		if ((CLES[i].groupes & groupe) && strlen(CLES[i].nom) == n && !memcmp(CLES[i].nom, cle, n))
			return (int)i;
	return -1;
}

static bool famille_lire(const char *s, mh_leve_famille *f)
{
	for (int i = 0; i <= MH_LEVE_MELANGE; i++)
		if (!strcmp(s, mh_leve_famille_nom((mh_leve_famille)i))) {
			*f = (mh_leve_famille)i;
			return true;
		}
	return false;
}

/* « Sans objet » d'une distance à la position autonome (N13) : la seule clé numérique qui l'accepte. */
static bool sans_objet_autonome(mh_leve_mesures *m, int cle, const char *s)
{
	if (CLES[cle].champ != offsetof(mh_leve_mesures, autonome_plan_m) || strcmp(s, SANS_OBJET) != 0)
		return false;
	m->autonome = MH_LEVE_SANS_OBJET;
	return true;
}

bool mh_leve_poser(mh_leve_mesures *m, int cle, const char *s)
{
	if (cle < 0 || (size_t)cle >= N_CLES)
		return false;
	void *c = (char *)m + CLES[cle].champ;
	switch (CLES[cle].genre) {
	case TEXTE: *(const char **)c = s; return true;
	case REPONSE:
		*(mh_leve_reponse *)c = !strcmp(s, "1")		? MH_LEVE_OUI
					: !strcmp(s, "0")	? MH_LEVE_NON
					: !strcmp(s, SANS_OBJET) ? MH_LEVE_SANS_OBJET
								: MH_LEVE_INCONNU;
		return *(mh_leve_reponse *)c != MH_LEVE_INCONNU;
	case JOURS: return mh_leve_jours_lire(s, c);
	case FAMILLE: return famille_lire(s, c);
	case NOMBRE:
	case ENTIER: return sans_objet_autonome(m, cle, s) || !mh_parse_f64(s, strlen(s), c);
	}
	return false;
}

static json_t *valeur_json(const mh_leve_mesures *m, size_t i)
{
	const void *c = (const char *)m + CLES[i].champ;
	switch (CLES[i].genre) {
	case TEXTE: return json_string(*(const char *const *)c ? *(const char *const *)c : "");
	case REPONSE: {
		mh_leve_reponse r = *(const mh_leve_reponse *)c;
		return r == MH_LEVE_INCONNU ? json_null() : r == MH_LEVE_SANS_OBJET ? json_string(SANS_OBJET) : json_boolean(r == MH_LEVE_OUI);
	}
	case JOURS: {
		char s[MH_LEVE_JOURS_MAX * 24];
		const mh_leve_jours *j = c;
		mh_leve_jours_ecrire(j, s, sizeof s);
		return json_string(j->sans_objet ? SANS_OBJET : s);
	}
	case FAMILLE: return json_string(mh_leve_famille_nom(*(const mh_leve_famille *)c));
	case ENTIER:
	case NOMBRE: {
		double v = *(const double *)c;
		if (CLES[i].champ == offsetof(mh_leve_mesures, autonome_plan_m) && m->autonome == MH_LEVE_SANS_OBJET)
			return json_string(SANS_OBJET);
		if (!isfinite(v))
			return json_null();
		return CLES[i].genre == ENTIER ? json_integer((json_int_t)v) : json_real(v);
	}
	}
	return nullptr;
}

json_t *mh_leve_mesures_json(const mh_leve_mesures *m, unsigned groupe)
{
	json_t *o = json_object();
	for (size_t i = 0; o && i < N_CLES; i++)
		if ((CLES[i].groupes & groupe) && json_object_set_new(o, CLES[i].nom, valeur_json(m, i)) != 0) {
			json_decref(o);
			return nullptr;
		}
	return o;
}

void mh_leve_mesures_relire(const json_t *o, mh_leve_mesures *m)
{
	for (size_t i = 0; i < N_CLES; i++) {
		const json_t *v = json_object_get(o, CLES[i].nom);
		void *c = (char *)m + CLES[i].champ;
		if (json_is_boolean(v) && CLES[i].genre == REPONSE)
			*(mh_leve_reponse *)c = json_is_true(v) ? MH_LEVE_OUI : MH_LEVE_NON;
		else if (json_is_number(v) && (CLES[i].genre == NOMBRE || CLES[i].genre == ENTIER))
			*(double *)c = json_number_value(v);
		else if (json_is_string(v) && (CLES[i].genre == TEXTE || CLES[i].genre == JOURS || CLES[i].genre == FAMILLE)) {
			/* Une liste illisible reste inconnue. */
			if (!mh_leve_poser(m, (int)i, json_string_value(v)) && CLES[i].genre == JOURS)
				*(mh_leve_jours *)c = (mh_leve_jours){0};
		} else if (json_is_string(v) && !strcmp(json_string_value(v), SANS_OBJET))
			(void)!mh_leve_poser(m, (int)i, SANS_OBJET);
	}
}

/* ------------------------------------------------------------------ résultat enregistré */

static bool trois(const json_t *a, double v[3])
{
	if (!json_is_array(a) || json_array_size(a) != 3)
		return false;
	for (size_t i = 0; i < 3; i++) {
		const json_t *x = json_array_get(a, i);
		if (!json_is_number(x))
			return false;
		v[i] = json_number_value(x);
	}
	return true;
}

/* Levé calculé avant « mesures_n » : rien sur le jour, la durée ni les moitiés. */
static void lire_ancien(const json_t *result, mh_leve_mesures *m)
{
	double v[3];
	m->ancien = true;
	m->voisine = m->autonome = MH_LEVE_SANS_OBJET;
	/* Écart des positions retenues ; à défaut, celui des dernières solutions. */
	if (trois(json_object_get(result, "check_retained_enu"), v) || trois(json_object_get(result, "check_ge_minus_g_enu"), v)) {
		m->ecart_plan_m = hypot(v[0], v[1]);
		m->ecart_haut_m = fabs(v[2]);
	}
	if (trois(json_object_get(result, "check_retained_minus_last_enu"), v)) {
		m->moyenne_retenue = MH_LEVE_OUI;
		m->moyenne_plan_m = hypot(v[0], v[1]);
		m->moyenne_haut_m = fabs(v[2]);
	}
	if (trois(json_object_get(result, "sigma_enu"), v) && v[0] >= 0.0 && v[1] >= 0.0) {
		m->sigma_plan_m = hypot(v[0], v[1]);
		m->sigma_haut_m = v[2];
	}
	const json_t *a = json_object_get(result, "antenna"), *pco = json_object_get(a, "pco_neu");
	if (!a) {
		/* Levé qui ne dit rien de l'antenne : inconnu comme le reste, à confirmer. */
		m->antenne_dans_table = MH_LEVE_SANS_OBJET;
		return;
	}
	/* Nom de l'étalonnage employé : il est donc dans la table. Null : calcul sans modèle d'antenne. */
	const char *cal = json_string_value(json_object_get(a, "calibration"));
	m->antenne = json_string_value(json_object_get(a, "name"));
	m->antenne_dans_table = m->antenne ? MH_LEVE_OUI : MH_LEVE_NON;
	m->radome_exact = cal && !strcmp(cal, "no_radome") ? MH_LEVE_NON : MH_LEVE_OUI;
	m->etalonnage_l1 = !json_is_object(pco) || json_object_get(pco, "G1") ? MH_LEVE_OUI : MH_LEVE_NON;
	m->etalonnage_l2 = !json_is_object(pco) || json_object_get(pco, "G2") ? MH_LEVE_OUI : MH_LEVE_NON;
}

mh_leve_mesures mh_leve_lire(const json_t *result)
{
	mh_leve_mesures m = mh_leve_mesures_vides();
	const json_t *n = json_object_get(result, "mesures_n");
	if (json_is_object(n))
		mh_leve_mesures_relire(n, &m);
	else
		lire_ancien(result, &m);
	const json_t *f = json_object_get(result, "fixed"), *s = json_object_get(result, "solutions");
	if (json_is_number(f) && json_is_number(s)) {
		m.fixees = json_number_value(f);
		m.total = json_number_value(s);
	}
	return m;
}

/* ------------------------------------------------------------------ textes */

static void virgule(char *s, bool en)
{
	for (; !en && *s; s++)
		if (*s == '.')
			*s = ',';
}

/* « 3,42 cm » sous 1 m, « 40,27 m » au-delà ; virgule en français. Juste au-dessus de `limite`, où l'arrondi
 * montrerait la limite elle-même : « plus de 5 cm ». */
static void longueur(double m, double limite, bool en, char out[48])
{
	char l[48];
	snprintf(l, sizeof l, "%.2f", limite < 1.0 ? limite * 100.0 : limite);
	snprintf(out, 48, "%.2f", m < 1.0 ? m * 100.0 : m < 1e6 ? m : 0.0);
	if (m > limite && (m < 1.0) == (limite < 1.0) && !strcmp(l, out)) {
		snprintf(out, 48, limite < 1.0 ? "%s %.4g cm" : "%s %.4g m", en ? "more than" : "plus de", limite < 1.0 ? limite * 100.0 : limite);
	} else if (m >= 1e6)
		snprintf(out, 48, "%s", en ? "more than 1000 km" : "plus de 1000 km");
	else
		snprintf(out, 48, m < 1.0 ? "%.2f cm" : "%.2f m", m < 1.0 ? m * 100.0 : m);
	virgule(out, en);
}

/* Une décimale, arrondie du mauvais côté de la limite : 22,99 h s'écrit « 22,9 », jamais « 23,0 ». */
static void decimale(double v, bool vers_le_haut, bool en, char out[48])
{
	double x = vers_le_haut ? ceil(v * 10.0 - 1e-6) : floor(v * 10.0 + 1e-6);
	snprintf(out, 48, "%.1f", x / 10.0);
	virgule(out, en);
}

static void ecart_texte(mh_buf *o, const char *fr, const char *en_, bool en, double plan, double haut, double s_plan,
			double s_haut, bool refus)
{
	char a[48], b[48];
	longueur(plan, refus ? MH_LEVE_REFUS_M : s_plan, en, a);
	longueur(haut, refus ? MH_LEVE_REFUS_M : s_haut, en, b);
	mh_buf_puts(o, en ? en_ : fr);
	mh_buf_putf(o, en ? " %s horizontally and %s in height" : " de %s en plan et de %s en hauteur", a, b);
	if (refus)
		mh_buf_puts(o, en ? " (limit: 5 cm)" : " (limite : 5 cm)");
	else {
		snprintf(a, sizeof a, "%.4g cm", s_plan * 100.0);
		snprintf(b, sizeof b, "%.4g cm", s_haut * 100.0);
		virgule(a, en);
		virgule(b, en);
		mh_buf_putf(o, en ? " (expected: %s and %s)" : " (attendu : %s et %s)", a, b);
	}
}

static void raison_texte(const mh_leve_mesures *m, mh_leve_raison r, bool en, mh_buf *o)
{
	bool refus = mh_leve_raison_verdict(r) == MH_LEVE_REFUSE;
	const char *antenne = m->antenne ? m->antenne : "";
	char v[48], nom[80];
	size_t a, l;
	mh_trim_unicode(antenne, strlen(antenne), &a, &l);
	/* Un nom trop long est coupé entre deux caractères. */
	if (l > 60)
		for (l = 60; l > 0 && ((unsigned char)antenne[a + l] & 0xc0) == 0x80; l--) {
		}
	snprintf(nom, sizeof nom, "%.*s", (int)l, antenne + a);
#define DIRE(fr, anglais) mh_buf_puts(o, en ? anglais : fr)
	switch (r) {
	case MH_LEVE_ANTENNE_ABSENTE:
		DIRE("aucune antenne étalonnée n'est déclarée : sans elle, la hauteur serait fausse de plusieurs centimètres",
		     "no calibrated antenna is declared: without it, the height would be wrong by several centimetres");
		break;
	case MH_LEVE_ANTENNE_INCONNUE:
		mh_buf_putf(o,
			    en ? "antenna “%s” is not in the IGS antenna table" : "l'antenne « %s » n'est pas dans la table d'antennes de l'IGS",
			    nom);
		break;
	case MH_LEVE_SANS_SATELLITES:
		DIRE("la table d'antennes ne contient aucun des satellites employés : la hauteur peut être fausse de plus de 10 cm",
		     "the antenna table contains none of the satellites used: the height may be wrong by more than 10 cm");
		break;
	case MH_LEVE_MATERIEL_CHANGE:
		if (m->changement == MH_LEVE_OUI)
			DIRE("l'antenne, sa hauteur ou le récepteur a changé pendant les mesures",
			     "the antenna, its height or the receiver changed during the measurements");
		else
			DIRE("rien ne dit si l'antenne ou le récepteur a changé pendant les mesures",
			     "it is not known whether the antenna or the receiver changed during the measurements");
		break;
	case MH_LEVE_REGLAGE_DIFFERENT:
		DIRE("l'antenne déclarée n'est pas celle que la base annonçait pendant les mesures",
		     "the declared antenna is not the one the base announced during the measurements");
		break;
	case MH_LEVE_PRODUITS_JOUR:
		DIRE("les orbites, les horloges ou les biais ne sont pas ceux des jours mesurés",
		     "the orbits, clocks or biases are not those of the measured days");
		break;
	case MH_LEVE_PRODUITS_FAMILLES:
		DIRE("des produits rapides et des produits finaux ont été mélangés", "rapid and final products were mixed");
		break;
	case MH_LEVE_DUREE_REFUS:
	case MH_LEVE_DUREE:
		if (!(m->duree_h >= 0.0) || isinf(m->duree_h)) {
			DIRE("la durée des mesures n'est pas connue", "the duration of the measurements is unknown");
			break;
		}
		decimale(m->duree_h, false, en, v);
		mh_buf_putf(o, en ? "there are %s h of measurements" : "il y a %s h de mesures", v);
		mh_buf_putf(o, refus ? en ? " (limit: %.0f h)" : " (limite : %.0f h)" : en ? " (expected: %.0f h)" : " (attendu : %.0f h)",
			    refus ? MH_LEVE_DUREE_REFUS_H : MH_LEVE_DUREE_H);
		break;
	case MH_LEVE_TROU:
		if (!(m->trou_h >= 0.0) || isinf(m->trou_h)) {
			DIRE("rien ne dit s'il manque des mesures", "it is not known whether measurements are missing");
			break;
		}
		decimale(m->trou_h, true, en, v);
		mh_buf_putf(o,
			    en ? "%s h of measurements are missing in a row (expected: %.0f h at most)"
			       : "il manque %s h de mesures à la suite (attendu : %.0f h au plus)",
			    v, MH_LEVE_TROU_H);
		break;
	case MH_LEVE_GPS_REFUS:
	case MH_LEVE_GPS:
		if (!(m->part_5gps >= 0.0 && m->part_5gps <= 1.0)) {
			DIRE("la part des mesures GPS à deux fréquences n'est pas connue",
			     "the share of dual-frequency GPS measurements is unknown");
			break;
		}
		decimale(m->part_5gps * 100.0, false, en, v);
		mh_buf_putf(o,
			    en ? "only %s%% of the epochs have at least 5 dual-frequency GPS satellites"
			       : "seulement %s %% des époques ont au moins 5 satellites GPS à deux fréquences",
			    v);
		mh_buf_putf(o, refus ? en ? " (limit: %.0f%%)" : " (limite : %.0f %%)" : en ? " (expected: %.0f%%)" : " (attendu : %.0f %%)",
			    100.0 * (refus ? MH_LEVE_PART_GPS_REFUS : MH_LEVE_PART_GPS));
		break;
	case MH_LEVE_ECART_REFUS:
	case MH_LEVE_ECART:
		ecart_texte(o, "les deux calculs (GPS + Galileo, et GPS seul) s'écartent",
			    "the two computations (GPS + Galileo, and GPS only) differ by", en, m->ecart_plan_m, m->ecart_haut_m,
			    MH_LEVE_PLAN_M, MH_LEVE_HAUT_M, refus);
		break;
	case MH_LEVE_SANS_CONTROLE:
		DIRE("aucun second calcul n'a pu contrôler la position", "no second computation could check the position");
		break;
	case MH_LEVE_MOYENNE_REFUS:
	case MH_LEVE_MOYENNE:
		if (!(m->moyenne_plan_m >= 0.0 && m->moyenne_haut_m >= 0.0)) {
			DIRE("rien ne dit si la position calculée, une moyenne, s'accorde avec la dernière solution",
			     "it is not known whether the computed position, a mean, agrees with the last solution");
			break;
		}
		ecart_texte(o, "la position calculée, une moyenne, s'écarte de la dernière solution",
			    "the computed position, a mean, differs from the last solution by", en, m->moyenne_plan_m, m->moyenne_haut_m,
			    MH_LEVE_PLAN_M, MH_LEVE_HAUT_M, refus);
		break;
	case MH_LEVE_MOITIES_REFUS:
	case MH_LEVE_MOITIES:
		ecart_texte(o, "les positions des deux moitiés des mesures s'écartent",
			    "the positions of the two halves of the measurements differ by", en, m->moities_plan_m, m->moities_haut_m,
			    m->c_plan_m >= MH_LEVE_PLAN_M ? m->c_plan_m : MH_LEVE_C_PLAN_M,
			    m->c_haut_m >= MH_LEVE_HAUT_M ? m->c_haut_m : MH_LEVE_C_HAUT_M, refus);
		break;
	case MH_LEVE_SANS_MOITIE:
		DIRE("une moitié des mesures ne donne pas de position : rien ne dit si l'antenne a bougé",
		     "one half of the measurements gives no position: it is not known whether the antenna moved");
		break;
	case MH_LEVE_SIGMA_REFUS:
	case MH_LEVE_SIGMA:
		ecart_texte(o, "la précision estimée est", "the estimated precision is", en, m->sigma_plan_m, m->sigma_haut_m,
			    MH_LEVE_PLAN_M, MH_LEVE_HAUT_M, refus);
		break;
	case MH_LEVE_SANS_SIGMA:
		DIRE("la précision estimée n'est pas connue", "the estimated precision is unknown");
		break;
	case MH_LEVE_SANS_RADOME:
		mh_buf_putf(o,
			    en ? "the calibration of antenna “%s” does not include its radome"
			       : "l'étalonnage de l'antenne « %s » ne connaît pas son radôme",
			    nom);
		break;
	case MH_LEVE_SANS_BANDE:
		mh_buf_putf(o,
			    en ? "the calibration of antenna “%s” lacks one of the two GPS frequencies (L1 and L2)"
			       : "l'étalonnage de l'antenne « %s » n'a pas les deux fréquences GPS (L1 et L2)",
			    nom);
		break;
	case MH_LEVE_VOISINE:
		if (m->voisine == MH_LEVE_OUI)
			DIRE("une partie au moins des mesures vient d'une base voisine",
			     "at least part of the measurements comes from a neighbouring base");
		else
			DIRE("rien ne dit si des mesures viennent d'une base voisine",
			     "it is not known whether some measurements come from a neighbouring base");
		break;
	case MH_LEVE_AUTONOME:
		longueur(m->autonome_plan_m, MH_LEVE_AUTONOME_M, en, v);
		mh_buf_putf(o,
			    en ? "the computed position is %s away from the one given by the receiver alone (limit: %.0f m)"
			       : "la position calculée est à %s de celle que donne le récepteur seul (limite : %.0f m)",
			    v, MH_LEVE_AUTONOME_M);
		break;
	case MH_LEVE_AUTONOME_INCONNUE:
		DIRE("la position donnée par le récepteur seul n'est pas connue", "the position given by the receiver alone is unknown");
		break;
	case MH_LEVE_ANCIEN:
		DIRE("ce levé vient d'une version plus ancienne, qui ne faisait pas tous les contrôles",
		     "this survey comes from an older version, which did not run all the checks");
		break;
	case MH_LEVE_N_RAISONS: break;
	}
#undef DIRE
}

void mh_leve_texte(const mh_leve_mesures *m, const mh_leve_decision *d, bool en, mh_buf *out)
{
	for (size_t i = 0; i < d->n; i++) {
		if (i)
			mh_buf_puts(out, en ? "; " : " ; ");
		raison_texte(m, d->raisons[i], en, out);
	}
}

json_t *mh_leve_avis(const mh_leve_mesures *m, const mh_leve_decision *d)
{
	json_t *codes = json_array(), *avis = nullptr;
	mh_buf fr, en;
	mh_buf_init(&fr, 0);
	mh_buf_init(&en, 0);
	mh_leve_texte(m, d, false, &fr);
	mh_leve_texte(m, d, true, &en);
	bool ok = codes && !mh_buf_failed(&fr) && !mh_buf_failed(&en);
	for (size_t i = 0; ok && i < d->n; i++)
		ok = json_array_append_new(codes, json_string(mh_leve_raison_code(d->raisons[i]))) == 0;
	if (ok)
		avis = json_pack("{s:s, s:O, s:s, s:s}", "verdict", mh_leve_verdict_code(d->verdict), "reasons", codes, "fr",
				 fr.data ? fr.data : "", "en", en.data ? en.data : "");
	json_decref(codes);
	mh_buf_free(&fr);
	mh_buf_free(&en);
	return avis;
}
