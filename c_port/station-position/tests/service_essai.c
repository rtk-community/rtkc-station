/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Le service du calcul de position, mené ligne par ligne par station-position/banc/service.py : heure,
 * diffusion et clics viennent de l'entrée ; l'état gardé est rendu sur la sortie. Rien que 127.0.0.1.
 *
 * Arguments : dossier, dossier RINEX (« - » : aucune sortie), adresse des produits, adresse de la table,
 * certificat PEM, programme de calcul, moteur PRIDE, échange, sortie de PRIDE. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <event2/event.h>
#include <openssl/ssl.h>

#include "station/st_netc.h"
#include "station/st_rinex_run.h"
#include "station/st_service.h"
#include "../../station/src/st_util.h"

typedef struct {
    int64_t heure;
    bool retard;
    uint64_t perdues;
    const char *rinex;
} essai;

/* La chaîne que la surveillance suit : antenne et hauteur viennent de l'essai. */
static char g_antenne[21] = "TRM57971.00";
static const char *veillee(void *ctx, st_svc_demande *d, ge_ds *dossier)
{
    const essai *e = ctx;
    if (!strcmp(e->rinex, "-")) return "enregistrement_absent";
    ge_ds_cat(dossier, e->rinex);
    *d = (st_svc_demande){.pipeline = "base", .antenne = g_antenne, .radome = "", .serie = "", .recepteur = "essai", .hauteur_m = 2.0431};
    return nullptr;
}
static bool jamais(void *ctx)
{
    (void)ctx;
    return false;
}

/* La dernière journée que la surveillance a signalée, telle qu'elle partirait au hub. */
static char g_calculee[8192] = "null";
static void envoi_texte(const st_svc *svc, char *out, size_t cap)
{
    sj *c = st_svc_envoi(svc, true);
    if (!c) c = st_svc_envoi(svc, false);
    ge_ds t = {0};
    if (c) sj_write(&t, c);
    snprintf(out, cap, "%s", t.s ? t.s : "null");
    ge_ds_free(&t);
    sj_free(c);
}
/* Des seuils d'essai seulement : ceux de la Station attendent l'épreuve. */
static const st_mv_seuils g_seuils = {.jours = 3, .relatif_m = {0.010, 0.020}, .diffusee_m = {0.020, 0.040}};
static void calculee(void *ctx, const st_svc *svc, const st_svc_demande *d, unsigned retenues, const char *etat)
{
    (void)etat;
    (void)ctx;
    (void)d;
    (void)retenues;
    envoi_texte(svc, g_calculee, sizeof g_calculee);
}

static int64_t heure(void *ctx) { return ((essai *)ctx)->heure; }
static void diffusion(void *ctx, st_svc_diffusion *d)
{
    const essai *e = ctx;
    *d = (st_svc_diffusion){.retard = e->retard, .perdues = e->perdues};
}
static bool dossier_rinex(void *ctx, const char *pipeline, ge_ds *dossier)
{
    const essai *e = ctx;
    if (!strcmp(e->rinex, "-") || strcmp(pipeline, "base") != 0) return false;
    ge_ds_cat(dossier, e->rinex);
    return !dossier->oom;
}

/* Laisse vivre la boucle (téléchargements) pendant `ms`. */
static void vivre(struct event_base *b, int ms)
{
    for (int k = 0; k < ms; k += 5) {
        (void)event_base_loop(b, EVLOOP_NONBLOCK);
        nanosleep(&(struct timespec){0, 5000000}, nullptr);
    }
}

