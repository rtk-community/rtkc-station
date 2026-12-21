/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C : diagnostic de capacité (st_capacity.c) sur une machine 32 bits
 * (armv7, Raspberry Pi 32 bits). Le nombre de cœurs et de récepteurs est un `size_t` (`usize` du
 * Rust) : 32 bits sur armv7. La mémoire, les trames perdues et la latence restent sur 64 bits.
 *
 * Écart d'architecture déclaré (c_port/docs/station-calculs-musl.md) : l'oracle Rust, construit
 * pour x86_64, tire des nombres de cœurs et de récepteurs jusqu'à 2^64 − 1 ; une Station 32 bits
 * (le Rust 32 bits comme le C) ne peut pas les représenter. Le programme d'essai le dit pour chaque
 * cas concerné (entrée refusée, h_base.c) au lieu de tronquer en silence. Ici, on vérifie que le
 * code de la Station, lui, ne déborde ni ne tronque rien sur toute la plage de ses types :
 *   1. bornes de `size_t` (cœurs, récepteurs) : JSON et message exacts ;
 *   2. champs de 64 bits (mémoire, trames perdues, latence) : valeurs au-delà de 2^32 exactes ;
 *   3. lecture de /proc/meminfo : au-delà de 2^32 kB exacte, au-delà de 2^64 refusée (jamais
 *      repliée) ;
 *   4. la machine où tourne l'essai (qemu-arm pour armv7) : cœurs = sysconf, mémoire cohérente ;
 *   5. récepteurs comptés dans l'état : nombre exact.
 * Les contrôles tournent sur toutes les architectures ; sur 64 bits, ceux du point 1 portent sur
 * 2^64 − 1. */
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_capacity.h"

/* Le JSON du verdict de `m` (nullptr si l'évaluation échoue). */
static char *verdict_json(const st_cap_inputs *m, st_cap_verdict *v)
{
    if (!st_cap_evaluate(m, v)) return nullptr;
    ge_ds d = {0};
    st_cap_verdict_json(&d, v);
    char *s = malloc(d.len + 1);
    if (s) {
        memcpy(s, d.s, d.len);
        s[d.len] = 0;
    }
    ge_ds_free(&d);
    return s;
}

static bool contient(const char *s, const char *motif) { return s && strstr(s, motif); }

static void c_bornes_size_t(void)
{
    char arch[] = "armv7";
    st_cap_inputs m = {0};
    m.arch = arch;
    m.cores = SIZE_MAX;
    m.receivers = SIZE_MAX;
    m.has_load1 = true;
    m.load1 = 1e300; /* charge par cœur > 1,5 même pour SIZE_MAX cœurs : message avec le nombre */
    st_cap_verdict v;
    char *j = verdict_json(&m, &v);
    char attendu[64], phrase[96];
    snprintf(attendu, sizeof attendu, "\"cores\":%zu,", (size_t)SIZE_MAX);
    C_CHECK(contient(j, attendu), "cœurs = SIZE_MAX écrits exactement dans le JSON");
    snprintf(attendu, sizeof attendu, "\"receivers\":%zu,", (size_t)SIZE_MAX);
    C_CHECK(contient(j, attendu), "récepteurs = SIZE_MAX écrits exactement dans le JSON");
    snprintf(phrase, sizeof phrase, "pour %zu cœur(s)", (size_t)SIZE_MAX);
    C_CHECK(contient(j, phrase), "message de charge avec SIZE_MAX cœurs, sans repli");
    C_CHECK(contient(j, "\"level\":\"warning\""), "SIZE_MAX récepteurs : plusieurs récepteurs, niveau calculé");
    free(j);
    st_cap_verdict_free(&v);

    /* 0 cœur (sysconf en échec ailleurs) : ramené à 1 pour la division, écrit tel quel. */
    m.cores = 0;
    m.load1 = 2.0;
    j = verdict_json(&m, &v);
    C_CHECK(contient(j, "\"cores\":0,") && contient(j, "pour 1 cœur(s)"), "0 cœur : division par 1, valeur gardée");
    free(j);
    st_cap_verdict_free(&v);
    if (SIZE_MAX == UINT32_MAX) {
        C_CHECK(sizeof(size_t) == 4, "machine 32 bits : size_t sur 32 bits");
    } else {
        C_CHECK(SIZE_MAX == UINT64_MAX, "machine 64 bits : size_t sur 64 bits");
    }
}

