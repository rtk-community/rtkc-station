/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Une base qui ne diffuse plus rien le dit et ne se dit pas rétablie. Relevés simulés (heure donnée),
 * lancé dans un dossier vide. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "station/st_agents.h"
#include "station/st_alertes.h"
#include "station/st_monitor_run.h"
#include "station/st_system.h"

#define S INT64_C(1000)
#define MUR INT64_C(1798099200000) /* heure murale du démarrage simulé */

static int echecs;
static void controle(bool ok, const char *nom)
{
    printf("%s %s\n", ok ? "ok   " : "ÉCHEC", nom);
    echecs += !ok;
}

/* Une base : un récepteur série, un récepteur de réserve facultatif, une sortie. */
typedef struct {
    st_mon_state *m;
    int64_t t; /* ms depuis le démarrage simulé */
    st_input_status in[2];
    st_output_status out;
    st_pipeline_status p;
} base;

static void demarrer(base *b, const char *etat, size_t entrees)
{
    *b = (base){.m = st_mon_state_new(), .t = 100 * S};
    if (!b->m || (etat && !st_mon_service_dir(b->m, etat))) exit(2);
    b->in[0] = (st_input_status){.label = "série /dev/recepteur à 115200 bauds", .state = "connecting"};
    b->in[1] = (st_input_status){.label = "série /dev/reserve à 115200 bauds", .state = "connecting"};
    b->out = (st_output_status){.label = "ntrip v2 exemple.invalid:2101/M", .kind = "ntrip", .name = "caster", .state = "waiting_data"};
    b->p = (st_pipeline_status){.id = "base", .inputs = b->in, .n_inputs = entrees, .outputs = &b->out, .n_outputs = 1, .has_active_input = true};
}

static void arreter(base *b) { st_mon_state_free(b->m); }

static void trame(base *b, size_t i)
{
    b->in[i].state = "receiving";
    b->in[i].has_last_frame_ms = b->in[i].has_last_frame_mono = true;
    b->in[i].last_frame_ms = MUR + b->t;
    b->in[i].last_frame_mono_ms = b->t;
    b->in[i].frames++;
}

enum { RIEN = 0, POSITION, MESURES };

/* `s` secondes de marche ; l'entrée `i` donne `quoi` chaque seconde. */
static void passer(base *b, int s, size_t i, int quoi)
{
    for (int k = 0; k < s; k++) {
        if (quoi != RIEN) trame(b, i);
        if (quoi == MESURES) {
            b->p.has_last_obs_mono = true;
            b->p.last_obs_mono_ms = b->t;
        }
        if (k % 10 == 0) st_mon_tick(b->m, &b->p, 1, MUR, ".", MUR + b->t, (uint64_t)b->t * 1000000u, nullptr, 0);
        b->t += S;
    }
}

static const st_mon_alert *alerte(const base *b, const char *cle)
{
    const st_mon_host *h;
    const st_mon_pipe *p;
    size_t np;
    const st_mon_alerts *a;
    st_mon_view(b->m, &h, &p, &np, &a);
    for (size_t k = 0; k < a->n; k++)
        if (strcmp(a->v[k].key, cle) == 0) return &a->v[k];
    return nullptr;
}

/* Nombre d'événements `ev` de la clé donnée. */
static int dits(const base *b, const char *ev, const char *cle)
{
    sj *v = st_mon_current(b->m);
    const sj *e = sj_get(v, "events");
    int n = 0;
    for (size_t k = 0; k < sj_len(e); k++) {
        const char *x = "", *y = "";
        size_t l;
        (void)sj_as_str(sj_get(sj_at(e, k), "event"), &x, &l);
        (void)sj_as_str(sj_get(sj_at(e, k), "key"), &y, &l);
        n += strcmp(x, ev) == 0 && strcmp(y, cle) == 0;
    }
    sj_free(v);
    return n;
}

static bool critique(const base *b, const char *cle)
{
    const st_mon_alert *a = alerte(b, cle);
    return a && strcmp(a->level, "critical") == 0;
}

static void neuve(void)
{
    base b;
    demarrer(&b, "neuve", 1);
    b.in[0].state = "absent";
    passer(&b, 3600, 0, RIEN);
    controle(!alerte(&b, "input:base") && !dits(&b, "raised", "input:base"), "installation neuve sans récepteur : aucune alerte");
    arreter(&b);
}

