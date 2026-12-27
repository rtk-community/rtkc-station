/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Rapport technique RTKC, format 1. Copie à l'identique de l'autre dépôt ; changer les deux.
 * Unités internes : secondes UTC, jours de 86400 s et Mo de 1048576 octets.
 */
#define _POSIX_C_SOURCE 200809L /* gmtime_r */
#include "rapport_technique.h"
#include <math.h>
#include <string.h>

const char *rt_connu(const char *const *table, size_t n, const char *s, size_t len)
{
	if (s && len && len <= 128)
		for (size_t i = 0; i < n; ++i)
			if (strlen(table[i]) == len && !memcmp(table[i], s, len))
				return table[i];
	return nullptr;
}

void rt_nombre(FILE *f, double x, double min, double max, unsigned dec)
{
	if (!isfinite(x) || x < min || x > max || dec > 3 || fabs(x) > 1e15) {
		rt_texte(f, "inconnu");
		return;
	}
	long long echelle = dec == 0 ? 1 : dec == 1 ? 10 : dec == 2 ? 100 : 1000;
	long long v = llround(fabs(x) * (double)echelle);
	if (x < 0 && v)
		rt_texte(f, "-");
	fprintf(f, "%lld", v / echelle);
	if (dec)
		fprintf(f, ",%0*lld", (int)dec, v % echelle);
}

void rt_date(FILE *f, time_t t, bool jour)
{
	struct tm tm;
	char s[32];
	if (t <= 0 || !gmtime_r(&t, &tm) || tm.tm_year > 8099 ||
	    !strftime(s, sizeof s, jour ? "%Y-%m-%d" : "%Y-%m-%d %H:%M UTC", &tm))
		rt_texte(f, "inconnu");
	else
		fputs(s, f);
}

void rt_duree(FILE *f, double sec)
{
	if (!isfinite(sec) || sec < 0 || sec > 3155760000.0) {
		rt_texte(f, "inconnu");
		return;
	}
	if (sec < 3600) {
		rt_nombre(f, sec, 0, 3600, 0);
		rt_texte(f, " s");
	} else if (sec < 86400) {
		rt_nombre(f, sec / 3600, 1, 24, 1);
		rt_texte(f, " h");
	} else {
		rt_nombre(f, sec / 86400, 1, 36525, 1);
		rt_texte(f, " jours");
	}
}

void rt_version(FILE *f, const char *s)
{
	unsigned a[3] = {0}, n = 0;
	while (s && n < 3 && *s >= '0' && *s <= '9') {
		unsigned k = 0;
		while (*s >= '0' && *s <= '9') {
			if (++k > 5) {
				rt_texte(f, "inconnu");
				return;
			}
			a[n] = 10 * a[n] + (unsigned)(*s++ - '0');
		}
		++n;
		if (*s != '.')
			break;
		++s;
	}
	if (!n)
		rt_texte(f, "inconnu");
	for (unsigned i = 0; i < n; ++i)
		fprintf(f, "%s%u", i ? "." : "", a[i]);
}

void rt_debut(FILE *f, bool station, const char *version_compilee, time_t instant)
{
	rt_texte(f, "RAPPORT TECHNIQUE RTKC\nformat : 1\nproduit : ");
	fputs(station ? "station" : "hub", f);
	rt_texte(f, "\nversion : ");
	fputs(version_compilee, f);
	rt_texte(f, "\nétabli le : ");
	rt_date(f, instant, false);
	rt_texte(f, "\npériode lue : ");
}

void rt_section(FILE *f, enum rt_rubrique r)
{
	static const char *const titres[RT_NB] = {"Signes", "Machine", "Mémoire des programmes", "Retards",
		"Reconnexions", "Redémarrages", "Essais internes", "Files et tâches", "Disque et sauvegardes",
		"Horloge", "Erreurs comptées", "Ce que ce fichier ne dit pas"};
	fprintf(f, "\n== %s ==\n", titres[r]);
}

void rt_signe_ecrire(FILE *f, enum rt_signe s, rt_niveau niveau)
{
	static const char *const signes[RT_DIX] = {"mémoire", "retards", "reconnexions", "redémarrages",
		"essais internes", "machine", "disque", "horloge", "files", "tâches"};
	static const char *const mots[] = {"NON MESURÉ", "PAS ASSEZ DE DONNÉES", "RIEN VU", "À SURVEILLER", "GRAVE"};
	static const char *const raisons[RT_DIX] = {
		"Évolution de la mémoire des programmes depuis leur dernière relance.",
		"Comparaison des délais récents avec les six jours précédents.",
		"Nombre de connexions par base sur les dernières 24 heures.",
		"Relances automatiques des programmes et redémarrages de la machine.",
		"Part des essais internes en échec sur les dernières 24 heures.",
		"Pression sur la mémoire, température et bridage du processeur.",
		"Espace utilisé, évolution du remplissage et état des disques.",
		"Synchronisation de la dernière mesure et des mesures précédentes.",
		"Attente des traitements et pertes de messages du journal.",
		"Fraîcheur des mesures, contrôle qualité, purge et sauvegarde."
	};
	fprintf(f, "[%s] %s\n  %s\n", mots[niveau], signes[s], raisons[s]);
}

