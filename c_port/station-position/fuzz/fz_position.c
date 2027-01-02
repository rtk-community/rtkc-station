/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* libFuzzer : préparation des fichiers du calcul de position. Un fichier accepté se relit par le
 * moteur, et le préparer de nouveau ne change rien ; un fichier refusé ne laisse rien.
 * FZ_CIBLE : 0 RINEX, 1 table d'antennes, 2 orbites, 3 horloges, 4 biais, 5 /proc/meminfo,
 * 6 groupe de mémoire (chemin et valeur), 7 demande.json, 8 resultat.json,
 * 9 memory.stat, 10 etat.json (puis des passages d'étape au hasard : l'état s'écrit toujours),
 * 11 en-têtes des serveurs (date, redirection, réponse HTTP).
 * Fichiers de travail : préfixe FZ_POSITION, trois noms fixes réécrits à chaque entrée. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gnss_codec/gc_common.h"
#include "gnss_engine/ge_products.h"
#include "gnss_engine/ge_time.h"
#include "station/st_calcul.h"
#include "station/st_netc.h"
#include "station/st_suivi.h"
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
#elif FZ_CIBLE == 10
static bool connue(const char *c) { return !strcmp(c, "essai_un"); }

/* L'état s'écrit (sauf trop long) et, si `relu`, se relit à la même étape. */
static void tient(const st_suivi *e, bool relu)
{
    ge_ds t = {0};
    st_suivi r;
    if (st_suivi_json(e, &t)) {
        if (!relu) {
            ge_ds_free(&t);
            return;
        }
        if (!st_suivi_texte(t.s, t.len, connue, &r) || r.etape != e->etape || r.prochain_ms != e->prochain_ms) abort();
        st_suivi_liberer(&r);
    } else if (t.len <= ST_SUIVI_MAX) {
        abort();
    }
    ge_ds_free(&t);
}

static void passage(st_suivi *e, uint8_t op, int64_t t)
{
    st_prod_fichier f = {.nom = "igs20.atx.gz", .adresse = "https://exemple.invalid/x", .taille = 1, .date_ms = 1, .recu_ms = 1};
    memset(f.sha256, '0', 64);
    st_prod_fin fin = {.issue = (st_prod_issue)(op >> 4) % ST_PROD_N, .attendre = op & 1, .attendre_s = (uint64_t)op << (op % 50), .f = {f, f, f}};
    st_suivi_demande d = {.id = "essai-2", .pipeline = "base", .jour = e->jour ? e->jour : 20448, .final = op & 16, .fichier_pret = op & 32};
    st_suivi_position p = {.ecef_m = {1, 2, 3}, .pco = op & 16};
    static const char *const R[] = {
        "{\"id\":\"%s\",\"jour\":\"%04d-%02u-%02u\",\"antenne\":\"A\",\"radome\":\"\",\"hauteur_m\":0,\"version\":\"1\",\"verdict\":\"ok\",\"raisons\":[],"
        "\"mesures_n\":{},\"sans_antenne\":0,\"galileo_non_utilise\":false}",
        "{\"id\":\"%s\",\"jour\":\"%04d-%02u-%02u\",\"antenne\":\"A\",\"radome\":\"\",\"hauteur_m\":0,\"version\":\"1\",\"verdict\":\"refuse\",\"raisons\":[\"essai_un\"],"
        "\"mesures_n\":{},\"sans_antenne\":0,\"galileo_non_utilise\":false}"};
    st_calc_resultat r = {0};
    int64_t a;
    uint32_t m, j;
    bool fait = false;
    switch (op % 16) {
    case 0: fait = st_suivi_lancer(e, &d, t, op); break;
    case 1: fait = st_suivi_fichier_pret(e, &d.provenance, t, op); break;
    case 2: fait = st_suivi_telecharger(e, e->prochain_ms); break;
    case 3: fait = st_suivi_lot_fini(e, t, op, &fin); break;
    case 4: st_suivi_table_recue(e, &f); break;
    case 5: fait = st_suivi_calculer(e, t); break;
    case 6: {
        ge_ds x = {0};
        ge_civil_from_days(e->jour, &a, &m, &j);
        st_ds_printf(&x, R[(op >> 4) & 1], e->id, (int)a, (unsigned)m, (unsigned)j);
        if (x.s && st_calc_resultat_texte(x.s, x.len, e->id, connue, &r)) fait = st_suivi_verdict(e, t, op, &r, op & 32);
        sj_free(r.o);
        ge_ds_free(&x);
        break;
    }
    case 7: fait = st_suivi_controle_fini(e, t, op & 16, op / 1000.0, op / 5000.0); break;
    case 8: fait = st_suivi_produits_mauvais(e, t, op); break;
    case 9: fait = st_suivi_table_ancienne(e, t, op); break;
    case 10: fait = st_suivi_retenir(e, t, "memoire"); break;
    case 11: fait = st_suivi_remettre_plus_tard(e, t); break;
    case 12: fait = op & 16 ? st_suivi_echouer(e, t, "panne") : st_suivi_refuser(e, t, "essai_un"); break;
    case 13: fait = op & 16 ? st_suivi_arreter(e, t) : st_suivi_arret_service(e, t); break;
    case 14: fait = st_suivi_reprise(e, t); break;
    default: fait = st_suivi_appliquer(e, t, op & 16, &p, op & 32 ? &p : nullptr); break;
    }
    (void)fait;
}

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    st_suivi e;
    /* Texte, puis passages après le premier octet nul (absent d'un texte JSON). */
    const uint8_t *z = n ? memchr(p, 0, n) : nullptr;
    size_t k = z ? (size_t)(z - p) : n;
    if (!st_suivi_texte((const char *)p, k, connue, &e) && (e.etape != ST_ETAPE_INACTIF || e.id[0] || e.resultat[0])) abort();
    tient(&e, true);
    int64_t t = 1798000000000;
    for (size_t i = k + 1; i + 1 < n && i < k + 64; i += 2) {
        t += (int64_t)p[i] * 600000;
        passage(&e, p[i + 1], t);
        tient(&e, false);
    }
    tient(&e, true);
    st_suivi_liberer(&e);
    return 0;
}
#elif FZ_CIBLE == 11
int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    char *s = malloc(n + 1), u[300];
    if (!s) return 0;
    if (n) memcpy(s, p, n);
    s[n] = '\0';
    int64_t t = 0;
    if (st_prod_date_http(s, &t) && (t < 315964800000 || t > 7289654400000)) abort();
    if (st_prod_redirection("https://exemple.invalid/a", s, u, sizeof u) && (strncmp(u, "https://", 8) || strlen(u) >= sizeof u)) abort();
    free(s);
    st_http_result r;
    if (st_http_parse_response(p, n, &r) >= 0) st_http_result_free(&r);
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
