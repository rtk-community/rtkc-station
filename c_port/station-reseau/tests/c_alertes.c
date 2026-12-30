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

/* Canaux en échec dont le serveur a pu prendre le message. */
static unsigned joints;

/* Heure (UTC) de l'état gardé. */
#define UTC INT64_C(1798099200)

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
            st_al_resultat(a, &e, rates, joints & rates, t);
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
            st_al_resultat(a, &e, passe ? 0 : HOOK, 0, t);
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
    st_al_resultat(a, &e, 0, 0, 2003 * S);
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
            "securite warning 2 adresse 3 (et 2 autre(s) du même type, non envoyée(s));");
    /* Une note moins grave ne prend pas la place de celle qui attend, avant, pendant et après un envoi raté. */
    note(a, 1000 * S, "message", "hub.operator", "critical", "coupure à midi");
    note(a, 1001 * S, "message", "hub.operator", "info", "bonne journée");
    derouler(a, 1001 * S, 1002 * S, 0);
    attendu("la plus grave part", "message critical 2 coupure à midi (et 1 autre(s) du même type, non envoyée(s));");
    note(a, 2000 * S, "message", "hub.operator", "info", "essai");
    note(a, 2001 * S, "message", "hub.operator", "critical", "coupure à midi");
    derouler(a, 2001 * S, 2002 * S, 0);
    attendu("une note plus grave remplace", "message critical 2 coupure à midi (et 1 autre(s) du même type, non envoyée(s));");
    st_al_envoi e;
    uint64_t r;
    note(a, 3000 * S, "message", "hub.operator", "warning", "entretien");
    C_CHECK(st_al_choisir(a, 3000 * S, &e, &r), "envoi commencé");
    note(a, 3000 * S, "message", "hub.operator", "critical", "coupure ce soir");
    note(a, 3000 * S, "message", "hub.operator", "info", "bonne soirée");
    st_al_resultat(a, &e, HOOK, 0, 3000 * S);
    note(a, 3001 * S, "message", "hub.operator", "info", "bonne nuit");
    derouler(a, 3001 * S, 3100 * S, 0);
    attendu("pendant un envoi : la plus grave part",
            "message critical 2 coupure ce soir (et 3 autre(s) du même type, non envoyée(s));");
    /* Envoi réussi : les notes perdues pendant l'envoi sont comptées avec la suivante. */
    note(a, 4000 * S, "message", "hub.operator", "warning", "entretien");
    C_CHECK(st_al_choisir(a, 4000 * S, &e, &r), "second envoi commencé");
    note(a, 4000 * S, "message", "hub.operator", "critical", "coupure demain");
    note(a, 4000 * S, "message", "hub.operator", "info", "bonne soirée");
    note(a, 4000 * S, "message", "hub.operator", "info", "bonne nuit");
    st_al_resultat(a, &e, 0, 0, 4000 * S);
    derouler(a, 4001 * S, 4100 * S, 0);
    attendu("pendant un envoi réussi : le compte suit",
            "message critical 2 coupure demain (et 2 autre(s) du même type, non envoyée(s));");
    st_al_free(a);
    a = st_al_new(&c);
    if (!a) return;
    char k[32];
    note(a, 60 * S, "raised", "grave", "critical", "grave");
    for (unsigned i = 0; i < 3 * ST_AL_MAX; i++) {
        snprintf(k, sizeof k, "k%u", i);
        note(a, (61 + i) * S, "raised", k, "warning", "m");
    }
    C_CHECK(st_al_attente(a) == ST_AL_MAX, "file bornée");
    st_note n = {"info", "peu", "info", "m", "x"};
    C_CHECK(!st_al_note(a, &n, false, 400 * S, nullptr), "file pleine : une note moins grave est écartée");
    C_CHECK(st_al_choisir(a, 400 * S, &e, &r) && strcmp(e.key, "grave") == 0, "file pleine : la plus grave est gardée");
    st_al_resultat(a, &e, 0, 0, 400 * S);
    st_al_free(a);
}

