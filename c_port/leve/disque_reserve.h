/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/*
 * Réserve du disque, PROPRE AU HUB C. Sous la réserve, le hub n'écrit plus de gros fichier (mesures
 * des bases, levés absolus, fichiers des rovers, produits, versions déposées, sauvegardes) : la place
 * qui reste est pour la base de données et le fonctionnement. La diffusion n'en dépend jamais.
 *
 * LA RÉSERVE SE RÈGLE ICI ET NULLE PART AILLEURS : les scripts de deploy/ (reserve-disque.sh,
 * reserve_disque.py) relisent ces quatre lignes. Go décimaux.
 */
#ifndef MH_DISQUE_RESERVE_H
#define MH_DISQUE_RESERVE_H

#define MH_RESERVE_PCT 10
#define MH_RESERVE_MIN_GO 5
#define MH_RESERVE_MAX_GO 20
#define MH_RESERVE_REPRISE_PCT 125

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

/* Réponse des API (507) et raison notée dans les travaux : code et texte stables. */
#define MH_RESERVE_CODE "disk_reserve"
#define MH_RESERVE_TEXTE "disque presque plein : le hub n'écrit plus de gros fichier tant que la place n'est pas revenue"
#define MH_RESERVE_TEXTE_EN "disk almost full: the hub writes no large file until space is available again"
#define MH_RESERVE_REESSAYER_S 600

/* Pendant une écriture longue, la place est relue à ce pas : un appel au noyau, jamais par morceau. */
enum { MH_RESERVE_PAS_MS = 10000 };

/* ------------------------------------------------------------------ règles (sans appel au système) */

/* La règle du hub : une part du disque, entre deux bornes. */
static inline uint64_t mh_reserve_regle(uint64_t total)
{
	const uint64_t go = 1000000000, r = total / 100 * MH_RESERVE_PCT;
	return r < MH_RESERVE_MIN_GO * go ? MH_RESERVE_MIN_GO * go : r > MH_RESERVE_MAX_GO * go ? MH_RESERVE_MAX_GO * go : r;
}

static inline uint64_t mh_reserve_octets(uint64_t total)
{
#ifdef MH_RESERVE_ESSAI
	/* Programmes des essais seulement (Makefile : SAN, VGFLAGS) : ils tournent sur de petits disques, et leur
	 * résultat ne dépend pas de la place qui reste sur la machine. Absent des programmes du paquet. */
	const char *e = getenv("MH_RESERVE_ESSAI_OCTETS");
	return e ? strtoull(e, nullptr, 10) : total / 100 < 16000000 ? total / 100 : 16000000;
#else
	return mh_reserve_regle(total);
#endif
}

/* Place qu'il faut retrouver pour reprendre : un quart de plus, pour ne pas osciller. */
static inline uint64_t mh_reserve_reprise(uint64_t total)
{
	return mh_reserve_octets(total) / 100 * MH_RESERVE_REPRISE_PCT;
}

/* `deja` : les écritures sont déjà suspendues. */
static inline bool mh_reserve_suspendre(uint64_t total, uint64_t libre, bool deja)
{
	return libre < (deja ? mh_reserve_reprise(total) : mh_reserve_octets(total));
}

/* Un fichier de `octets` tient-il sans entamer la réserve ? */
static inline bool mh_reserve_tient(uint64_t total, uint64_t libre, uint64_t octets)
{
	return libre >= octets && libre - octets >= mh_reserve_octets(total);
}

/* ------------------------------------------------------------------ mesure */

typedef struct {
	uint64_t dev, total, libre; /* libre : pour un programme ordinaire (f_bavail) */
} mh_place;

static inline int mh_place_de(int rc, const struct statvfs *v, const struct stat *st, mh_place *p)
{
	uint64_t u = v->f_frsize ? (uint64_t)v->f_frsize : (uint64_t)v->f_bsize;
	/* Certains systèmes de fichiers ne disent pas leur taille : place inconnue, jamais « plein ». */
	if (rc != 0 || v->f_blocks == 0 || __builtin_mul_overflow((uint64_t)v->f_blocks, u, &p->total) ||
	    __builtin_mul_overflow((uint64_t)v->f_bavail, u, &p->libre))
		return -1;
	p->dev = (uint64_t)st->st_dev;
	return 0;
}

/* Disque du fichier ouvert `fd`. 0, ou -1 : place inconnue. */
static inline int mh_place_fichier(int fd, mh_place *p)
{
	struct statvfs v = {0};
	struct stat st = {0};
	int rc = fstat(fd, &st) == 0 ? fstatvfs(fd, &v) : -1;
	return mh_place_de(rc, &v, &st, p);
}

/* Disque où `chemin` est, ou sera créé : liens suivis, premier dossier existant en remontant. */
static inline int mh_place_chemin(const char *chemin, mh_place *p)
{
	char c[4096];
	size_t n = strlen(chemin);
	if (n == 0 || n >= sizeof c)
		return -1;
	memcpy(c, chemin, n + 1);
	struct statvfs v = {0};
	struct stat st = {0};
	while (stat(c, &st) != 0) {
		if (errno != ENOENT && errno != ENOTDIR)
			return -1;
		char *s = strrchr(c, '/');
		if (!s) {
			if (!strcmp(c, "."))
				return -1;
			memcpy(c, ".", 2);
		} else if (s == c) {
			if (!c[1])
				return -1;
			c[1] = '\0';
		} else {
			*s = '\0';
		}
	}
	return mh_place_de(statvfs(c, &v), &v, &st, p);
}

/* Avant d'écrire un gros fichier de taille connue. Place inconnue : permis, l'écriture dira l'erreur. */
static inline bool mh_reserve_permet(const char *chemin, uint64_t octets)
{
	mh_place p;
	return mh_place_chemin(chemin, &p) != 0 || mh_reserve_tient(p.total, p.libre, octets);
}

/* ------------------------------------------------------------------ écriture longue */

typedef struct {
	bool suspendu;
	int64_t prochain_ms; /* horloge monotone ; 0 : à relire tout de suite */
	mh_place place;	     /* dernière mesure */
} mh_garde_disque;

/* Vrai si l'on peut écrire. `fd` : fichier déjà ouvert, ou -1 (alors `chemin`). Appelable à chaque
 * morceau : la place n'est relue que tous les MH_RESERVE_PAS_MS. Mesure impossible : rien ne change. */
static inline bool mh_garde_disque_ouverte(mh_garde_disque *g, int fd, const char *chemin, int64_t now_ms)
{
	if (now_ms >= g->prochain_ms) {
		mh_place p;
		g->prochain_ms = now_ms + MH_RESERVE_PAS_MS;
		if ((fd >= 0 ? mh_place_fichier(fd, &p) : mh_place_chemin(chemin, &p)) == 0) {
			g->place = p;
			g->suspendu = mh_reserve_suspendre(p.total, p.libre, g->suspendu);
		}
	}
	return !g->suspendu;
}

/* « 3.2 Go libres, réserve de 5.0 Go » ; en Mo sur un petit disque. */
static inline void mh_place_texte(const mh_place *p, char *out, size_t n)
{
	uint64_t r = mh_reserve_octets(p->total);
	if (p->total < 10000000000u)
		snprintf(out, n, "%.0f Mo libres, réserve de %.0f Mo", (double)p->libre / 1e6, (double)r / 1e6);
	else
		snprintf(out, n, "%.1f Go libres, réserve de %.1f Go", (double)p->libre / 1e9, (double)r / 1e9);
}

#endif
