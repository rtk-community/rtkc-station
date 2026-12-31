/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Journée simulée d'une base (moteur ge_sim) et ses données précises, écrites comme de vrais fichiers :
 * RINEX de la Station (jour UTC, donc jusqu'à 0 h le lendemain), orbites, horloges, biais, table
 * d'antennes et demande.json. Rien ne vient d'un vrai récepteur ni d'un vrai centre.
 * Mercredi 23 décembre 2026 : la journée ne passe pas d'une semaine GPS à l'autre. */
#ifndef JOURNEE_H
#define JOURNEE_H

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_common.h"
#include "gnss_engine/ge_models.h"
#include "gnss_engine/ge_products.h"
#include "gnss_engine/ge_sim.h"
#include "../../station/src/st_util.h"

#define PJ_JOUR "2026-12-23"
#define PJ_ANTENNE "ESSAI900.00     DOME"
#define PJ_HAUTEUR 1.5
#define PJ_LUMIERE 299792458.0

/* Zéro : journée normale. */
typedef struct {
    unsigned pas_s;          /* au lieu de 300 */
    unsigned heures;         /* au lieu de 24 */
    bool final, serie;
    bool e5b;                /* récepteur Galileo E1 et E5b, et biais sans E5b, comme ceux de CODE */
    bool une_frequence;      /* L1 et E1 seulement */
    double saut_m;           /* antenne montée d'autant à midi */
    unsigned sans_antenne;   /* premiers satellites Galileo absents de la table */
    const char *entete;      /* antenne écrite dans l'en-tête, au lieu de PJ_ANTENNE */
} pj_options;

typedef struct {
    double arp[3]; /* bas de l'antenne, vrai */
    size_t epoques;
} pj_verite;

static inline void pj_echec(const char *quoi)
{
    fprintf(stderr, "journée simulée : %s\n", quoi);
    exit(2);
}

static inline void pj_ecrire(const char *dossier, const char *nom, const char *p, size_t n)
{
    char c[500];
    snprintf(c, sizeof c, "%s/%s", dossier, nom);
    FILE *f = fopen(c, "wb");
    if (!f || (n && fwrite(p, 1, n, f) != n) || fclose(f) != 0) pj_echec(nom);
}

/* Texte du moteur dont l'en-tête, jusqu'à la première ligne qui commence par `corps`, est remplacé. */
static inline void pj_entete(const char *dossier, const char *nom, const char *tete, ge_string *s, const char *corps)
{
    const char *p = s->s ? strstr(s->s, corps) : nullptr;
    if (!p) pj_echec(nom);
    ge_ds d = {0};
    ge_ds_cat(&d, tete);
    ge_ds_catn(&d, p, s->len - (size_t)(p - s->s));
    if (d.oom) pj_echec("mémoire");
    pj_ecrire(dossier, nom, d.s, d.len);
    ge_ds_free(&d);
    ge_string_free(s);
}

static inline ge_string pj_chaine(const char *t)
{
    ge_string s = {st_strdup(t), strlen(t)};
    if (!s.s) pj_echec("mémoire");
    return s;
}

static inline void pj_mesures(const char *dossier, const pj_options *o, ge_sim_world *w, pj_verite *v)
{
    ge_epoch_obs *e = nullptr;
    size_t n = 0;
    if (ge_sim_generate(w, &e, nullptr, &n) != GC_OK) pj_echec("mesures");
    double repere[3], haut[3] = {0.0, 0.0, PJ_HAUTEUR}, d[3];
    ge_sim_truth_position(w, w->cfg.start, repere);
    const ge_geodetic g = ge_geodetic_from_ecef(repere);
    ge_geodetic_from_enu(&g, haut, d);
    ge_add(repere, d, v->arp);
    v->epoques = n;
    ge_rinex_obs_header h = {.marker = pj_chaine("ESSA"), .receiver_type = pj_chaine("ESSAI"),
                             .antenna_type = pj_chaine(o->entete ? o->entete : PJ_ANTENNE), .antenna_delta_hen = {PJ_HAUTEUR},
                             .has_interval = true, .interval = w->cfg.interval_s, .has_approx_xyz = true};
    memcpy(h.approx_xyz, repere, sizeof repere);
    for (size_t i = 0; i < w->cfg.n_signals; i++) {
        const ge_sim_signals *s = &w->cfg.signals[i];
        bool ok = ge_rinex_obs_header_add_sys(&h, s->sys) == GC_OK;
        for (size_t k = 0; ok && k < 2 * s->n; k++) {
            const char t[3] = {k % 2 ? 'L' : 'C', (char)('0' + s->sigs[k / 2].band), (char)s->sigs[k / 2].attr};
            ok = ge_rinex_obs_header_add_type(&h, s->sys, t, 3) == GC_OK;
        }
        if (!ok) pj_echec("en-tête");
    }
    ge_string s = {0};
    if (ge_write_rinex_obs_dated(&h, e, n, 1.8e9, &s) != GC_OK) pj_echec("RINEX");
    if (o->serie) {
        char *type = strstr(s.s, "ANT # / TYPE");
        if (!type || type < s.s + 60) pj_echec("série");
        memcpy(type - 60, "SN001", 5);
    }
    pj_ecrire(dossier, "mesures.rnx", s.s, s.len);
    ge_string_free(&s);
    ge_rinex_obs_header_free(&h);
    for (size_t i = 0; i < n; i++) ge_epoch_obs_free(&e[i]);
    free(e);
}

#define PJ_DATES 290 /* toutes les 300 s, 0 h le lendemain compris, puis 23:59:30 pour les horloges */

static inline void pj_produits(const char *dossier, const pj_options *o, ge_sim_world *w, ge_epoch minuit)
{
    static ge_sp3_epoch orb[PJ_DATES];
    static ge_clk_epoch clk[PJ_DATES];
    gc_sat sats[128];
    size_t n = 0, no = 0, nc = 0;
    /* Orbites de toute la journée, même si les mesures s'arrêtent avant. */
    for (double t = 0.0; t <= 86400.0; t += 900.0) {
        size_t plus;
        if (ge_sim_extend_nav(w, ge_epoch_add_secs(minuit, t), &plus) != GC_OK) pj_echec("orbites");
    }
    (void)ge_nav_store_sats(&w->nav, sats, 128, &n);
    if (n > 128) pj_echec("satellites");
    for (unsigned k = 0; k < PJ_DATES; k++) {
        /* 0 h, 0 h 05, … 23 h 55, 23:59:30 (horloges), 0 h le lendemain (orbites). */
        const bool derniere = k == 288, suivant = k == 289;
        const ge_epoch t = ge_epoch_add_secs(minuit, derniere ? 86370.0 : suivant ? 86400.0 : 300.0 * k);
        ge_sp3_sat_value *p = calloc(n + 1, sizeof *p);
        ge_clk_sat_value *c = calloc(n + 1, sizeof *c);
        if (!p || !c) pj_echec("mémoire");
        size_t m = 0;
        for (size_t i = 0; i < n; i++) {
            ge_sat_state e;
            if (ge_sim_truth_state(w, sats[i], t, &e) != GC_OK) continue;
            p[m].sat = c[m].sat = sats[i];
            memcpy(p[m].pos, e.pos, sizeof e.pos);
            c[m++].bias = e.clk + 2.0 * ge_dot(e.pos, e.vel) / (PJ_LUMIERE * PJ_LUMIERE);
        }
        if (derniere) free(p);
        else orb[no++] = (ge_sp3_epoch){.t = t, .v = p, .n = m};
        if (suivant) free(c);
        else clk[nc++] = (ge_clk_epoch){.t = t, .v = c, .n = m};
    }
    ge_string s = {0};
    if (ge_write_sp3(orb, no, 300.0, &s) != GC_OK) pj_echec("orbites");
    /* Première ligne et commentaires : ceux d'un centre « ESS », données rapides. */
    char *p = strstr(s.s, " HUB\n");
    if (!p) pj_echec("orbites");
    memcpy(p, " ESS", 4);
    pj_ecrire(dossier, "orbites.essai", s.s, s.len);
    ge_string_free(&s);
    if (ge_write_clk(clk, nc, &s) != GC_OK) pj_echec("horloges");
    ge_ds t = {0};
    st_ds_printf(&t, "%-60s%s\n%-60s%s\n%-60s%s\n%-60s%s\n%-60s%s\n", "     3.00           C", "RINEX VERSION / TYPE",
                 o->final ? "ESSAI final" : "ESSAI rapid", "COMMENT", "   GPS", "TIME SYSTEM ID", "ESS  Essai", "ANALYSIS CENTER", "", "END OF HEADER");
    pj_entete(dossier, "horloges.essai", t.s, &s, "AS ");
    ge_ds_free(&t);
    ge_osb_value osb[1024];
    size_t nb = 0;
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < w->cfg.n_signals; j++)
            for (size_t q = 0; w->cfg.signals[j].sys == sats[i].sys && q < w->cfg.signals[j].n && nb + 2 <= 1024; q++) {
                const gc_signal sig = w->cfg.signals[j].sigs[q];
                double code, phase;
                if (o->e5b && sats[i].sys == GC_GALILEO && sig.band == 7) continue;
                ge_sim_truth_sat_bias(w, sats[i], sig, &code, &phase);
                osb[nb++] = (ge_osb_value){sats[i], sig, false, code / PJ_LUMIERE * 1e9};
                osb[nb++] = (ge_osb_value){sats[i], sig, true, phase / PJ_LUMIERE * 1e9};
            }
    if (ge_write_bia(osb, nb, minuit, ge_epoch_add_secs(minuit, 86400.0), &s) != GC_OK) pj_echec("biais");
    pj_entete(dossier, "biais.essai", "%=BIA 1.00 ESS 2026:358:00000 ESS 2026:357:00000 2026:358:00000 A 00000000\n", &s,
              "+BIAS/SOLUTION");
    for (size_t k = 0; k < no; k++) free((void *)(uintptr_t)orb[k].v);
    for (size_t k = 0; k < nc; k++) free((void *)(uintptr_t)clk[k].v);
}

