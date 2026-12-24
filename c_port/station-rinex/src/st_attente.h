/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Trames reçues avant que l'heure soit sûre (propre au C, écart voulu avec le Rust) : le RTCM ne dit
 * que l'heure dans la semaine ; la date vient de l'horloge. Tant qu'elle n'est pas sûre, les trames
 * attendent dans « .attente-<démarrage>.rtcm » du dossier de la sortie, chacune avec son instant
 * monotone ; elles sont datées et relues quand l'heure l'est.
 *
 * Fichier : position de lecture (8 octets), puis pour chaque trame longueur (4), instant monotone en
 * ms (8) et octets de la trame ; entiers petit-boutistes. <démarrage> : boot_id de Linux, l'horloge
 * monotone ne vaut que pour un démarrage de la machine. */
#ifndef ST_ATTENTE_H
#define ST_ATTENTE_H

#include <stddef.h>
#include <stdint.h>

/* Taille au-delà de laquelle les trames suivantes ne sont plus gardées. */
#define ST_ATTENTE_MAX (512ull * 1024 * 1024)
#define ST_ATTENTE_TRAME_MAX 2048u

typedef struct {
    int fd; /* -1 : fermé */
    uint64_t rd, len;
    char name[64];
} st_attente;

/* Ouvre le fichier de ce démarrage, ou le reprend (fin incomplète retirée) : 0 ou -errno. */
[[nodiscard]] int st_attente_open(st_attente *a, const char *dir);
/* Le reprend seulement s'il existe : vrai s'il reste des trames à lire. */
bool st_attente_resume(st_attente *a, const char *dir);
/* Ajoute une trame : 0, -errno, ou -EFBIG à la limite. */
[[nodiscard]] int st_attente_put(st_attente *a, const uint8_t *p, size_t n, int64_t mono_ms);
bool st_attente_left(const st_attente *a);
/* Trame suivante dans buf (ST_ATTENTE_TRAME_MAX) ; faux : plus rien de lisible. */
bool st_attente_next(st_attente *a, uint8_t *buf, size_t *n, int64_t *mono_ms);
/* Inscrit la position de lecture : après un arrêt, rien n'est relu deux fois. */
void st_attente_mark(st_attente *a);
/* Ferme ; `dir` non nul : efface le fichier. */
void st_attente_close(st_attente *a, const char *dir);
/* Trames d'un démarrage précédent, impossibles à dater : rangées dans le jour `day` sous
 * « heure-inconnue-<démarrage>.rtcm3 », jamais publiées en RINEX. Nombre de fichiers rangés. */
size_t st_attente_put_aside(const char *dir, const char *day);

#endif
