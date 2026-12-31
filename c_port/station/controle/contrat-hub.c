/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Les réponses du hub telles que le contrat les écrit (docs/contrat-api) : dates des événements et repère
 * de la référence. Les hubs plus anciens et plus récents sont lus aussi. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_hub_avis.h"

static int echecs;
static void controle(bool ok, const char *nom)
{
    printf("%s %s\n", ok ? "ok   " : "ÉCHEC", nom);
    echecs += !ok;
}

static sj *json(const char *s) { return sj_parse(s, strlen(s)); }

/* Premier exemple JSON d'un document du contrat. */
static sj *exemple(const char *chemin)
{
    static char t[65536];
    FILE *f = fopen(chemin, "r");
    if (!f) exit(2);
    t[fread(t, 1, sizeof t - 1, f)] = 0;
    (void)fclose(f);
    char *d = strstr(t, "```json\n"), *e = d ? strstr(d + 8, "\n```") : nullptr;
    if (!e) exit(2);
    *e = 0;
    sj *v = json(d + 8);
    if (!v) exit(2);
    return v;
}

static int64_t ms(const char *s)
{
    int64_t t = 0;
    int32_t off;
    if (!st_parse_rfc3339(s, strlen(s), &t, &off)) exit(2);
    return t;
}

static const sj *avis(const sj *l, const char *kind)
{
    for (size_t i = 0; i < sj_len(l); i++)
        if (!strcmp(st_avis_str(sj_at(l, i), "kind"), kind)) return sj_at(l, i);
    return nullptr;
}

static void evenements(const char *contrat)
{
    char chemin[512];
    snprintf(chemin, sizeof chemin, "%s/11-evenements.md", contrat);
    sj *v = exemple(chemin);
    const sj *l = sj_get(v, "events"), *m = sj_at(l, sj_len(l) - 1);
    int64_t t = ms("2026-11-01T15:30:00Z");
    controle(!strcmp(st_avis_str(m, "type"), "operator_message"), "message de l'opérateur lu dans l'exemple du contrat");
    controle(st_avis_notify(m, t + 5000), "message récent : alerte envoyée");
    controle(!st_avis_notify(m, t + INT64_C(86400000)), "message de la veille : pas d'alerte");
    controle(st_avis_notify(m, t - 3000), "horloge du hub en avance de trois secondes : alerte envoyée");
    controle(!st_avis_notify(m, t - 3600000), "message daté d'une heure plus tard : pas d'alerte");
    sj *hub = sj_obj(), *out = sj_arr();
    st_pipeline p = {.id = (char *)"base"};
    sj_set(hub, "events", sj_clone(l));
    st_hub_avis(out, hub, &p, t + 5000, 0, nullptr, 0, false);
    controle(st_avis_num(avis(out, "message"), "since") == t, "la page donne la date du message");
    sj_free(out);
    sj_free(hub);
    sj_free(v);
    /* hub plus ancien, et champ inconnu d'un hub plus récent */
    sj *e = json("{\"at\":\"2026-11-01T15:30:00Z\"}");
    controle(st_avis_notify(e, t), "ancien champ « at » : encore lu");
    sj_free(e);
    e = json("{\"at_utc\":\"2026-11-01T15:30:00Z\",\"at\":\"2020-01-01T00:00:00Z\",\"nouveau\":{}}");
    controle(st_avis_notify(e, t), "les deux champs : « at_utc » compte");
    sj_free(e);
    e = json("{\"at_utc\":7}");
    controle(!st_avis_notify(e, t), "date illisible : pas d'alerte");
    sj_free(e);
}

static void reperes(const char *contrat)
{
    char chemin[512];
    snprintf(chemin, sizeof chemin, "%s/09-controle-position.md", contrat);
    sj *pc = exemple(chemin), *ref = sj_get_mut(pc, "reference");
    controle(!strcmp(st_avis_hub_frame(pc), "ETRF2000"), "repère du hub lu dans l'exemple du contrat");
    sj_remove(ref, "ref_frame");
    controle(!st_avis_frame_unknown(pc, "RGF93"), "rien à corriger : aucune question");
    sj_set(pc, "suggested_delta_basis", sj_str("network"));
    controle(!st_avis_frame_unknown(pc, "RGF93"), "écart mesuré entre voisines : aucune question");
    sj_set(pc, "suggested_delta_basis", sj_str("hub_reference"));
    controle(!*st_avis_hub_frame(pc) && st_avis_frame_unknown(pc, "RGF93"), "repère du hub absent : à vérifier");
    controle(!st_avis_different_frame(pc, "RGF93"), "repère du hub absent : pas dit différent");
    sj_set(ref, "ref_frame", sj_str("ITRF2020"));
    controle(st_avis_different_frame(pc, "RGF93"), "repères connus et différents : refus");
    controle(!st_avis_frame_unknown(pc, "RGF93"), "repères connus : aucune question");
    controle(!st_avis_different_frame(pc, "IGS20") && !st_avis_frame_unknown(pc, "IGS20"), "même repère : accepté");
    controle(st_avis_frame_unknown(pc, nullptr) && st_avis_frame_unknown(pc, ""), "repère de la Station vide : à vérifier");
    sj_free(pc);
}