/* Table dont tous les décalages sont nuls : les mesures simulées n'en portent pas. */
static inline void pj_bloc(ge_ds *d, const char *nom, const char *serie, const char *const *f, size_t nf)
{
    st_ds_printf(d, "%-60s%s\n%-20s%-40s%s\n%-60s%s\n%-60s%s\n", "", "START OF ANTENNA", nom, serie, "TYPE / SERIAL NO", "     0.0", "DAZI",
                 "     0.0  90.0  45.0", "ZEN1 / ZEN2 / DZEN");
    for (size_t k = 0; k < nf; k++)
        st_ds_printf(d, "   %-57s%s\n%-60s%s\n   NOAZI    0.00    0.00    0.00\n   %-57s%s\n", f[k], "START OF FREQUENCY",
                     "      0.00      0.00      0.00", "NORTH / EAST / UP", f[k], "END OF FREQUENCY");
    st_ds_printf(d, "%-60s%s\n", "", "END OF ANTENNA");
}

static inline void pj_table(const char *dossier, const pj_options *o)
{
    static const char *const G[] = {"G01", "G02", "G05"}, *const E[] = {"E01", "E05", "E07"};
    static const char *const R[] = {"G01", "G02", "G05", "E01", "E05", "E07"};
    ge_ds d = {0};
    st_ds_printf(&d, "%-60s%s\n%-60s%s\n", "     1.4            M", "ANTEX VERSION / SYST", "", "END OF HEADER");
    char s[8];
    for (unsigned k = 1; k <= 24; k++) {
        snprintf(s, sizeof s, "G%02u", k);
        pj_bloc(&d, "BLOCK ESSAI", s, G, 3);
        snprintf(s, sizeof s, "E%02u", k);
        if (k > o->sans_antenne) pj_bloc(&d, "GALILEO ESSAI", s, E, 3);
    }
    pj_bloc(&d, PJ_ANTENNE, "", R, 6);
    pj_bloc(&d, "AUTRE123        NONE", "", R, 6);
    if (d.oom) pj_echec("mémoire");
    pj_ecrire(dossier, "antennes.essai", d.s, d.len);
    ge_ds_free(&d);
}

