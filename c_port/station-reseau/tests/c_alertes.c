/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* File des alertes envoyées (st_alertes.h), contrôles propres au C : heure donnée, envois simulés. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_alertes.h"

#define S 1000u
#define HOOK 2u /* bit du canal webhook */
#define NTFY 1u

/* Envois faits depuis le dernier contrôle : « événement niveau canaux message ; ». */
static ge_ds fait;

static void note(st_alertes *a, uint64_t t, const char *ev, const char *key, const char *lv, const char *msg)
{
    bool suivie = strcmp(ev, "raised") == 0 || strcmp(ev, "changed") == 0 || strcmp(ev, "resolved") == 0;
    st_note n = {ev, key, lv, msg, "2026-12-24T08:00:00Z"};
    C_CHECK(st_al_note(a, &n, suivie, t, nullptr), "note acceptée");
}

/* Déroule la file de t à fin, un envoi par seconde ; `rates` : canaux injoignables. */
static unsigned derouler(st_alertes *a, uint64_t t, uint64_t fin, unsigned rates)
{
    unsigned n = 0;
    while (t <= fin) {
        st_al_envoi e;
        uint64_t r;
        if (st_al_choisir(a, t, &e, &r)) {
            if (e.canaux & ~rates) {
                char b[256];
                snprintf(b, sizeof b, "%s %s %u %s%s;", e.event, e.level, e.canaux & ~rates, e.message,
                         e.tard ? " (tard)" : "");
                ge_ds_cat(&fait, b);
            }
            n++;
            st_al_resultat(a, &e, rates, t);
            t += S;
        } else if (r) {
            t = r > t ? r : t + 1;
        } else {
            break;
        }
    }
    return n;
}

static void attendu(const char *nom, const char *v)
{
    const char *f = fait.s && fait.len ? fait.s : "";
    if (strcmp(f, v) != 0) printf("  %s\n  attendu : %s\n  obtenu  : %s\n", nom, v, f);
    C_CHECK(strcmp(f, v) == 0, nom);
    ge_ds_free(&fait);
}

static st_notify_config reglages(const char *niveau, uint64_t silence, bool fin)
{
    return (st_notify_config){.webhook = (char *)"http://127.0.0.1:1/x", .min_level = (char *)niveau,
                              .quiet_s = silence, .resolved = fin};
}

static void silence(void)
{
    st_notify_config c = reglages("warning", 300, true);
    st_alertes *a = st_al_new(&c);
    if (!a) return;
    note(a, 1 * S, "raised", "input:b", "critical", "muet 1");
    derouler(a, 1 * S, 20 * S, 0);
    note(a, 20 * S, "resolved", "input:b", "critical", "muet 1");
    derouler(a, 20 * S, 35 * S, 0);
    attendu("silence : panne, puis fin", "raised critical 2 muet 1;resolved critical 2 muet 1;");
    note(a, 35 * S, "raised", "input:b", "critical", "muet 2");
    derouler(a, 35 * S, 300 * S, 0);
    attendu("silence : deuxième panne retenue", "");
    C_CHECK(st_al_attente(a) == 1, "silence : deuxième panne en attente");
    derouler(a, 301 * S, 900 * S, 0);
    attendu("silence : deuxième panne dite à la fin du silence", "raised critical 2 muet 2 (tard);");
    /* Panne qui clignote : une panne et une fin par silence au plus, le dernier message est vrai. */
    for (unsigned k = 0; k < 60; k++) {
        uint64_t t = (1000 + 10 * k) * S;
        note(a, t, k % 2 ? "raised" : "resolved", "input:b", "critical", "x");
        derouler(a, t, t + 9 * S, 0);
    }
    note(a, 1600 * S, "resolved", "input:b", "critical", "x");
    derouler(a, 1600 * S, 4000 * S, 0);
    attendu("silence : clignotement borné, fini par « résolu »",
            "resolved critical 2 x;raised critical 2 x;resolved critical 2 x;raised critical 2 x;"
            "resolved critical 2 x;");
    st_al_free(a);
}