/* Un serveur joint a pu prendre le message : peu de copies, mais la note n'est jamais abandonnée. */
static void doutes(void)
{
    st_notify_config c = reglages("warning", 300, true);
    st_alertes *a = st_al_new(&c);
    if (!a) return;
    joints = HOOK;
    note(a, 1 * S, "raised", "input:b", "critical", "muet");
    unsigned n5 = derouler(a, 1 * S, 300 * S, HOOK), jour = n5 + derouler(a, 300 * S, 86400 * S, HOOK);
    if (n5 != 2 || jour != 5) printf("  copies : %u en 5 min, %u en un jour\n", n5, jour);
    C_CHECK(n5 == 2 && jour == 5, "serveur joint : 2 copies en 5 min, 5 en un jour");
    C_CHECK(derouler(a, 86400 * S, 5 * 86400 * S, HOOK) == 4, "serveur joint : ensuite une par jour");
    /* une autre alerte n'attend pas celle-là */
    uint64_t t = 5 * 86400 * S;
    note(a, t, "raised", "disk", "warning", "90 %");
    derouler(a, t, t + 301 * S, 0);
    attendu("serveur joint : les autres alertes passent", "raised warning 2 90 %;");
    note(a, t + 310 * S, "resolved", "input:b", "critical", "muet");
    derouler(a, t + 310 * S, t + 320 * S, 0);
    attendu("serveur joint : la fin part tout de suite", "resolved critical 2 muet;");
    st_al_free(a);

    /* Panne qui clignote vers un serveur joint : le silence vaut aussi pour ce qui a pu être reçu. */
    c = reglages("warning", 3600, true);
    a = st_al_new(&c);
    if (!a) return;
    unsigned n = 0;
    for (unsigned k = 0; k < 180; k++) {
        note(a, (1 + 20 * k) * S, k % 2 ? "resolved" : "raised", "input:b", "critical", "x");
        n += derouler(a, (1 + 20 * k) * S, (19 + 20 * k) * S, HOOK);
    }
    if (n > 4) printf("  essais en une heure : %u\n", n);
    C_CHECK(n <= 4, "serveur joint : clignotement borné par le silence");
    joints = 0;
    st_al_free(a);
}

/* Écrit l'état, le relit dans une file neuve. */
static st_alertes *redemarrer_apres(st_alertes *a, const st_notify_config *c, uint64_t now, int64_t arret,
                                    st_al_lecture veut)
{
    ge_ds t = {0};
    bool ok = st_al_ecrire(a, UTC, &t);
    st_al_free(a);
    a = st_al_new(c);
    C_CHECK(ok && a && st_al_lire(a, t.s, t.len, now, UTC + arret) == veut, "redémarrage : état relu");
    ge_ds_free(&t);
    return a;
}

static st_alertes *redemarrer(st_alertes *a, const st_notify_config *c, uint64_t now)
{
    return redemarrer_apres(a, c, now, 60, ST_AL_LU);
}

