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

#include "station/st_netc.h"
#include "station/st_service.h"
#include "../../station/src/st_util.h"

typedef struct {
    int64_t heure;
    bool retard;
    uint64_t perdues;
    const char *rinex;
} essai;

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
    const st_svc_env env = {.diffusion = diffusion, .dossier_rinex = dossier_rinex, .ctx = &e, .programme = argv[6],
                            .pride_moteur = argv[7], .pride_echange = argv[8], .pride_sortie = argv[9], .produits = &p,
                            .maintenant = heure, .tic_ms = 3600000};
    struct event_base *b = event_base_new();
    st_svc *s = nullptr;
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
        } else if (!strcmp(mot, "fermer")) {
            st_svc_free(s);
            s = nullptr;
        } else if (!strcmp(mot, "retard") && sscanf(ligne, "%*s %lld", &v) == 1) {
            e.retard = v != 0;
        } else if (s && !strcmp(mot, "lancer") && sscanf(ligne, "%*s %lld %63s %lf %63s", &v, a, &h, c) == 4) {
            st_suivi_demande d = {.pipeline = "base", .jour = v, .saisie = {.hauteur_m = h}};
            snprintf(d.saisie.antenne, sizeof d.saisie.antenne, "%s", a);
            snprintf(d.saisie.radome, sizeof d.saisie.radome, "%s", strcmp(c, "-") ? c : "");
            printf("lancer %d\n", (int)st_svc_lancer(s, &d));
        } else if (s && !strcmp(mot, "arreter")) {
            st_svc_arreter(s);
        } else if (s && !strcmp(mot, "pride") && sscanf(ligne, "%*s %lld", &v) == 1) {
            printf("pride %d\n", (int)st_svc_pride_regler(s, v != 0));
        } else if (s && !strcmp(mot, "tic")) {
            st_svc_tic(s);
            vivre(b, 150);
        } else if (s && !strcmp(mot, "etat")) {
            ge_ds t = {0};
            if (st_suivi_json(st_svc_etat(s), &t))
                fputs(t.s, stdout);
            else
                puts("etat incoherent");
            ge_ds_free(&t);
        }
        puts(".");
        fflush(stdout);
    }
    st_svc_free(s);
    if (b) event_base_free(b);
    st_netc_cleanup();
    return b && ca ? 0 : 1;
}