static void niveaux(void)
{
    st_notify_config c = reglages("warning", 300, true);
    st_alertes *a = st_al_new(&c);
    if (!a) return;
    note(a, 1 * S, "raised", "disk", "warning", "90 %");
    derouler(a, 1 * S, 120 * S, 0);
    note(a, 120 * S, "changed", "disk", "critical", "97 %");
    derouler(a, 120 * S, 121 * S, 0);
    attendu("aggravation : dite tout de suite", "raised warning 2 90 %;changed critical 2 97 %;");
    note(a, 130 * S, "changed", "disk", "warning", "96 %");
    note(a, 140 * S, "changed", "disk", "critical", "98 %");
    derouler(a, 140 * S, 419 * S, 0);
    attendu("aggravation déjà dite : retenue par le silence", "");
    derouler(a, 420 * S, 430 * S, 0);
    attendu("aggravation : dernier état dit à la fin du silence", "changed critical 2 98 % (tard);");
    st_al_free(a);

    /* « Pannes seulement » : la fin d'une panne annoncée arrive, une simple attention n'est jamais dite. */
    c = reglages("critical", 300, true);
    a = st_al_new(&c);
    if (!a) return;
    note(a, 1 * S, "raised", "disk", "critical", "97 %");
    derouler(a, 1 * S, 10 * S, 0);
    note(a, 10 * S, "changed", "disk", "warning", "96 %");
    note(a, 20 * S, "resolved", "disk", "warning", "96 %");
    note(a, 20 * S, "raised", "mem", "warning", "92 %");
    note(a, 21 * S, "resolved", "mem", "warning", "92 %");
    derouler(a, 21 * S, 900 * S, 0);
    attendu("pannes seulement : fin de la panne reçue", "raised critical 2 97 %;resolved warning 2 96 %;");
    note(a, 1000 * S, "raised", "disk", "critical", "97 %");
    derouler(a, 1000 * S, 1001 * S, 0);
    note(a, 1010 * S, "changed", "disk", "warning", "96 %");
    derouler(a, 1010 * S, 2000 * S, 0);
    attendu("pannes seulement : panne redescendue, dite", "raised critical 2 97 %;changed warning 2 96 % (tard);");
    st_al_free(a);

    /* Fins non voulues : aucune « résolu ». */
    c = reglages("warning", 0, false);
    a = st_al_new(&c);
    if (!a) return;
    note(a, 1 * S, "raised", "disk", "warning", "90 %");
    derouler(a, 1 * S, 5 * S, 0);
    note(a, 5 * S, "resolved", "disk", "warning", "90 %");
    note(a, 6 * S, "raised", "disk", "warning", "91 %");
    derouler(a, 6 * S, 50 * S, 0);
    note(a, 50 * S, "resolved", "disk", "warning", "91 %");
    note(a, 60 * S, "raised", "disk", "warning", "92 %");
    derouler(a, 60 * S, 61 * S, HOOK);
    note(a, 62 * S, "resolved", "disk", "warning", "92 %");
    derouler(a, 62 * S, 100 * S, 0);
    attendu("fins non voulues : panne ratée dite, terminée",
            "raised warning 2 90 %;raised warning 2 91 %;raised warning 2 92 % (terminé avant l'envoi);");
    st_al_free(a);
}