/* Ce que la Station a dit avant l'arrêt et ce qu'elle constate après. */
static void reprise(void)
{
    /* Arrêt net pendant un envoi, la fin déjà constatée : le dernier message est la fin. */
    st_notify_config c = reglages("warning", 300, true);
    st_alertes *a = st_al_new(&c);
    st_al_envoi e;
    uint64_t r;
    if (!a) return;
    note(a, 1 * S, "raised", "input:b", "critical", "muet");
    C_CHECK(st_al_choisir(a, 1 * S, &e, &r), "arrêt net : envoi en cours");
    note(a, 2 * S, "resolved", "input:b", "critical", "muet");
    a = redemarrer(a, &c, 5 * S);
    st_al_envoi_free(&e);
    derouler(a, 5 * S, 400 * S, 0);
    attendu("arrêt net : fin constatée pendant l'envoi, dite", "resolved critical 2 muet (tard);");

    /* Serveur joint, trois redémarrages rapprochés : pas une copie à chacun. */
    joints = HOOK;
    note(a, 500 * S, "raised", "disk", "critical", "disque plein à 97 % : enregistrements");
    C_CHECK(derouler(a, 500 * S, 501 * S, HOOK) == 1, "serveur joint : premier essai");
    unsigned n = 0;
    for (unsigned k = 0; k < 3; k++) {
        a = redemarrer(a, &c, 5 * S);
        n += derouler(a, 5 * S, 60 * S, HOOK);
    }
    C_CHECK(n == 0, "serveur joint : aucune copie aux redémarrages");
    joints = 0;
    note(a, 61 * S, "raised", "disk", "critical", "disque plein à 97 % : enregistrements");
    derouler(a, 61 * S, 400 * S, 0);
    attendu("serveur joint : refaite ensuite", "raised critical 2 disque plein à 97 % : enregistrements (tard);");

    /* Même alerte, autre valeur dans le texte : pas redite. */
    a = redemarrer(a, &c, 5 * S);
    note(a, 40 * S, "raised", "disk", "critical", "disque plein à 98 % : enregistrements");
    derouler(a, 40 * S, 900 * S, 0);
    attendu("redémarrage : autre pourcentage, pas redite", "");
    st_al_free(a);

    /* « Pannes seulement » : redescendue à attention pendant l'arrêt. */
    c = reglages("critical", 300, true);
    a = st_al_new(&c);
    if (!a) return;
    note(a, 1 * S, "raised", "disk", "critical", "97 %");
    derouler(a, 1 * S, 2 * S, 0);
    ge_ds_free(&fait);
    a = redemarrer(a, &c, 5 * S);
    note(a, 40 * S, "raised", "disk", "warning", "92 %");
    derouler(a, 40 * S, 900 * S, 0);
    attendu("redémarrage : baisse dite", "changed warning 2 92 %;");
    note(a, 1000 * S, "resolved", "disk", "warning", "92 %");
    derouler(a, 1000 * S, 1001 * S, 0);
    attendu("redémarrage : fin dite après la baisse", "resolved warning 2 92 %;");
    st_al_free(a);

    /* Nouveau destinataire : aucune fin d'une panne qu'il n'a pas apprise. */
    c = reglages("warning", 300, true);
    a = st_al_new(&c);
    if (!a) return;
    note(a, 1 * S, "raised", "disk", "warning", "90 %");
    note(a, 1 * S, "raised", "mem", "warning", "92 %");
    derouler(a, 1 * S, 5 * S, 0);
    note(a, 6 * S, "resolved", "mem", "warning", "92 %");
    ge_ds_free(&fait);
    c.webhook = (char *)"http://127.0.0.1:2/z";
    a = redemarrer(a, &c, 5 * S);
    derouler(a, 5 * S, 900 * S, 0);
    attendu("nouveau destinataire : pas de « résolu » inconnu", "");

    /* Diagnostic des agents, long à revenir : pas dit résolu entre-temps. */
    note(a, 1000 * S, "raised", "agents:diag.casters@b", "warning", "agents : casters");
    note(a, 1000 * S, "raised", "agents:diag.disk", "warning", "agents : disque");
    derouler(a, 1000 * S, 1010 * S, 0);
    ge_ds_free(&fait);
    a = redemarrer(a, &c, 5 * S);
    derouler(a, 5 * S, 1000 * S, 0);
    note(a, 1000 * S, "raised", "agents:diag.casters@b", "warning", "agents : casters");
    derouler(a, 1000 * S, 6 * 3600 * S, 0);
    attendu("agents : diagnostic revenu après 15 min, ni résolu ni redit", "");
    derouler(a, 6 * 3600 * S, 8 * 3600 * S, 0);
    attendu("agents : jamais revenu, résolu",
            "resolved warning 2 agents : disque (plus constaté depuis le redémarrage de la station);");

    /* Vieille copie de l'état : laissée de côté. */
    note(a, 9 * 3600 * S, "raised", "input:b", "critical", "muet");
    a = redemarrer_apres(a, &c, 5 * S, 4 * 86400, ST_AL_PERIME);
    derouler(a, 5 * S, 900 * S, 0);
    attendu("état trop ancien : rien d'envoyé", "");
    st_al_free(a);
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

    static const char *const MAUVAIS[] = {"", "{", "[]", "{\"version\":2,\"alertes\":[]}",
                                         "{\"version\":1,\"alertes\":[]}", "{\"alertes\":[]}"};
    for (size_t k = 0; k < sizeof MAUVAIS / sizeof *MAUVAIS; k++)
        C_CHECK(st_al_lire(a, MAUVAIS[k], strlen(MAUVAIS[k]), 1, UTC) == ST_AL_ILLISIBLE, "état illisible : refusé");
    st_al_free(a);
    a = st_al_new(&c);
    static const char TORDU[] =
        "{\"version\":1,\"ecrit\":1798099200,\"alertes\":[1,{},{\"key\":\"a\",\"canaux\":3},"
        "{\"key\":\"b\",\"canaux\":{\"webhook\":"
        "{\"annonce\":99,\"rang\":-1,\"note\":{\"event\":\"raised\"}}}},{\"key\":\"b\"},"
        "{\"key\":\"d\",\"level\":\"x\"}]}";
    C_CHECK(a && st_al_lire(a, TORDU, sizeof TORDU - 1, 1, UTC) == ST_AL_LU && st_al_attente(a) == 0,
            "état tordu : rien d'envoyé");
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
    doutes();
    bornes();
    redemarrage();
    reprise();
}