static void debranche(void)
{
    base b;
    demarrer(&b, "service", 1);
    b.out.state = "connected";
    passer(&b, 120, 0, MESURES);
    controle(!alerte(&b, "input:base"), "base en marche : aucune alerte");
    b.in[0].state = "absent";
    b.out.state = "waiting_data";
    passer(&b, 21, 0, RIEN);
    controle(!alerte(&b, "input:base"), "récepteur rebranché en moins de 20 s : aucune alerte");
    passer(&b, 30, 0, RIEN);
    controle(critique(&b, "input:base"), "récepteur retiré : alerte critique en moins d'une minute");
    const st_mon_alert *a = alerte(&b, "input:base");
    controle(a && strstr(a->message, "débranché"), "l'alerte dit que le récepteur est débranché");
    passer(&b, 7200, 0, RIEN);
    controle(critique(&b, "input:base") && !dits(&b, "resolved", "input:base"), "alerte tenue tant que le récepteur est absent");
    /* le port revient, le récepteur ne dit encore rien */
    b.in[0].state = "connecting";
    passer(&b, 20, 0, RIEN);
    controle(critique(&b, "input:base") && !dits(&b, "resolved", "input:base"), "port revenu sans données : toujours en alerte");
    b.out.state = "connected";
    passer(&b, 20, 0, MESURES);
    controle(!alerte(&b, "input:base") && dits(&b, "raised", "input:base") == 1 && dits(&b, "resolved", "input:base") == 1,
             "récepteur revenu : résolue une fois");
    arreter(&b);

    /* Même Station relancée, récepteur absent dès le départ. */
    demarrer(&b, "service", 1);
    b.in[0].state = "absent";
    passer(&b, 61, 0, RIEN);
    controle(critique(&b, "input:base"), "récepteur absent après un redémarrage : alerte critique");
    b.out.state = "connected";
    passer(&b, 20, 0, MESURES);
    controle(!alerte(&b, "input:base"), "revenu après le redémarrage : résolue");
    arreter(&b);

    /* Autre récepteur choisi dans les réglages, jamais branché : comme une installation neuve. */
    demarrer(&b, "service", 1);
    b.in[0].label = "série /dev/autre à 115200 bauds";
    b.in[0].state = "absent";
    passer(&b, 600, 0, RIEN);
    controle(!alerte(&b, "input:base"), "récepteur jamais vu sur ce port : aucune alerte");
    arreter(&b);
}

static void sans_mesures(void)
{
    base b;
    demarrer(&b, "mesures", 1);
    b.out.state = "connected";
    passer(&b, 100, 0, MESURES);
    /* antenne coupée : la position part encore, plus les mesures ; la sortie se ferme puis se rouvre */
    passer(&b, 31, 0, POSITION);
    b.out.state = "retry";
    passer(&b, 10, 0, POSITION);
    controle(alerte(&b, "output:base:0"), "sortie coupée faute de mesures : alerte");
    b.out.state = "waiting_data";
    passer(&b, 19, 0, POSITION);
    controle(critique(&b, "input:base"), "récepteur sans mesures : alerte critique en une minute");
    const st_mon_alert *a = alerte(&b, "input:base");
    controle(a && strstr(a->message, "n'envoie plus de mesures"), "l'alerte dit que les mesures manquent");
    for (int k = 0; k < 20; k++) {
        b.out.state = "connected"; /* le caster accepte la source, aucune mesure ne part */
        passer(&b, 30, 0, POSITION);
        b.out.state = "retry";
        passer(&b, 10, 0, POSITION);
        b.out.state = "waiting_data";
        passer(&b, 20, 0, POSITION);
    }
    controle(critique(&b, "input:base") && alerte(&b, "output:base:0") && !dits(&b, "resolved", "input:base") &&
                 !dits(&b, "resolved", "output:base:0"),
             "vingt reconnexions sans mesures : rien n'est dit résolu");
    /* récepteur débranché pendant l'alerte : la même alerte continue */
    b.in[0].state = "absent";
    passer(&b, 60, 0, RIEN);
    controle(critique(&b, "input:base") && dits(&b, "raised", "input:base") == 1 && !dits(&b, "resolved", "output:base:0"),
             "débranché ensuite : même alerte, rien de résolu");
    passer(&b, 10, 0, MESURES);
    controle(alerte(&b, "output:base:0"), "mesures revenues, sortie pas encore reliée : son alerte reste");
    b.out.state = "connected";
    passer(&b, 20, 0, MESURES);
    controle(!alerte(&b, "input:base") && !alerte(&b, "output:base:0") && dits(&b, "resolved", "input:base") == 1 &&
                 dits(&b, "resolved", "output:base:0") == 1,
             "diffusion reprise : tout est résolu une fois");
    /* sortie coupée par l'utilisateur pendant une panne : son alerte n'a plus d'objet */
    b.out.state = "auth_refused";
    passer(&b, 10, 0, MESURES);
    b.in[0].state = "absent";
    passer(&b, 60, 0, RIEN);
    controle(critique(&b, "output:base:0"), "refus du caster : gardé pendant l'absence du récepteur");
    b.out.state = "disabled";
    passer(&b, 10, 0, RIEN);
    controle(!alerte(&b, "output:base:0") && critique(&b, "input:base"), "sortie coupée par l'utilisateur : son alerte se ferme");
    arreter(&b);

    /* Récepteur qui n'a jamais donné de mesures : l'Accueil propose de le régler, pas d'alerte. */
    demarrer(&b, "a-regler", 1);
    passer(&b, 600, 0, POSITION);
    controle(!alerte(&b, "input:base"), "récepteur jamais réglé : aucune alerte de mesures");
    arreter(&b);
}