static void echecs(void)
{
    st_notify_config c = reglages("warning", 300, true);
    c.ntfy = (char *)"http://127.0.0.1:1/y";
    st_alertes *a = st_al_new(&c);
    if (!a) return;
    note(a, 1 * S, "raised", "input:b", "critical", "muet");
    /* webhook injoignable une heure : attente croissante, ntfy servi une seule fois */
    unsigned n = derouler(a, 1 * S, 3600 * S, HOOK);
    attendu("échec : le canal qui marche ne reçoit la panne qu'une fois", "raised critical 1 muet;");
    /* 10, 20, 40, 80, 160 s, puis toutes les 5 min */
    C_CHECK(n >= 14 && n <= 18, "échec : moins de vingt essais en une heure");
    for (unsigned k = 0; k < 50; k++) {
        note(a, (3600 + 2 * k) * S, "resolved", "input:b", "critical", "muet");
        note(a, (3601 + 2 * k) * S, "raised", "input:b", "critical", "muet encore");
    }
    note(a, 3700 * S, "raised", "output:b:0", "warning", "liaison coupée");
    note(a, 3701 * S, "resolved", "output:b:0", "warning", "liaison coupée");
    derouler(a, 3702 * S, 3703 * S, HOOK);
    ge_ds_free(&fait);
    derouler(a, 3704 * S, 9000 * S, 0);
    C_CHECK(fait.s && strstr(fait.s, "raised critical 2 muet encore (tard);"), "retour : panne en cours reçue");
    C_CHECK(fait.s && strstr(fait.s, "resolved warning 2 liaison coupée"), "retour : panne finie dite par sa fin");
    unsigned recus = 0;
    for (const char *p = fait.s; p && (p = strchr(p, ';')); p++) recus++;
    C_CHECK(recus <= 4, "retour : un message par alerte et par canal au plus");
    ge_ds_free(&fait);
    C_CHECK(st_al_attente(a) == 0, "retour : plus rien en attente");
    st_al_free(a);

    /* Une note que le canal refuse toujours ne bouche pas la file. */
    c = reglages("warning", 0, true);
    a = st_al_new(&c);
    if (!a) return;
    note(a, 1 * S, "raised", "poison", "warning", "refusée");
    note(a, 2 * S, "raised", "input:b", "critical", "muet");
    uint64_t t = 3 * S, r;
    bool passe = false;
    for (unsigned k = 0; k < 5 && !passe; k++) {
        st_al_envoi e;
        if (st_al_choisir(a, t, &e, &r)) {
            passe = strcmp(e.key, "input:b") == 0;
            st_al_resultat(a, &e, passe ? 0 : HOOK, t);
        } else {
            t = r;
        }
    }
    C_CHECK(passe, "note toujours refusée : la suivante passe");

    /* Un essai demandé à la main et réussi lève l'attente. */
    derouler(a, t, 2000 * S, HOOK);
    st_al_envoi e;
    C_CHECK(!st_al_choisir(a, 2001 * S, &e, &r) && st_al_autre_en_echec(a, 0), "attente en cours");
    st_al_retabli(a, HOOK);
    C_CHECK(!st_al_autre_en_echec(a, 0) && st_al_choisir(a, 2001 * S, &e, &r), "essai réussi : l'alerte part");
    /* Fin arrivée pendant l'envoi : dite ensuite, une fois. */
    note(a, 2002 * S, "resolved", "poison", "warning", "refusée");
    st_al_resultat(a, &e, 0, 2003 * S);
    derouler(a, 2004 * S, 3000 * S, 0);
    attendu("fin pendant l'envoi : dite après", "resolved warning 2 refusée;");
    st_al_free(a);
}

static void bornes(void)
{
    st_notify_config c = reglages("info", 300, true);
    st_alertes *a = st_al_new(&c);
    if (!a) return;
    /* Notes sans fin : la dernière part, avec le nombre des précédentes. */
    note(a, 1 * S, "securite", "securite", "warning", "adresse 1");
    derouler(a, 1 * S, 2 * S, HOOK);
    note(a, 3 * S, "securite", "securite", "warning", "adresse 2");
    note(a, 4 * S, "securite", "securite", "warning", "adresse 3");
    derouler(a, 4 * S, 50 * S, 0);
    attendu("notes sans fin : la dernière, et le compte",
            "securite warning 2 adresse 3 (et 2 autre(s) du même type avant, non envoyée(s));");
    char k[32];
    st_al_envoi e;
    uint64_t r;
    note(a, 60 * S, "raised", "grave", "critical", "grave");
    for (unsigned i = 0; i < 3 * ST_AL_MAX; i++) {
        snprintf(k, sizeof k, "k%u", i);
        note(a, (61 + i) * S, "raised", k, "warning", "m");
    }
    C_CHECK(st_al_attente(a) == ST_AL_MAX, "file bornée");
    st_note n = {"info", "peu", "info", "m", "x"};
    C_CHECK(!st_al_note(a, &n, false, 400 * S, nullptr), "file pleine : une note moins grave est écartée");
    C_CHECK(st_al_choisir(a, 400 * S, &e, &r) && strcmp(e.key, "grave") == 0, "file pleine : la plus grave est gardée");
    st_al_resultat(a, &e, 0, 400 * S);
    st_al_free(a);
}

/* Écrit l'état, le relit dans une file neuve. */
static st_alertes *redemarrer(st_alertes *a, const st_notify_config *c, uint64_t now)
{
    ge_ds t = {0};
    bool ok = st_al_ecrire(a, &t);
    st_al_free(a);
    a = st_al_new(c);
    C_CHECK(ok && a && st_al_lire(a, t.s, t.len, now), "redémarrage : état relu");
    ge_ds_free(&t);
    return a;
}

