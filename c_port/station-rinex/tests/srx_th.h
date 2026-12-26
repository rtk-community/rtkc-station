/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Aides du banc de la tranche 2 (rinex en réseau) : dossier vidé, fichier entier, gzip relu,
 * arborescence comparée comme oracle-station-rinex/src/m_run.rs (`arbre`). */
#ifndef SRX_TH_H
#define SRX_TH_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "gc_test/harness.h"
#include "station/st_rinex.h"
#include "../../station/src/st_util.h"
#include "../../station/tests/st_th.h"

void srx_rm_rf(const char *p);
void srx_mkdir_p(const char *p);
char *srx_slurp(const char *path, size_t *n);
bool srx_write(const char *path, const void *p, size_t n);
/* Arborescence triée : noms, puis contenu (gzip décompressé, tampons `.rtcm` par leur taille,
 * `push.jsonl` horodatage masqué, date des lignes de programme masquée). */
void srx_arbre(sb_t *out, const char *dir, const st_station_rewrite *station);
/* Dossier d'essai propre au processus : /tmp/essai-0/srx-c-<pid>/<nom>. */
void srx_base(char *out, size_t cap, const char *nom);

#endif
