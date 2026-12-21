/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/*
 * Fichiers de l'interface Vigie intégrés au programme (hub C, Station C) : feuilles de style,
 * scripts, polices. La table est produite à la construction par embarquer.c (C23 sans #embed,
 * docs/hub-c/regles-c.md) ; rien n'est lu sur le disque à l'exécution, rien ne vient de crates/.
 */
#ifndef VG_FICHIERS_H
#define VG_FICHIERS_H

#include <stddef.h>
#include <string.h>

typedef struct {
	const char *nom;  /* chemin servi sous /vigie/ : « hub.css », « polices/IBMPlexSans-variable.ttf » */
	const char *mime; /* type servi */
	const unsigned char *octets;
	size_t taille;
} vg_fichier;

/* Fichier de nom exact `nom` (n octets, sans zéro final exigé) dans `t` (n_t entrées), ou nul.
 * Recherche telle quelle : « .. », « / » en tête, majuscules différentes → nul. */
static inline const vg_fichier *vg_cherche(const vg_fichier *t, size_t n_t, const char *nom, size_t n)
{
	for (size_t i = 0; i < n_t; i++)
		if (strlen(t[i].nom) == n && memcmp(t[i].nom, nom, n) == 0)
			return &t[i];
	return nullptr;
}

#endif