int main(int argc, char **argv)
{
    if (argc != 10) return 2;
    FILE *f = fopen(argv[5], "r");
    static char pem[1 << 16];
    size_t n = f ? fread(pem, 1, sizeof pem, f) : 0, certs = 0;
    if (f) fclose(f);
    void *ca = st_netc_ca_new(pem, n, &certs);
    essai e = {.rinex = argv[2]};
    const st_prod_essai p = {.code = argv[3], .table = argv[4], .tls_ctx = ca, .debit = 50u << 20};
    st_svc_env env = {.diffusion = diffusion, .dossier_rinex = dossier_rinex, .ctx = &e, .programme = argv[6],
                            .pride_moteur = argv[7], .pride_echange = argv[8], .pride_sortie = argv[9], .produits = &p,
                            .maintenant = heure, .tic_ms = 3600000};
    struct event_base *b = event_base_new();
    st_svc *s = nullptr;
    st_veille *veille = nullptr;
    char ligne[512];
    while (b && ca && fgets(ligne, sizeof ligne, stdin)) {
        ligne[strcspn(ligne, "\n")] = '\0';
        long long v = 0;
        char mot[32] = "", a[64] = "", c[64] = "";
        double h = 0;
        if (sscanf(ligne, "%31s", mot) != 1) continue;
        if (!strcmp(mot, "heure") && sscanf(ligne, "%*s %lld", &v) == 1) {
            e.heure = v;
        } else if (!strcmp(mot, "ouvrir")) {
            s = st_svc_new(b, argv[1], &env);
        } else if (!strcmp(mot, "veille_ouvrir")) {
            st_veille_free(veille); /* rouverte : la relance de la Station */
            const st_veille_env ve = {.chaine = veillee, .manuel_occupe = jamais, .calculee = calculee, .seuils = &g_seuils, .ctx = &e};
            ge_ds d = {0};
            st_ds_printf(&d, "%s-veille", argv[1]);
            veille = st_veille_new(b, d.s, &env, &ve);
            ge_ds_free(&d);
        } else if (veille && !strcmp(mot, "veille_tic")) {
            st_veille_tic(veille);
            vivre(b, 150);
        } else if (veille && !strcmp(mot, "veille_regler") && sscanf(ligne, "%*s %lld %63s", &v, a) == 2) {
            printf("regler %d\n", (int)st_veille_regler(veille, v != 0, !strcmp(a, "rapide")));
        } else if (!strcmp(mot, "purge") && sscanf(ligne, "%*s %lld", &v) == 1) {
            st_output_purge(e.rinex, (uint32_t)v, e.heure / 1000); /* la purge des enregistrements */
        } else if (!strcmp(mot, "antenne") && sscanf(ligne, "%*s %63s", a) == 1) {
            snprintf(g_antenne, sizeof g_antenne, "%.20s", a);
        } else if (veille && !strcmp(mot, "veille_lu")) {
            printf("lu %d\n", (int)st_veille_avis_lu(veille));
        } else if (!strcmp(mot, "veille_envoi")) {
            puts(g_calculee);
        } else if (s && !strcmp(mot, "envoi")) {
            char l[8192];
            envoi_texte(s, l, sizeof l);
            puts(l);
        } else if (veille && !strcmp(mot, "veille_etat")) {
            sj *o = st_veille_vue(veille);
            ge_ds t = {0};
            if (o) sj_write(&t, o);
            puts(t.s ? t.s : "null");
            ge_ds_free(&t);
            sj_free(o);
        } else if (!strcmp(mot, "fermer")) {
            st_svc_free(s);
            s = nullptr;
        } else if (!strcmp(mot, "retard") && sscanf(ligne, "%*s %lld", &v) == 1) {
            e.retard = v != 0;
        } else if (s && !strcmp(mot, "lancer") && sscanf(ligne, "%*s %lld %63s %lf %63s", &v, a, &h, c) == 4) {
            const st_svc_demande d = {.pipeline = "base", .jour = v, .antenne = a, .radome = strcmp(c, "-") ? c : "", .hauteur_m = h};
            printf("lancer %d\n", (int)st_svc_lancer(s, &d));
        } else if (s && !strcmp(mot, "arreter")) {
            st_svc_arreter(s);
        } else if (s && !strcmp(mot, "pride") && sscanf(ligne, "%*s %lld", &v) == 1) {
            printf("pride %d\n", (int)st_svc_pride_regler(s, v != 0));
        } else if (!strcmp(mot, "eprouve") && sscanf(ligne, "%*s %lld", &v) == 1) {
            env.seuil_eprouve = v != 0; /* avant « ouvrir » */
        } else if (s && !strcmp(mot, "tic")) {
            st_svc_tic(s);
            vivre(b, 150);
        } else if (s && !strcmp(mot, "etat")) {
            ge_ds t = {0};
            if (st_svc_json(s, &t))
                fputs(t.s, stdout);
            else
                puts("etat incoherent");
            ge_ds_free(&t);
        }
        puts(".");
        fflush(stdout);
    }
    st_svc_free(s);
    st_veille_free(veille);
    if (b) event_base_free(b);
    st_netc_cleanup();
    bool ok = b && ca;
    SSL_CTX_free(ca);
    return ok ? 0 : 1;
}