/* Quand la vérification est demandée, selon l'origine et la taille de l'écart. */
static void questions(void)
{
    sj *pc = json("{\"reference\":{},\"suggested_delta_basis\":\"network\",\"suggested_delta_enu_m\":[0.1,-0.2,0.05]}");
    controle(!st_avis_large(pc) && !st_avis_frame_unknown(pc, "ITRF2020"), "petit écart entre voisines : aucune question");
    controle(!st_avis_frame_unknown(pc, "WGS84"), "petit écart entre voisines, WGS84 : aucune question");
    sj_set(pc, "suggested_delta_enu_m", json("[0.55,0.5,0.27]"));
    controle(st_avis_large(pc) && st_avis_frame_unknown(pc, "ITRF2020"), "grand écart entre voisines : à vérifier");
    sj_set(sj_get_mut(pc, "reference"), "ref_frame", sj_str("ITRF2020"));
    controle(!st_avis_frame_unknown(pc, "ITRF2020"), "grand écart, même repère : aucune question");
    controle(st_avis_frame_unknown(pc, nullptr), "grand écart, repère de la Station absent : à vérifier");
    sj_set(pc, "reference", sj_obj());
    sj_set(pc, "suggested_delta_enu_m", json("[0.1,0,0]"));
    sj_set(pc, "suggested_delta_basis", sj_null());
    controle(st_avis_frame_unknown(pc, "RGF93"), "origine de l'écart absente : à vérifier");
    sj_set(pc, "suggested_delta_basis", sj_str("ppp"));
    controle(st_avis_frame_unknown(pc, "RGF93"), "origine de l'écart inconnue : à vérifier");
    sj_set(pc, "suggested_delta_basis", sj_i64(1));
    controle(st_avis_frame_unknown(pc, "RGF93"), "origine de l'écart illisible : à vérifier");
    sj_free(pc);
}

/* Chaque nom que l'import d'un rapport écrit ou que l'on saisit, devant les deux repères du hub :
 * « = » même repère, « ! » différent, « ? » à vérifier. */
static void noms(void)
{
    static const struct {
        const char *nom, *itrf, *etrf;
    } N[] = {
        {"ITRF2020", "=", "!"},          {"ITRF2020 (IGS20)", "=", "!"},   {"ITRF20", "=", "!"},
        {"IGS20", "=", "!"},             {"IGb20", "=", "!"},              {"itrf 2020", "=", "!"},
        {"ITRF2020 (R1)", "=", "!"},     {"ITRF2020 (2025.8)", "=", "!"},  {"ITRF", "=", "!"},
        {"RGF93", "!", "="},             {"RGF93 v1", "!", "="},           {"RGF93 v2", "!", "="},
        {"RGF93 v2b", "!", "="},         {"RGF93 (v2b)", "!", "="},        {"RGF93 v2b (ETRF2000)", "!", "="},
        {"RGF93 v2b (ETRS89)", "!", "="}, {"ETRF2000", "!", "="},          {"ETRF2000 (R14)", "!", "="},
        {"ETRF2000 (R05)", "!", "="},    {"ETRS89", "!", "="},             {"ETRS89 (ETRF2000)", "!", "="},
        {"ITRF2014", "!", "!"},          {"ITRF2014 (IGb14)", "!", "!"},   {"IGS14", "!", "!"},
        {"ITRF2008", "!", "!"},          {"IGS08", "!", "!"},              {"ETRF2014", "!", "!"},
        {"ETRF2020", "!", "!"},          {"NAD83", "!", "!"},              {"NAD_83(2011)", "!", "!"},
        {"GDA2020", "!", "!"},           {"WGS84", "?", "!"},              {"WGS 84", "?", "!"},
        /* noms qui se contredisent ou que la Station ne connaît pas */
        {"ETRS89 (ETRF2014)", "!", "?"}, {"RGF93 (ITRF2020)", "?", "?"},   {"ITRF2020 (ETRF2000)", "?", "?"},
        {"ITRF2020 (ETRF2000 2019.0)", "?", "?"}, {"WGS84 (ITRF2020)", "?", "!"}, {"WGS84 (ETRF2000)", "?", "?"},
        {"ITRF2020 ETRF2000", "?", "?"}, {"ITRF2020 époque 2025", "?", "?"}, {"Lambert 93", "?", "?"},
        {"(ITRF2020)", "?", "?"},        {" ", "?", "?"},
        {"ITRF2020 aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "?", "?"},
    };
    for (size_t i = 0; i < 2 * sizeof N / sizeof *N; i++) {
        const char *nom = N[i / 2].nom, *hub = i % 2 ? "ETRF2000" : "ITRF2020", *v = i % 2 ? N[i / 2].etrf : N[i / 2].itrf;
        /* petit écart entre voisines : seul WGS84, repère non précisé, passe alors sans question */
        for (int k = 0; k < 2; k++) {
            sj *pc = json(k ? "{\"suggested_delta_basis\":\"hub_reference\",\"suggested_delta_enu_m\":[0.1,0,0]}"
                            : "{\"suggested_delta_basis\":\"network\",\"suggested_delta_enu_m\":[0.1,0,0]}");
            sj_set(pc, "ref_frame", sj_str(hub));
            bool d = st_avis_different_frame(pc, nom), q = st_avis_frame_unknown(pc, nom);
            bool muet = !k && (!strcmp(nom, "WGS84") || !strcmp(nom, "WGS 84"));
            char t[256];
            snprintf(t, sizeof t, "hub %s, Station « %s » : %s%s", hub, nom, v, k ? "" : " (petit écart entre voisines)");
            controle(d == (*v == '!') && q == (*v == '?' && !muet), t);
            sj_free(pc);
        }
    }
}

int main(int n, char **v)
{
    if (n != 2) return 2;
    evenements(v[1]);
    reperes(v[1]);
    questions();
    noms();
    printf("contrat du hub : %d échec(s)\n", echecs);
    return echecs ? 1 : 0;
}