static void reserve(void)
{
    base b;
    demarrer(&b, "reserve", 2);
    b.out.state = "connected";
    trame(&b, 0);
    passer(&b, 60, 1, MESURES);
    b.in[0].state = "absent";
    b.p.active_input = 1;
    passer(&b, 60, 1, MESURES);
    const st_mon_alert *a = alerte(&b, "receiver:base");
    controle(!alerte(&b, "input:base") && a && strcmp(a->level, "warning") == 0 && strstr(a->message, "/dev/recepteur"),
             "un récepteur retiré, l'autre diffuse : avertissement qui le nomme");
    arreter(&b);
    demarrer(&b, "reserve", 2);
    b.out.state = "connected";
    b.in[0].state = "absent";
    b.p.active_input = 1;
    passer(&b, 360, 1, MESURES);
    controle(alerte(&b, "receiver:base") && !dits(&b, "resolved", "receiver:base"),
             "après redémarrage, la réserve diffuse mais le principal manque toujours");
    trame(&b, 0);
    passer(&b, 20, 1, MESURES);
    controle(!alerte(&b, "receiver:base") && dits(&b, "resolved", "receiver:base") == 1, "récepteur revenu : avertissement fermé");
    arreter(&b);
    demarrer(&b, "reserve", 2);
    b.out.state = "connected";
    b.in[0].label = "nouvelle entrée";
    b.in[0].state = "absent";
    b.p.active_input = 1;
    passer(&b, 360, 1, MESURES);
    controle(!alerte(&b, "receiver:base") && !dits(&b, "raised", "receiver:base"),
             "entrée retirée et remplacée par une entrée jamais utilisée : aucune alerte");
    arreter(&b);
}

/* Dossier d'état inutilisable : rien n'est retenu, la surveillance marche. */
static void lecture_seule(void)
{
    base b;
    FILE *f = fopen("fichier", "w");
    if (f) (void)fclose(f);
    demarrer(&b, "fichier", 1);
    b.out.state = "connected";
    passer(&b, 60, 0, MESURES);
    b.in[0].state = "absent";
    passer(&b, 60, 0, RIEN);
    controle(critique(&b, "input:base"), "dossier d'état inutilisable : alerte quand même");
    arreter(&b);
}

