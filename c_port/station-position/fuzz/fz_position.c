/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* libFuzzer : préparation des fichiers du calcul de position. Un fichier accepté se relit par le
 * moteur, et le préparer de nouveau ne change rien ; un fichier refusé ne laisse rien.
 * FZ_CIBLE : 0 RINEX, 1 table d'antennes, 2 orbites, 3 horloges, 4 biais, 5 /proc/meminfo,
 * 6 groupe de mémoire (chemin et valeur), 7 demande.json, 8 resultat.json,
 * 9 memory.stat.
 * Fichiers de travail : préfixe FZ_POSITION, trois noms fixes réécrits à chaque entrée. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gnss_codec/gc_common.h"
#include "gnss_engine/ge_products.h"
#include "station/st_calcul.h"
#include "../../station/src/st_util.h"

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n);

#if FZ_CIBLE == 5
int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    uint64_t v = 1;
    if (st_calc_meminfo((const char *)p, n, &v) && v % 1024 != 0) abort();
    return 0;
}
#elif FZ_CIBLE == 6
int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    char c[64];
    uint64_t v;
    if (st_calc_groupe_chemin((const char *)p, n, c, sizeof c) && (c[0] != '/' || strstr(c, "/../"))) abort();
    if (st_calc_groupe_valeur((const char *)p, n, &v) && !(p[0] == 'm' && v == UINT64_MAX) && (p[0] < '0' || p[0] > '9')) abort();
    return 0;
}
#elif FZ_CIBLE == 9
int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    uint64_t v;
    /* Lu seulement si une ligne le nomme (au moins « inactive_file 0 »). */
    if (st_calc_groupe_inactif((const char *)p, n, &v) && n < 15) abort();
    return 0;
}
#elif FZ_CIBLE == 7
int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    st_calc_demande d;
    ge_ds e = {0};
    if (st_calc_demande_texte((const char *)p, n, &d, &e) == ST_SORTIE_VERDICT) {
        char nom[48];
        st_calc_antenne_nom(&d, nom);
        if (e.len || !d.id[0] || !(d.hauteur_m >= 0.0) || (d.antenne[0] != 0) != (nom[0] != 0)) abort();
        for (size_t k = 0; k < ST_PREP_F_N; k++)
            if (!d.fichiers[k][0] || d.fichiers[k][0] == '.' || strchr(d.fichiers[k], '/')) abort();
    } else if (!e.len || strchr(e.s, '\n') || d.id[0]) {
        abort();
    }
    ge_ds_free(&e);
    return 0;
}
#elif FZ_CIBLE == 8
static bool connue(const char *c) { return !strcmp(c, "essai_un"); }

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    st_calc_resultat r;
    if (st_calc_resultat_texte((const char *)p, n, "essai-1", connue, &r)) {
        if (!r.o || (r.raison_inconnue && r.verdict != ST_VERDICT_REFUSE)) abort();
        if (r.verdict == ST_VERDICT_REFUSE && sj_len(r.o) != 11) abort();
    } else if (r.o || r.verdict != ST_VERDICT_REFUSE) {
        abort();
    }
    sj_free(r.o);
    return 0;
}
#else
static char g_de[300], g_vers[300], g_encore[300];
static int64_t g_jour;

static st_prep_err preparer(const char *de, const char *vers)
{
#if FZ_CIBLE == 0
    return st_prep_rinex(de, vers, g_jour);
#elif FZ_CIBLE == 1
    st_prep_table t;
    return st_prep_antennes(de, vers, "ESSAI900.00     DOME", "", g_jour, &t);
#else
    st_prep_fichier f;
#if FZ_CIBLE == 2
    return st_prep_orbites(de, vers, g_jour, &f);
#elif FZ_CIBLE == 3
    return st_prep_horloges(de, vers, g_jour, nullptr, &f);
#else
    return st_prep_biais(de, vers, g_jour, &f);
#endif
#endif
}

static void relire(const char *t, size_t n)
{
#if FZ_CIBLE == 0
    ge_rinex_obs o;
    ge_string e = {0};
    if (ge_parse_rinex_obs(t, n, &o, &e) == GC_OK) ge_rinex_obs_free(&o);
    ge_string_free(&e);
#elif FZ_CIBLE == 1
    ge_antex a;
    if (ge_parse_antex(t, n, &a) != GC_OK) abort();
    ge_antenna_match m;
    if (!a.n_sats || !ge_antex_receiver_or_no_radome(&a, "ESSAI900.00     DOME", 20, "", 0, &m)) abort();
    for (size_t i = 0; i < a.n_sats; i++)
        if (a.sats[i].sat.sys != GC_GPS && a.sats[i].sat.sys != GC_GALILEO) abort();
    ge_antex_free(&a);
#elif FZ_CIBLE == 2
    ge_sp3 s;
    ge_string e = {0};
    if (ge_parse_sp3(t, n, &s, &e) != GC_OK) abort();
    ge_string_free(&e);
    ge_sp3_free(&s);
#elif FZ_CIBLE == 3
    ge_clock_file c;
    if (ge_parse_clk(t, n, &c) != GC_OK) abort();
    for (size_t i = 0; i < c.n_sats; i++)
        if (c.sats[i].sat.sys != GC_GPS && c.sats[i].sat.sys != GC_GALILEO) abort();
    ge_clock_file_free(&c);
#else
    ge_bias_file b;
    if (ge_parse_bia(t, n, &b) != GC_OK) abort();
    ge_bias_file_free(&b);
#endif
}

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    if (!g_de[0]) {
        const char *d = getenv("FZ_POSITION");
        if (!d || strlen(d) > 280) {
            fputs("FZ_POSITION : préfixe des fichiers de travail attendu\n", stderr);
            abort();
        }
        snprintf(g_de, sizeof g_de, "%s.recu", d);
        snprintf(g_vers, sizeof g_vers, "%s.pret", d);
        snprintf(g_encore, sizeof g_encore, "%s.encore", d);
        if (!st_prep_jour(2026, 12, 26, &g_jour)) abort();
    }
    FILE *f = fopen(g_de, "wb");
    if (!f || (n && fwrite(p, 1, n, f) != n) || fclose(f) != 0) abort();
    if (preparer(g_de, g_vers) != ST_PREP_OK) {
        if (access(g_vers, F_OK) == 0) abort();
        return 0;
    }
    size_t a = 0, b = 0;
    char *t = st_read_small(g_vers, (size_t)256 << 20, &a);
    if (!t) abort();
    relire(t, a);
    if (preparer(g_vers, g_encore) != ST_PREP_OK) abort();
    char *u = st_read_small(g_encore, (size_t)256 << 20, &b);
    if (!u || a != b || memcmp(t, u, a) != 0) abort();
    free(t);
    free(u);
    return 0;
}
#endif
