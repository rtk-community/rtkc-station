/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/*
 * Noms techniques « rtkc » (décision du propriétaire du 17/12/2026, docs/renommage-rtkc.md) :
 * les nouveaux noms passent d'abord, les anciens restent acceptés pendant la transition, avec un
 * seul avertissement par nom et par processus sur la sortie d'erreur (le journal sous systemd ou
 * Docker). Rien n'est déplacé ni réécrit.
 *
 * Fonctions `static inline` : aucun fichier à lier, l'en-tête suffit (hub C et Station C).
 * Le drapeau `averti` appartient à l'appelant (une variable `static bool` par nom lu).
 */
#ifndef C_PORT_RTKC_NOMS_H
#define C_PORT_RTKC_NOMS_H

#include <stdio.h>
#include <sys/stat.h>

/* Valeur d'une variable renommée : celle du nouveau nom s'il est posé (même vide), sinon celle de
 * l'ancien, avec un avertissement la première fois. Les valeurs sont lues par l'appelant (getenv,
 * ou sa propre lecture qui vérifie l'UTF-8), pour garder ses règles. */
static inline const char *rtkc_env_choisir(const char *nouveau, const char *v_nouveau, const char *ancien,
                                           const char *v_ancien, bool *averti)
{
    if (v_nouveau) return v_nouveau;
    if (v_ancien && averti && !*averti) {
        *averti = true;
        fprintf(stderr, "avertissement : %s lue sous son ancien nom ; renommez-la %s (l'ancien nom sera retiré)\n",
                ancien, nouveau);
    }
    return v_ancien;
}

/* Chemin renommé (fichier ou dossier) : le nouveau s'il existe, sinon l'ancien s'il existe (avec
 * un avertissement la première fois), sinon le nouveau (installation neuve). */
static inline const char *rtkc_chemin_choisir(const char *nouveau, const char *ancien, bool *averti)
{
    struct stat st;
    if (stat(nouveau, &st) == 0) return nouveau;
    if (stat(ancien, &st) != 0) return nouveau;
    if (averti && !*averti) {
        *averti = true;
        fprintf(stderr, "avertissement : %s lu sous son ancien nom ; le nouveau est %s (rien n'est déplacé)\n", ancien,
                nouveau);
    }
    return ancien;
}

/* Variante pour un chemin que l'installation pose encore sous l'ancien nom (Station, phase 1 :
 * install.sh crée toujours /etc/rtkc-station et /var/lib/rtkc-station) : le nouveau s'il
 * existe, sinon l'ancien (avertissement la première fois s'il existe). Sans l'un ni l'autre, l'ancien
 * reste le défaut, comme le programme Rust. */
static inline const char *rtkc_chemin_repli(const char *nouveau, const char *ancien, bool *averti)
{
    struct stat st;
    if (stat(nouveau, &st) == 0) return nouveau;
    if (stat(ancien, &st) == 0) return rtkc_chemin_choisir(nouveau, ancien, averti); /* l'ancien, averti */
    return ancien;
}

#endif
