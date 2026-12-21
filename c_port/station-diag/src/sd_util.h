/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Outils internes du point 6 de la tranche 2 : dates de chrono, lecture de fichiers, texte
 * « lossy », lancement d'une commande de la liste fixe. */
#ifndef SD_UTIL_H
#define SD_UTIL_H

#include <stddef.h>
#include <stdint.h>

#include "c_port/compat.h"
#include "station/st_json.h"
#include "../../engine/src/ge_text.h"

/* Formes de date de chrono pour `DateTime::from_timestamp_millis(ms)` (faux hors du domaine de
 * chrono 0.4.45, comme le `None` de Rust ; rien n'est alors écrit). */
typedef enum {
    SD_RFC3339_SECS,   /* to_rfc3339_opts(Secs, true) : 2026-11-21T10:00:00Z */
    SD_RFC3339_MILLIS, /* to_rfc3339_opts(Millis, true) : 2026-11-21T10:00:00.123Z */
    SD_UTC_MINUTE,     /* format("%Y-%m-%d %H:%M UTC") */
    SD_COMPACT,        /* format("%Y%m%dT%H%M%SZ") */
    SD_DAY_MINUTE,     /* format("%Y%m%d-%H%M") */
} sd_datefmt;
bool sd_date(ge_ds *d, int64_t ms, sd_datefmt f);
/* Jours depuis l'époque → (année, mois, jour). */
void sd_civil(int64_t days, int64_t *y, unsigned *m, unsigned *dd);
int64_t sd_days_from_civil(int64_t y, unsigned m, unsigned d);

/* `std::fs::read_to_string(p)` : contenu (NUL final, *n) ou nullptr (absent, illisible, non
 * UTF-8, plus de `limit` octets). */
char *sd_read_utf8(const char *path, size_t limit, size_t *n);
/* `String::from_utf8_lossy`. */
void sd_lossy(ge_ds *d, const void *p, size_t n);
/* `std::fs::create_dir_all(p)` (même algorithme : mkdir, parent si ENOENT, dossier déjà là
 * accepté) : 0 ou errno. */
int sd_create_dir_all(const char *p);
/* Chemin `a/b` (b relatif) ou `b` s'il est absolu (`Path::join`). */
void sd_join(ge_ds *d, const char *a, const char *b);

/* Sortie d'une commande (`diag::command`, `storage_inventory::enrich_smart`) : lancée sans
 * shell (fork + execvp, entrée /dev/null), délai en ms, sorties gardées jusqu'à `limit` octets
 * (le reste lu et jeté). Rend 0 (terminée : *code, *signaled), 1 (introuvable : ENOENT à
 * l'exécution), 2 (délai dépassé, tuée), -1 (autre échec : errno_out). */
typedef struct {
    int code;
    bool signaled;
    ge_ds out, err;
    bool out_over; /* plus de `limit` octets sur la sortie standard */
    int errno_out;
} sd_cmd;
int sd_cmd_run(const char *const *argv, int64_t timeout_ms, size_t limit, bool want_err, sd_cmd *r);
void sd_cmd_free(sd_cmd *r);

#endif
