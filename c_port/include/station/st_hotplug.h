/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/hotplug.rs (récepteurs branchés à chaud ou à froid) et de la partie
 * de setup.rs qu'il emploie (`sniff`, comptes seulement) — lot A, tranche 2, moteur des chaînes.
 * Le premier récepteur d'une Station sans chaîne et en recherche
 * automatique est ajouté si le choix est unique. Une Station réglée
 * continue de proposer les nouveaux récepteurs sans écrire. */
#ifndef ST_HOTPLUG_H
#define ST_HOTPLUG_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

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
/* Phrases NMEA à somme juste. Zéro s'il y en a moins de deux. */
size_t st_hotplug_valid_nmea(const uint8_t *b, size_t n);
void st_hotplug_device_key(ge_ds *d, const char *label);
const char *st_hotplug_model_hint(const char *label);
/* Processus visibles qui tiennent déjà le port, même sans verrou. */
void st_rx_holders(const char *device, ge_ds *who);
/* Débit du terminal local uniquement. Aucune commande au récepteur. */
int st_serial_listen_baud(int fd, uint32_t baud);
/* Identification par libellé pour la première écoute et le réglage sur demande. */
bool st_hotplug_native_label(const char *label);
bool st_hotplug_native_usb(const char *label, const char *target /* nullptr : None */);
void st_hotplug_chain_id(ge_ds *d, const char *label, char *const *existing, size_t n);

/* Même liste pour les réglages et l’écoute. Les noms stables priment.
 * En service, la détection n’inspecte que les noms by-id. */
typedef struct {
    char *path, *label, *target;
    dev_t device, fs;
    ino_t ino;
    bool link;
} st_serial_entry;
[[nodiscard]] bool st_serial_collect(bool all, st_serial_entry **entries, size_t *count);
void st_serial_entries_free(st_serial_entry *entries, size_t count);
bool st_serial_current(const st_serial_entry *entry);
[[nodiscard]] sj *st_serial_candidates(void);

/* ---- tâche ------------------------------------------------------------------------------- */
typedef struct st_hotplug st_hotplug;
/* `run(config_path, edition)` : premier passage après 5 s. `restart(arg)` est appelé
 * quand la configuration a été réécrite (2 s après), au lieu de `lifecycle::exit(76, …)`. */
[[nodiscard]] st_hotplug *st_hotplug_start(struct event_base *base, const char *config_path, st_mode edition_mode,
                                           void (*restart)(void *arg), void *arg);
void st_hotplug_free(st_hotplug *h);
/* `detected()` (path nullptr : tableau trié par chemin) ou la détection d'un chemin (Null). */
[[nodiscard]] sj *st_hotplug_detected(void *h, const char *path);

#endif