/* Alertes d'avant un redémarrage : pas dites résolues tant que leur chaîne se tait. */
static void redemarrage(void)
{
    static const char ETAT[] =
        "{\"version\":1,\"ecrit\":1798099200,\"alertes\":["
        "{\"key\":\"agents:signal.weak@autre,base\",\"level\":\"warning\",\"message\":\"signal faible\",\"canaux\":"
        "{\"webhook\":{\"dest\":\"%s\",\"annonce\":1,\"rang\":2}}},"
        "{\"key\":\"agents:signal.weak@base2\",\"level\":\"warning\",\"message\":\"autre base\",\"canaux\":"
        "{\"webhook\":{\"dest\":\"%s\",\"annonce\":1,\"rang\":2}}}]}";
    st_notify_config c = {.webhook = (char *)"http://127.0.0.1:9/x", .resolved = true};
    st_alertes *a = st_al_new(&c);
    ge_ds t = {0};
    if (!a) exit(2);
    /* empreinte du destinataire : relue d'un état écrit par ce programme */
    st_note n = {"raised", "x", "critical", "x", "2026-12-24T08:00:00Z"};
    if (!st_al_note(a, &n, true, 1, nullptr) || !st_al_ecrire(a, 1798099200, &t)) exit(2);
    const char *d = strstr(t.s, "\"dest\":\"");
    char dest[17] = {0}, etat[1024];
    if (!d) exit(2);
    memcpy(dest, d + 8, 16);
    ge_ds_free(&t);
    st_al_free(a);
    int l = snprintf(etat, sizeof etat, ETAT, dest, dest);
    a = st_al_new(&c);
    if (!a || st_al_lire(a, etat, (size_t)l, 1, 1798099200) != ST_AL_LU) exit(2);
    st_al_envoi e;
    uint64_t r;
    int base1 = 0, base2 = 0;
    for (uint64_t x = 1000; x < 3600000; x += 10000) {
        if (x < 900000) st_al_inconnue(a, "base", x);
        while (st_al_choisir(a, x, &e, &r)) {
            bool deux = strstr(e.key, "base2") != nullptr;
            if (deux) base2++;
            else if (x < 890000 + 1800000) base1 += 100; /* délai de ce diagnostic, compté depuis la reprise */
            else base1++;
            st_al_resultat(a, &e, 0, 0, x);
        }
    }
    controle(base1 == 1 && base2 == 1, "après un redémarrage : résolue seulement quand la chaîne diffuse à nouveau");
    st_al_free(a);
}

/* Diagnostic annoncé (caster injoignable) : gardé pendant que la base se tait. */
static void diagnostic(void)
{
    st_ag_learned appris = {0};
    st_ag_engine *g = st_ag_engine_new(&appris);
    if (!g) exit(2);
    st_ag_out o = {.kind = "ntrip", .host = "exemple.invalid", .label = "ntrip v2 exemple.invalid:2101/M", .state = "retry",
                   .last_error = "connexion refusée"};
    st_ag_chain ch = {.id = "base", .input_state = "receiving", .has_age = true, .outputs = &o, .n_outputs = 1};
    int leves = 0, resolus = 0, trop_tot = 0;
    for (int k = 0; k < 80; k++) {
        if (k == 30) ch = (st_ag_chain){.id = "base", .input_state = "absent", .muette = true, .outputs = &o, .n_outputs = 1};
        if (k == 30) o.state = "waiting_data";
        if (k == 60) ch = (st_ag_chain){.id = "base", .input_state = "receiving", .has_age = true, .outputs = &o, .n_outputs = 1};
        if (k == 60) o.state = "connected";
        st_ag_obs obs = {.t_ms = MUR + k * 30 * S, .chains = &ch, .n_chains = 1};
        st_ag_step s;
        if (!st_ag_engine_step(g, &obs, &s)) exit(2);
        for (size_t j = 0; j < sj_len(s.events); j++) {
            const char *ev = "", *cl = "";
            size_t l;
            (void)sj_as_str(sj_get(sj_at(s.events, j), "event"), &ev, &l);
            (void)sj_as_str(sj_get(sj_at(s.events, j), "class"), &cl, &l);
            if (!st_ag_notified(cl)) continue;
            leves += strcmp(ev, "raised") == 0;
            resolus += strcmp(ev, "resolved") == 0;
            trop_tot += strcmp(ev, "resolved") == 0 && k < 60;
        }
        st_ag_step_free(&s);
    }
    controle(leves >= 1 && resolus == leves && !trop_tot, "caster injoignable : dit résolu seulement après la reprise");
    st_ag_engine_free(g);
}

int main(void)
{
    static const char *const DOSSIERS[] = {"neuve", "service", "mesures", "a-regler", "reserve"};
    for (size_t k = 0; k < sizeof DOSSIERS / sizeof *DOSSIERS; k++)
        if (mkdir(DOSSIERS[k], 0700) != 0) return 2;
    neuve();
    debranche();
    sans_mesures();
    reserve();
    lecture_seule();
    redemarrage();
    diagnostic();
    st_log_clear();
    printf("base muette : %d échec(s)\n", echecs);
    return echecs ? 1 : 0;
}