static void c_champs_64(void)
{
    char arch[] = "armv7";
    st_cap_inputs m = {0};
    m.arch = arch;
    m.cores = 4;
    m.receivers = 1;
    m.has_mem_total = m.has_mem_available = true;
    m.mem_total_mb = UINT64_MAX;
    m.mem_available_mb = (uint64_t)UINT32_MAX + 1; /* 2^32 : vaudrait 0 sur 32 bits */
    m.lagged_frames = UINT64_MAX;
    m.has_max_latency = true;
    m.max_latency_ms = INT64_MAX;
    st_cap_verdict v;
    char *j = verdict_json(&m, &v);
    C_CHECK(contient(j, "\"mem_total_mb\":18446744073709551615,"), "mémoire totale 2^64 − 1 exacte");
    C_CHECK(contient(j, "\"mem_available_mb\":4294967296,"), "mémoire libre 2^32 exacte (pas repliée à 0)");
    C_CHECK(contient(j, "\"lagged_frames\":18446744073709551615"), "trames perdues 2^64 − 1 exactes");
    C_CHECK(contient(j, "\"max_latency_ms\":9223372036854775807"), "latence i64 max exacte");
    /* 2^32 Mo libres sur 2^64 − 1 : moins de 5 % : critique, avec les deux nombres exacts. */
    C_CHECK(contient(j, "mémoire presque épuisée : 4294967296 Mo libres sur 18446744073709551615"),
            "message de mémoire avec les valeurs 64 bits exactes");
    free(j);
    st_cap_verdict_free(&v);
}

static void c_meminfo(void)
{
    static const struct {
        const char *texte;
        bool ok;
        uint64_t mo;
        const char *quoi;
    } T[] = {
        {"MemTotal:       4294967296 kB\n", true, 4194304, "2^32 kB : 4 194 304 Mo (pas 0)"},
        {"MemTotal: 18446744073709551615 kB\n", true, UINT64_MAX / 1024, "2^64 − 1 kB exact"},
        {"MemTotal: 18446744073709551616 kB\n", false, 0, "2^64 kB refusé (pas replié)"},
        {"MemTotal: 99999999999999999999999 kB\n", false, 0, "nombre trop grand refusé"},
        {"MemFree: 1 kB\nMemTotal:   8388608 kB\n", true, 8192, "8 Gio : 8 192 Mo"},
    };
    for (size_t k = 0; k < sizeof T / sizeof T[0]; k++) {
        uint64_t mo = 12345;
        bool ok = st_cap_meminfo("MemTotal:", T[k].texte, strlen(T[k].texte), &mo);
        C_CHECK(ok == T[k].ok && (!ok || mo == T[k].mo), T[k].quoi);
    }
}

static void c_machine(void)
{
    st_cap_inputs m;
    bool ok = st_cap_machine(&m);
    C_CHECK(ok, "lecture de la machine");
    if (!ok) return;
    long c = sysconf(_SC_NPROCESSORS_ONLN);
    C_CHECK(m.cores == (c > 0 ? (size_t)c : 1), "cœurs = sysconf(_SC_NPROCESSORS_ONLN)");
    C_CHECK(!m.has_mem_available || !m.has_mem_total || m.mem_available_mb <= m.mem_total_mb,
            "mémoire libre <= mémoire totale");
    st_cap_inputs_free(&m);
}

static void c_recepteurs(void)
{
    /* Cinq chaînes actives (une entrée chacune), deux sans entrée : 5 récepteurs. */
    static const char etat[] =
        "{\"pipelines\":["
        "{\"inputs\":[{\"bytes\":1}],\"outputs\":[{\"kind\":\"ntrip\"}]},"
        "{\"inputs\":[{\"bytes\":1}],\"outputs\":[{\"kind\":\"ntrip\"}]},"
        "{\"inputs\":[{\"bytes\":1}],\"outputs\":[{\"kind\":\"ntrip\"}]},"
        "{\"inputs\":[{\"bytes\":1}],\"outputs\":[{\"kind\":\"ntrip\"}]},"
        "{\"inputs\":[{\"bytes\":1}],\"outputs\":[{\"kind\":\"ntrip\"}]},"
        "{\"inputs\":[],\"outputs\":[]},{\"inputs\":[],\"outputs\":[]}]}";
    sj *s = sj_parse(etat, sizeof etat - 1);
    C_CHECK(s != nullptr, "état d'essai lu");
    if (!s) return;
    char arch[] = "armv7";
    st_cap_inputs m = {0};
    m.arch = arch;
    m.cores = 4;
    st_cap_verdict v;
    bool ok = st_cap_current_with(&m, s, false, &v);
    sj_free(s);
    C_CHECK(ok, "capacité calculée depuis l'état");
    if (!ok) return;
    C_CHECK(v.machine.receivers == 5, "cinq chaînes actives : cinq récepteurs");
    char attendu[48];
    snprintf(attendu, sizeof attendu, "\"receivers\":%zu,", v.machine.receivers);
    ge_ds d = {0};
    st_cap_verdict_json(&d, &v);
    C_CHECK(d.s && d.len && strstr(d.s, attendu), "nombre de récepteurs écrit tel que compté");
    ge_ds_free(&d);
    st_cap_verdict_free(&v);
}

void run_c_capacite32(void);
void run_c_capacite32(void)
{
    c_bornes_size_t();
    c_champs_64();
    c_meminfo();
    c_machine();
    c_recepteurs();
}
