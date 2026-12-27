/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Rapport technique RTKC, format 1. Copie à l'identique de l'autre dépôt ; changer les deux.
 * Unités internes : secondes UTC, jours de 86400 s et Mo de 1048576 octets.
 */
#ifndef RTKC_RAPPORT_TECHNIQUE_H
#define RTKC_RAPPORT_TECHNIQUE_H
#include <stddef.h>
#include <stdio.h>
#include <time.h>

#define rt_texte(f, mot) ((void)fputs("" mot "", (f)))
#define RT_MAX 65536U
enum rt_rubrique { RT_SIGNES, RT_MACHINE, RT_MEM, RT_RETARD, RT_RECO, RT_BOOT, RT_ESSAI,
                   RT_FILES, RT_DISQUE, RT_HEURE, RT_ERREUR, RT_LIMITES, RT_NB };
enum rt_signe { RT_RAM, RT_MS, RT_CONN, RT_REDEM, RT_PROBE, RT_HOTE, RT_DISK, RT_NTP, RT_FILE, RT_TACHE, RT_DIX };
typedef enum { RT_ABSENT, RT_COURT, RT_RAS, RT_VEILLE, RT_GRAVE } rt_niveau;
typedef struct { double t, y; } rt_point;
typedef struct { double jours, pente, r2, hausse, reste; rt_niveau niveau; } rt_tendance;
typedef struct { unsigned automatiques, autres, machine; } rt_reprises;
const char *rt_connu(const char *const *table, size_t n, const char *s, size_t len);
void rt_nombre(FILE *f, double x, double min, double max, unsigned dec);
void rt_date(FILE *f, time_t t, bool jour);
void rt_duree(FILE *f, double sec);
void rt_version(FILE *f, const char *s);
void rt_debut(FILE *f, bool station, const char *version_compilee, time_t instant);
void rt_section(FILE *f, enum rt_rubrique r);
void rt_signe_ecrire(FILE *f, enum rt_signe s, rt_niveau niveau);
void rt_fin(FILE *f);
rt_tendance rt_pente(const rt_point *p, size_t n, double minimum, double limite);
rt_niveau rt_disque(const rt_point *p, size_t n, double *reste);
rt_niveau rt_retard(double recent, size_t nr, double ancien, size_t na, bool base);
rt_niveau rt_seuil(double x, double avertir, double grave);
rt_niveau rt_essais(double echecs, double total);
rt_niveau rt_redemarrages(double heures, unsigned machine, unsigned sept, unsigned jour);
rt_reprises rt_reprise(int avant, int apres, bool change, double delta_amorcage);
#endif