/* demande.json, où la première occurrence de `a` devient `b` (nul : rien). */
static inline void pj_demande(const char *dossier, const pj_verite *v, const char *a, const char *b)
{
    ge_ds d = {0}, e = {0};
    st_ds_printf(&d,
                 "{\"format\":1,\"id\":\"essai\",\"jour\":\"" PJ_JOUR "\",\"produits\":\"rapide\",\"antenne\":\"ESSAI900.00\","
                 "\"radome\":\"DOME\",\"serie\":\"\",\"hauteur_m\":1.5,\"antenne_confirmee\":false,\"voisine\":false,"
                 "\"table_reprise\":false,\"autonome_ecef_m\":[%.1f,%.1f,%.1f],\"fichiers\":{\"mesures\":\"mesures.rnx\","
                 "\"orbites\":\"orbites.essai\",\"horloges\":\"horloges.essai\",\"biais\":\"biais.essai\","
                 "\"antennes\":\"antennes.essai\"}}\n",
                 v->arp[0] + 1.0, v->arp[1] - 1.5, v->arp[2] + 1.0);
    const char *p = a ? strstr(d.s, a) : d.s;
    if (!p) pj_echec(a);
    ge_ds_catn(&e, d.s, (size_t)(p - d.s));
    if (a) ge_ds_cat(&e, b);
    ge_ds_cat(&e, p + (a ? strlen(a) : 0));
    if (e.oom) pj_echec("mémoire");
    pj_ecrire(dossier, "demande.json", e.s, e.len);
    ge_ds_free(&d);
    ge_ds_free(&e);
}

