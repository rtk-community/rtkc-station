/*
 * Contrôle de conformité d'un fichier RINEX d'observations 3.0x / 4.0x et rapport par
 * satellite (port de crates/gnss-engine/src/rinexqc.rs). Toutes les chaînes rendues sont en
 * UTF-8 avec leur longueur (elles peuvent contenir l'octet 0 lu dans le fichier) ; le rapport
 * est alloué et se libère par ge_obs_report_free.
 */
#ifndef GE_RINEXQC_H
#define GE_RINEXQC_H

#include <stddef.h>
#include <stdint.h>

#include "gnss_codec/gc_common.h"

typedef struct {
    char *s; /* terminée par un NUL en plus de len, nullptr si vide */
    size_t len;
} ge_string;

typedef enum { GE_LEVEL_ERROR = 0, GE_LEVEL_WARNING = 1 } ge_level;

typedef struct {
    ge_level level;
    size_t line; /* 1 = première ligne, 0 = fichier entier */
    ge_string message;
} ge_finding;

typedef struct {
    ge_string type;
    size_t count;
} ge_obs_count;

typedef struct {
    ge_string sat;
    size_t epochs;
    double presence;
    ge_obs_count *obs; /* par type, ordre des chaînes (BTreeMap) */
    size_t n_obs;
    size_t slips;
} ge_sat_report;

typedef struct {
    uint32_t sys;      /* point de code du système (clé de BTreeMap<char, …>) */
    ge_string *types;  /* types d'observation déclarés, dans l'ordre */
    size_t n_types;
    bool has_declared; /* interne : nombre annoncé lisible */
    size_t declared;
} ge_sys_types;

typedef struct {
    ge_string version, marker, receiver, antenna;
    size_t epochs;
    bool has_first, has_last;
    ge_string first, last;
    bool has_interval;
    double interval_s;
    size_t gaps, missing_epochs;
    ge_sys_types *obs_types; /* triés par système ; `systems` = leurs clés */
    size_t n_systems;
    size_t errors, warnings;
    ge_finding *findings; /* les 50 premiers */
    size_t n_findings;
    ge_sat_report *sats; /* par identifiant (ordre des chaînes) */
    size_t n_sats;
    bool conform;
} ge_obs_report;

#define GE_MAX_FINDINGS 50

/* `check_obs(text)` : GC_OK, GC_ERR_NULL, GC_ERR_NOMEM. */
[[nodiscard]] int ge_check_obs(const char *text, size_t n, ge_obs_report *out);
void ge_obs_report_free(ge_obs_report *r);

#endif