static void redemarrage(void)
{
    st_notify_config c = reglages("warning", 300, true);
    c.ntfy = (char *)"http://127.0.0.1:1/y";
    st_alertes *a = st_al_new(&c);
    if (!a) return;
    note(a, 1 * S, "raised", "input:b", "critical", "chaîne b : muet depuis 31 s");
    note(a, 2 * S, "raised", "output:b:0", "warning", "caster : coupé");
    note(a, 3 * S, "raised", "input:c", "critical", "chaîne c : muet depuis 31 s");
    derouler(a, 3 * S, 9 * S, 0);
    note(a, 10 * S, "raised", "disk", "warning", "90 %");
    ge_ds_free(&fait);
    /* heure monotone repartie de peu ; b encore muette, c débranchée, la liaison est revenue */
    a = redemarrer(a, &c, 5 * S);
    derouler(a, 5 * S, 20 * S, 0);
    attendu("redémarrage : ce qui attendait part, une fois", "raised warning 3 90 % (tard);");
    note(a, 40 * S, "raised", "input:b", "critical", "chaîne b : muet depuis 40 s");
    note(a, 41 * S, "raised", "disk", "warning", "90 %");
    for (uint64_t t = 20 * S; t < 400 * S; t += 10 * S) st_al_inconnue(a, "c", t);
    derouler(a, 41 * S, 400 * S, 0);
    attendu("redémarrage : panne réparée dite résolue, les autres pas redites",
            "resolved warning 3 caster : coupé (plus constaté depuis le redémarrage de la station);");
    note(a, 500 * S, "resolved", "input:b", "critical", "chaîne b : muet depuis 40 s");
    derouler(a, 500 * S, 501 * S, 0);
    attendu("redémarrage : fin d'une panne d'avant", "resolved critical 3 chaîne b : muet depuis 40 s;");

    /* Autre adresse de webhook : elle n'a rien reçu, la panne en cours lui est dite, pas à ntfy. */
    c.webhook = (char *)"http://127.0.0.1:2/z";
    a = redemarrer(a, &c, 5 * S);
    note(a, 40 * S, "raised", "disk", "warning", "90 %");
    derouler(a, 40 * S, 41 * S, 0);
    attendu("redémarrage : nouveau destinataire prévenu", "raised warning 2 90 %;");
    /* L'autre sortie prend le rang de la première : autre sujet, redit. */
    note(a, 50 * S, "raised", "output:b:0", "warning", "caster un : coupé");
    derouler(a, 50 * S, 51 * S, 0);
    ge_ds_free(&fait);
    a = redemarrer(a, &c, 5 * S);
    note(a, 40 * S, "raised", "output:b:0", "warning", "caster deux : coupé");
    derouler(a, 40 * S, 41 * S, 0);
    attendu("redémarrage : autre sortie au même rang, dite", "raised warning 3 caster deux : coupé;");

    static const char *const MAUVAIS[] = {"", "{", "[]", "{\"version\":2,\"alertes\":[]}", "{\"alertes\":[]}"};
    for (size_t k = 0; k < sizeof MAUVAIS / sizeof *MAUVAIS; k++)
        C_CHECK(!st_al_lire(a, MAUVAIS[k], strlen(MAUVAIS[k]), 1), "état illisible : refusé");
    st_al_free(a);
    a = st_al_new(&c);
    static const char TORDU[] =
        "{\"version\":1,\"alertes\":[1,{},{\"key\":\"a\",\"canaux\":3},{\"key\":\"b\",\"canaux\":{\"webhook\":"
        "{\"annonce\":99,\"rang\":-1,\"note\":{\"event\":\"raised\"}}}},{\"key\":\"b\"},"
        "{\"key\":\"d\",\"level\":\"x\"}]}";
    C_CHECK(a && st_al_lire(a, TORDU, sizeof TORDU - 1, 1) && st_al_attente(a) == 0, "état tordu : rien d'envoyé");
    if (a) derouler(a, 1, 999 * S, 0);
    attendu("état tordu : rien à dire", "");
    st_al_free(a);
}

void run_c_alertes(void);
void run_c_alertes(void)
{
    silence();
    niveaux();
    echecs();
    bornes();
    redemarrage();
}