void rt_fin(FILE *f)
{
	rt_texte(f, "\nFIN DU RAPPORT\n");
}

rt_niveau rt_seuil(double x, double avertir, double grave)
{
	return !isfinite(x) || x < 0 ? RT_ABSENT : x >= grave ? RT_GRAVE : x >= avertir ? RT_VEILLE : RT_RAS;
}

rt_niveau rt_essais(double echecs, double total)
{
	if (!isfinite(total) || total <= 0 || !isfinite(echecs) || echecs < 0 || echecs > total)
		return RT_ABSENT;
	return total < 20 ? RT_COURT : rt_seuil(echecs * 100 / total, 5, 20);
}

rt_niveau rt_redemarrages(double heures, unsigned machine, unsigned sept, unsigned jour)
{
	if (!isfinite(heures) || heures < 0)
		return RT_ABSENT;
	return heures < 24 ? RT_COURT : jour >= 3 ? RT_GRAVE : sept >= 3 || machine >= 3 ? RT_VEILLE : RT_RAS;
}

rt_reprises rt_reprise(int avant, int apres, bool change, double delta_amorcage)
{
	unsigned auto_n = avant >= 0 && apres > avant ? (unsigned)(apres - avant) : 0;
	return (rt_reprises){auto_n, !auto_n && change, delta_amorcage > 300};
}

rt_niveau rt_retard(double recent, size_t nr, double ancien, size_t na, bool base)
{
	if (!isfinite(recent) || !isfinite(ancien) || recent < 0 || ancien < 0)
		return nr || na ? RT_COURT : RT_ABSENT;
	if (nr < 6 || na < 24)
		return RT_COURT;
	if (recent >= 5 * ancien && recent - ancien >= 2000)
		return RT_GRAVE;
	return recent >= 2 * ancien && recent - ancien >= (base ? 1000 : 300) ? RT_VEILLE : RT_RAS;
}

/* Régression centrée sur des temps réels, même si des mesures manquent. */
rt_tendance rt_pente(const rt_point *p, size_t n, double minimum, double limite)
{
	rt_tendance r = {.niveau = RT_ABSENT, .reste = NAN};
	if (!n)
		return r;
	double sx = 0, sy = 0, xx = 0, yy = 0, xy = 0;
	size_t milieu = 0;
	for (size_t i = 0; i < n; i++) {
		if (!isfinite(p[i].t) || !isfinite(p[i].y) || p[i].y < 0 || p[i].y > 1e9 ||
		    (i && p[i].t <= p[i-1].t))
			return r;
		double t = (p[i].t - p[0].t) / 86400;
		double dx = t - sx, dy = p[i].y - sy;
		sx += dx / (double)(i + 1);
		sy += dy / (double)(i + 1);
		xx += dx * (t - sx);
		yy += dy * (p[i].y - sy);
		xy += dx * (p[i].y - sy);
		if (t * 172800 <= p[n-1].t - p[0].t)
			milieu = i;
	}
	double fin = p[n-1].y;
	r.jours = (p[n-1].t - p[0].t) / 86400;
	r.hausse = fin - p[0].y;
	r.pente = xx > 0 ? xy / xx : 0;
	r.r2 = xx > 0 && yy > 0 ? xy * xy / (xx * yy) : 0;
	if (r.pente > 0 && limite > 0 && isfinite(limite))
		r.reste = fmax(0, (limite - fin) / r.pente);
	r.niveau = RT_COURT;
	if (n < 20 || r.jours < 2)
		return r;
	r.niveau = RT_RAS;
	if (r.hausse >= minimum && r.hausse >= p[0].y * 0.15 && r.r2 >= 0.7 && r.pente > 0 &&
	    (fin - p[milieu].y) * 4 >= r.hausse)
		r.niveau = r.reste < 7 ? RT_GRAVE : RT_VEILLE;
	return r;
}

rt_niveau rt_disque(const rt_point *p, size_t n, double *reste)
{
	*reste = NAN;
	if (!n || p[n-1].y > 100)
		return RT_ABSENT;
	rt_niveau now = rt_seuil(p[n-1].y, 80, 90);
	rt_tendance t = rt_pente(p, n, 0, 95);
	if (t.jours < 3 || !isfinite(t.reste))
		return now;
	*reste = t.reste;
	rt_niveau avenir = t.reste < 3 ? RT_GRAVE : t.reste < 30 ? RT_VEILLE : RT_RAS;
	return now > avenir ? now : avenir;
}