static inline void pj_fabriquer(const char *dossier, const pj_options *o, pj_verite *v)
{
    const ge_epoch minuit = ge_epoch_from_gps_civil(2026, 12, 23, 0, 0, 0.0);
    const double pas = o->pas_s ? o->pas_s : 300.0;
    ge_sim_config c;
    ge_sim_config_default(&c);
    /* La Station range par jour UTC : première époque après 0 h UTC, dernière à 0 h GPS le lendemain. */
    c.start = ge_epoch_add_secs(minuit, pas);
    c.interval_s = pas;
    c.duration_s = (o->heures ? o->heures : 24) * 3600.0 - pas;
    c.seed = 11;
    c.arp_offset_enu[2] = PJ_HAUTEUR;
    if (o->e5b) c.signals[1] = (ge_sim_signals){GC_GALILEO, {{1, 'C'}, {7, 'Q'}}, 2};
    if (o->une_frequence) c.signals[0].n = c.signals[1].n = 1;
    if (o->saut_m > 0.0) c.motion = (ge_motion){.kind = GE_MOTION_STEP, .at_s = 43200.0, .enu = {0.0, 0.0, o->saut_m}};
    ge_sim_world w;
    if (ge_sim_world_new(&w, &c) != GC_OK) pj_echec("monde");
    pj_mesures(dossier, o, &w, v);
    pj_produits(dossier, o, &w, minuit);
    ge_sim_world_free(&w);
    pj_table(dossier, o);
    pj_demande(dossier, v, nullptr, nullptr);
}

#endif
