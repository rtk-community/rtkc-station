/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Essais du suivi du calcul de position (include/station/st_suivi.h) : heures, passages d'étape, état relu et
 * écrit, reprise au démarrage. Deux dossiers en mémoire en arguments (position.mk), dont un presque plein. */
#define _DEFAULT_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "station/st_suivi.h"
#include "../../station/src/st_util.h"

static int echecs, essais;
#define VERIFIE(c)                                                                                 \
    do {                                                                                           \
        essais++;                                                                                  \
        if (!(c)) {                                                                                \
            echecs++;                                                                              \
            fprintf(stderr, "%s:%d : échec : %s\n", __FILE__, __LINE__, #c);                       \
        }                                                                                          \
    } while (0)

#define MIN 60000LL
#define H (60 * MIN)
#define J (24 * H)
static int64_t g_jour; /* 2026-12-26 */
static int64_t le(int jours, int h, int mn) { return (g_jour + jours) * J + h * H + mn * MIN; }

static bool connue(const char *c) { return !strcmp(c, "essai_un") || !strcmp(c, "essai_deux"); }

static st_calc_resultat resultat(const char *verdict, const char *raisons)
{
    ge_ds t = {0};
    st_calc_resultat r;
    st_ds_printf(&t,
                 "{\"id\":\"essai-1\",\"jour\":\"2026-12-26\",\"antenne\":\"A\",\"radome\":\"\",\"hauteur_m\":0,\"version\":\"1\",\"verdict\":"
                 "\"%s\",\"raisons\":%s,\"mesures_n\":{},\"sans_antenne\":0,\"galileo_non_utilise\":false,\"point\":\"arp\",\"essai_ecef\":4200000.5}",
                 verdict, raisons);
    if (t.oom || !st_calc_resultat_texte(t.s, t.len, "essai-1", connue, &r)) exit(2);
    ge_ds_free(&t);
    return r;
}

static st_prod_fichier fichier(const char *nom)
{
    st_prod_fichier f = {.taille = 1000, .date_ms = 1798300000000, .recu_ms = 1798300100000};
    snprintf(f.nom, sizeof f.nom, "%s", nom);
    snprintf(f.adresse, sizeof f.adresse, "https://exemple.invalid/%s", nom);
    memset(f.sha256, 'a', 64);
    return f;
}

static st_prod_fin lot(void)
{
    return (st_prod_fin){.issue = ST_PROD_OK, .statut = 200, .f = {fichier("O.SP3"), fichier("B.BIA"), fichier("C.CLK")}};
}

static st_suivi_demande demande(bool final)
{
    st_suivi_demande d = {.id = "essai-1", .pipeline = "base", .jour = g_jour, .final = final, .fichier_pret = true};
    snprintf(d.saisie.antenne, sizeof d.saisie.antenne, "ESSAI900.00");
    snprintf(d.saisie.recepteur, sizeof d.saisie.recepteur, "Récepteur d’essai");
    d.saisie.hauteur_m = 1.5;
    d.provenance = (st_suivi_provenance){.voisine = ST_VOISINE_NON, .autonome = true, .autonome_ecef_m = {4200000.5, -370000.25, 4780000.0}};
    return d;
}

/* L'état s'écrit, se relit, et se réécrit pareil. */
static bool tient(const st_suivi *e)
{
    ge_ds a = {0}, b = {0};
    st_suivi r;
    bool ok = st_suivi_json(e, &a) && st_suivi_texte(a.s, a.len, connue, &r);
    if (ok) {
        ok = st_suivi_json(&r, &b) && a.len == b.len && !memcmp(a.s, b.s, a.len) && r.etape == e->etape && r.prochain_ms == e->prochain_ms;
        st_suivi_liberer(&r);
    }
    ge_ds_free(&a);
    ge_ds_free(&b);
    return ok;
}

/* Amène un état neuf jusqu'au calcul, premier essai du lendemain. */
static void jusqu_au_calcul(st_suivi *e, bool final)
{
    st_suivi_demande d = demande(final);
    st_prod_fichier t = fichier(ST_PROD_TABLE);
    st_prod_fin f = lot();
    *e = (st_suivi){0};
    st_suivi_table_recue(e, &t);
    if (!st_suivi_lancer(e, &d, le(1, 1, 0), 0) || !st_suivi_telecharger(e, le(1, 16, 30)) || !st_suivi_lot_fini(e, le(1, 16, 40), 0, &f) ||
        !st_suivi_calculer(e, le(1, 16, 41)))
        exit(2);
}

static void verdict(st_suivi *e, int64_t t, const char *v, const char *raisons)
{
    st_calc_resultat r = resultat(v, raisons);
    VERIFIE(st_suivi_verdict(e, t, 0, &r, false) && !r.o);
}

static void t_heures(void)
{
    VERIFIE(st_suivi_premier_ms(g_jour, false, 0) == le(1, 16, 30));
    VERIFIE(st_suivi_premier_ms(g_jour, false, 90 * MIN) == le(1, 18, 0) && st_suivi_premier_ms(g_jour, false, 90 * MIN + 1) == le(1, 16, 30));
    VERIFIE(st_suivi_premier_ms(g_jour, true, 0) == le(6, 0, 0) && st_suivi_limite_ms(g_jour) == le(22, 0, 0));
    for (uint32_t k = 0, h = 1; k < 1000; k++, h = h * 1664525u + 1013904223u) {
        int64_t t = st_suivi_premier_ms(g_jour, false, h);
        if (t < le(1, 16, 30) || t > le(1, 18, 0)) VERIFIE(!"premier essai hors de l'heure prévue");
    }
    static const struct {
        int j, h;
        bool final;
        st_prod_issue i;
        int64_t attendre_s; /* -1 : non demandée */
        int vj, vh; /* attendu ; vj -1 : abandon */
        bool vfinal;
    } T[] = {
        {1, 17, false, ST_PROD_ABSENT, -1, 1, 20, false},
        {1, 17, false, ST_PROD_RESEAU, -1, 1, 20, false},
        {1, 17, false, ST_PROD_REFUSE, -1, 2, 17, false},
        {1, 17, false, ST_PROD_REFUSE, 60, 2, 17, false},
        {1, 17, false, ST_PROD_REFUSE, 48 * 3600, 3, 17, false},
        {1, 17, false, ST_PROD_SERVEUR, 60, 1, 20, false},
        {1, 17, false, ST_PROD_SERVEUR, 5 * 3600, 1, 22, false},
        /* Rapides jamais publiés : les finals prennent la suite, à partir du 6e jour. */
        {5, 20, false, ST_PROD_ABSENT, -1, 5, 23, false},
        {5, 21, false, ST_PROD_ABSENT, -1, 6, 0, true},
        {5, 22, false, ST_PROD_ABIME, -1, 6, 1, true},
        {5, 22, false, ST_PROD_RESEAU, -1, 6, 1, false},
        {30, 0, false, ST_PROD_ABSENT, -1, 30, 3, true},
        {30, 0, false, ST_PROD_RESEAU, -1, -1, 0, false},
        {6, 1, true, ST_PROD_ABSENT, -1, 7, 1, true},
        {20, 23, true, ST_PROD_ABSENT, -1, 21, 23, true},
        {21, 0, true, ST_PROD_ABSENT, -1, -1, 0, true},
        {21, 1, true, ST_PROD_SERVEUR, 1, -1, 0, true},
        {1, 17, false, ST_PROD_SERVEUR, INT64_MAX, -1, 0, false},
    };
    for (size_t k = 0; k < sizeof T / sizeof *T; k++) {
        bool f = T[k].final;
        st_prod_fin fin = {.issue = T[k].i, .attendre = T[k].attendre_s >= 0, .attendre_s = T[k].attendre_s >= 0 ? (uint64_t)T[k].attendre_s : 0};
        int64_t t = st_suivi_prochain_ms(g_jour, &f, le(T[k].j, T[k].h, 0), 0, &fin), v = T[k].vj < 0 ? 0 : le(T[k].vj, T[k].vh, 0);
        if (t != v || f != T[k].vfinal) fprintf(stderr, "heure %zu : %lld au lieu de %lld\n", k, (long long)t, (long long)v);
        VERIFIE(t == v && f == T[k].vfinal);
    }
}

static void t_parcours(void)
{
    st_suivi e = {0};
    st_suivi_demande d = demande(true);
    VERIFIE(tient(&e));
    /* Journée pas encore close. */
    d.fichier_pret = false;
    d.arreter_apres = true;
    d.sortie = "enregistrement-1";
    VERIFIE(st_suivi_lancer(&e, &d, le(0, 12, 0), 0) && e.etape == ST_ETAPE_ATTENTE_FICHIER && tient(&e));
    VERIFIE(!st_suivi_lancer(&e, &d, le(0, 12, 0), 0) && !st_suivi_mesures_utiles(&e, le(0, 12, 0)));
    VERIFIE(!st_suivi_telecharger(&e, le(9, 0, 0)));
    d.provenance.voisine = ST_VOISINE_INCONNU;
    VERIFIE(st_suivi_fichier_pret(&e, &d.provenance, le(1, 0, 1), 10 * MIN) && e.etape == ST_ETAPE_ATTENTE_PRODUITS &&
            e.prochain_ms == le(1, 16, 40) && tient(&e));
    VERIFIE(st_suivi_mesures_utiles(&e, le(25, 23, 59)) && !st_suivi_mesures_utiles(&e, le(26, 0, 0)));
    VERIFIE(!st_suivi_telecharger(&e, le(1, 16, 39)) && st_suivi_telecharger(&e, le(1, 16, 40)) && !e.prochain_ms && tient(&e));
    /* Pas publié : attente, 3 h plus tard. */
    st_prod_fin f = {.issue = ST_PROD_ABSENT, .statut = 404};
    VERIFIE(st_suivi_lot_fini(&e, le(1, 16, 41), 0, &f) && e.etape == ST_ETAPE_ATTENTE_PRODUITS && e.prochain_ms == le(1, 19, 41) &&
            !strcmp(e.raison, "produits_absents") && tient(&e));
    VERIFIE(st_suivi_telecharger(&e, le(1, 19, 41)) && !e.raison[0]);
    f = lot();
    VERIFIE(st_suivi_lot_fini(&e, le(1, 19, 45), 0, &f) && e.etape == ST_ETAPE_TELECHARGEMENT && tient(&e));
    /* Sans table d'antennes : jamais de calcul. */
    VERIFIE(!st_suivi_calculer(&e, le(1, 19, 45)) && st_suivi_table_perimee(&e, le(1, 19, 45)));
    st_prod_fichier t = fichier(ST_PROD_TABLE);
    t.recu_ms = le(1, 19, 46);
    st_suivi_table_recue(&e, &t);
    VERIFIE(!st_suivi_table_perimee(&e, le(1, 19, 46)) && !st_suivi_table_perimee(&e, le(61, 19, 45)) && st_suivi_table_perimee(&e, le(61, 19, 46)) &&
            st_suivi_table_perimee(&e, le(1, 0, 0)));
    VERIFIE(st_suivi_calculer(&e, le(1, 19, 46)) && e.essais == 1 && tient(&e));
    verdict(&e, le(1, 19, 50), "confirm", "[\"essai_un\"]");
    VERIFIE(e.etape == ST_ETAPE_PRET && !e.essais && st_suivi_accepte(&e, ST_RAPIDE) && e.controle[0].etat == ST_CTRL_ABSENT);
    VERIFIE(e.vise_final && e.prochain_ms == le(6, 0, 0) && tient(&e) && st_suivi_mesures_utiles(&e, le(2, 0, 0)));
    /* Affinage : le premier résultat reste, celui des finals vient à côté. */
    VERIFIE(st_suivi_telecharger(&e, le(6, 0, 0)));
    f = (st_prod_fin){.issue = ST_PROD_ABSENT};
    VERIFIE(st_suivi_lot_fini(&e, le(6, 0, 1), 0, &f) && e.etape == ST_ETAPE_PRET && e.prochain_ms == le(7, 0, 1) && tient(&e));
    f = lot();
    VERIFIE(st_suivi_telecharger(&e, le(7, 0, 1)) && st_suivi_lot_fini(&e, le(7, 0, 2), 0, &f) && st_suivi_calculer(&e, le(7, 0, 2)) && tient(&e));
    verdict(&e, le(7, 0, 9), "ok", "[]");
    VERIFIE(e.etape == ST_ETAPE_PRET && !e.prochain_ms && st_suivi_accepte(&e, ST_RAPIDE) && st_suivi_accepte(&e, ST_FINAL) && tient(&e));
    VERIFIE(!st_suivi_mesures_utiles(&e, le(7, 1, 0)) && !st_suivi_arreter(&e, le(7, 1, 0)));
    /* Nouveau calcul : la table et la position appliquée restent, les résultats partent. */
    st_suivi_position p = {.ecef_m = {4200000.1234, -370000.2, 4780000.3}, .repere = "ETRF2000", .origine = "essai"}, q = p;
    q.ecef_m[0] += 1;
    q.pco = true;
    q.pco_mm[2] = 63.1;
    VERIFIE(st_suivi_appliquer(&e, le(7, 2, 0), true, &q, &p) && tient(&e));
    VERIFIE(st_suivi_remise_possible(&e, &q) && !st_suivi_remise_possible(&e, &p) && !st_suivi_remise_possible(&e, nullptr));
    q.ecef_m[2] += 0.00005;
    VERIFIE(st_suivi_remise_possible(&e, &q));
    q.pco_mm[2] += 1;
    VERIFIE(!st_suivi_remise_possible(&e, &q));
    VERIFIE(st_suivi_lancer(&e, &d, le(8, 0, 0), 0) && e.table.nom[0] && e.applique.est && !e.resultat[0] && !e.resultat[1] && tient(&e));
    st_suivi_remise_faite(&e);
    VERIFIE(!e.applique.est && tient(&e));
    /* Première position : rien à remettre. */
    st_suivi_liberer(&e);
    jusqu_au_calcul(&e, false);
    verdict(&e, le(1, 17, 0), "ok", "[]");
    VERIFIE(!e.prochain_ms && !e.vise_final && !st_suivi_appliquer(&e, le(1, 18, 0), true, &p, nullptr));
    VERIFIE(st_suivi_appliquer(&e, le(1, 18, 0), false, &p, nullptr) && !st_suivi_remise_possible(&e, &p) && tient(&e));
    st_suivi_liberer(&e);
    /* Demandes refusées : rien ne change. */
    d = demande(false);
    d.id = "../x";
    VERIFIE(!st_suivi_lancer(&e, &d, le(1, 0, 0), 0) && e.etape == ST_ETAPE_INACTIF);
    d = demande(false);
    d.pipeline = "un-nom-de-recepteur-bien-trop-long";
    VERIFIE(!st_suivi_lancer(&e, &d, le(1, 0, 0), 0));
    d = demande(false);
    d.saisie.hauteur_m = -1;
    VERIFIE(!st_suivi_lancer(&e, &d, le(1, 0, 0), 0) && tient(&e));
}

static void t_refus(void)
{
    st_suivi e;
    jusqu_au_calcul(&e, true);
    verdict(&e, le(1, 17, 0), "refuse", "[\"essai_deux\",\"essai_un\"]");
    VERIFIE(e.etape == ST_ETAPE_REFUSE && !strcmp(e.raison, "essai_deux") && !e.prochain_ms && !sj_get(e.resultat[0], "essai_ecef") && tient(&e));
    VERIFIE(st_suivi_mesures_utiles(&e, le(2, 0, 0))); /* antenne corrigée : les 24 h resservent */
    st_suivi_position p = {.ecef_m = {1, 2, 3}};
    VERIFIE(!st_suivi_appliquer(&e, le(2, 0, 0), false, &p, nullptr));
    st_suivi_liberer(&e);
    /* Raison inconnue de cette version : refusé. */
    jusqu_au_calcul(&e, true);
    verdict(&e, le(1, 17, 0), "confirm", "[\"raison_nouvelle\"]");
    VERIFIE(e.etape == ST_ETAPE_REFUSE && !strcmp(e.raison, "raison_inconnue") && tient(&e));
    st_suivi_liberer(&e);
    /* Final refusé : le premier résultat reste utilisable, et la page a la raison. */
    jusqu_au_calcul(&e, true);
    verdict(&e, le(1, 17, 0), "ok", "[]");
    st_prod_fin f = lot();
    VERIFIE(st_suivi_telecharger(&e, le(6, 0, 0)) && st_suivi_lot_fini(&e, le(6, 0, 1), 0, &f) && st_suivi_calculer(&e, le(6, 0, 2)));
    verdict(&e, le(6, 0, 3), "refuse", "[\"essai_un\"]");
    VERIFIE(e.etape == ST_ETAPE_PRET && !strcmp(e.raison, "essai_un") && !e.prochain_ms && st_suivi_accepte(&e, ST_RAPIDE) &&
            !st_suivi_accepte(&e, ST_FINAL) && e.resultat[1] && tient(&e));
    st_suivi_liberer(&e);
    /* Refus sans calcul, dès l'attente. */
    st_suivi_demande d = demande(true);
    VERIFIE(st_suivi_lancer(&e, &d, le(1, 0, 0), 0) && st_suivi_refuser(&e, le(1, 0, 1), "antenne_absente") && e.etape == ST_ETAPE_REFUSE && tient(&e));
    VERIFIE(!st_suivi_refuser(&e, le(1, 0, 1), "antenne_absente") && !st_suivi_echouer(&e, le(1, 0, 1), "panne"));
    st_suivi_liberer(&e);
    /* Un résultat trop gros pour l'état n'y entre pas. */
    jusqu_au_calcul(&e, false);
    st_calc_resultat r = resultat("ok", "[]");
    char *gros = malloc(ST_SUIVI_RESULTAT_MAX);
    if (!gros) exit(2);
    memset(gros, 'x', ST_SUIVI_RESULTAT_MAX);
    VERIFIE(sj_set(r.o, "gros", sj_strn(gros, ST_SUIVI_RESULTAT_MAX)) && !st_suivi_verdict(&e, le(1, 17, 0), 0, &r, false) && r.o &&
            e.etape == ST_ETAPE_CALCUL);
    free(gros);
    sj_free(r.o);
    VERIFIE(st_suivi_echouer(&e, le(1, 17, 0), "panne") && e.etape == ST_ETAPE_ECHEC && tient(&e));
    st_suivi_liberer(&e);
}

static void t_pannes(void)
{
    st_suivi e = {0};
    st_suivi_demande d = demande(true);
    st_prod_fin f = {.issue = ST_PROD_REFUSE, .statut = 429, .attendre = true, .attendre_s = 30 * 3600};
    /* 403 ou 429 : au moins 24 h ; au deuxième, plus rien. */
    VERIFIE(st_suivi_lancer(&e, &d, le(1, 17, 0), 0) && st_suivi_telecharger(&e, le(1, 17, 0)) && st_suivi_lot_fini(&e, le(1, 17, 0), 0, &f));
    VERIFIE(e.etape == ST_ETAPE_ATTENTE_PRODUITS && e.refus == 1 && e.prochain_ms == le(2, 23, 0) && !strcmp(e.raison, "acces_refuse") && tient(&e));
    VERIFIE(st_suivi_telecharger(&e, le(2, 23, 0)) && st_suivi_lot_fini(&e, le(2, 23, 0), 0, &f) && e.etape == ST_ETAPE_ECHEC && !e.prochain_ms && tient(&e));
    VERIFIE(!st_suivi_heure_venue(&e, le(9, 0, 0)) && st_suivi_mesures_utiles(&e, le(9, 0, 0)));
    /* Jamais publiés : finals, puis abandon au 21e jour ; en nombre d'essais borné. */
    f = (st_prod_fin){.issue = ST_PROD_ABSENT};
    VERIFIE(st_suivi_lancer(&e, &d, le(1, 0, 0), 77));
    int n = 0, n_final = 0;
    int64_t t = 0;
    while (e.etape == ST_ETAPE_ATTENTE_PRODUITS && n < 1000) {
        t = e.prochain_ms;
        n++;
        if (!st_suivi_telecharger(&e, t)) break;
        n_final += e.vise_final;
        if (!st_suivi_lot_fini(&e, t + MIN, 0, &f)) break;
    }
    VERIFIE(e.etape == ST_ETAPE_ECHEC && t >= le(20, 0, 0) && t < le(22, 0, 0) && n_final >= 15 && n_final <= 17 && n < 60);
    /* Lot refusé par le calcul : redemandé tout de suite une fois, puis le lendemain. */
    st_suivi_liberer(&e);
    jusqu_au_calcul(&e, true);
    VERIFIE(st_suivi_produits_mauvais(&e, le(1, 17, 0), 0) && e.prochain_ms == le(1, 17, 0) && e.produits_repris && tient(&e));
    f = lot();
    VERIFIE(st_suivi_telecharger(&e, le(1, 17, 0)) && st_suivi_lot_fini(&e, le(1, 17, 3), 0, &f) && st_suivi_calculer(&e, le(1, 17, 3)) &&
            e.essais == 1 && st_suivi_produits_mauvais(&e, le(1, 17, 5), 0) && e.prochain_ms == le(2, 17, 5) && tient(&e));
    /* Table d'antennes ancienne : reprise une seule fois par calcul. */
    st_suivi_liberer(&e);
    jusqu_au_calcul(&e, true);
    VERIFIE(st_suivi_table_ancienne(&e, le(1, 17, 0), 0) && e.table_reprise && !e.table.nom[0] && e.prochain_ms == le(1, 17, 0) && tient(&e));
    st_prod_fichier tb = fichier(ST_PROD_TABLE);
    st_suivi_table_recue(&e, &tb);
    VERIFIE(st_suivi_telecharger(&e, le(1, 17, 0)) && st_suivi_lot_fini(&e, le(1, 17, 3), 0, &f) && st_suivi_calculer(&e, le(1, 17, 3)) &&
            st_suivi_table_ancienne(&e, le(1, 17, 4), 0) && e.table.nom[0] && e.produits_repris);
    /* La diffusion passe d'abord : trois remises de 6 h, puis échec. */
    st_suivi_liberer(&e);
    jusqu_au_calcul(&e, false);
    t = le(1, 17, 0);
    for (int k = 0; k < 3; k++) {
        VERIFIE(st_suivi_remettre_plus_tard(&e, t) && e.etape == ST_ETAPE_ATTENTE_PRODUITS && e.prochain_ms == t + 6 * H && !e.essais && tient(&e));
        t = e.prochain_ms;
        VERIFIE(st_suivi_telecharger(&e, t) && st_suivi_lot_fini(&e, t, 0, &f) && st_suivi_calculer(&e, t));
    }
    VERIFIE(st_suivi_remettre_plus_tard(&e, t) && e.etape == ST_ETAPE_ECHEC && !strcmp(e.raison, "diffusion") && tient(&e));
    /* Mémoire : 24 h d'attente au plus ; un calcul qui part remet le compte à zéro. */
    VERIFIE(st_suivi_lancer(&e, &d, le(2, 0, 0), 0));
    for (t = le(2, 0, 0); t < le(3, 0, 0); t += 30 * MIN)
        if (!st_suivi_retenir(&e, t, "memoire") || e.etape != ST_ETAPE_ATTENTE_PRODUITS || e.prochain_ms != t + 30 * MIN) VERIFIE(!"attente de la mémoire");
    VERIFIE(tient(&e) && st_suivi_retenir(&e, t, "memoire") && e.etape == ST_ETAPE_ECHEC && !strcmp(e.raison, "memoire") && tient(&e));
    VERIFIE(!st_suivi_retenir(&e, t, "memoire"));
    st_suivi_liberer(&e);
}

static void t_controle(void)
{
    st_suivi e;
    static const struct {
        bool rendu;
        double plat, haut;
        st_suivi_ctrl v;
    } T[] = {{true, 0.01, -0.02, ST_CTRL_ACCORD}, {true, 0.0101, 0, ST_CTRL_ECART}, {true, 0, 0.0201, ST_CTRL_ECART}, {false, 0, 0, ST_CTRL_ECHEC}};
    for (size_t k = 0; k < sizeof T / sizeof *T; k++) {
        jusqu_au_calcul(&e, true);
        st_calc_resultat r = resultat("ok", "[]");
        VERIFIE(st_suivi_verdict(&e, le(1, 17, 0), 0, &r, true) && e.etape == ST_ETAPE_CONTROLE && e.controle[0].etat == ST_CTRL_EN_COURS && tient(&e));
        st_suivi_position p = {.ecef_m = {1, 2, 3}};
        VERIFIE(!st_suivi_appliquer(&e, le(1, 17, 0), false, &p, nullptr)); /* pas avant la fin du contrôle */
        VERIFIE(st_suivi_controle_fini(&e, le(1, 18, 0), T[k].rendu, T[k].plat, T[k].haut) && e.etape == ST_ETAPE_PRET &&
                e.controle[0].etat == T[k].v && e.controle[0].haut_m >= 0 && e.vise_final && e.prochain_ms == le(6, 0, 0) && tient(&e));
        st_suivi_liberer(&e);
    }
    /* Coupé ou arrêté : le résultat reste, dit « non contrôlé ». */
    jusqu_au_calcul(&e, false);
    st_calc_resultat r = resultat("ok", "[]");
    VERIFIE(st_suivi_verdict(&e, le(1, 17, 0), 0, &r, true) && st_suivi_reprise(&e, le(1, 18, 0)) && e.etape == ST_ETAPE_PRET &&
            e.controle[0].etat == ST_CTRL_ECHEC && tient(&e));
    st_suivi_liberer(&e);
    jusqu_au_calcul(&e, true);
    r = resultat("ok", "[]");
    VERIFIE(st_suivi_verdict(&e, le(1, 17, 0), 0, &r, true) && st_suivi_arreter(&e, le(1, 18, 0)) && e.etape == ST_ETAPE_PRET &&
            e.controle[0].etat == ST_CTRL_ABSENT && !e.prochain_ms && tient(&e));
    st_suivi_liberer(&e);
}

static void t_arrets(void)
{
    st_suivi e;
    /* Arrêt propre du service : l'essai ne compte pas, autant de fois que l'on veut. */
    jusqu_au_calcul(&e, false);
    st_prod_fin f = lot();
    for (int k = 0; k < 5; k++)
        VERIFIE(st_suivi_arret_service(&e, le(1, 17, k)) && e.etape == ST_ETAPE_ATTENTE_PRODUITS && !e.essais && tient(&e) &&
                !st_suivi_reprise(&e, le(1, 17, k)) && st_suivi_telecharger(&e, le(1, 17, k)) && st_suivi_lot_fini(&e, le(1, 17, k), 0, &f) &&
                st_suivi_calculer(&e, le(1, 17, k)) && e.essais == 1);
    /* Coupé pendant le calcul : repris une fois ; la deuxième fois, plus d'essai automatique. */
    VERIFIE(st_suivi_reprise(&e, le(1, 18, 0)) && e.etape == ST_ETAPE_ATTENTE_PRODUITS && e.essais == 1 && e.prochain_ms == le(1, 18, 0) && tient(&e));
    /* Coupé pendant le téléchargement : ne compte pas. */
    VERIFIE(st_suivi_telecharger(&e, le(1, 18, 0)) && st_suivi_reprise(&e, le(1, 18, 1)) && e.essais == 1);
    VERIFIE(st_suivi_telecharger(&e, le(1, 18, 1)) && st_suivi_lot_fini(&e, le(1, 18, 2), 0, &f) && st_suivi_calculer(&e, le(1, 18, 2)) && tient(&e));
    VERIFIE(st_suivi_reprise(&e, le(1, 19, 0)) && e.etape == ST_ETAPE_ECHEC && !strcmp(e.raison, "coupures") && !e.prochain_ms && tient(&e));
    VERIFIE(!st_suivi_reprise(&e, le(1, 19, 1)) && !st_suivi_heure_venue(&e, le(20, 0, 0)));
    /* Un nouveau clic repart de zéro. */
    st_suivi_demande d = demande(true);
    VERIFIE(st_suivi_lancer(&e, &d, le(2, 0, 0), 0) && !e.essais);
    /* « Arrêter » : inactif, sans perdre la table ; sans effet la deuxième fois. */
    VERIFIE(st_suivi_arreter(&e, le(2, 0, 1)) && e.etape == ST_ETAPE_INACTIF && !e.id[0] && e.table.nom[0] && tient(&e) && !st_suivi_arreter(&e, le(2, 0, 1)));
    st_suivi_liberer(&e);
    /* Affinage coupé deux fois, ou arrêté : le premier résultat reste. */
    for (int arret = 0; arret < 2; arret++) {
        jusqu_au_calcul(&e, true);
        verdict(&e, le(1, 17, 0), "ok", "[]");
        int64_t t = le(6, 0, 0);
        for (int k = 0; k < 2; k++, t += H) {
            VERIFIE(st_suivi_telecharger(&e, t) && st_suivi_lot_fini(&e, t, 0, &f) && st_suivi_calculer(&e, t));
            if (arret) break;
            VERIFIE(st_suivi_reprise(&e, t) && e.etape == ST_ETAPE_PRET && (k ? !e.prochain_ms : e.prochain_ms == t) && tient(&e));
        }
        if (arret) VERIFIE(st_suivi_arreter(&e, t) && e.etape == ST_ETAPE_PRET && !e.prochain_ms && !e.options.final && tient(&e));
        VERIFIE(st_suivi_accepte(&e, ST_RAPIDE) && !st_suivi_heure_venue(&e, le(20, 0, 0)));
        st_suivi_liberer(&e);
    }
}

/* Remplace `a` par `b` dans l'état écrit ; vrai s'il se relit. */
static bool relit(const char *texte, const char *a, const char *b, st_suivi *e)
{
    const char *p = strstr(texte, a);
    if (!p) {
        fprintf(stderr, "absent de l'état : %s\n", a);
        exit(2);
    }
    ge_ds t = {0};
    ge_ds_catn(&t, texte, (size_t)(p - texte));
    ge_ds_cat(&t, b);
    ge_ds_cat(&t, p + strlen(a));
    bool ok = !t.oom && st_suivi_texte(t.s, t.len, connue, e);
    ge_ds_free(&t);
    if (!ok) VERIFIE(e->etape == ST_ETAPE_INACTIF && !e->id[0] && !e->resultat[0]);
    return ok;
}

static void t_lecture(void)
{
    st_suivi e, r;
    ge_ds t = {0};
    jusqu_au_calcul(&e, true);
    verdict(&e, le(1, 17, 0), "confirm", "[\"essai_un\"]");
    VERIFIE(st_suivi_json(&e, &t));
    VERIFIE(relit(t.s, "\"essais\"", "\"essais\"", &r) && r.jour == g_jour && r.saisie.hauteur_m == 1.5 && r.provenance.autonome &&
            r.provenance.autonome_ecef_m[1] == -370000.25 && !strcmp(r.saisie.recepteur, "Récepteur d’essai") &&
            !strcmp(r.produits[0][ST_PROD_BIAIS].nom, "B.BIA"));
    st_suivi_liberer(&r);
    static const char *const FAUX[][2] = {
        {"\"format\":1", "\"format\":2"}, {"\"format\":1", "\"format\":1,\"nouvelle\":0"}, {"\"format\":1,", ""},
        {"\"essais\":0", "\"essais\":0,\"essais\":0"}, {"\"essais\":0", "\"essais\":-1"}, {"\"essais\":0", "\"essais\":0.5"},
        {"\"etape\":\"pret\"", "\"etape\":\"parti\""}, {"\"etape\":\"pret\"", "\"etape\":\"inactif\""}, {"\"etape\":\"pret\"", "\"etape\":\"calcul\""},
        {"\"etape\":\"pret\"", "\"etape\":\"attente_produits\""}, {"\"etape\":\"pret\"", "\"etape\":\"controle\""},
        {"\"etape\":\"pret\"", "\"etape\":\"refuse\""}, {"\"id\":\"essai-1\",\"jour\":\"2026-12-26\",\"options\"", "\"id\":\"essai-2\",\"jour\":\"2026-12-26\",\"options\""},
        {"\"jour\":\"2026-12-26\",\"options\"", "\"jour\":\"2026-12-25\",\"options\""}, {"\"jour\":\"2026-12-26\",\"options\"", "\"jour\":\"2026-02-30\",\"options\""},
        {"\"jour\":\"2026-12-26\",\"options\"", "\"jour\":null,\"options\""}, {"\"pipeline\":\"base\"", "\"pipeline\":\"\""},
        {"\"nom\":\"B.BIA\"", "\"nom\":\"../B.BIA\""}, {"https://exemple.invalid/B.BIA", "http://exemple.invalid/B.BIA"},
        {"\"nom\":\"igs20.atx.gz\"", "\"nom\":\"autre.atx.gz\""}, {"\"sha256\":\"aa", "\"sha256\":\"AA"}, {"\"taille\":1000", "\"taille\":0"},
        {"\"hauteur_m\":1.5", "\"hauteur_m\":-1.5"}, {"\"hauteur_m\":1.5", "\"hauteur_m\":\"1.5\""}, {"[4200000.5,", "[1e9,"},
        {"[4200000.5,", "[4200000.5,1,"}, {"\"antenne\":\"ESSAI900.00\"", "\"antenne\":\"ESSAI 900\""}, {"\"raison\":\"\"", "\"raison\":\"Une phrase\""},
        {"\"etat\":\"absent\"", "\"etat\":\"accord\""}, {"{\"etat\":\"absent\",\"haut_m\":null,\"plat_m\":null}", "{\"etat\":\"accord\",\"haut_m\":0.5,\"plat_m\":0}"},
        {"\"prochain_ms\":1", "\"prochain_ms\":99999999999999991"}, {"\"vise\":\"final\"", "\"vise\":\"autre\""},
        {"\"arreter_apres\":false", "\"arreter_apres\":true"}, {"\"verdict\":\"confirm\"", "\"verdict\":\"ok\""}, {"\"voisine\":false", "\"voisine\":0"}};
    for (size_t k = 0; k < sizeof FAUX / sizeof *FAUX; k++)
        if (relit(t.s, FAUX[k][0], FAUX[k][1], &r)) {
            fprintf(stderr, "accepté : %s\n", FAUX[k][1]);
            VERIFIE(!"état faux accepté");
            st_suivi_liberer(&r);
        }
    /* Coupé n'importe où : jamais accepté. */
    for (size_t k = 0; k + 1 < t.len; k++)
        if (st_suivi_texte(t.s, k ? k - 1 : 0, connue, &r)) VERIFIE(!"état coupé accepté");
    VERIFIE(!st_suivi_texte(nullptr, 0, connue, &r));
    /* Écrit par une version plus récente, avec une raison inconnue ici : relu comme refusé, sans coordonnées. */
    VERIFIE(relit(t.s, "[\"essai_un\"]", "[\"raison_nouvelle\"]", &r) && r.etape == ST_ETAPE_REFUSE && !strcmp(r.raison, "raison_inconnue") &&
            !sj_get(r.resultat[0], "essai_ecef") && tient(&r));
    st_suivi_liberer(&r);
    ge_ds_free(&t);
    st_suivi_liberer(&e);
    /* Un état qui ne se tient pas ne s'écrit pas. */
    e = (st_suivi){.etape = ST_ETAPE_PRET};
    VERIFIE(!st_suivi_json(&e, &t));
    ge_ds_free(&t);
}

static char g_dir[300];
static const char *ch(const char *nom)
{
    static char b[2][600];
    static unsigned k;
    k ^= 1;
    snprintf(b[k], sizeof b[k], "%s/%s", g_dir, nom);
    return b[k];
}
static void poser(const char *nom, const char *t)
{
    FILE *f = fopen(ch(nom), "wb");
    if (!f || fputs(t, f) < 0 || fclose(f) != 0) exit(2);
}
static bool existe(const char *nom)
{
    struct stat s;
    return lstat(ch(nom), &s) == 0;
}
static unsigned droits(const char *nom)
{
    struct stat s;
    return lstat(ch(nom), &s) == 0 ? (unsigned)s.st_mode & 07777 : 0;
}

static void t_dossier(const char *grand)
{
    st_suivi e, r;
    int64_t t = le(1, 20, 0);
    snprintf(g_dir, sizeof g_dir, "%s/position", grand);
    VERIFIE(st_suivi_ouvrir(g_dir, t, connue, &e) == ST_SUIVI_ABSENT && e.etape == ST_ETAPE_INACTIF && droits("") == 0700 && droits("travail") == 0700);
    /* Calcul en cours au moment de la coupure. */
    jusqu_au_calcul(&e, true);
    VERIFIE(st_suivi_ecrire(g_dir, &e) && droits("etat.json") == 0600);
    poser("igs20.atx.gz", "x");
    poser("mesures.rnx.gz", "x");
    poser(".prive-0123.tmp", "x");
    poser("travail/O.SP3", "x");
    poser("travail/C.CLK.part", "x");
    if (mkdir(ch("travail/prets"), 0700) != 0 || symlink(grand, ch("travail/lien")) != 0) exit(2);
    poser("travail/prets/orbites.sp3", "x");
    poser("../ailleurs", "x");
    VERIFIE(chmod(g_dir, 0755) == 0);
    VERIFIE(st_suivi_ouvrir(g_dir, t, connue, &r) == ST_SUIVI_REPRIS && r.etape == ST_ETAPE_ATTENTE_PRODUITS && r.essais == 1 && r.table.nom[0]);
    VERIFIE(droits("") == 0700 && !existe("travail/O.SP3") && !existe("travail/C.CLK.part") && !existe("travail/prets") && !existe("travail/lien") &&
            existe("travail") && existe("../ailleurs") && existe("mesures.rnx.gz") && existe("igs20.atx.gz") && !existe(".prive-0123.tmp"));
    st_suivi_liberer(&r);
    /* La reprise est déjà enregistrée. */
    VERIFIE(st_suivi_ouvrir(g_dir, t, connue, &r) == ST_SUIVI_LU && r.etape == ST_ETAPE_ATTENTE_PRODUITS);
    st_suivi_liberer(&r);
    /* Deuxième coupure en plein calcul : échec, et il reste. */
    e.essais = 2;
    VERIFIE(st_suivi_ecrire(g_dir, &e) && st_suivi_ouvrir(g_dir, t, connue, &r) == ST_SUIVI_REPRIS && r.etape == ST_ETAPE_ECHEC);
    st_suivi_liberer(&r);
    VERIFIE(st_suivi_ouvrir(g_dir, t, connue, &r) == ST_SUIVI_LU && r.etape == ST_ETAPE_ECHEC);
    st_suivi_liberer(&r);
    /* Fichiers disparus : rien ne compte dessus. */
    VERIFIE(unlink(ch("igs20.atx.gz")) == 0 && unlink(ch("mesures.rnx.gz")) == 0);
    e.essais = 1;
    VERIFIE(st_suivi_ecrire(g_dir, &e) && st_suivi_ouvrir(g_dir, t, connue, &r) == ST_SUIVI_REPRIS && r.etape == ST_ETAPE_ECHEC &&
            !strcmp(r.raison, "mesures_absentes") && !r.table.nom[0]);
    st_suivi_liberer(&r);
    st_suivi_liberer(&e);
    /* Illisible, trop long, autre format, lien ou dossier : mis de côté, et l'on repart. */
    char *long_ = malloc(ST_SUIVI_MAX + 2);
    if (!long_) exit(2);
    memset(long_, ' ', ST_SUIVI_MAX + 1);
    long_[ST_SUIVI_MAX + 1] = '\0';
    const char *const MAUVAIS[] = {"", "{", "{\"format\":2}", long_};
    for (size_t k = 0; k < 4; k++) {
        poser("etat.json", MAUVAIS[k]);
        VERIFIE(st_suivi_ouvrir(g_dir, t, connue, &r) == ST_SUIVI_DE_COTE && r.etape == ST_ETAPE_INACTIF && !existe("etat.json") && existe("etat.illisible.json"));
        VERIFIE(st_suivi_ouvrir(g_dir, t, connue, &r) == ST_SUIVI_ABSENT);
    }
    free(long_);
    VERIFIE(symlink("../ailleurs", ch("etat.json")) == 0 && st_suivi_ouvrir(g_dir, t, connue, &r) == ST_SUIVI_DE_COTE && existe("../ailleurs"));
    /* « travail » pris par un fichier, ou dossier impossible : dit, sans rien casser. */
    VERIFIE(rmdir(ch("travail")) == 0);
    poser("travail", "x");
    VERIFIE(st_suivi_ouvrir(g_dir, t, connue, &r) == ST_SUIVI_PANNE && existe("travail") && !st_suivi_vider_travail(g_dir));
    VERIFIE(st_suivi_ouvrir("/dev/null/position", t, connue, &r) == ST_SUIVI_PANNE && st_suivi_ouvrir("", t, connue, &r) == ST_SUIVI_PANNE);
}

/* Carte pleine : l'ancien état reste entier. */
static void t_plein(const char *plein)
{
    st_suivi e = {0}, r;
    snprintf(g_dir, sizeof g_dir, "%s/position", plein);
    VERIFIE(st_suivi_ouvrir(g_dir, le(1, 0, 0), connue, &e) == ST_SUIVI_ABSENT);
    st_suivi_demande d = demande(false);
    VERIFIE(st_suivi_lancer(&e, &d, le(1, 0, 0), 0) && st_suivi_ecrire(g_dir, &e));
    char b[4096] = {0};
    int fd = open(ch("mesures.rnx.gz"), O_WRONLY | O_CREAT, 0600);
    while (fd >= 0 && write(fd, b, sizeof b) == (ssize_t)sizeof b) {
    }
    if (fd >= 0) close(fd);
    VERIFIE(st_suivi_telecharger(&e, le(1, 17, 0)) && !st_suivi_ecrire(g_dir, &e));
    VERIFIE(st_suivi_ouvrir(g_dir, le(1, 0, 0), connue, &r) == ST_SUIVI_LU && r.etape == ST_ETAPE_ATTENTE_PRODUITS);
    st_suivi_liberer(&r);
    st_suivi_liberer(&e);
}

static void t_textes(void)
{
    for (int k = 1; k < ST_PROD_N; k++) {
        const char *c = st_suivi_issue_code((st_prod_issue)k), *fr = st_suivi_raison_texte(c, false), *en = st_suivi_raison_texte(c, true);
        VERIFIE(*c && fr && en && strcmp(fr, en) != 0);
    }
    static const char *const C[] = {"memoire", "diffusion", "coupures", "duree", "raison_inconnue", "mesures_absentes", "panne"};
    for (size_t k = 0; k < sizeof C / sizeof *C; k++) VERIFIE(st_suivi_raison_texte(C[k], false) && st_suivi_raison_texte(C[k], true));
    VERIFIE(!st_suivi_raison_texte("essai_un", false) && !st_suivi_raison_texte(nullptr, false) && !strcmp(st_suivi_etape_nom(ST_ETAPE_CONTROLE), "controle") &&
            !strcmp(st_suivi_ctrl_nom(ST_CTRL_ECART), "ecart"));
}

int main(int argc, char **argv)
{
    if (argc != 3 || !st_prep_jour(2026, 12, 26, &g_jour)) {
        fputs("usage : test_station_suivi <dossier vide> <dossier de 64 Kio>\n", stderr);
        return 2;
    }
    t_textes();
    t_heures();
    t_parcours();
    t_refus();
    t_pannes();
    t_controle();
    t_arrets();
    t_lecture();
    t_dossier(argv[1]);
    t_plein(argv[2]);
    printf("suivi du calcul : %d vérifications, %d échec(s)\n", essais, echecs);
    return echecs != 0;
}
