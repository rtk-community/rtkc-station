/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/hotplug.rs (récepteurs branchés à chaud ou à froid) et de la partie
 * de setup.rs qu'il emploie (`sniff`, comptes seulement) — lot A, tranche 2, moteur des chaînes.
 * Toutes les 3 s, le dossier des noms stables (`STATION_SERIAL_BY_ID`, sinon /dev/serial/by-id)
 * est relu ; un périphérique absent de la configuration est écouté sans rien y écrire, aux
 * vitesses usuelles ; un récepteur GNSS utilisable ajoute une chaîne à station.toml (copie
 * gardée, journal, alerte) puis la station redémarre (code 76). `DETECTED` est servi à
 * /api/devices et /api/settings. */
#ifndef ST_HOTPLUG_H
#define ST_HOTPLUG_H

#include <stddef.h>
#include <stdint.h>

#include <event2/event.h>

#include "station/st_config.h"
#include "station/st_json.h"

/* ---- partie pure ------------------------------------------------------------------------- */
typedef struct {
    size_t bytes, rtcm_frames, nmea_sentences, ubx_frames, ubx_rawx, sbf_blocks, sbf_meas;
    bool has_observations;
} st_sniff;
/* `setup::sniff(buf)` (comptes ; la position n'est pas lue ici). Faux si mémoire épuisée. */
[[nodiscard]] bool st_sniff_buf(const uint8_t *b, size_t n, st_sniff *s);
/* `classify` : format (nullptr : None) et utilisabilité. */
const char *st_hotplug_classify(const st_sniff *s, bool *usable);
void st_hotplug_device_key(ge_ds *d, const char *label);
const char *st_hotplug_model_hint(const char *label);
bool st_hotplug_native_usb(const char *label, const char *target /* nullptr : None */);
void st_hotplug_chain_id(ge_ds *d, const char *label, char *const *existing, size_t n);

/* ---- tâche ------------------------------------------------------------------------------- */
typedef struct st_hotplug st_hotplug;
/* `run(config_path, edition, auto)` : premier passage après 5 s. `restart(arg)` est appelé
 * quand la configuration a été réécrite (2 s après), au lieu de `lifecycle::exit(76, …)`. */
[[nodiscard]] st_hotplug *st_hotplug_start(struct event_base *base, const char *config_path, st_mode edition_mode,
                                           bool auto_add, void (*restart)(void *arg), void *arg);
void st_hotplug_free(st_hotplug *h);
/* `detected()` (path nullptr : tableau trié par chemin) ou la détection d'un chemin (Null). */
[[nodiscard]] sj *st_hotplug_detected(void *h, const char *path);

#endif
