/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C des données Vigie (st_vigie.h) : fichiers d'historique bornés (ajout,
 * lecture, purge à 182 jours, taille, liens refusés), réglages `vigie.json`, collecteur (seaux
 * de 5 min complets seulement, désactivation qui efface). Dossiers temporaires sous /tmp. */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_records.h"
#include "station/st_settings.h"
#include "station/st_shared.h"
#include "station/st_vigie.h"
#include "station/st_rx_exp.h"
#include "station/st_etats.h"
#include "../../station/src/st_util.h"

#define DAY 86400000LL

static char *tmpdir(void)
{
    char t[] = "/tmp/vigie-essai-XXXXXX";
    char *d = mkdtemp(t);
    return d ? strdup(d) : nullptr;
}

static void rm_rf(const char *d)
{
    char cmd[512];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", d);
    if (system(cmd) != 0) fprintf(stderr, "rm -rf %s : échec\n", d);
}

static size_t count_lines(const char *dir, const char *name)
{
    char p[512];
    snprintf(p, sizeof p, "%s/historiques/%s", dir, name);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    size_t n = 0;
    for (int c; (c = fgetc(f)) != EOF;)
        if (c == '\n') n++;
    fclose(f);
    return n;
}

static bool exists(const char *dir, const char *rel)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, rel);
    struct stat st;
    return lstat(p, &st) == 0;
}

static void c_histo_fichiers(void)
{
    char *d = tmpdir();
    C_CHECK(d != nullptr, "vigie : dossier temporaire");
    if (!d) return;
    const int64_t now = 1796000000000LL;
    /* 200 jours de lignes, une par jour, plus une ligne illisible. */
    ge_ds l = {0};
    for (int k = 199; k >= 0; k--) st_ds_printf(&l, "{\"t\":%lld,\"chain\":\"base\",\"k\":%d}\n", (long long)(now - k * DAY), k);
    ge_ds_cat(&l, "pas du json\n");
    C_CHECK(st_histo_append(d, "essai.jsonl", l.s, l.len, ST_HISTO_MAX_BYTES), "vigie : ajout");
    ge_ds_free(&l);
    C_CHECK(count_lines(d, "essai.jsonl") == 201, "vigie : 201 lignes écrites");
    sj *r = st_histo_read(d, "essai.jsonl", now - 10 * DAY, nullptr, nullptr);
    C_CHECK(r && sj_len(r) == 11, "vigie : lecture des 10 derniers jours (11 lignes)");
    sj_free(r);
    size_t rm = 0;
    C_CHECK(st_histo_purge(d, "essai.jsonl", now, ST_HISTO_KEEP_MS, ST_HISTO_MAX_BYTES, &rm), "vigie : purge");
    /* gardées : t >= now - 182 j, soit k = 0..182 (183 lignes) ; ôtées : 17 anciennes + l'illisible */
    C_CHECK(rm == 18 && count_lines(d, "essai.jsonl") == 183, "vigie : purge à 182 jours (183 gardées, 18 ôtées)");
    r = st_histo_read(d, "essai.jsonl", INT64_MIN, nullptr, nullptr);
    int64_t t0 = 0;
    C_CHECK(r && sj_len(r) == 183 && sj_as_i64(sj_get(sj_at(r, 0), "t"), &t0) && t0 == now - 182 * DAY,
            "vigie : plus ancienne ligne gardée = 182 jours exactement");
    sj_free(r);
    C_CHECK(st_histo_purge(d, "essai.jsonl", now, ST_HISTO_KEEP_MS, ST_HISTO_MAX_BYTES, &rm) && rm == 0,
            "vigie : seconde purge sans effet");
    /* Purge générale (tous les .jsonl) le lendemain : la plus ancienne part. */
    st_histo_purge_all(d, now + DAY);
    C_CHECK(count_lines(d, "essai.jsonl") == 182, "vigie : purge générale le lendemain");
    /* Taille bornée : au-delà de max, réduit aux 3/4 (lignes anciennes ôtées). */
    ge_ds g = {0};
    for (int k = 0; k < 100; k++) st_ds_printf(&g, "{\"t\":%lld,\"x\":\"%080d\"}\n", (long long)(now + k), k);
    C_CHECK(st_histo_append(d, "gros.jsonl", g.s, g.len, 4000), "vigie : ajout au-delà de la borne");
    struct stat st;
    char p[512];
    snprintf(p, sizeof p, "%s/historiques/gros.jsonl", d);
    C_CHECK(stat(p, &st) == 0 && st.st_size <= 3000 && st.st_size > 2800, "vigie : fichier réduit aux 3/4 de la borne");
    r = st_histo_read(d, "gros.jsonl", INT64_MIN, nullptr, nullptr);
    int64_t tl = 0;
    C_CHECK(r && sj_len(r) > 0 && sj_as_i64(sj_get(sj_at(r, sj_len(r) - 1), "t"), &tl) && tl == now + 99,
            "vigie : la ligne la plus récente reste");
    sj_free(r);
    ge_ds_free(&g);
    /* Noms refusés, lien refusé. */
    C_CHECK(!st_histo_append(d, "../x.jsonl", "{\"t\":1}\n", 8, 100), "vigie : nom avec / refusé");
    C_CHECK(!st_histo_append(d, ".cache", "{\"t\":1}\n", 8, 100), "vigie : nom caché refusé");
    char cible[512];
    snprintf(cible, sizeof cible, "%s/cible", d);
    snprintf(p, sizeof p, "%s/historiques/lien.jsonl", d);
    C_CHECK(symlink(cible, p) == 0, "vigie : lien posé");
    C_CHECK(!st_histo_append(d, "lien.jsonl", "{\"t\":1}\n", 8, 100) && !exists(d, "cible"),
            "vigie : lien refusé, cible non créée");
    r = st_histo_read(d, "absent.jsonl", 0, nullptr, nullptr);
    C_CHECK(r && sj_len(r) == 0, "vigie : fichier absent = tableau vide");
    sj_free(r);
    C_CHECK(st_histo_erase(d) && !exists(d, "historiques"), "vigie : effacement de tous les historiques");
    C_CHECK(st_histo_erase(d), "vigie : effacement sans dossier");
    rm_rf(d);
    free(d);
}

static void c_vigie_reglages(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie_settings s;
    ge_ds e = {0};
    C_CHECK(st_vigie_settings_load(d, &s, &e) && s.historiques, "vigie : défauts sans fichier");
    sj *pt = sj_parse("{\"historiques\":false}", strlen("{\"historiques\":false}"));
    C_CHECK(st_vigie_settings_patch(&s, pt, &e) && !s.historiques, "vigie : réglage appliqué");
    sj_free(pt);
    C_CHECK(st_vigie_settings_save(d, &s), "vigie : enregistré");
    st_vigie_settings r;
    C_CHECK(st_vigie_settings_load(d, &r, &e) && !r.historiques, "vigie : relu");
    const char *bad[] = {"{\"inconnu\":true}", "{\"historiques\":1}", "[]", "{\"historiques\":null}"};
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
        sj *b = sj_parse(bad[k], strlen(bad[k]));
        st_vigie_settings x = r;
        ge_ds_free(&e);
        C_CHECK(!st_vigie_settings_patch(&x, b, &e) && e.len > 0 && x.historiques == r.historiques,
                "vigie : réglage refusé sans rien changer");
        sj_free(b);
    }
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

/* ---- Fichiers de réglages : retour à la 1.0.0-rc.2, clé inconnue, fichier illisible ----------- */
static void poser(const char *d, const char *nom, const char *t)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", d, nom);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fwrite(t, 1, strlen(t), f);
    fclose(f);
}

static sj *relire(const char *d, const char *nom)
{
    char p[512], b[4096];
    snprintf(p, sizeof p, "%s/%s", d, nom);
    FILE *f = fopen(p, "rb");
    if (!f) return nullptr;
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    return sj_parse(b, n);
}

/* Les clés que la 1.0.0-rc.2 accepte dans vigie.json, recopiées de son code : pour une clé de plus, elle
 * refuse le fichier entier et repart des valeurs d'origine. */
static bool lu_par_rc2(const sj *v)
{
    static const char *const K[] = {"age_max_s",   "code",       "commune",       "duree_jours",    "historiques",
                                    "journal_acces", "journaux_jours", "labels",  "maj_accord",     "maj_auto",
                                    "maj_canal",   "maj_creneau", "pays",         "recepteurs_experimentaux"};
    if (!v || v->kind != SJ_OBJ) return false;
    for (size_t i = 0; i < v->o.n; i++) {
        bool connu = false;
        for (size_t k = 0; k < sizeof K / sizeof *K; k++) connu |= !strcmp(K[k], v->o.m[i].k);
        if (!connu) return false;
    }
    return sj_len(v) == sizeof K / sizeof *K;
}

/* Fichiers mis de côté (`<debut>-mis-de-cote-…`) ; *premier : contenu de l'un d'eux. */
static size_t mis_de_cote(const char *d, const char *debut, char *premier, size_t cap)
{
    char pre[64];
    snprintf(pre, sizeof pre, "%s-mis-de-cote-", debut);
    size_t n = 0;
    DIR *x = opendir(d);
    for (struct dirent *e; x && (e = readdir(x));) {
        if (strncmp(e->d_name, pre, strlen(pre))) continue;
        n++;
        char p[800];
        snprintf(p, sizeof p, "%s/%s", d, e->d_name);
        FILE *f = fopen(p, "rb");
        size_t k = f ? fread(premier, 1, cap - 1, f) : 0;
        premier[k] = 0;
        if (f) fclose(f);
    }
    if (x) closedir(x);
    return n;
}

static bool lu_hub(const st_vigie_settings *s, const char *instance, int64_t seq)
{
    for (size_t k = 0; k < s->n_read_hub; k++)
        if (!strcmp(s->read_hub[k].instance, instance)) return s->read_hub[k].seq == seq;
    return false;
}

static bool changer(st_vigie *v, const char *t)
{
    sj *p = sj_parse(t, strlen(t));
    ge_ds e = {0};
    bool ok = p && st_vigie_apply(v, p, 1796000000000LL, &e);
    ge_ds_free(&e);
    sj_free(p);
    return ok;
}

static void c_vigie_retour_rc2(void)
{
    char *d = tmpdir();
    if (!d) return;
    /* Un réglage enregistré : vigie.json reste au format de la rc.2, le reste est à côté. */
    st_vigie *v = st_vigie_new(d);
    C_CHECK(v && changer(v, "{\"code\":\"ESSA\",\"duree_jours\":100,\"update_check_daily\":false,"
                            "\"hub_read\":{\"hub-essai\":7}}"),
            "retour rc.2 : réglages enregistrés");
    st_vigie_free(v);
    sj *p = relire(d, "vigie.json"), *a = relire(d, "vigie-ajouts.json");
    C_CHECK(lu_par_rc2(p), "retour rc.2 : vigie.json ne porte que les clés de la rc.2, toutes présentes");
    C_CHECK(a && sj_len(a) == 2 && sj_get(a, "update_check_daily") && sj_get(a, "hub_read"),
            "retour rc.2 : les réglages ajoutés sont dans vigie-ajouts.json");
    sj_free(a);
    /* La rc.2 récrit vigie.json et ne connaît pas l'autre fichier : au retour, rien n'est perdu. */
    if (p && sj_set(p, "duree_jours", sj_u64(60))) {
        ge_ds t = {0};
        sj_write(&t, p);
        poser(d, "vigie.json", t.s ? t.s : "");
        ge_ds_free(&t);
    }
    sj_free(p);
    v = st_vigie_new(d);
    const st_vigie_settings *s = v ? st_vigie_get_settings(v) : nullptr;
    C_CHECK(s && s->duree_jours == 60 && !strcmp(s->code, "ESSA") && !s->update_check_daily && lu_hub(s, "hub-essai", 7),
            "retour rc.2 : réglage changé par la rc.2 et réglages ajoutés relus ensemble");
    st_vigie_free(v);
    /* Tout réglage écrit est relu, et aucun n'est pris pour une clé inconnue. */
    st_vigie_settings r;
    ge_ds e = {0};
    C_CHECK(st_vigie_settings_load(d, &r, &e) && e.len == 0, "retour rc.2 : aucune clé écrite n'est inconnue à la relecture");
    ge_ds_free(&e);
    rm_rf(d);
    free(d);

    /* vigie.json d'une version de développement, avec les deux clés : repris au démarrage, sans geste. */
    d = tmpdir();
    if (!d) return;
    poser(d, "vigie.json", "{\"code\":\"DEV1\",\"duree_jours\":90,\"maj_auto\":\"toutes\",\"update_check_daily\":false,"
                           "\"hub_read\":{\"a\":3,\"b\":9}}");
    v = st_vigie_new(d);
    s = v ? st_vigie_get_settings(v) : nullptr;
    C_CHECK(s && !strcmp(s->code, "DEV1") && s->duree_jours == 90 && !strcmp(s->maj_auto, "toutes") && !s->update_check_daily &&
                lu_hub(s, "a", 3) && lu_hub(s, "b", 9),
            "version de développement : tous les réglages repris");
    st_vigie_free(v);
    p = relire(d, "vigie.json");
    const char *c = nullptr;
    size_t n;
    C_CHECK(lu_par_rc2(p) && sj_as_str(sj_get(p, "code"), &c, &n) && !strcmp(c, "DEV1"),
            "version de développement : vigie.json rangé dès le démarrage, relisible par la rc.2");
    sj_free(p);
    /* La version de développement revient puis s'en va : ses valeurs, plus récentes, l'emportent. */
    poser(d, "vigie.json", "{\"code\":\"DEV2\",\"update_check_daily\":true,\"hub_read\":{\"a\":4}}");
    v = st_vigie_new(d);
    s = v ? st_vigie_get_settings(v) : nullptr;
    C_CHECK(s && s->update_check_daily && lu_hub(s, "a", 4) && lu_hub(s, "b", 9) && !strcmp(s->code, "DEV2"),
            "version de développement : vigie.json l'emporte sur vigie-ajouts.json");
    st_vigie_free(v);
    char x[256];
    C_CHECK(mis_de_cote(d, "vigie", x, sizeof x) == 0, "version de développement : rien à mettre de côté");
    rm_rf(d);
    free(d);
}

static void c_vigie_cle_inconnue(void)
{
    char *d = tmpdir();
    if (!d) return;
    poser(d, "vigie.json", "{\"code\":\"ESSA\",\"duree_jours\":100,\"reglage_futur\":{\"a\":[1,2]}}");
    poser(d, "vigie-ajouts.json", "{\"update_check_daily\":false,\"autre_futur\":\"oui\"}");
    st_vigie_settings s;
    ge_ds e = {0};
    C_CHECK(st_vigie_settings_load(d, &s, &e) && !strcmp(s.code, "ESSA") && s.duree_jours == 100 && !s.update_check_daily,
            "clé inconnue : les autres réglages sont gardés");
    C_CHECK(e.s && strstr(e.s, "vigie.json : réglage inconnu « reglage_futur »") &&
                strstr(e.s, "vigie-ajouts.json : réglage inconnu « autre_futur »"),
            "clé inconnue : signalée avec son fichier");
    ge_ds_free(&e);
    st_vigie *v = st_vigie_new(d);
    C_CHECK(v && changer(v, "{\"commune\":\"Essai\"}"), "clé inconnue : réglage enregistré");
    C_CHECK(v && !changer(v, "{\"reglage_futur\":1}") && !changer(v, "{\"commune\":\"X\",\"autre_futur\":\"oui\"}") &&
                !strcmp(st_vigie_get_settings(v)->commune, "Essai"),
            "clé inconnue : toujours refusée par l'API, sans rien changer");
    st_vigie_free(v);
    sj *p = relire(d, "vigie.json"), *a = relire(d, "vigie-ajouts.json");
    ge_ds t = {0};
    if (a && sj_get(a, "reglage_futur")) sj_write(&t, sj_get(a, "reglage_futur"));
    const char *c = nullptr;
    size_t n;
    C_CHECK(lu_par_rc2(p), "clé inconnue : vigie.json reste relisible par la rc.2");
    C_CHECK(t.s && !strcmp(t.s, "{\"a\":[1,2]}") && sj_as_str(sj_get(a, "autre_futur"), &c, &n) && !strcmp(c, "oui"),
            "clé inconnue : gardée telle quelle, d'où qu'elle vienne");
    char x[256];
    C_CHECK(mis_de_cote(d, "vigie", x, sizeof x) == 0, "clé inconnue : aucun fichier mis de côté, rien n'est perdu");
    ge_ds_free(&t);
    sj_free(p);
    sj_free(a);

    /* Le nom d'une clé inconnue ne coupe ni une ligne du journal, ni un caractère. */
    char longue[256] = "{\"a\\nb\\u0000c\":1,\"";
    for (int k = 0; k < 40; k++) strcat(longue, k ? "é" : "x");
    strcat(longue, "\":2}");
    poser(d, "vigie.json", longue);
    ge_ds_free(&e);
    C_CHECK(st_vigie_settings_load(d, &s, &e) && e.s && strlen(e.s) == e.len && !strchr(e.s, '\n') && strstr(e.s, "« a?b?c »") &&
                strstr(e.s, "éé »"),
            "clé inconnue : nom net dans le journal");
    ge_ds_free(&e);

    /* Une valeur que ce programme refuse : ce réglage seul est écarté, et l'original reste à côté. */
    const char *avant = "{\"code\":\"ESSA\",\"maj_auto\":\"demain\",\"age_max_s\":30}";
    poser(d, "vigie.json", avant);
    v = st_vigie_new(d);
    const st_vigie_settings *g = v ? st_vigie_get_settings(v) : nullptr;
    C_CHECK(g && !strcmp(g->code, "ESSA") && g->age_max_s == 30 && !strcmp(g->maj_auto, "jamais"),
            "valeur refusée : seul ce réglage reprend sa valeur d'origine");
    C_CHECK(mis_de_cote(d, "vigie", x, sizeof x) == 0, "valeur refusée : fichier laissé en place tant que rien n'est enregistré");
    C_CHECK(v && changer(v, "{\"code\":\"NEUF\"}") && mis_de_cote(d, "vigie", x, sizeof x) == 1 && !strcmp(x, avant),
            "valeur refusée : l'original est gardé à côté avant l'enregistrement");
    st_vigie_free(v);

    /* Trop de clés inconnues pour un seul fichier : elles restent dans les fichiers mis de côté. */
    enum { GROS = 40000 };
    char *gros = malloc(GROS + 64);
    if (gros) {
        for (int k = 0; k < 2; k++) {
            int w = snprintf(gros, 32, "{\"long_%d\":\"", k);
            memset(gros + w, 'x', GROS);
            memcpy(gros + w + GROS, "\"}", 3);
            poser(d, k ? "vigie-ajouts.json" : "vigie.json", gros);
        }
        st_vigie_settings z;
        C_CHECK(st_vigie_settings_load(d, &z, &e) && st_vigie_settings_save(d, &z) &&
                    mis_de_cote(d, "vigie-ajouts", x, sizeof x) == 1 && mis_de_cote(d, "vigie", x, sizeof x) == 2,
                "clés inconnues trop longues : les deux fichiers gardés à côté");
        ge_ds_free(&e);
        C_CHECK(st_vigie_settings_load(d, &z, &e) && e.len == 0, "clés inconnues trop longues : fichiers écrits relisibles");
        ge_ds_free(&e);
        free(gros);
    }
    rm_rf(d);
    free(d);
}

static void c_vigie_illisible(void)
{
    static const char *const MAUVAIS[] = {"{\"code\":\"ESSA\",", "[1,2]", ""};
    for (size_t k = 0; k < sizeof MAUVAIS / sizeof *MAUVAIS; k++) {
        char *d = tmpdir();
        if (!d) return;
        poser(d, "vigie.json", MAUVAIS[k]);
        poser(d, "vigie-ajouts.json", "{\"update_check_daily\":false}");
        st_vigie_settings s;
        ge_ds e = {0};
        C_CHECK(!st_vigie_settings_load(d, &s, &e) && e.len && !s.code[0] && s.duree_jours == 182 && !s.update_check_daily,
                "illisible : signalé, valeurs d'origine, l'autre fichier reste lu");
        ge_ds_free(&e);
        st_vigie *v = st_vigie_new(d);
        char x[256];
        C_CHECK(v && mis_de_cote(d, "vigie", x, sizeof x) == 0 && exists(d, "vigie.json"),
                "illisible : rien n'est touché au démarrage");
        C_CHECK(v && changer(v, "{\"code\":\"NEUF\"}") && mis_de_cote(d, "vigie", x, sizeof x) == 1 && !strcmp(x, MAUVAIS[k]),
                "illisible : gardé tel quel sous un autre nom avant l'enregistrement");
        C_CHECK(v && changer(v, "{\"commune\":\"Essai\"}") && mis_de_cote(d, "vigie", x, sizeof x) == 1,
                "illisible : mis de côté une seule fois");
        st_vigie_free(v);
        C_CHECK(st_vigie_settings_load(d, &s, &e) && e.len == 0 && !strcmp(s.code, "NEUF") && !s.update_check_daily,
                "illisible : nouveau fichier relu");
        ge_ds_free(&e);
        rm_rf(d);
        free(d);
    }
    /* Un lien n'est pas suivi : c'est lui qui est mis de côté, sa cible reste intacte. Le fichier voisin
     * illisible est traité de même, et n'empêche pas de lire vigie.json. */
    char *d = tmpdir();
    if (!d) return;
    char p[512], x[256];
    poser(d, "cible", "{\"code\":\"CIBL\"}");
    snprintf(p, sizeof p, "%s/vigie.json", d);
    C_CHECK(symlink("cible", p) == 0, "illisible : lien posé");
    st_vigie_settings s;
    ge_ds e = {0};
    C_CHECK(!st_vigie_settings_load(d, &s, &e) && !s.code[0], "illisible : lien non suivi");
    ge_ds_free(&e);
    C_CHECK(st_vigie_settings_save(d, &s) && mis_de_cote(d, "vigie", x, sizeof x) == 1 && !strcmp(x, "{\"code\":\"CIBL\"}"),
            "illisible : lien gardé à côté, cible intacte");
    poser(d, "vigie.json", "{\"code\":\"ESSA\"}");
    poser(d, "vigie-ajouts.json", "pas du JSON");
    C_CHECK(st_vigie_settings_load(d, &s, &e) && e.len && !strcmp(s.code, "ESSA") && s.update_check_daily,
            "illisible : vigie-ajouts.json seul, vigie.json reste lu");
    ge_ds_free(&e);
    C_CHECK(st_vigie_settings_save(d, &s) && mis_de_cote(d, "vigie-ajouts", x, sizeof x) == 1 && !strcmp(x, "pas du JSON"),
            "illisible : vigie-ajouts.json gardé à côté");
    rm_rf(d);
    free(d);

    /* Aucun nom libre pour mettre le fichier de côté (tous pris pour les secondes qui viennent) : rien
     * n'est écrit, et le fichier reste tel quel. */
    d = tmpdir();
    if (!d) return;
    poser(d, "vigie.json", "{\"code\":");
    time_t t0 = time(nullptr);
    for (int k = 0; k < 20 * 999; k++) {
        char quand[32], suite[16] = "";
        struct tm tm;
        time_t t = t0 + k / 999;
        gmtime_r(&t, &tm);
        strftime(quand, sizeof quand, "%Y%m%dT%H%M%SZ", &tm);
        if (k % 999) snprintf(suite, sizeof suite, "-%d", k % 999 + 1);
        snprintf(p, sizeof p, "%s/vigie-mis-de-cote-%s%s.json", d, quand, suite);
        if (symlink("pris", p)) break;
    }
    st_vigie_settings_default(&s);
    C_CHECK(!st_vigie_settings_save(d, &s), "illisible : aucun nom libre, enregistrement refusé");
    sj *v = relire(d, "vigie-ajouts.json");
    char b[64] = "";
    snprintf(p, sizeof p, "%s/vigie.json", d);
    FILE *f = fopen(p, "rb");
    if (f) {
        b[fread(b, 1, sizeof b - 1, f)] = 0;
        fclose(f);
    }
    C_CHECK(!strcmp(b, "{\"code\":") && !v && !exists(d, ".vigie.json.tmp") && !exists(d, ".vigie-ajouts.json.tmp"),
            "illisible : aucun nom libre, fichier intact et rien d'autre écrit");
    sj_free(v);
    rm_rf(d);
    free(d);
}

/* Contrôle de position avec une chaîne `base` (médiane, sigma, état). */
static sj *pilier_json(double e)
{
    char b[512];
    snprintf(b, sizeof b,
             "{\"chains\":[{\"id\":\"base\",\"reference\":\"ref\",\"state\":\"stable\",\"fixed_pct\":97.25,"
             "\"median_enu_m\":[%.6f,0.002,-0.003],\"last\":{\"sigma_enu_m\":[0.004,0.005,0.012]}},"
             "{\"id\":\"vide\",\"median_enu_m\":null}]}",
             e);
    return sj_parse(b, strlen(b));
}

#include "../src/st_permanence.h"

static void c_permanence(void)
{
    ge_ds d = {0};
    st_output_status o = {.kind = "ntrip", .state = "connected", .has_connected_since_ms = true, .connected_since_ms = 80};
    st_pipeline_status p = {.id = "A<&", .outputs = &o, .n_outputs = 1};
    const char *json = "{\"outputs\":[{\"chain\":\"A<&\",\"index\":0,\"base_position\":{\"sent\":true,\"last_ms\":70},"
                       "\"rover_check\":{\"state\":\"ok\",\"checked_ms\":90}}]}";
    sj *r = sj_parse(json, strlen(json));
    permanence_id(&d, p.id);
    permanence_live(&d, &p, r, 100, 100);
    C_CHECK(d.s && strstr(d.s, "A&lt;&amp;") && strstr(d.s, "position à confirmer") && strstr(d.s, "flux relu"),
            "permanence : position de la session précédente et relecture courante");
    ge_ds_free(&d);
    permanence_live(&d, &p, r, 100, 120091);
    C_CHECK(d.s && !strstr(d.s, "flux relu") && strstr(d.s, "non confirmée"), "relecture périmée");
    ge_ds_free(&d);
    const char *incident = "{\"integrity\":[{\"chain\":\"A<&\",\"offset_duration_ms\":5000}],"
        "\"outputs\":[{\"chain\":\"A<&\",\"index\":0,\"rover_check\":{\"state\":\"different\",\"checked_ms\":90}}]}";
    sj *bad = sj_parse(incident, strlen(incident));
    permanence_live(&d, &p, bad, 100, 100);
    C_CHECK(d.s && strstr(d.s, "flux différent") && strstr(d.s, "5.0 s entre observations"), "durée et diagnostic");
    ge_ds_free(&d);
    sj_free(bad);
    o.state = "retry";
    permanence_live(&d, &p, r, 100, 100);
    C_CHECK(d.s && strstr(d.s, "sans connexion") && !strstr(d.s, "flux relu"), "permanence : réessai");
    ge_ds_free(&d);
    permanence_history(&d, nullptr);
    C_CHECK(d.s && strstr(d.s, "Aucun relevé"), "permanence : historique ancien");
    ge_ds_free(&d);
    sj_free(r);
}

static void c_vigie_ecart(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    C_CHECK(v != nullptr, "vigie : collecteur");
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    /* Une chaîne sans pilier avec une position autonome (SPP). */
    st_pipeline_status ps[1] = {{.id = "spp", .has_autonomous = true}};
    ps[0].autonomous_position = (st_auto_view){.median_enu_m = {1.23456, -0.5, 2.0}, .n_solutions = 12};
    const int64_t t0 = 1796000100000LL; /* début d'un seau de 5 min */
    C_CHECK(t0 % ST_VIGIE_BUCKET_MS == 0, "vigie : instant de départ aligné");
    /* Seau incomplet (10 relevés) puis seau complet (30 relevés), puis un relevé du seau suivant. */
    int64_t t = t0 - 10 * ST_VIGIE_STEP_MS;
    for (int k = 0; k < 10; k++, t += ST_VIGIE_STEP_MS) {
        sj *p = pilier_json(0.001);
        st_vigie_sample(v, t, p, ps, 1, nullptr);
        sj_free(p);
    }
    C_CHECK(count_lines(d, "ecart-position.jsonl") == 0, "vigie : seau incomplet non écrit");
    for (int k = 0; k < 30; k++, t += ST_VIGIE_STEP_MS) {
        sj *p = pilier_json(0.001 * k);
        st_vigie_sample(v, t, p, ps, 1, nullptr);
        sj_free(p);
    }
    C_CHECK(count_lines(d, "ecart-position.jsonl") == 0, "vigie : rien d'écrit avant la fin du seau");
    sj *p = pilier_json(0.5);
    st_vigie_sample(v, t, p, ps, 1, nullptr);
    sj_free(p);
    C_CHECK(count_lines(d, "ecart-position.jsonl") == 2, "vigie : seau complet écrit d'un coup (pilier + spp)");
    sj *h = st_vigie_pilier_history(v, "base", 24, t);
    const sj *pts = h ? sj_get(h, "points") : nullptr;
    const sj *p0 = pts ? sj_at(pts, 0) : nullptr;
    int64_t tt = 0;
    double e0 = -1, fp = 0;
    const char *src = nullptr;
    size_t sn = 0;
    C_CHECK(pts && sj_len(pts) == 1 && sj_as_i64(sj_get(p0, "t"), &tt) && tt == t0 + ST_VIGIE_BUCKET_MS &&
                sj_as_f64(sj_at(sj_get(p0, "enu_m"), 0), &e0) && e0 == 0.029 &&
                sj_as_f64(sj_get(p0, "fixed_pct"), &fp) && fp == 97.3 && sj_as_str(sj_get(p0, "src"), &src, &sn) &&
                sn == 6 && !memcmp(src, "pilier", 6),
            "vigie : point du pilier (fin du seau, dernière médiane, arrondis)");
    sj_free(h);
    h = st_vigie_pilier_history(v, "spp", 24, t);
    pts = h ? sj_get(h, "points") : nullptr;
    p0 = pts ? sj_at(pts, 0) : nullptr;
    C_CHECK(pts && sj_len(pts) == 1 && sj_as_f64(sj_at(sj_get(p0, "enu_m"), 0), &e0) && e0 == 1.2346 &&
                sj_as_str(sj_get(p0, "src"), &src, &sn) && sn == 3 && !memcmp(src, "spp", 3),
            "vigie : point du calcul autonome sans pilier");
    sj_free(h);
    h = st_vigie_pilier_history(v, nullptr, 0, t);
    C_CHECK(h && sj_len(sj_get(h, "points")) == 2, "vigie : toutes les chaînes, heures bornées à 1");
    sj_free(h);
    /* Désactiver efface. */
    sj *off = sj_parse("{\"historiques\":false}", strlen("{\"historiques\":false}"));
    ge_ds e = {0};
    C_CHECK(st_vigie_apply(v, off, t, &e) && !exists(d, "historiques"), "vigie : désactiver efface les historiques");
    C_CHECK(exists(d, "vigie.json") && exists(d, "journal-etats.jsonl"), "vigie : réglage gardé et noté au journal");
    sj_free(off);
    for (int k = 0; k < 40; k++, t += ST_VIGIE_STEP_MS) {
        p = pilier_json(0.0);
        st_vigie_sample(v, t, p, ps, 1, nullptr);
        sj_free(p);
    }
    C_CHECK(!exists(d, "historiques"), "vigie : désactivé, rien n'est écrit");
    h = st_vigie_pilier_history(v, nullptr, 24, t);
    bool en = true;
    C_CHECK(h && sj_len(sj_get(h, "points")) == 0 && sj_as_bool(sj_get(h, "enabled"), &en) && !en,
            "vigie : désactivé, historique vide");
    sj_free(h);
    sj *on = sj_parse("{\"historiques\":true}", strlen("{\"historiques\":true}"));
    C_CHECK(st_vigie_apply(v, on, t, &e), "vigie : réactivé");
    sj_free(on);
    ge_ds_free(&e);
    st_vigie_free(v);
    /* Réglage relu au démarrage suivant. */
    v = st_vigie_new(d);
    C_CHECK(v && st_vigie_get_settings(v)->historiques, "vigie : réglage relu");
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

static void c_vigie_hub(void)
{
    /* Compteur de la liaison : lecture longue des événements exclue, sans réponse comptée à part. */
    st_hub_rtt r;
    st_hub_rtt_take(&r);
    st_hub_rtt_note("/api/v1/station/events?after=1&wait_s=30", true, 30000);
    st_hub_rtt_note("/api/v1/station/telemetry", true, 40);
    st_hub_rtt_note("/api/v1/station/status", true, 60);
    st_hub_rtt_note("/api/v1/station/status", false, 10000);
    double avg = 0;
    C_CHECK(st_hub_rtt_recent(&avg) && avg == 50.0, "vigie hub : moyenne des derniers échanges");
    st_hub_rtt_take(&r);
    C_CHECK(r.sum_ms == 100 && r.n == 2 && r.max_ms == 60 && r.fail == 1, "vigie hub : relevé (événements exclus)");
    st_hub_rtt_take(&r);
    C_CHECK(r.n == 0 && r.fail == 0, "vigie hub : remis à zéro");
    for (int k = 0; k < 12; k++) st_hub_rtt_note("/x", true, (uint64_t)k);
    C_CHECK(st_hub_rtt_recent(&avg) && avg == 6.5, "vigie hub : 10 derniers seulement");
    st_hub_rtt_take(&r);

    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    const int64_t t0 = 1796000100000LL;
    int64_t t = t0;
    /* Deux seaux : le premier 30 ms de moyenne, le second 90 ms ; un seau sans échange n'écrit rien. */
    for (int b = 0; b < 3; b++)
        for (int k = 0; k < 30; k++, t += ST_VIGIE_STEP_MS) {
            st_hub_rtt x = {0};
            if (b < 2 && k % 3 == 0) x = (st_hub_rtt){.sum_ms = b ? 180 : 60, .n = 2, .max_ms = b ? 120 : 45, .fail = (uint64_t)(k == 0)};
            st_vigie_sample(v, t, nullptr, nullptr, 0, &x);
        }
    st_vigie_sample(v, t, nullptr, nullptr, 0, nullptr);
    C_CHECK(count_lines(d, "hub.jsonl") == 2, "vigie hub : deux seaux écrits, seau sans échange ignoré");
    sj *h = st_vigie_hub_history(v, 24, t, 41.25);
    const sj *pts = h ? sj_get(h, "points") : nullptr;
    double m0 = 0, m1 = 0, us = 0, rt = 0;
    uint64_t mx = 0, fl = 0;
    C_CHECK(pts && sj_len(pts) == 2 && sj_as_f64(sj_get(sj_at(pts, 0), "mean_ms"), &m0) && m0 == 30.0 &&
                sj_as_f64(sj_get(sj_at(pts, 1), "mean_ms"), &m1) && m1 == 90.0 &&
                sj_as_u64(sj_get(sj_at(pts, 1), "max_ms"), &mx) && mx == 120 &&
                sj_as_u64(sj_get(sj_at(pts, 0), "fail"), &fl) && fl == 1 &&
                sj_as_f64(sj_get(h, "usual_ms"), &us) && us == 60.0 && sj_as_f64(sj_get(h, "rtt_ms"), &rt) &&
                rt == 41.3,
            "vigie hub : moyennes, maximum, échecs, médiane sur 7 jours, moyenne récente");
    sj_free(h);
    h = st_vigie_hub_history(v, 24, t + 8 * DAY, -1);
    C_CHECK(h && sj_len(sj_get(h, "points")) == 0 && sj_is_null(sj_get(h, "usual_ms")) &&
                sj_is_null(sj_get(h, "rtt_ms")),
            "vigie hub : rien sur la fenêtre, pas de valeur habituelle");
    sj_free(h);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

/* Une chaîne `base` dont l'entrée a reçu `bytes` octets. */
static void dispo_run(st_vigie *v, st_input_status *in, st_pipeline_status *p, int64_t from, int64_t to,
                      int64_t cut_from, int64_t cut_to)
{
    for (int64_t t = from; t < to; t += ST_VIGIE_STEP_MS) {
        if (!(t >= cut_from && t < cut_to)) in->bytes += 1000;
        st_vigie_sample(v, t, nullptr, p, 1, nullptr);
    }
}

static void c_vigie_continuite(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    st_input_status in = {.state = "receiving"};
    st_output_status os[2] = {{.kind = "ntrip"}, {.kind = "file"}};
    st_pipeline_status p = {.id = "test", .inputs = &in, .n_inputs = 1, .outputs = os, .n_outputs = 2};
    const int64_t start = 20800LL * DAY;
    for (int i = 0; v && i <= 360; i++) {
        in.bytes += 100;
        os[1].bytes_sent += 100;
        if (i <= 120) os[0].bytes_sent += 100;
        st_vigie_sample(v, start + i * ST_VIGIE_STEP_MS, nullptr, &p, 1, nullptr);
    }
    st_vigie_free(v);
    v = st_vigie_new(d);
    if (v) {
        for (int i = 366; i <= 370; i++) {
            if (i == 368) os[0].bytes_sent = 0;
            else os[0].bytes_sent++;
            st_vigie_sample(v, start + i * ST_VIGIE_STEP_MS, nullptr, &p, 1, nullptr);
        }
        sj *r = st_vigie_dispo(v, 30, start + 370 * ST_VIGIE_STEP_MS);
        const sj *a = sj_get(sj_at(sj_get(r, "chains"), 0), "continuity");
        uint64_t x;
        C_CHECK(sj_as_u64(sj_get(a, "input_steps"), &x) && x == 360, "continuité : entrées");
        C_CHECK(sj_as_u64(sj_get(a, "sent_steps"), &x) && x == 123, "continuité : NTRIP seul");
        C_CHECK(sj_as_u64(sj_get(a, "observed_steps"), &x) && x == 363, "continuité : redémarrage et compteur remis à zéro");
        C_CHECK(sj_as_u64(sj_get(a, "unknown_steps"), &x) && x == 29*8640 + 7, "continuité : jours absents et interruption");
        sj_free(r);
        st_vigie_free(v);
    } else c_fail("continuité", "vigie");
    rm_rf(d);
    free(d);
}

static void c_vigie_dispo(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    const int64_t H = 3600000, D0 = 20800LL * DAY; /* 13/12/2026, minuit UTC */
    st_input_status in = {.state = "receiving"};
    st_pipeline_status p = {.id = "base", .inputs = &in, .n_inputs = 1};
    /* 22 h → 01 h, coupure de 23:00 à 23:05 ; puis arrêt. */
    dispo_run(v, &in, &p, D0 + 22 * H, D0 + 25 * H, D0 + 23 * H, D0 + 23 * H + 300000);
    C_CHECK(count_lines(d, "disponibilite.jsonl") == 1, "vigie dispo : jour écrit à minuit");
    st_vigie_free(v);
    C_CHECK(count_lines(d, "disponibilite.jsonl") == 2, "vigie dispo : jour en cours écrit à l'arrêt");
    /* Redémarrage à 01:30, une heure. */
    v = st_vigie_new(d);
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    dispo_run(v, &in, &p, D0 + 25 * H + 1800000, D0 + 26 * H + 1800000, 0, 0);
    sj *r = st_vigie_dispo(v, 2, D0 + 26 * H + 1800000);
    const sj *c = r ? sj_at(sj_get(r, "chains"), 0) : nullptr;
    const sj *days = c ? sj_get(c, "days") : nullptr;
    double p0 = 0, p1 = 0, pc = 0;
    int64_t l0 = 0, l1 = 0, dn = 0;
    uint64_t cu = 0;
    const char *day = nullptr;
    size_t dl = 0;
    C_CHECK(days && sj_len(days) == 2 && sj_as_str(sj_get(sj_at(days, 0), "day"), &day, &dl) && dl == 10 &&
                !memcmp(day, "2026-12-13", 10) && sj_as_f64(sj_get(sj_at(days, 0), "availability_pct"), &p0) &&
                p0 == 95.69 && sj_as_i64(sj_get(sj_get(sj_at(days, 0), "longest"), "s"), &l0) && l0 == 310,
            "vigie dispo : jour fermé (95,69 %, coupure de 310 s)");
    C_CHECK(days && sj_as_f64(sj_get(sj_at(days, 1), "availability_pct"), &p1) && p1 == 79.89 &&
                sj_as_i64(sj_get(sj_get(sj_at(days, 1), "longest"), "s"), &l1) && l1 == 1810,
            "vigie dispo : jour repris après l'arrêt (arrêt compté comme coupure)");
    C_CHECK(c && sj_as_f64(sj_get(c, "availability_pct"), &pc) && pc == 86.91 && sj_as_u64(sj_get(c, "cuts"), &cu) &&
                cu == 2 && sj_as_i64(sj_get(c, "down_s"), &dn) && dn == 2120,
            "vigie dispo : deux jours (86,91 %, 2 coupures, 2 120 s)");
    sj_free(r);
    r = st_vigie_dispo(v, 1, D0 + 26 * H + 1800000);
    days = r ? sj_get(sj_at(sj_get(r, "chains"), 0), "days") : nullptr;
    C_CHECK(days && sj_len(days) == 1, "vigie dispo : fenêtre d'un jour");
    sj_free(r);
    /* Purge : 183 jours plus tard, plus rien. */
    st_histo_purge_all(d, D0 + 184 * DAY);
    r = st_vigie_dispo(v, 182, D0 + 184 * DAY);
    C_CHECK(r && sj_len(sj_get(r, "chains")) == 0 && count_lines(d, "disponibilite.jsonl") == 0,
            "vigie dispo : purgé après 182 jours");
    sj_free(r);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

static void c_vigie_constellations(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    st_cnr g1[] = {{"1C", 40.0}, {"2W", 44.0}}, g2[] = {{"1C", 38.0}}, e1[] = {{"1C", 47.0}}, bas[] = {{"1C", 20.0}};
    st_sat_view sky[] = {
        {.sat = "G01", .sys = "G", .has_el = true, .el = 40, .cnr = g1, .n_cnr = 2},
        {.sat = "G02", .sys = "G", .has_el = true, .el = 60, .cnr = g2, .n_cnr = 1},
        {.sat = "E11", .sys = "E", .cnr = e1, .n_cnr = 1},                            /* hauteur inconnue : gardé */
        {.sat = "G30", .sys = "G", .has_el = true, .el = 10, .cnr = bas, .n_cnr = 1}, /* sous 15° */
    };
    st_pipeline_status p = {.id = "base", .sky = sky, .n_sky = 4};
    const int64_t t0 = 1796000100000LL;
    int64_t t = t0;
    for (int k = 0; k <= 30; k++, t += ST_VIGIE_STEP_MS) st_vigie_sample(v, t, nullptr, &p, 1, nullptr);
    sj *r = st_vigie_constellations(v, "base", 24, t);
    const sj *p0 = r ? sj_at(sj_get(r, "points"), 0) : nullptr;
    double g = 0, e = 0, ng = 0;
    C_CHECK(p0 && sj_len(sj_get(r, "points")) == 1 && sj_as_f64(sj_get(sj_get(p0, "cn0"), "G"), &g) && g == 41.0 &&
                sj_as_f64(sj_get(sj_get(p0, "cn0"), "E"), &e) && e == 47.0 &&
                sj_as_f64(sj_get(sj_get(p0, "sats"), "G"), &ng) && ng == 2.0,
            "vigie constellations : meilleur signal par satellite, moyenne par constellation, sous 15° exclu");
    sj_free(r);
    r = st_vigie_constellations(v, "autre", 24, t);
    C_CHECK(r && sj_len(sj_get(r, "points")) == 0, "vigie constellations : filtre par chaîne");
    sj_free(r);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

/* Dernières 24 heures (`GET /api/vigie/24h`) : un point par seau de 5 min complet (au moins
 * ST_VIGIE_MIN_SAMPLES relevés) : part des relevés où l'entrée a reçu, débit envoyé, satellites et
 * signal moyen (meilleur C/N0 de chaque satellite) ; seau incomplet non écrit ; filtre par chaîne. */
static void c_vigie_24h(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    st_cnr g1[] = {{"1C", 38.0}, {"2W", 40.0}}, e1[] = {{"1C", 44.0}};
    st_sat_view sky[] = {
        {.sat = "G01", .sys = "G", .cnr = g1, .n_cnr = 2},
        {.sat = "E11", .sys = "E", .cnr = e1, .n_cnr = 1},
        {.sat = "C20", .sys = "C"}, /* sans signal : non compté */
    };
    st_input_status in[2] = {{.state = "receiving"}, {.state = "receiving"}};
    st_output_status out[2] = {{0}, {0}};
    st_pipeline_status p[2] = {{.id = "base", .sky = sky, .n_sky = 3, .inputs = &in[0], .n_inputs = 1, .outputs = &out[0], .n_outputs = 1},
                               {.id = "tard", .inputs = &in[1], .n_inputs = 1, .outputs = &out[1], .n_outputs = 1}};
    const int64_t t0 = 1796000100000LL; /* début d'un seau de 5 min */
    for (int k = 0; k <= 30; k++) {
        in[0].bytes = (uint64_t)(k < 20 ? k : 19) * 100; /* reçoit pendant 19 relevés sur 30 */
        out[0].bytes_sent = (uint64_t)k * 1000;        /* 1000 octets par 10 s */
        in[1].bytes = out[1].bytes_sent = (uint64_t)k;
        /* « tard » n'apparaît qu'au 11e relevé : 20 relevés dans le seau, incomplet. */
        st_vigie_sample(v, t0 + k * ST_VIGIE_STEP_MS, nullptr, p, k < 10 ? 1 : 2, nullptr);
    }
    sj *r = st_vigie_24h(v, nullptr, t0 + 300000);
    const sj *pts = r ? sj_get(r, "points") : nullptr, *p0 = sj_at(pts, 0);
    const char *c = nullptr;
    size_t cn = 0;
    double up = 0, bps = 0, ns = 0, sig = 0;
    int64_t t = 0;
    C_CHECK(pts && sj_len(pts) == 1 && sj_as_str(sj_get(p0, "chain"), &c, &cn) && cn == 4 && !memcmp(c, "base", 4) &&
                sj_as_i64(sj_get(p0, "t"), &t) && t == t0 + 300000,
            "vigie 24h : un point par seau complet, daté de sa fin ; seau incomplet non écrit");
    C_CHECK(p0 && sj_as_f64(sj_get(p0, "up_pct"), &up) && up == 63.3 && sj_as_f64(sj_get(p0, "out_bps"), &bps) && bps == 100.0 &&
                sj_as_f64(sj_get(p0, "sats"), &ns) && ns == 2.0 && sj_as_f64(sj_get(p0, "cn0"), &sig) && sig == 42.0,
            "vigie 24h : réception 63,3 %, 100 o/s envoyés, 2 satellites, signal moyen 42 dB-Hz");
    uint64_t step = 0;
    bool on = false;
    C_CHECK(r && sj_as_u64(sj_get(r, "step_s"), &step) && step == 300 && sj_as_bool(sj_get(r, "enabled"), &on) && on,
            "vigie 24h : pas de 300 s, historiques activés");
    sj_free(r);
    r = st_vigie_24h(v, "tard", t0 + 300000);
    C_CHECK(r && sj_len(sj_get(r, "points")) == 0, "vigie 24h : filtre par chaîne");
    sj_free(r);
    r = st_vigie_24h(v, "base", t0 + 300000 + 25LL * 3600000);
    C_CHECK(r && sj_len(sj_get(r, "points")) == 0, "vigie 24h : rien au-delà de 24 heures");
    sj_free(r);
    /* Une base voisine reçoit sans sortie. Puis une sortie au compteur fixe, puis une deuxième
     * qui progresse de 1 000 octets par relevé. Le premier cumul de chaque sortie n'est pas un débit. */
    st_input_status entree = {.state = "receiving"};
    st_output_status sorties[2] = {{.bytes_sent = 9000}, {.bytes_sent = 30000}};
    st_pipeline_status voisine = {.id = "voisine", .inputs = &entree, .n_inputs = 1, .outputs = sorties};
    const int64_t debut = t0 + 2 * ST_VIGIE_BUCKET_MS;
    for (int k = 0; k <= 90; k++) {
        entree.bytes += 100;
        if (k == 30 || k == 60) voisine.n_outputs++;
        if (k >= 60) sorties[1].bytes_sent += 1000;
        st_vigie_sample(v, debut + k * ST_VIGIE_STEP_MS, nullptr, &voisine, 1, nullptr);
    }
    r = st_vigie_24h(v, "voisine", debut + 3 * ST_VIGIE_BUCKET_MS);
    pts = r ? sj_get(r, "points") : nullptr;
    const sj *sans = sj_get(sj_at(pts, 0), "out_bps");
    C_CHECK(sj_len(pts) == 3 && sans && sans->kind == SJ_NULL && sj_as_f64(sj_get(sj_at(pts, 0), "up_pct"), &up) && up == 96.7,
            "vigie 24h : sans sortie, débit absent et réception mesurée");
    C_CHECK(sj_as_f64(sj_get(sj_at(pts, 1), "out_bps"), &bps) && bps == 0.0,
            "vigie 24h : compteur de sortie stable, zéro mesuré");
    C_CHECK(sj_as_f64(sj_get(sj_at(pts, 2), "out_bps"), &bps) && bps == 100.0,
            "vigie 24h : ajout d'une sortie, 100 o/s sans pic artificiel");
    sj_free(r);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

/* Deux sorties tout au long de l'essai. Le total augmente même quand un compteur repart. */
static void c_vigie_24h_remplacement(void)
{
    char *d = tmpdir();
    C_CHECK(d != nullptr, "vigie 24h : dossier de l'essai de remplacement");
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    C_CHECK(v != nullptr, "vigie 24h : collecteur pour l'essai de remplacement");
    if (v) {
        const int64_t t0 = 1796000100000LL;
        char label[] = "flux-A";
        st_output_status out[] = {{.kind = "ntrip", .label = label, .name = "sortie-A"},
                                  {.kind = "file", .label = "archives"}};
        st_pipeline_status p = {.id = "base", .outputs = out, .n_outputs = 2};
        for (int k = 0; k <= 150; k++) {
            out[0].bytes_sent += 1000; /* 100 o/s entre les changements */
            if (k == 15) {
                label[5] = 'B'; /* même adresse mémoire, autre destination */
                out[0].bytes_sent += 87000;
            }
            if (k == 45) {
                out[0].name = "sortie-B";
                out[0].bytes_sent += 90000;
            }
            if (k == 75) {
                out[0].bytes_sent -= 3000;
                out[1].bytes_sent += 93000;
            }
            if (k >= 90 && k < 120) {
                out[0].state = k % 2 ? "connecting" : "connected";
                out[0].sessions++;
            }
            if (k >= 120) out[1].kind = k % 2 ? "file" : "rinex";
            st_vigie_sample(v, t0 + k * ST_VIGIE_STEP_MS, nullptr, &p, 1, nullptr);
        }
        sj *r = st_vigie_24h(v, "base", t0 + 5 * ST_VIGIE_BUCKET_MS);
        const sj *pts = sj_get(r, "points");
        double bps = 0;
        C_CHECK(sj_as_f64(sj_get(sj_at(pts, 0), "out_bps"), &bps) && bps == 100.0,
                "vigie 24h : destination remplacée à nombre de sorties constant, aucun pic");
        C_CHECK(sj_as_f64(sj_get(sj_at(pts, 1), "out_bps"), &bps) && bps == 100.0,
                "vigie 24h : nouveau nom de sortie, aucun pic");
        C_CHECK(sj_as_f64(sj_get(sj_at(pts, 2), "out_bps"), &bps) && bps == 100.0,
                "vigie 24h : recul d'un compteur masqué par la progression d'un autre");
        C_CHECK(sj_as_f64(sj_get(sj_at(pts, 3), "out_bps"), &bps) && bps == 100.0,
                "vigie 24h : les changements de session ne changent pas la sortie");
        const sj *sans = sj_get(sj_at(pts, 4), "out_bps");
        C_CHECK(sj_len(pts) == 5 && sans && sans->kind == SJ_NULL,
                "vigie 24h : type différent à chaque relevé, aucun débit comparable");
        sj_free(r);
        st_vigie_free(v);
    }
    rm_rf(d);
    free(d);
}

static void c_vigie_ciel(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    st_cnr a1[] = {{"1C", 40.0}, {"2W", 42.0}}, a2[] = {{"1C", 30.0}};
    st_sat_view sky[] = {
        {.sat = "G01", .sys = "G", .has_az = true, .az = 195.5, .has_el = true, .el = 12.0, .cnr = a1, .n_cnr = 2},
        {.sat = "G02", .sys = "G", .has_az = true, .az = -5.0, .has_el = true, .el = 90.0, .cnr = a2, .n_cnr = 1},
        {.sat = "G03", .sys = "G", .has_el = true, .el = 45.0, .cnr = a2, .n_cnr = 1}, /* sans azimut */
    };
    st_pipeline_status p = {.id = "base", .sky = sky, .n_sky = 3};
    const int64_t D0 = 20800LL * DAY, H = 3600000;
    /* 23:00 → 01:00 : la première heure a 40/42 dans la case (190°, 10°), la seconde 46. */
    for (int64_t t = D0 + 23 * H; t < D0 + 25 * H; t += ST_VIGIE_STEP_MS) {
        a1[1].cnr = t < D0 + 24 * H ? 42.0 : 46.0;
        st_vigie_sample(v, t, nullptr, &p, 1, nullptr);
    }
    C_CHECK(count_lines(d, "ciel.jsonl") == 1, "vigie ciel : résumé du jour écrit à minuit");
    sj *r = st_vigie_skymap(v, "base", 1, 0, D0 + 25 * H - 1);
    const sj *cells = r ? sj_get(sj_at(sj_get(r, "chains"), 0), "cells") : nullptr;
    uint64_t az = 0, el = 0, n = 0;
    double cn = 0;
    C_CHECK(cells && sj_len(cells) == 2 && sj_as_u64(sj_get(sj_at(cells, 0), "az"), &az) && az == 190 &&
                sj_as_u64(sj_get(sj_at(cells, 0), "el"), &el) && el == 10 &&
                sj_as_f64(sj_get(sj_at(cells, 0), "cn0"), &cn) && cn == 46.0 &&
                sj_as_u64(sj_get(sj_at(cells, 0), "n"), &n) && n == 360,
            "vigie ciel : dernière heure, case (190°, 10°), meilleur signal");
    C_CHECK(cells && sj_as_u64(sj_get(sj_at(cells, 1), "az"), &az) && az == 350 &&
                sj_as_u64(sj_get(sj_at(cells, 1), "el"), &el) && el == 80,
            "vigie ciel : azimut négatif ramené, zénith dans la dernière bande");
    sj_free(r);
    r = st_vigie_skymap(v, nullptr, 24, 0, D0 + 25 * H - 1);
    cells = r ? sj_get(sj_at(sj_get(r, "chains"), 0), "cells") : nullptr;
    C_CHECK(cells && sj_as_f64(sj_get(sj_at(cells, 0), "cn0"), &cn) && cn == 44.0, "vigie ciel : 24 heures en mémoire");
    sj_free(r);
    st_vigie_free(v);
    C_CHECK(count_lines(d, "ciel.jsonl") == 2, "vigie ciel : jour en cours écrit à l'arrêt");
    v = st_vigie_new(d);
    r = v ? st_vigie_skymap(v, "base", 0, 2, D0 + 25 * H) : nullptr;
    cells = r ? sj_get(sj_at(sj_get(r, "chains"), 0), "cells") : nullptr;
    C_CHECK(cells && sj_as_f64(sj_get(sj_at(cells, 0), "cn0"), &cn) && cn == 44.0 &&
                sj_as_u64(sj_get(sj_at(cells, 0), "n"), &n) && n == 720,
            "vigie ciel : deux jours relus du fichier");
    sj_free(r);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

static bool patch_txt(st_vigie_settings *s, const char *t, ge_ds *e)
{
    sj *p = sj_parse(t, strlen(t));
    ge_ds_free(e);
    bool ok = p && st_vigie_settings_patch(s, p, e);
    sj_free(p);
    return ok;
}

static bool derived_matches(const sj *root, size_t n)
{
    const sj *ps = sj_get(root, "pipelines");
    bool derived = false;
    return sj_len(ps) == n && !sj_get(sj_at(ps, 0), "derived") && !sj_get(sj_at(ps, 1), "derived") &&
           (n == 2 || (sj_as_bool(sj_get(sj_at(ps, 2), "derived"), &derived) && derived));
}

/* La deuxième chaîne a une entrée propre et reprend la première en secours. Seule la
 * troisième, qui reprend la première dès son entrée principale, est dérivée. */
static void c_vigie_derivee(const st_vigie *v, const char *d)
{
    st_input source = {.kind = ST_IN_FILE, .path = "source.rtcm"};
    st_input avec_secours[] = {{.kind = ST_IN_FILE, .path = "base.rtcm"}, {.kind = ST_IN_CHAIN, .id = "source"}};
    st_pipeline pp[] = {
        {.id = "source", .enabled = true, .inputs = &source, .n_inputs = 1},
        {.id = "base", .enabled = true, .inputs = avec_secours, .n_inputs = 2},
        {.id = "derivee", .enabled = true, .inputs = &avec_secours[1], .n_inputs = 1},
    };
    for (size_t n = 2; n <= 3; n++) {
        st_config cfg = {.pipelines = pp, .n_pipelines = n};
        sj *id = st_vigie_identity(v, &cfg, nullptr, 0, nullptr);
        C_CHECK(derived_matches(id, n), "/api/vigie : derived présent et vrai sur la seule chaîne dérivée");
        sj_free(id);
        st_shared *shared = st_shared_new(&cfg, d, ST_EDITION_STATION, 1796000000000LL);
        sj *status = shared ? st_shared_snapshot(shared, 1796000010000LL) : nullptr;
        C_CHECK(derived_matches(status, n), "/api/status : derived présent et vrai sur la seule chaîne dérivée");
        sj_free(status);
        st_shared_free(shared);
    }
}

/* Code court, libellés des récepteurs et `GET /api/vigie` (identité). */
static void c_vigie_identite(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie_settings s;
    ge_ds e = {0};
    st_vigie_settings_default(&s);
    C_CHECK(!s.code[0] && s.n_labels == 0, "identité : rien par défaut");
    C_CHECK(patch_txt(&s, "{\"code\":\"ab-12\"}", &e) && !strcmp(s.code, "AB-12"), "identité : code mis en capitales");
    const char *bad[] = {"{\"code\":\"ab\"}",          "{\"code\":\"abcdefghij\"}", "{\"code\":\"a b c\"}",
                         "{\"code\":\"é12\"}",         "{\"code\":12}",             "{\"labels\":[]}",
                         "{\"labels\":{\"a\":1}}",     "{\"labels\":{\"a\":\"x\\ny\"}}",
                         "{\"labels\":{\"a\":\"0123456789012345678901234567890123456789X\"}}",
                         "{\"labels\":{\"\":\"x\"}}"};
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
        st_vigie_settings x = s;
        C_CHECK(!patch_txt(&x, bad[k], &e) && e.len > 0 && !strcmp(x.code, "AB-12"), "identité : valeur refusée");
    }
    C_CHECK(patch_txt(&s, "{\"labels\":{\"base\":\"Toit nord\",\"b2\":\"Mât\",\"vide\":\"\"}}", &e) && s.n_labels == 2,
            "identité : libellés (vide retiré)");
    C_CHECK(st_vigie_label(&s, "base") && !strcmp(st_vigie_label(&s, "base"), "Toit nord") &&
                !st_vigie_label(&s, "vide"),
            "identité : libellé lu");
    char big[300] = "{\"labels\":{";
    for (int k = 0; k < ST_VIGIE_LABELS_MAX + 1; k++)
        snprintf(big + strlen(big), sizeof big - strlen(big), "%s\"c%d\":\"x\"", k ? "," : "", k);
    strcat(big, "}}");
    {
        st_vigie_settings x = s;
        C_CHECK(!patch_txt(&x, big, &e) && x.n_labels == 2, "identité : nombre de libellés borné");
    }
    C_CHECK(st_vigie_settings_save(d, &s), "identité : enregistré");
    st_vigie_settings r;
    C_CHECK(st_vigie_settings_load(d, &r, &e) && !strcmp(r.code, "AB-12") && r.n_labels == 2 &&
                !strcmp(st_vigie_label(&r, "b2"), "Mât"),
            "identité : relu");
    C_CHECK(patch_txt(&r, "{\"code\":null,\"labels\":{}}", &e) && !r.code[0] && r.n_labels == 0 &&
                st_vigie_settings_save(d, &r),
            "identité : effacés");

    /* Numéro de série : caractères visibles seulement (le fichier du Pi finit par un NUL). */
    char sp[512];
    snprintf(sp, sizeof sp, "%s/serial", d);
    FILE *f = fopen(sp, "wb");
    if (f) {
        fwrite("10000000abcd1234\n\0", 1, 18, f);
        fclose(f);
    }
    char *ser = st_vigie_read_serial(sp);
    C_CHECK(ser && !strcmp(ser, "10000000abcd1234"), "identité : numéro de série lu");
    free(ser);
    snprintf(sp, sizeof sp, "%s/absent", d);
    C_CHECK(st_vigie_read_serial(sp) == nullptr, "identité : pas de numéro de série");

    /* Identité : code du réglage, sinon premier point de montage ; 4 récepteurs au plus. */
    st_vigie *v = st_vigie_new(d);
    C_CHECK(v != nullptr, "identité : collecteur");
    if (v) {
        c_vigie_derivee(v, d);
        st_output o1[2] = {{.kind = ST_OUT_FILE}, {.kind = ST_OUT_NTRIP, .mountpoint = "MONT1"}};
        st_pipeline pp[2] = {{.id = "base", .outputs = o1, .n_outputs = 2}, {.id = "b2"}};
        st_config cfg = {.pipelines = pp, .n_pipelines = 1};
        sj *id = st_vigie_identity(v, &cfg, nullptr, 0, nullptr);
        const char *c = nullptr;
        size_t n;
        C_CHECK(id && sj_as_str(sj_get(id, "code"), &c, &n) && !strcmp(c, "MONT1") &&
                    sj_as_str(sj_get(id, "code_source"), &c, &n) && !strcmp(c, "point_de_montage"),
                "identité : code tiré du point de montage");
        const sj *h = id ? sj_get(id, "host") : nullptr;
        C_CHECK(h && sj_is_null(sj_get(h, "serial")), "identité : série nulle");
        uint64_t u = 0;
        C_CHECK(id && sj_as_u64(sj_get(id, "max_receivers"), &u) && u == 4 && sj_as_u64(sj_get(id, "receivers"), &u) &&
                    u == 1,
                "identité : 1 récepteur sur 4");
        sj_free(id);
        ge_ds_free(&e);
        sj *pt = sj_parse("{\"code\":\"lyon1\",\"labels\":{\"b2\":\"Secours\"}}",
                          strlen("{\"code\":\"lyon1\",\"labels\":{\"b2\":\"Secours\"}}"));
        C_CHECK(st_vigie_apply(v, pt, 1796000000000LL, &e), "identité : réglage appliqué");
        sj_free(pt);
        cfg.n_pipelines = 2;
        st_pipeline_status pst[2] = {{.id = "b2"}, {.id = "base"}};
        pst[0].announced = (st_rcv_announced){.has = true, .at_ms = 1796000000000LL, .receiver = "SEPT MOSAIC-X5",
                                              .firmware = "4.14.4"};
        id = st_vigie_identity(v, &cfg, pst, 2, "SN1");
        const sj *ps = id ? sj_get(id, "pipelines") : nullptr;
        C_CHECK(ps && ps->kind == SJ_ARR && ps->a.n == 2 && sj_as_str(sj_get(id, "code"), &c, &n) &&
                    !strcmp(c, "LYON1") && sj_as_u64(sj_get(id, "receivers"), &u) && u == 2,
                "identité : 2 récepteurs sur 4, code du réglage");
        if (ps && ps->kind == SJ_ARR && ps->a.n == 2) {
            C_CHECK(sj_as_str(sj_get(ps->a.v[1], "label"), &c, &n) && !strcmp(c, "Secours") &&
                        sj_is_null(sj_get(ps->a.v[1], "mountpoint")) && sj_is_null(sj_get(ps->a.v[0], "label")),
                    "identité : libellés par chaîne");
            const sj *rv = sj_get(ps->a.v[1], "receiver");
            C_CHECK(sj_as_str(sj_get(rv, "model"), &c, &n) && !strcmp(c, "SEPT MOSAIC-X5") &&
                        sj_as_str(sj_get(rv, "firmware"), &c, &n) && !strcmp(c, "4.14.4") &&
                        sj_is_null(sj_get(rv, "serial")) && sj_is_null(sj_get(ps->a.v[0], "receiver")),
                    "identité : modèle et micrologiciel annoncés");
        }
        C_CHECK(id && sj_as_str(sj_get(sj_get(id, "host"), "serial"), &c, &n) && !strcmp(c, "SN1"),
                "identité : numéro de série rendu");
        sj_free(id);
        st_vigie_free(v);
    }
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

/* Envois RINEX : lecture de push.jsonl. */
static void put_text(const char *d, const char *rel, const char *s)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", d, rel);
    FILE *f = fopen(p, "w");
    if (f) fputs(s, f);
    if (f) fclose(f);
}

static void c_vigie_envois(void)
{
    static const char J[] = "coupée\",\"ok\":true}\n"
                            "{\"at_utc\":\"2026-12-13T10:02:00Z\",\"file\":\"A.crx.gz\",\"to\":\"ferme:x\",\"ok\":true,\"error\":null}\n"
                            "pas du JSON\n"
                            "{\"at_utc\":\"2026-12-13T10:05:00Z\",\"file\":\"B.crx.gz\",\"to\":\"ferme:x\",\"ok\":false,"
                            "\"error\":\"quota dépassé\"}\n"
                            "{\"ok\":\"oui\"}\n"
                            "{\"at_utc\":\"2026-12-13T11:02:00Z\",\"file\":\"C.crx.gz\",\"to\":\"ferme:x\",\"ok\":true,\"error\":null}";
    sj *r = st_vigie_push_parse(J, strlen(J), true, 2);
    uint64_t u = 0;
    const char *c;
    size_t n;
    C_CHECK(r && sj_as_u64(sj_get(r, "sent"), &u) && u == 2 && sj_as_u64(sj_get(r, "failed"), &u) && u == 1 &&
                sj_as_u64(sj_get(r, "unreadable_lines"), &u) && u == 2,
            "envois : comptes (ligne coupée ignorée, lignes illisibles comptées)");
    C_CHECK(r && sj_as_str(sj_get(r, "last_ok_utc"), &c, &n) && !strcmp(c, "2026-12-13T11:02:00Z"),
            "envois : dernier envoi réussi");
    const sj *lf = r ? sj_get(r, "last_failure") : nullptr;
    C_CHECK(sj_as_str(sj_get(lf, "error"), &c, &n) && !strcmp(c, "quota dépassé") &&
                sj_as_str(sj_get(lf, "file"), &c, &n) && !strcmp(c, "B.crx.gz"),
            "envois : dernier échec");
    const sj *rc = r ? sj_get(r, "recent") : nullptr;
    C_CHECK(rc && rc->kind == SJ_ARR && rc->a.n == 2 && sj_as_str(sj_get(rc->a.v[0], "file"), &c, &n) &&
                !strcmp(c, "C.crx.gz") && sj_as_str(sj_get(rc->a.v[1], "state"), &c, &n) && !strcmp(c, "failed"),
            "envois : les plus récents d'abord, bornés");
    sj_free(r);
    r = st_vigie_push_parse("", 0, false, 0);
    C_CHECK(r && sj_is_null(sj_get(r, "last_ok_utc")) && sj_is_null(sj_get(r, "last_failure")), "envois : journal vide");
    sj_free(r);

    char *d = tmpdir();
    if (!d) return;
    char p[512];
    snprintf(p, sizeof p, "%s/rx", d);
    mkdir(p, 0755);
    st_output o[2] = {{.kind = ST_OUT_RINEX, .dir = "rx", .push = "ferme"}, {.kind = ST_OUT_RINEX, .dir = "/nulle/part"}};
    st_pipeline pp[1] = {{.id = "base", .outputs = o, .n_outputs = 2}};
    st_config cfg = {.pipelines = pp, .n_pipelines = 1};
    r = st_vigie_push_report(&cfg, d, 10);
    const sj *os = r ? sj_get(r, "outputs") : nullptr;
    C_CHECK(os && os->kind == SJ_ARR && os->a.n == 2 && sj_as_str(sj_get(os->a.v[0], "journal"), &c, &n) &&
                !strcmp(c, "absent") && sj_is_null(sj_get(os->a.v[0], "report")),
            "envois : pas encore de journal");
    sj_free(r);
    snprintf(p, sizeof p, "%s/rx/push.jsonl", d);
    FILE *f = fopen(p, "w");
    if (f) {
        fputs(J + 20, f);
        fclose(f);
    }
    r = st_vigie_push_report(&cfg, d, 10);
    os = r ? sj_get(r, "outputs") : nullptr;
    C_CHECK(os && os->a.n == 2 && sj_as_str(sj_get(os->a.v[0], "journal"), &c, &n) && !strcmp(c, "ok") &&
                sj_as_u64(sj_get(sj_get(os->a.v[0], "report"), "sent"), &u) && u == 2 &&
                sj_as_str(sj_get(os->a.v[0], "push"), &c, &n) && !strcmp(c, "ferme"),
            "envois : journal lu");
    sj_free(r);
    /* Journal qui vient de tourner : la fin du précédent (push.jsonl.1) est lue aussi, dans l'ordre. */
    put_text(d, "rx/push.jsonl.1", "{\"at_utc\":\"2026-12-12T09:00:00Z\",\"file\":\"Z.crx.gz\",\"to\":\"ferme:x\","
                                   "\"ok\":true,\"error\":null}\n");
    r = st_vigie_push_report(&cfg, d, 10);
    os = r ? sj_get(r, "outputs") : nullptr;
    rc = os ? sj_get(sj_get(sj_at(os, 0), "report"), "recent") : nullptr;
    C_CHECK(rc && sj_len(rc) == 4 && sj_as_str(sj_get(sj_at(rc, 3), "file"), &c, &n) && !strcmp(c, "Z.crx.gz") &&
                sj_as_str(sj_get(sj_at(rc, 0), "file"), &c, &n) && !strcmp(c, "C.crx.gz"),
            "envois : journal précédent lu avant le journal en cours");
    sj_free(r);
    /* Un lien à la place du journal est refusé. */
    char q[512];
    snprintf(q, sizeof q, "%s/autre", d);
    rename(p, q);
    C_CHECK(symlink(q, p) == 0, "envois : lien posé");
    r = st_vigie_push_report(&cfg, d, 10);
    os = r ? sj_get(r, "outputs") : nullptr;
    C_CHECK(os && os->a.n == 2 && sj_as_str(sj_get(os->a.v[0], "journal"), &c, &n) && !strcmp(c, "unreadable"),
            "envois : lien refusé");
    sj_free(r);
    rm_rf(d);
    free(d);
}

/* Sauvegardes : lecture de backups.jsonl. */
static void c_vigie_sauvegardes(void)
{
    static const char J[] =
        "{\"at_utc\":\"2026-12-12T03:00:00Z\",\"ok\":true,\"file\":\"a.tar.gz.age\",\"size\":10,\"files\":2,\"skipped\":0,"
        "\"local\":true,\"remote\":false,\"error\":null,\"next_utc\":\"x\",\"secret\":\"jamais\"}\n"
        "{\"ok\":true}\n"
        "{\"at_utc\":\"2026-12-13T03:00:00Z\",\"ok\":false,\"file\":null,\"size\":0,\"files\":0,\"skipped\":0,"
        "\"local\":false,\"remote\":false,\"error\":\"dépôt injoignable\",\"next_utc\":null}\n";
    sj *r = st_vigie_backup_parse(J, strlen(J), false, 10);
    uint64_t u = 0;
    const char *c;
    size_t n;
    const sj *l = r ? sj_get(r, "backups") : nullptr;
    C_CHECK(r && sj_as_u64(sj_get(r, "ok"), &u) && u == 1 && sj_as_u64(sj_get(r, "failed"), &u) && u == 1 &&
                sj_as_u64(sj_get(r, "unreadable_lines"), &u) && u == 1,
            "sauvegardes : comptes");
    C_CHECK(l && l->kind == SJ_ARR && l->a.n == 2 && sj_as_str(sj_get(l->a.v[0], "error"), &c, &n) &&
                !strcmp(c, "dépôt injoignable") && !sj_get(l->a.v[1], "secret") && !sj_get(l->a.v[1], "next_utc"),
            "sauvegardes : plus récente d'abord, champs connus seulement");
    sj_free(r);
    r = st_vigie_backup_parse(J, strlen(J), false, 1);
    l = r ? sj_get(r, "backups") : nullptr;
    C_CHECK(l && l->a.n == 1, "sauvegardes : liste bornée");
    sj_free(r);

    char *d = tmpdir();
    if (!d) return;
    st_config cfg = {0};
    r = st_vigie_backup_report(&cfg, d, false, 10);
    C_CHECK(r && sj_get(r, "configured") && !sj_get(r, "configured")->b && sj_as_str(sj_get(r, "journal"), &c, &n) &&
                !strcmp(c, "absent"),
            "sauvegardes : non réglée, pas de journal");
    sj_free(r);
    char p[512];
    snprintf(p, sizeof p, "%s/backups.jsonl", d);
    FILE *f = fopen(p, "w");
    if (f) {
        fputs(J, f);
        fclose(f);
    }
    cfg.has_backup = true;
    cfg.backup = (st_backup_config){.every_h = 24, .keep = 7, .remote = "ferme"};
    r = st_vigie_backup_report(&cfg, d, true, 10);
    C_CHECK(r && sj_as_u64(sj_get(r, "keep"), &u) && u == 7 && sj_get(r, "running")->b && sj_get(r, "remote")->b &&
                !sj_get(r, "local")->b && sj_as_u64(sj_get(sj_get(r, "report"), "ok"), &u) && u == 1,
            "sauvegardes : réglage et journal lus");
    sj_free(r);
    rm_rf(d);
    free(d);
}

static void put_file(const char *d, const char *rel, size_t n)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", d, rel);
    FILE *f = fopen(p, "w");
    for (size_t k = 0; f && k < n; k++) fputc('x', f);
    if (f) fclose(f);
}

static void c_campagne(void)
{
    char *d = tmpdir();
    C_CHECK(d != nullptr, "campagne : dossier temporaire");
    if (!d) return;
    char table[512], journal[512], p[512];
    snprintf(table, sizeof table, "%s/montages", d);
    snprintf(journal, sizeof journal, "%s/%s", d, ST_VIGIE_JOURNAUX[0]);
    st_output sorties[] = {{.kind = ST_OUT_FILE, .enabled = true, .dir = "brut"},
                            {.kind = ST_OUT_RINEX, .enabled = true, .dir = "rinex", .push = "depot:essai"}};
    st_pipeline pp = {.id = "base", .enabled = true, .outputs = sorties, .n_outputs = 2};
    st_config cfg = {.pipelines = &pp, .n_pipelines = 1};
    for (size_t i = 0; i < 2; i++) {
        snprintf(p, sizeof p, "%s/%s", d, sorties[i].dir);
        C_CHECK(mkdir(p, 0700) == 0, "campagne : dossier de sortie");
    }
    st_place_opts opt = {.montages = table, .reserve = 123456};
    st_place *place = st_place_new(&cfg, d, &opt);
    const int64_t now = 1797163200000LL; /* 13 décembre 2026 à midi UTC */
    sj *r = st_records_list(&cfg, d);
    const sj *s = sj_get(r, "recordings");
    C_CHECK(place && sj_len(s) == 2 && !sj_get(r, "campaign") && !sj_get(sj_at(s, 0), "storage"),
            "campagne : liste ordinaire inchangée");
    C_CHECK(st_vigie_campagne(r, place, d, now) && sj_is_null(sj_get(sj_at(s, 0), "storage")) &&
                sj_is_null(sj_get(sj_get(r, "campaign"), "logs")), "campagne : table absente, historique inconnu");
    FILE *f = fopen(table, "w");
    if (f) {
        fputs("/dev/test / ext4 rw 0 0\n", f);
        fclose(f);
    }
    const char ligne[] = "{\"at_utc\":\"2026-12-12T11:00:00Z\"}\n";
    f = fopen(journal, "w");
    if (f) {
        fputs(ligne, f);
        fputs("{\"at_utc\":\"2026-12-13T10:00:00Z\"}\n", f);
        fclose(f);
    }
    if (place) st_place_engager(place, "base", 1, 150);
    C_CHECK(st_vigie_campagne(r, place, d, now), "campagne : nouvel instantané");
    const sj *a = sj_get(sj_at(s, 0), "storage"), *b = sj_get(sj_at(s, 1), "storage");
    const sj *c = sj_get(r, "campaign"), *logs = sj_get(c, "logs");
    uint64_t n;
    bool oui;
    C_CHECK(sj_as_u64(sj_get(a, "volume"), &n) && sj_eq(sj_get(a, "volume"), sj_get(b, "volume")) &&
                sj_eq(sj_get(a, "volume"), sj_get(sj_get(c, "storage"), "volume")),
            "campagne : RTCM, RINEX et journaux sur le même volume");
    C_CHECK(sj_as_u64(sj_get(a, "reserve"), &n) && n == 123456 && sj_as_bool(sj_get(a, "active"), &oui) && oui &&
                sj_as_u64(sj_get(b, "committed"), &n) && n == 150 && sj_as_bool(sj_get(b, "push"), &oui) && oui,
            "campagne : réserve, enregistrement actif, engagement et dépôt");
    C_CHECK(sj_as_u64(sj_get(logs, "bytes"), &n) && n == strlen(ligne) && sj_as_u64(sj_get(logs, "days"), &n) && n == 1,
            "campagne : octets de la veille, jour courant exclu");
    sj_free(r);
    for (size_t i = 1; i < 3; i++) {
        snprintf(p, sizeof p, "%s/%s", d, ST_VIGIE_JOURNAUX[i]);
        f = fopen(p, "w");
        if (f) {
            fputs(ligne, f);
            fclose(f);
        }
    }
    /* Plus d'entrées à la racine que la liste ordinaire ne peut en parcourir. */
    size_t k = 0;
    for (; k < ST_LIST_ENTRIES + 9; k++) {
        time_t t = (time_t)(now / 1000 - (int64_t)k * 86400);
        struct tm utc;
        char jour[9];
        if (!gmtime_r(&t, &utc) || !strftime(jour, sizeof jour, "%Y%m%d", &utc)) break;
        snprintf(p, sizeof p, "%s/brut/%s", d, jour);
        if (mkdir(p, 0700) != 0) break;
    }
    r = st_records_list(&cfg, d);
    C_CHECK(k == ST_LIST_ENTRIES + 9 && sj_as_bool(sj_get(r, "partial"), &oui) && oui,
            "campagne : liste ordinaire plafonnée");
    sj_free(r);
    r = st_records_campagne(&cfg, d, now);
    const sj *jours = sj_get(sj_at(sj_get(r, "recordings"), 0), "days");
    C_CHECK(sj_as_bool(sj_get(r, "partial"), &oui) && !oui && sj_len(jours) == 8,
            "campagne : sept jours terminés et aujourd'hui malgré les archives anciennes");
    C_CHECK(st_vigie_campagne(r, place, d, now), "campagne : trois journaux créés");
    logs = sj_get(sj_get(r, "campaign"), "logs");
    C_CHECK(sj_as_u64(sj_get(logs, "available"), &n) && n == 3 && sj_as_u64(sj_get(logs, "total"), &n) && n == 5 &&
                sj_as_u64(sj_get(logs, "bytes"), &n) && n == 3 * strlen(ligne),
            "campagne : signaler les journaux absents et compter les octets effectivement observés");
    put_file(d, ST_VIGIE_JOURNAUX[3], 10);
    C_CHECK(st_vigie_campagne(r, place, d, now) && sj_is_null(sj_get(sj_get(r, "campaign"), "logs")),
            "campagne : un journal présent mais illisible invalide la mesure");
    sj_free(r);
    st_place_free(place);
    rm_rf(d);
    free(d);
}

/* Faire de la place : dossiers de jour plus vieux que N jours, jamais le jour en cours. */
static void c_vigie_purge(void)
{
    char *d = tmpdir();
    if (!d) return;
    const char *dirs[] = {"rx", "rx/20200101", "rx/20261211", "rx/20261212", "rx/20261213", "rx/autre", "ailleurs"};
    char p[512], q[512];
    for (size_t k = 0; k < sizeof dirs / sizeof dirs[0]; k++) {
        snprintf(p, sizeof p, "%s/%s", d, dirs[k]);
        mkdir(p, 0755);
    }
    put_file(d, "rx/20200101/a.rnx", 100);
    put_file(d, "rx/20261211/b.rnx", 10);
    put_file(d, "rx/20261212/c.rnx", 1);
    put_file(d, "rx/20261213/d.rnx", 1000);
    put_file(d, "ailleurs/garde.rnx", 5);
    snprintf(p, sizeof p, "%s/ailleurs", d);
    snprintf(q, sizeof q, "%s/rx/20190101", d);
    C_CHECK(symlink(p, q) == 0, "purge : lien posé");
    st_output o[1] = {{.kind = ST_OUT_RINEX, .dir = "rx"}};
    st_pipeline pp[1] = {{.id = "base", .outputs = o, .n_outputs = 1}};
    st_config cfg = {.pipelines = pp, .n_pipelines = 1};
    const int64_t now = 1797163200000LL; /* 2026-12-13 12:00 UTC */
    uint64_t fr = 0;
    ge_ds e = {0};
    C_CHECK(st_vigie_records_purge(&cfg, d, 0, now, &fr, &e) == nullptr && e.len > 0, "purge : 0 jour refusé");
    ge_ds_free(&e);
    sj *r = st_vigie_records_purge(&cfg, d, 2, now, &fr, &e);
    const char *c;
    size_t n;
    C_CHECK(r && fr == 110 && sj_len(sj_get(r, "deleted")) == 2 && sj_as_str(sj_get(r, "before_day"), &c, &n) &&
                !strcmp(c, "20261212"),
            "purge : plus vieux que 2 jours");
    sj_free(r);
    C_CHECK(!exists(d, "rx/20200101") && !exists(d, "rx/20261211") && exists(d, "rx/20261212") && exists(d, "rx/20261213") &&
                exists(d, "rx/20190101") && exists(d, "ailleurs/garde.rnx") && exists(d, "rx/autre"),
            "purge : jours récents, lien et autres dossiers gardés");
    r = st_vigie_records_purge(&cfg, d, 1, now, &fr, &e);
    C_CHECK(r && fr == 1 && exists(d, "rx/20261213/d.rnx") && !exists(d, "rx/20261212"), "purge : jamais le jour en cours");
    sj_free(r);
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

/* Journal des accès à la page : désactivé par défaut, une ligne par adresse et par heure, 30 jours,
 * effacé à la désactivation. */
static void c_vigie_acces(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    C_CHECK(v != nullptr, "accès : collecteur");
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    const int64_t h0 = 1797163200000LL; /* 2026-12-13 12:00 UTC */
    C_CHECK(!st_vigie_get_settings(v)->journal_acces, "accès : désactivé par défaut");
    st_vigie_access_note(v, "192.0.2.1", false, false, h0);
    st_vigie_sample(v, h0 + 3600000, nullptr, nullptr, 0, nullptr);
    sj *r = st_vigie_access(v, 30, h0 + 3600000);
    C_CHECK(r && sj_len(sj_get(r, "entries")) == 0 && !exists(d, "historiques/acces.jsonl"),
            "accès : rien de gardé tant que c'est désactivé");
    sj_free(r);
    ge_ds e = {0};
    sj *pt = sj_parse("{\"journal_acces\":true}", strlen("{\"journal_acces\":true}"));
    C_CHECK(st_vigie_apply(v, pt, h0, &e), "accès : activé");
    sj_free(pt);
    st_vigie_access_note(v, "192.0.2.1", false, false, h0 + 1000);
    st_vigie_access_note(v, "192.0.2.1", true, false, h0 + 2000);
    st_vigie_access_note(v, "2001:db8::7", false, true, h0 + 3000);
    st_vigie_sample(v, h0 + 600000, nullptr, nullptr, 0, nullptr);
    C_CHECK(count_lines(d, "acces.jsonl") == 0, "accès : heure en cours gardée en mémoire");
    r = st_vigie_access(v, 30, h0 + 600000);
    C_CHECK(r && sj_len(sj_get(r, "entries")) == 2, "accès : lu depuis la mémoire");
    sj_free(r);
    st_vigie_access_note(v, "192.0.2.1", false, false, h0 + 3600000 + 5);
    st_vigie_sample(v, h0 + 3600000 + 10000, nullptr, nullptr, 0, nullptr);
    C_CHECK(count_lines(d, "acces.jsonl") == 2, "accès : une ligne par adresse pour l'heure finie");
    r = st_vigie_access(v, 30, h0 + 3600000 + 10000);
    const sj *en = r ? sj_get(r, "entries") : nullptr;
    uint64_t u = 0;
    C_CHECK(sj_len(en) == 3 && sj_as_u64(sj_get(sj_at(en, 0), "requests"), &u) && u == 2 &&
                sj_get(sj_at(en, 0), "session")->b,
            "accès : requêtes comptées, connexion notée");
    sj_free(r);
    /* 30 jours : une ligne de 31 jours ôtée au changement de jour. */
    char line[160];
    snprintf(line, sizeof line, "{\"t\":%lld,\"ip\":\"198.51.100.9\",\"requests\":1}\n",
             (long long)(h0 - 31LL * 86400000LL));
    C_CHECK(st_histo_append(d, "acces.jsonl", line, strlen(line), ST_HISTO_MAX_BYTES), "accès : ligne ancienne posée");
    st_vigie_sample(v, h0 + 86400000LL, nullptr, nullptr, 0, nullptr);
    C_CHECK(count_lines(d, "acces.jsonl") == 3, "accès : purge à 30 jours");
    pt = sj_parse("{\"journal_acces\":false}", strlen("{\"journal_acces\":false}"));
    ge_ds_free(&e);
    C_CHECK(st_vigie_apply(v, pt, h0 + 86400000LL, &e), "accès : désactivé");
    sj_free(pt);
    C_CHECK(!exists(d, "historiques/acces.jsonl"), "accès : effacé à la désactivation");
    r = st_vigie_access(v, 30, h0 + 86400000LL);
    C_CHECK(r && sj_len(sj_get(r, "entries")) == 0, "accès : plus rien à lire");
    sj_free(r);
    ge_ds_free(&e);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

/* Chaque réglage n'efface que ses propres données (décision du propriétaire du 13/12/2026). */
static void c_vigie_effacements_separes(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    const int64_t t = 1797163200000LL;
    ge_ds e = {0};
    const char *on = "{\"journal_acces\":true}";
    sj *pt = sj_parse(on, strlen(on));
    C_CHECK(st_vigie_apply(v, pt, t, &e), "effacements : journal des accès activé");
    sj_free(pt);
    static const char L[] = "{\"t\":1797163200000,\"x\":1}\n";
    /* 1. Désactiver historiques garde le journal des accès. */
    C_CHECK(st_histo_append(d, "ecart-position.jsonl", L, strlen(L), ST_HISTO_MAX_BYTES) &&
                st_histo_append(d, "acces.jsonl", L, strlen(L), ST_HISTO_MAX_BYTES),
            "effacements : fichiers posés");
    pt = sj_parse("{\"historiques\":false}", strlen("{\"historiques\":false}"));
    ge_ds_free(&e);
    C_CHECK(st_vigie_apply(v, pt, t, &e), "effacements : historiques désactivés");
    sj_free(pt);
    C_CHECK(!exists(d, "historiques/ecart-position.jsonl") && count_lines(d, "acces.jsonl") == 1,
            "effacements : historiques effacés, journal des accès gardé");
    st_vigie_access_note(v, "192.0.2.5", false, false, t + 1000);
    st_vigie_sample(v, t + 3600000 + 1000, nullptr, nullptr, 0, nullptr);
    C_CHECK(count_lines(d, "acces.jsonl") == 2, "effacements : journal des accès continue sans historiques");
    /* 2. Désactiver journal_acces garde les historiques. */
    pt = sj_parse("{\"historiques\":true}", strlen("{\"historiques\":true}"));
    ge_ds_free(&e);
    C_CHECK(st_vigie_apply(v, pt, t, &e), "effacements : historiques réactivés");
    sj_free(pt);
    C_CHECK(st_histo_append(d, "ecart-position.jsonl", L, strlen(L), ST_HISTO_MAX_BYTES), "effacements : historique posé");
    pt = sj_parse("{\"journal_acces\":false}", strlen("{\"journal_acces\":false}"));
    ge_ds_free(&e);
    C_CHECK(st_vigie_apply(v, pt, t, &e), "effacements : journal des accès désactivé");
    sj_free(pt);
    C_CHECK(!exists(d, "historiques/acces.jsonl") && count_lines(d, "ecart-position.jsonl") == 1,
            "effacements : journal des accès effacé, historiques gardés");
    /* 3. Sans journal des accès, désactiver historiques supprime tout le dossier. */
    pt = sj_parse("{\"historiques\":false}", strlen("{\"historiques\":false}"));
    ge_ds_free(&e);
    C_CHECK(st_vigie_apply(v, pt, t, &e) && !exists(d, "historiques"), "effacements : dossier supprimé quand il est vide");
    sj_free(pt);
    ge_ds_free(&e);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

/* Faire de la place avec une sortie RINEX envoyée vers un dépôt : un jour dont un fichier attend
 * son envoi (ou a échoué) est gardé et signalé ; un jour tout envoyé est supprimé. */
/* « Supprimer » : jour en cours et fichier RTCM de l'heure en cours refusés, le reste permis. */
static void c_records_en_cours(void)
{
    const int64_t s = 1797163200; /* 2026-12-13 12:00:00 UTC */
    C_CHECK(st_records_in_progress("20261213", s) && st_records_in_progress("20261213", s + 43199) &&
                !st_records_in_progress("20261213", s + 43200) && !st_records_in_progress("20261212", s),
            "suppression : le jour UTC en cours est protégé, pas la veille");
    C_CHECK(st_records_in_progress("20261213/12.rtcm3", s) && !st_records_in_progress("20261213/11.rtcm3", s) &&
                !st_records_in_progress("20261212/12.rtcm3", s) && !st_records_in_progress("20261213/A_MO.rnx", s),
            "suppression : le fichier RTCM de l'heure en cours est protégé, pas les fichiers finis");
    C_CHECK(st_records_in_progress("20261213/12-2.rtcm3", s) && st_records_in_progress("20261213/12-13.rtcm3", s) &&
                !st_records_in_progress("20261213/11-2.rtcm3", s) && !st_records_in_progress("20261213/12-.rtcm3", s) &&
                !st_records_in_progress("20261213/12-2.rtcm3x", s),
            "suppression : la suite de l'heure en cours (HH-2) est protégée aussi");
}

static void c_vigie_purge_envois(void)
{
    char *d = tmpdir();
    if (!d) return;
    const char *dirs[] = {"rx", "rx/20261210", "rx/20261211", "rx/20261212"};
    char p[512];
    for (size_t k = 0; k < sizeof dirs / sizeof dirs[0]; k++) {
        snprintf(p, sizeof p, "%s/%s", d, dirs[k]);
        mkdir(p, 0755);
    }
    put_file(d, "rx/20261210/A_MO.crx.gz", 10);
    put_file(d, "rx/20261210/.A.tmp", 1);
    put_file(d, "rx/20261211/B_MO.crx.gz", 20);
    put_file(d, "rx/20261212/C_MO.crx.gz", 30);
    st_output o[1] = {{.kind = ST_OUT_RINEX, .dir = "rx", .push = "ferme"}};
    st_pipeline pp[1] = {{.id = "base", .outputs = o, .n_outputs = 1}};
    st_config cfg = {.pipelines = pp, .n_pipelines = 1};
    const int64_t now = 1797163200000LL; /* 2026-12-13 12:00 UTC */
    uint64_t fr = 0;
    ge_ds e = {0};
    /* Sans journal des envois : rien n'est envoyé, rien n'est supprimé. */
    sj *r = st_vigie_records_purge(&cfg, d, 1, now, &fr, &e);
    C_CHECK(r && fr == 0 && sj_len(sj_get(r, "deleted")) == 0 && sj_len(sj_get(r, "kept")) == 3 &&
                exists(d, "rx/20261210/A_MO.crx.gz"),
            "purge : sans journal des envois, rien n'est supprimé");
    sj_free(r);
    /* A envoyé ; B en échec ; C jamais tenté. */
    static const char J[] = "{\"at_utc\":\"x\",\"file\":\"A_MO.crx.gz\",\"to\":\"ferme:a\",\"ok\":true,\"error\":null}\n"
                            "{\"at_utc\":\"x\",\"file\":\"B_MO.crx.gz\",\"to\":\"ferme:b\",\"ok\":false,\"error\":\"quota\"}\n";
    snprintf(p, sizeof p, "%s/rx/push.jsonl", d);
    FILE *f = fopen(p, "w");
    if (f) {
        fputs(J, f);
        fclose(f);
    }
    r = st_vigie_records_purge(&cfg, d, 1, now, &fr, &e);
    const sj *kept = r ? sj_get(r, "kept") : nullptr;
    const char *c;
    size_t n;
    C_CHECK(r && fr == 11 && sj_len(sj_get(r, "deleted")) == 1 && !exists(d, "rx/20261210"), "purge : jour tout envoyé supprimé");
    C_CHECK(sj_len(kept) == 2 && exists(d, "rx/20261211/B_MO.crx.gz") && exists(d, "rx/20261212/C_MO.crx.gz") &&
                sj_as_str(sj_get(sj_at(kept, 0), "reason"), &c, &n) && !strcmp(c, "push_pending") &&
                sj_len(sj_get(sj_at(kept, 0), "unsent")) == 1,
            "purge : envoi en échec ou en attente, jour gardé et signalé");
    sj_free(r);
    /* Envoi noté dans le journal précédent (il a tourné depuis) : le jour est bien envoyé. */
    put_file(d, "rx/20261211/D_MO.crx.gz", 5);
    snprintf(p, sizeof p, "%s/rx/20261211/B_MO.crx.gz", d);
    C_CHECK(unlink(p) == 0, "purge : fichier B retiré");
    put_text(d, "rx/push.jsonl.1", "{\"at_utc\":\"x\",\"file\":\"D_MO.crx.gz\",\"to\":\"ferme:d\","
                                   "\"ok\":true,\"error\":null}\n");
    r = st_vigie_records_purge(&cfg, d, 1, now, &fr, &e);
    C_CHECK(r && fr == 5 && !exists(d, "rx/20261211") && exists(d, "rx/20261212"),
            "purge : envoi noté dans push.jsonl.1 reconnu");
    sj_free(r);
    mkdir(strcat(strcpy(p, d), "/rx/20261211"), 0755);
    put_file(d, "rx/20261211/B_MO.crx.gz", 20);
    snprintf(p, sizeof p, "%s/rx/push.jsonl", d);
    /* Jour tout envoyé : des mesures sans heure sûre n'attendent aucun envoi, il part. */
    char j9[512];
    snprintf(j9, sizeof j9, "%s/rx/20261209", d);
    mkdir(j9, 0755);
    put_file(d, "rx/20261209/A_MO.crx.gz", 10);
    put_file(d, "rx/20261209/heure-inconnue-abc.rtcm3", 7);
    r = st_vigie_records_purge(&cfg, d, 1, now, &fr, &e);
    C_CHECK(r && fr == 17 && !exists(d, "rx/20261209") && sj_len(sj_get(r, "kept")) == 2,
            "purge : mesures sans heure sûre, jamais envoyées, ne retiennent pas le jour");
    sj_free(r);
    /* Tampon jamais publié, à côté d'un fichier envoyé : jour gardé, tampon nommé ; vide, il ne compte pas. */
    mkdir(j9, 0755);
    put_file(d, "rx/20261209/A_MO.crx.gz", 10);
    put_file(d, "rx/20261209/.spool-1796778000-2.rtcm", 1000);
    r = st_vigie_records_purge(&cfg, d, 1, now, &fr, &e);
    kept = nullptr;
    for (size_t k = 0; r && k < sj_len(sj_get(r, "kept")); k++) {
        const sj *x = sj_at(sj_get(r, "kept"), k);
        if (sj_as_str(sj_get(x, "day"), &c, &n) && n == 8 && !memcmp(c, "20261209", 8)) kept = sj_get(x, "unsent");
    }
    C_CHECK(r && fr == 0 && sj_len(kept) == 1 && sj_as_str(sj_at(kept, 0), &c, &n) &&
                n == strlen(".spool-1796778000-2.rtcm") && !memcmp(c, ".spool-1796778000-2.rtcm", n) &&
                exists(d, "rx/20261209/.spool-1796778000-2.rtcm"),
            "purge : tampon jamais publié, jour gardé et tampon nommé");
    sj_free(r);
    put_file(d, "rx/20261209/.spool-1796778000-2.rtcm", 0);
    r = st_vigie_records_purge(&cfg, d, 1, now, &fr, &e);
    C_CHECK(r && fr == 10 && !exists(d, "rx/20261209"), "purge : tampon vide, le jour part");
    sj_free(r);
    /* Journal illisible (lien) : rien n'est supprimé. */
    char q[512];
    snprintf(q, sizeof q, "%s/autre.jsonl", d);
    rename(p, q);
    C_CHECK(symlink(q, p) == 0, "purge : lien posé à la place du journal");
    r = st_vigie_records_purge(&cfg, d, 1, now, &fr, &e);
    kept = r ? sj_get(r, "kept") : nullptr;
    C_CHECK(r && fr == 0 && sj_len(kept) == 2 && sj_as_str(sj_get(sj_at(kept, 0), "reason"), &c, &n) &&
                !strcmp(c, "push_journal_unreadable"),
            "purge : journal des envois illisible, rien n'est supprimé");
    sj_free(r);
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

#include "../src/st_profiles.h"

static void c_profiles(void)
{
    const char *json = "{\"pipeline\":[{\"output\":[{\"kind\":\"file\"},{\"kind\":\"ntrip\","
                       "\"host\":\"adresse-masquee\",\"msm\":\"msm4_1hz\",\"rover_check\":true},"
                       "{\"kind\":\"ntrip_caster\"}]}]}";
    sj *cfg = sj_parse(json, strlen(json));
    ge_ds d = {0};
    profile_cards(&d, cfg);
    C_CHECK(d.s && strstr(d.s, "sortie 2") && !strstr(d.s, "sortie 1") && !strstr(d.s, "adresse-masquee"),
            "profils : rangs réels, aucune adresse");
    C_CHECK(d.s && strstr(d.s, "MSM4 à 1 Hz au plus · valeur active") && strstr(d.s, "rover_check = false"),
            "profils : envoi déjà configuré");
    C_CHECK(d.s && strstr(d.s, "Flux original · valeur active") && strstr(d.s, "auto_description = true"),
            "profils : choix par défaut du caster local");
    ge_ds_free(&d);
    sj_free(cfg);
}

/* Lignes de disponibilité aux valeurs extrêmes (fichier abîmé) : ignorées, aucun débordement
 * (essai lancé aussi sous UBSan). */
static void c_vigie_dispo_bornes(void)
{
    char *d = tmpdir();
    if (!d) return;
    const int64_t D0 = 20800LL * DAY;
    char ok[256];
    snprintf(ok, sizeof ok,
             "{\"t\":%lld,\"chain\":\"base\",\"day\":\"2026-12-13\",\"from_ms\":%lld,\"to_ms\":%lld,\"alive\":360,"
             "\"down_s\":0,\"cuts\":0,\"gaps\":[]}\n",
             (long long)D0, (long long)D0, (long long)(D0 + 3599000));
    static const char *const bad[] = {
        "{\"t\":%lld,\"chain\":\"base\",\"day\":\"2026-12-13\",\"from_ms\":-9223372036854775807,\"to_ms\":9223372036854775807,"
        "\"alive\":1,\"down_s\":0,\"cuts\":0}\n",
        "{\"t\":%lld,\"chain\":\"base\",\"day\":\"2026-12-13\",\"from_ms\":0,\"to_ms\":1000,\"alive\":9223372036854775807,"
        "\"down_s\":9223372036854775807,\"cuts\":18446744073709551615}\n",
        "{\"t\":%lld,\"chain\":\"base\",\"day\":\"2026-12-13\",\"from_ms\":1797120000000,\"to_ms\":1797120001000,\"alive\":1,"
        "\"down_s\":0,\"cuts\":1,\"gaps\":[{\"from_ms\":9223372036854775807,\"s\":9223372036854775807}]}\n",
        "{\"t\":%lld,\"chain\":\"base\",\"day\":\"2026-12-13\",\"from_ms\":1797120000000,\"to_ms\":1797120001000,\"alive\":-5,"
        "\"down_s\":-1,\"cuts\":0}\n"};
    C_CHECK(st_histo_append(d, "disponibilite.jsonl", ok, strlen(ok), ST_HISTO_MAX_BYTES), "dispo bornes : ligne saine");
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
        char b[512];
        snprintf(b, sizeof b, bad[k], (long long)D0);
        C_CHECK(st_histo_append(d, "disponibilite.jsonl", b, strlen(b), ST_HISTO_MAX_BYTES), "dispo bornes : ligne extrême");
        C_CHECK(st_histo_append(d, "disponibilite.jsonl", b, strlen(b), ST_HISTO_MAX_BYTES), "dispo bornes : en double");
    }
    st_vigie *v = st_vigie_new(d);
    sj *r = v ? st_vigie_dispo(v, 30, D0 + 12 * 3600000LL) : nullptr;
    const sj *c = sj_at(sj_get(r, "chains"), 0);
    int64_t down = -1;
    uint64_t cuts = 1;
    double pct = 0;
    C_CHECK(r && sj_len(sj_get(r, "chains")) == 1 && sj_as_i64(sj_get(c, "down_s"), &down) && down == 0 &&
                sj_as_u64(sj_get(c, "cuts"), &cuts) && cuts == 0 && sj_as_f64(sj_get(c, "availability_pct"), &pct) &&
                pct == 100.0,
            "dispo bornes : seules les lignes saines comptent");
    sj_free(r);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

/* ---- Vigie, pages Diagnostics --------------------------------------------------------------- */
/* Journal des accès : mots de passe acceptés et refusés comptés par adresse et par heure, gardés à
 * l'écriture de l'heure finie ; rien quand le réglage est coupé. */
static void c_vigie_acces_connexions(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    C_CHECK(v != nullptr, "accès, connexions : collecteur");
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    const int64_t h0 = 1797163200000LL; /* 2026-12-13 12:00 UTC */
    st_vigie_access_login(v, "192.0.2.1", false, h0);
    sj *r = st_vigie_access(v, 30, h0 + 1000);
    C_CHECK(r && sj_len(sj_get(r, "entries")) == 0, "accès, connexions : rien de noté tant que c'est désactivé");
    sj_free(r);
    ge_ds e = {0};
    sj *pt = sj_parse("{\"journal_acces\":true}", strlen("{\"journal_acces\":true}"));
    C_CHECK(st_vigie_apply(v, pt, h0, &e), "accès, connexions : activé");
    sj_free(pt);
    ge_ds_free(&e);
    st_vigie_access_note(v, "192.0.2.1", false, false, h0 + 1000);
    st_vigie_access_login(v, "192.0.2.1", false, h0 + 1100);
    st_vigie_access_login(v, "192.0.2.1", false, h0 + 1200);
    st_vigie_access_note(v, "192.0.2.1", false, false, h0 + 2000);
    st_vigie_access_login(v, "192.0.2.1", true, h0 + 2100);
    st_vigie_access_login(v, "198.51.100.9", false, h0 + 3000);
    r = st_vigie_access(v, 30, h0 + 4000);
    const sj *en = r ? sj_get(r, "entries") : nullptr;
    uint64_t lo = 9, re = 9, rq = 9, lo2 = 9, re2 = 9, rq2 = 9;
    C_CHECK(sj_len(en) == 2 && sj_as_u64(sj_get(sj_at(en, 0), "logins"), &lo) && sj_as_u64(sj_get(sj_at(en, 0), "refused"), &re) &&
                sj_as_u64(sj_get(sj_at(en, 0), "requests"), &rq) && lo == 1 && re == 2 && rq == 2,
            "accès, connexions : une connexion et deux refus, sans requête en plus");
    C_CHECK(sj_len(en) == 2 && sj_as_u64(sj_get(sj_at(en, 1), "logins"), &lo2) && sj_as_u64(sj_get(sj_at(en, 1), "refused"), &re2) &&
                sj_as_u64(sj_get(sj_at(en, 1), "requests"), &rq2) && lo2 == 0 && re2 == 1 && rq2 == 0,
            "accès, connexions : refus d'une autre adresse sur sa propre ligne");
    sj_free(r);
    st_vigie_sample(v, h0 + 3600000 + 10000, nullptr, nullptr, 0, nullptr);
    C_CHECK(count_lines(d, "acces.jsonl") == 2, "accès, connexions : heure finie écrite");
    r = st_vigie_access(v, 30, h0 + 3600000 + 10000);
    en = r ? sj_get(r, "entries") : nullptr;
    re = 9;
    C_CHECK(sj_len(en) == 2 && sj_as_u64(sj_get(sj_at(en, 0), "refused"), &re) && re == 2,
            "accès, connexions : refus relus dans le fichier");
    sj_free(r);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

/* ---- Groupe « flux » (pages Flux) : compteurs des 24 heures, coupures ------------------------- */
static uint64_t fc_u64(const sj *r, size_t k, const char *key)
{
    uint64_t x = UINT64_MAX;
    return r && sj_as_u64(sj_get(sj_at(sj_get(r, "chains"), k), key), &x) ? x : UINT64_MAX;
}

static void c_vigie_flux_compteurs(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    st_input_status in = {.state = "receiving"};
    st_output_status out[3] = {{.kind = "file"}, {.kind = "ntrip_caster"}, {.kind = "ntrip"}};
    st_pipeline_status p = {.id = "base", .inputs = &in, .n_inputs = 1, .outputs = out, .n_outputs = 3};
    const int64_t t0 = 1796000100000LL, H = 3600000; /* début d'un seau de 5 min */
    /* Deux heures : 10 trames abîmées et 4 trames en retard par heure ; 100 octets par relevé sur
     * chaque sortie de diffusion, 1000 sur le fichier (non compté). */
    for (int k = 0; k <= 720; k++) {
        in.crc_errors = (uint64_t)k / 36;
        out[1].lagged_frames = (uint64_t)k / 90;
        out[0].bytes_sent = (uint64_t)k * 1000;
        out[1].bytes_sent = out[2].bytes_sent = (uint64_t)k * 100;
        st_vigie_sample(v, t0 + k * ST_VIGIE_STEP_MS, nullptr, &p, 1, nullptr);
    }
    int64_t now = t0 + 2 * H;
    sj *r = st_vigie_flux_counters(v, now, t0 + H);
    int64_t since = 0;
    C_CHECK(r && sj_len(sj_get(r, "chains")) == 1 && fc_u64(r, 0, "lost_24h") == 28 &&
                sj_as_i64(sj_get(sj_at(sj_get(r, "chains"), 0), "since_ms"), &since) && since == t0,
            "vigie flux : trames perdues sur 24 h (20 abîmées + 8 en retard), depuis le premier relevé");
    C_CHECK(fc_u64(r, 0, "bytes_today") == 72200, "vigie flux : octets du jour (diffusion seulement, depuis minuit)");
    sj_free(r);
    /* Un compteur qui recule (sortie recréée) ne compte rien de faux. */
    out[1].bytes_sent = out[2].bytes_sent = 0;
    in.crc_errors = 0;
    st_vigie_sample(v, now + ST_VIGIE_STEP_MS, nullptr, &p, 1, nullptr);
    out[1].bytes_sent = 50;
    st_vigie_sample(v, now + 2 * ST_VIGIE_STEP_MS, nullptr, &p, 1, nullptr);
    r = st_vigie_flux_counters(v, now + 2 * ST_VIGIE_STEP_MS, t0 + H);
    C_CHECK(fc_u64(r, 0, "bytes_today") == 72250 && fc_u64(r, 0, "lost_24h") == 28,
            "vigie flux : compteur remis à zéro, aucun faux octet ni fausse trame");
    sj_free(r);
    /* 25 heures plus tard : plus rien sur 24 heures. */
    r = st_vigie_flux_counters(v, now + 25 * H, now + 24 * H);
    C_CHECK(fc_u64(r, 0, "lost_24h") == 0 && fc_u64(r, 0, "bytes_today") == 0, "vigie flux : rien au-delà de 24 heures");
    sj_free(r);
    /* Historiques désactivés : les compteurs en mémoire restent (rien n'est écrit). */
    sj *off = sj_parse("{\"historiques\":false}", 21);
    ge_ds e = {0};
    C_CHECK(off && st_vigie_apply(v, off, now, &e), "vigie flux : historiques désactivés");
    ge_ds_free(&e);
    sj_free(off);
    out[1].bytes_sent = 150;
    st_vigie_sample(v, now + 3 * ST_VIGIE_STEP_MS, nullptr, &p, 1, nullptr);
    r = st_vigie_flux_counters(v, now + 3 * ST_VIGIE_STEP_MS, t0 + H);
    C_CHECK(fc_u64(r, 0, "bytes_today") == 72350, "vigie flux : compteurs gardés sans historiques");
    sj_free(r);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

static const sj *fc_cut(const sj *r, size_t k) { return r ? sj_at(sj_get(r, "outages"), k) : nullptr; }
static bool fc_cut_is(const sj *c, const char *cause, int64_t from, int64_t s, bool ongoing)
{
    const char *x;
    size_t n;
    int64_t f, d;
    bool og;
    return c && sj_as_str(sj_get(c, "cause"), &x, &n) && n == strlen(cause) && !memcmp(x, cause, n) &&
           sj_as_i64(sj_get(c, "from_ms"), &f) && f == from && sj_as_i64(sj_get(c, "s"), &d) && d == s &&
           sj_as_bool(sj_get(c, "ongoing"), &og) && og == ongoing;
}

static void c_vigie_flux_coupures(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    const int64_t H = 3600000, D0 = 20800LL * DAY; /* 13/12/2026, minuit UTC */
    st_input_status in = {.state = "receiving"};
    st_pipeline_status p = {.id = "base", .inputs = &in, .n_inputs = 1};
    /* Même scénario que la disponibilité : 22 h → 01 h, rien reçu de 23:00 à 23:05, arrêt de la
     * Station de 01:00 à 01:30, puis une heure ; enfin plus rien reçu pendant 2 minutes. */
    dispo_run(v, &in, &p, D0 + 22 * H, D0 + 25 * H, D0 + 23 * H, D0 + 23 * H + 300000);
    st_vigie_free(v);
    v = st_vigie_new(d);
    if (!v) {
        rm_rf(d);
        free(d);
        return;
    }
    int64_t end = D0 + 26 * H + 1800000;
    dispo_run(v, &in, &p, D0 + 25 * H + 1800000, end + 120000, end, end + 120000);
    sj *r = st_vigie_outages(v, 30, end + 120000);
    uint64_t tot = 0;
    C_CHECK(r && sj_len(sj_get(r, "outages")) == 3 && sj_as_u64(sj_get(r, "total"), &tot) && tot == 3,
            "vigie coupures : trois coupures");
    C_CHECK(fc_cut_is(fc_cut(r, 0), "reception", end - ST_VIGIE_STEP_MS, 130, true),
            "vigie coupures : la plus récente d'abord, en cours (rien reçu depuis 2 min)");
    C_CHECK(fc_cut_is(fc_cut(r, 1), "station", D0 + 25 * H - ST_VIGIE_STEP_MS, 1810, false),
            "vigie coupures : Station arrêtée de 01:00 à 01:30 (aucun relevé)");
    C_CHECK(fc_cut_is(fc_cut(r, 2), "reception", D0 + 23 * H - ST_VIGIE_STEP_MS, 310, false),
            "vigie coupures : rien reçu du récepteur de 23:00 à 23:05 (310 s)");
    sj_free(r);
    r = st_vigie_outages(v, 1, end + 120000);
    C_CHECK(r && sj_len(sj_get(r, "outages")) == 2, "vigie coupures : fenêtre d'un jour (celle de la veille exclue)");
    sj_free(r);
    sj *off = sj_parse("{\"historiques\":false}", 21);
    ge_ds e = {0};
    C_CHECK(off && st_vigie_apply(v, off, end, &e), "vigie coupures : historiques désactivés");
    ge_ds_free(&e);
    sj_free(off);
    r = st_vigie_outages(v, 30, end + 120000);
    bool on = true;
    C_CHECK(r && sj_len(sj_get(r, "outages")) == 0 && sj_as_bool(sj_get(r, "enabled"), &on) && !on,
            "vigie coupures : rien sans historiques (enabled faux)");
    sj_free(r);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}


/* ---- Groupe reglages (page Vigie « Réglages ») ------------------------------------------------ */
static void c_reglages_lieu_duree(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie_settings s;
    ge_ds e = {0};
    C_CHECK(st_vigie_settings_load(d, &s, &e) && s.duree_jours == 182 && !s.commune[0] && !s.pays[0],
            "reglages : défauts (182 jours, commune et pays vides)");
    const char *ok = "{\"commune\":\"Saint-Mars-du-Désert\",\"pays\":\"France\",\"duree_jours\":90}";
    sj *v = sj_parse(ok, strlen(ok));
    C_CHECK(st_vigie_settings_patch(&s, v, &e) && s.duree_jours == 90, "reglages : commune, pays, durée acceptés");
    sj_free(v);
    C_CHECK(st_vigie_settings_save(d, &s), "reglages : enregistrés");
    st_vigie_settings r;
    C_CHECK(st_vigie_settings_load(d, &r, &e) && r.duree_jours == 90 && !strcmp(r.commune, "Saint-Mars-du-Désert") &&
                !strcmp(r.pays, "France"),
            "reglages : relus de vigie.json");
    const char *bad[] = {"{\"duree_jours\":0}", "{\"duree_jours\":183}", "{\"duree_jours\":-1}", "{\"pays\":\"a\\nb\"}",
                         "{\"commune\":\"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\"}"};
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
        sj *b = sj_parse(bad[k], strlen(bad[k]));
        st_vigie_settings x = r;
        ge_ds_free(&e);
        C_CHECK(b && !st_vigie_settings_patch(&x, b, &e) && e.len > 0 && x.duree_jours == 90, "reglages : valeur refusée, rien changé");
        sj_free(b);
    }
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

static int extra_de(const char *j, st_settings_extra *x)
{
    sj *v = sj_parse(j, strlen(j));
    ge_ds e = {0};
    int r = v ? st_settings_extra_from_json(v, x, &e) : -9;
    if (r == -1) C_CHECK(e.len > 0, "reglages : changement propre refusé avec sa raison");
    ge_ds_free(&e);
    sj_free(v);
    return r;
}

static void c_reglages_changements(void)
{
    st_settings_extra x = {0};
    C_CHECK(extra_de("{\"op\":\"station_id_set\",\"pipeline\":\"base\",\"station_id\":2417}", &x) == 1 &&
                x.kind == ST_VX_STATION_ID_SET && x.station_id == 2417,
            "reglages : station_id_set lu");
    st_settings_extra_free(&x);
    C_CHECK(extra_de("{\"op\":\"station_name\",\"name\":\"a\",\"tagline\":null}", &x) == 0, "reglages : autre op laissée à /api/settings/apply");
    const char *bad[] = {"{\"op\":\"station_id_set\",\"pipeline\":\"base\",\"station_id\":4096}",
                         "{\"op\":\"station_id_set\",\"pipeline\":\"base\"}",
                         "{\"op\":\"station_id_set\",\"pipeline\":\"base\",\"station_id\":1,\"x\":1}",
                         "{\"op\":\"input_set\",\"pipeline\":\"base\",\"index\":0}",
                         "{\"op\":\"input_set\",\"pipeline\":\"base\",\"index\":0,\"device\":\"\"}",
                         "{\"op\":\"input_set\",\"pipeline\":\"\",\"index\":0,\"address\":\"h:1\"}",
                         "{\"op\":\"input_set\",\"pipeline\":\"base\",\"index\":0,\"address\":\"a\\u0001\"}"};
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
        st_settings_extra y = {0};
        C_CHECK(extra_de(bad[k], &y) == -1, "reglages : changement propre illisible refusé");
        st_settings_extra_free(&y);
    }
    /* Écriture groupée : identifiant RTCM et entrée série, une seule copie. */
    char *d = tmpdir();
    if (!d) return;
    char p[300];
    snprintf(p, sizeof p, "%s/station.toml", d);
    static const char T[] = "[api]\nlisten = \"127.0.0.1:1\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\n"
                            "address = \"127.0.0.1:9\"\n";
    FILE *f = fopen(p, "w");
    if (f) {
        fputs(T, f);
        fclose(f);
    }
    st_settings_extra xs[2] = {0};
    C_CHECK(extra_de("{\"op\":\"station_id_set\",\"pipeline\":\"base\",\"station_id\":2417}", &xs[0]) == 1 &&
                extra_de("{\"op\":\"input_set\",\"pipeline\":\"base\",\"index\":0,\"device\":\"/dev/ttyACM0\"}", &xs[1]) == 1,
            "reglages : deux changements propres lus");
    ge_ds bk = {0}, what = {0}, e = {0};
    C_CHECK(st_settings_rewrite_many(p, ST_MODE_PRO, nullptr, 0, xs, 2, &bk, &what, &e) == 0 && bk.len > 0 && what.len > 0,
            "reglages : écriture groupée, une copie gardée");
    size_t n = 0;
    char *t = st_read_small(p, 1 << 16, &n);
    C_CHECK(t && strstr(t, "station_id = 2417") && strstr(t, "kind = \"serial\"") && strstr(t, "device = \"/dev/ttyACM0\"") &&
                strstr(t, "baud = 115200") && !strstr(t, "127.0.0.1:9"),
            "reglages : station.toml récrit (identifiant RTCM, entrée série avec sa vitesse, adresse TCP retirée)");
    free(t);
    ge_ds_free(&bk);
    ge_ds_free(&what);
    ge_ds_free(&e);
    C_CHECK(st_settings_rewrite_many(p, ST_MODE_PRO, nullptr, 0, xs, 0, &bk, &what, &e) != 0 && e.len > 0,
            "reglages : écriture groupée vide refusée");
    ge_ds_free(&e);
    st_settings_extra_free(&xs[0]);
    st_settings_extra_free(&xs[1]);
    /* Réglages d'usine : « Ma base », [api] gardée, première chaîne et son premier récepteur. */
    static const char T2[] = "[station]\nname = \"Ferme\"\n[api]\nlisten = \"127.0.0.1:8123\"\n[[pipeline]]\nid = \"a\"\n"
                             "[[pipeline.input]]\nkind = \"serial\"\ndevice = \"/dev/ttyUSB0\"\nbaud = 460800\n[[pipeline]]\nid = \"b\"\n"
                             "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9\"\n";
    st_config cfg;
    if (st_config_parse(T2, sizeof T2 - 1, &cfg)) {
        ge_ds out = {0};
        C_CHECK(st_settings_factory_text(&cfg, &out, &e) && strstr(out.s, "Ma base") && strstr(out.s, "127.0.0.1:8123") &&
                    strstr(out.s, "/dev/ttyUSB0") && !strstr(out.s, "Ferme") && !strstr(out.s, "\"b\""),
                "reglages : texte des réglages d'usine");
        ge_ds_free(&out);
        st_config_free(&cfg);
    } else {
        C_CHECK(false, "reglages : station.toml d'essai lu");
    }
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

/* ---- Vigie, groupe « état » : GGA des rovers, rovers servis, historique de la référence ---- */
static void c_etat_gga(void)
{
    static const char ok[] = "$GPGGA,092914.00,4713.1018,N,00036.7769,W,4,12,0.8,87.4,M,47.0,M,1.0,0000*";
    char line[128];
    uint8_t x = 0;
    for (size_t i = 1; i + 2 < sizeof ok; i++) x ^= (uint8_t)ok[i];
    snprintf(line, sizeof line, "%s%02X", ok, x);
    st_gga g;
    C_CHECK(st_rover_gga_parse(line, strlen(line), &g) && g.quality == 4 && g.has_pos &&
                fabs(g.lat - (47 + 13.1018 / 60)) < 1e-9 && fabs(g.lon + (0 + 36.7769 / 60)) < 1e-9,
            "gga : phrase lue (qualité RTK fixe, latitude, longitude ouest)");
    line[strlen(line) - 1] = line[strlen(line) - 1] == '0' ? '1' : '0';
    C_CHECK(!st_rover_gga_parse(line, strlen(line), &g), "gga : somme de contrôle fausse refusée");
    static const char sans[] = "$GNGGA,092914.00,,,,,0,00,99.9,,M,,M,,";
    C_CHECK(st_rover_gga_parse(sans, strlen(sans), &g) && g.quality == 0 && !g.has_pos,
            "gga : sans somme de contrôle ni position, qualité 0");
    static const char *const bad[] = {"$GPRMC,1,2,3", "GPGGA,1,2", "$GPGGA,1,2,N,3,E,x", "$GPGGA,1,4713.1,N,00036.7,W,12",
                                      "$GPGGA,1,4799.0,N,00036.7,W,4*ZZ"};
    for (size_t k = 0; k < sizeof bad / sizeof *bad; k++)
        C_CHECK(!st_rover_gga_parse(bad[k], strlen(bad[k]), &g), "gga : phrase refusée");
    static const char p2[] = "$GPGGA,1,4799.0,N,00036.7,W,4";
    C_CHECK(st_rover_gga_parse(p2, strlen(p2), &g) && !g.has_pos, "gga : minutes hors limites, position ignorée");
    st_rover_gga acc = {0};
    char flux[400];
    snprintf(flux, sizeof flux, "bruit\r\n$GPGSV,1*00\r\n%s\r\n$GPGG", line);
    C_CHECK(st_rover_gga_feed(&acc, (const uint8_t *)flux, strlen(flux)) && acc.lines == 1 &&
                strcmp(acc.last, line) == 0,
            "gga : dernière phrase GGA complète gardée, fin incomplète attendue");
    char longue[300];
    memset(longue, 'A', sizeof longue);
    longue[0] = '$';
    memcpy(longue + 3, "GGA,", 4);
    longue[sizeof longue - 1] = '\n';
    C_CHECK(!st_rover_gga_feed(&acc, (const uint8_t *)longue, sizeof longue) && strcmp(acc.last, line) == 0,
            "gga : ligne trop longue ignorée, la précédente reste");
    const uint8_t bin[] = {'$', 'G', 'P', 'G', 'G', 'A', ',', 0xd3, 0x00, '\n'};
    C_CHECK(!st_rover_gga_feed(&acc, bin, sizeof bin), "gga : octets non imprimables ignorés");
}

static void c_etat_rover(void)
{
    static const char gga[] = "$GPGGA,1,4713.1018,N,00036.7769,W,5,12,0.8,87.4,M,47.0,M,,";
    st_vigie_rover_in r = {.pipeline = "toit", .mountpoint = "TOIT", .peer = "192.0.2.7:4242", .since_ms = 1000,
                           .gga = gga, .gga_n = strlen(gga), .gga_ms = 5000, .has_base = true,
                           .base_lat = 47.21836412, .base_lon = -0.51294785};
    sj *o = st_vigie_rover(&r, 42, 9000);
    const char *s;
    size_t n;
    double km = 0;
    int64_t age = 0;
    C_CHECK(o && sj_as_str(sj_get(o, "solution"), &s, &n) && n == 5 && !memcmp(s, "float", 5) &&
                sj_as_f64(sj_get(o, "dist_km"), &km) && km > 7.4 && km < 7.7 && sj_as_i64(sj_get(o, "gga_age_s"), &age) &&
                age == 4,
            "rover : solution flottante, distance à 0,1 km, âge de la GGA");
    C_CHECK(o && sj_as_str(sj_get(o, "id"), &s, &n) && n == 4 && !sj_get(o, "peer") && !sj_get(o, "lat"),
            "rover : identifiant masqué, ni adresse ni position rendues");
    C_CHECK(o && sj_is_null(sj_get(o, "observation_age_ms")) && sj_is_null(sj_get(o, "differential_age_s")), "rover : âge différentiel absent");
    char id1[8] = "";
    if (o && sj_as_str(sj_get(o, "id"), &s, &n)) memcpy(id1, s, n);
    sj_free(o);
    o = st_vigie_rover(&r, 43, 9000);
    C_CHECK(o && sj_as_str(sj_get(o, "id"), &s, &n) && memcmp(id1, s, 4) != 0, "rover : identifiant qui dépend du sel");
    sj_free(o);
    r.has_base = false;
    r.wrote_obs = true;
    r.obs_age_ms = 270;
    const char *ages[] = {"1.5", "0", "-1", "1.2.3"};
    for (size_t i = 0; i < sizeof ages / sizeof *ages; i++) {
        char ligne[100];
        snprintf(ligne, sizeof ligne, "$GNGGA,1,4713.1,N,00036.7,W,4,12,0.8,87.4,M,47.0,M,%s,0042", ages[i]);
        r.gga = ligne;
        r.gga_n = strlen(ligne);
        o = st_vigie_rover(&r, 42, 9000);
        C_CHECK(sj_as_i64(sj_get(o, "observation_age_ms"), &age) && age == 270,
                "rover : dernière observation de la connexion même sans position de base");
        double valeur = -1;
        const sj *a = sj_get(o, "differential_age_s");
        C_CHECK(i < 2 ? sj_as_f64(a, &valeur) && valeur == (i ? 0.0 : 1.5) : sj_is_null(a),
                "rover : âge différentiel déclaré par le témoin, zéro distinct de l'absence");
        sj_free(o);
    }
    r.gga = nullptr;
    o = st_vigie_rover(&r, 42, 9000);
    C_CHECK(o && sj_is_null(sj_get(o, "dist_km")) && sj_is_null(sj_get(o, "solution")),
            "rover : sans GGA, solution et distance inconnues");
    sj_free(o);
}

static size_t refs_lines_n(const char *dir)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, ST_VIGIE_REFS_FILE);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    size_t n = 0;
    for (int c; (c = fgetc(f)) != EOF;)
        if (c == '\n') n++;
    fclose(f);
    return n;
}

static void c_etat_references(void)
{
    char *d = tmpdir();
    C_CHECK(d != nullptr, "références : dossier temporaire");
    if (!d) return;
    static const char v1[] = "{\"pipelines\":[{\"id\":\"toit\",\"declared\":true,\"llh\":[47.2,-0.6,87.4],\"frame\":"
                             "\"RGF93\",\"origin\":\"calcul IGN\",\"antenna_height_m\":1.62},{\"id\":\"mat\",\"declared\":false,"
                             "\"llh\":null}]}";
    static const char v2[] = "{\"pipelines\":[{\"id\":\"toit\",\"declared\":true,\"llh\":[47.3,-0.6,87.4],\"frame\":"
                             "\"RGF93\",\"origin\":\"hub\",\"antenna_height_m\":1.62}]}";
    sj *a = sj_parse(v1, strlen(v1)), *b = sj_parse(v2, strlen(v2));
    sj *r = st_vigie_refs(d, nullptr, true, a);
    bool t_null = false;
    C_CHECK(r && sj_len(sj_get(r, "entries")) == 1 && (t_null = sj_is_null(sj_get(sj_at(sj_get(r, "entries"), 0), "t"))),
            "références : déclarée, pas encore relevée (t null)");
    sj_free(r);
    C_CHECK(st_vigie_refs_note(d, a, 1000) && st_vigie_refs_note(d, a, 2000), "références : relevé écrit");
    C_CHECK(refs_lines_n(d) == 1, "références : même référence, une seule ligne");
    C_CHECK(st_vigie_refs_note(d, b, 3000) && refs_lines_n(d) == 2, "références : changement noté");
    r = st_vigie_refs(d, "toit", false, b);
    const sj *e = sj_get(r, "entries");
    bool cur0 = false, cur1 = true;
    int64_t t0 = 0;
    C_CHECK(r && sj_len(e) == 2 && sj_as_bool(sj_get(sj_at(e, 0), "current"), &cur0) && cur0 &&
                sj_as_i64(sj_get(sj_at(e, 0), "t"), &t0) && t0 == 3000 &&
                sj_as_bool(sj_get(sj_at(e, 1), "current"), &cur1) && !cur1 && sj_is_null(sj_get(sj_at(e, 0), "llh")),
            "références : plus récente en service, l'ancienne remplacée, sans coordonnées hors connexion");
    sj_free(r);
    r = st_vigie_refs(d, "mat", true, b);
    C_CHECK(r && sj_len(sj_get(r, "entries")) == 0, "références : filtre par chaîne");
    sj_free(r);
    static const char sale[] = "pas du json\n{\"t\":5,\"chain\":\"x\",\"llh\":[1,2,3]}\n{\"t\":\"a\"}\n{\"t\":6}\n";
    r = st_vigie_refs_parse(sale, strlen(sale), nullptr, true, nullptr);
    C_CHECK(r && sj_len(sj_get(r, "entries")) == 1, "références : lignes illisibles ignorées");
    sj_free(r);
    sj_free(a);
    sj_free(b);
    rm_rf(d);
    free(d);
    (void)t_null;
}

/* ==== Groupe « systeme » ==== */
/* Aperçu de « Faire de la place » : mêmes jours que la purge, rien n'est supprimé. */
static void c_vigie_purge_apercu(void)
{
    char *d = tmpdir();
    if (!d) return;
    const char *dirs[] = {"rx", "rx/20200101", "rx/20200101/sous", "rx/20261211", "rx/20261213"};
    char p[512];
    for (size_t k = 0; k < sizeof dirs / sizeof dirs[0]; k++) {
        snprintf(p, sizeof p, "%s/%s", d, dirs[k]);
        mkdir(p, 0755);
    }
    put_file(d, "rx/20200101/a.rnx", 100);
    put_file(d, "rx/20200101/sous/b.rnx", 20);
    put_file(d, "rx/20261211/c.rnx", 10);
    put_file(d, "rx/20261213/d.rnx", 1000);
    st_output o[1] = {{.kind = ST_OUT_FILE, .dir = "rx"}};
    st_pipeline pp[1] = {{.id = "base", .outputs = o, .n_outputs = 1}};
    st_config cfg = {.pipelines = pp, .n_pipelines = 1};
    const int64_t now = 1797163200000LL; /* 2026-12-13 12:00 UTC */
    uint64_t fr = 0, u = 0;
    ge_ds e = {0};
    C_CHECK(st_vigie_records_purge_preview(&cfg, d, 0, now, &fr, &e) == nullptr && e.len > 0, "aperçu : 0 jour refusé");
    ge_ds_free(&e);
    sj *r = st_vigie_records_purge_preview(&cfg, d, 2, now, &fr, &e);
    const sj *del = r ? sj_get(r, "deleted") : nullptr;
    C_CHECK(r && fr == 110 && sj_len(del) == 2 && sj_get(r, "preview") && sj_get(r, "preview")->b,
            "aperçu : taille totale (comptée comme la purge)");
    C_CHECK(sj_as_u64(sj_get(sj_at(del, 0), "files"), &u) && u >= 1, "aperçu : nombre de fichiers par jour");
    uint64_t nf = 0;
    for (size_t k = 0; k < sj_len(del); k++)
        if (sj_as_u64(sj_get(sj_at(del, k), "files"), &u)) nf += u;
    C_CHECK(nf == 2, "aperçu : deux fichiers (dossiers de jour seulement)");
    C_CHECK(exists(d, "rx/20200101/a.rnx") && exists(d, "rx/20200101/sous/b.rnx") && exists(d, "rx/20261211/c.rnx"),
            "aperçu : rien n'est supprimé");
    sj_free(r);
    r = st_vigie_records_purge(&cfg, d, 2, now, &fr, &e);
    C_CHECK(r && fr == 110 && !sj_get(r, "preview") && !exists(d, "rx/20200101"), "aperçu puis purge : mêmes octets");
    sj_free(r);
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

static size_t journal_lines(const char *dir)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, ST_SETTINGS_JOURNAL);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    size_t n = 0;
    for (int c; (c = fgetc(f)) != EOF;)
        if (c == '\n') n++;
    fclose(f);
    return n;
}

/* « Créer une sauvegarde » : copie privée à côté des réglages, journal, refus sans place. */
static void c_vigie_sauvegarde_creer(void)
{
    char *d = tmpdir();
    if (!d) return;
    char cf[512];
    snprintf(cf, sizeof cf, "%s/station.toml", d);
    FILE *f = fopen(cf, "w");
    if (f) {
        fputs("mode = \"pro\"\n[station]\nname = \"Essai\"\n", f);
        fclose(f);
    }
    int status = 0;
    ge_ds e = {0};
    const int64_t now = 1797163200000LL; /* 2026-12-13 12:00 UTC */
    const char why[] = "avant de changer d\xe2\x80\x99" "antenne";
    sj *r = st_vigie_sauvegarde(cf, why, strlen(why), now, 0, &status, &e);
    const char *c;
    size_t n;
    C_CHECK(r && status == 201 && sj_as_str(sj_get(r, "name"), &c, &n) &&
                !strncmp(c, "station.toml.sauvegarde-20261213T120000Z-", 41) && n == 41 + 16,
            "sauvegarde : nom de la copie");
    char cp[600] = "";
    if (r && sj_as_str(sj_get(r, "name"), &c, &n)) snprintf(cp, sizeof cp, "%s/%.*s", d, (int)n, c);
    struct stat st;
    C_CHECK(cp[0] && stat(cp, &st) == 0 && (st.st_mode & 0777) == 0600 && st.st_size == 38, "sauvegarde : copie privée, entière");
    uint64_t u;
    C_CHECK(sj_as_u64(sj_get(r, "size"), &u) && u == 38 && sj_as_str(sj_get(r, "at_utc"), &c, &n) &&
                !strcmp(c, "2026-12-13T12:00:00Z"),
            "sauvegarde : taille et date");
    sj_free(r);
    sj *cps = st_settings_copies(cf);
    C_CHECK(cps && sj_len(cps) == 1, "sauvegarde : listée avec les copies des réglages");
    sj_free(cps);
    C_CHECK(journal_lines(d) == 1, "sauvegarde : notée au journal des réglages");
    r = st_vigie_sauvegarde(cf, "", 0, now, UINT64_MAX, &status, &e);
    C_CHECK(!r && status == 507 && e.len > 0, "sauvegarde : refusée sans place, 507");
    ge_ds_free(&e);
    cps = st_settings_copies(cf);
    C_CHECK(cps && sj_len(cps) == 1 && journal_lines(d) == 1, "sauvegarde refusée : rien d'écrit");
    sj_free(cps);
    r = st_vigie_sauvegarde(cf, "a\nb", 3, now, 0, &status, &e);
    C_CHECK(!r && status == 422, "sauvegarde : raison avec saut de ligne refusée");
    ge_ds_free(&e);
    r = st_vigie_sauvegarde(cf, "\xff", 1, now, 0, &status, &e);
    C_CHECK(!r && status == 422, "sauvegarde : raison hors UTF-8 refusée");
    ge_ds_free(&e);
    char big[ST_VIGIE_SAUVEGARDE_WHY + 2];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = 0;
    r = st_vigie_sauvegarde(cf, big, strlen(big), now, 0, &status, &e);
    C_CHECK(!r && status == 422, "sauvegarde : raison trop longue refusée");
    ge_ds_free(&e);
    char absent[600];
    snprintf(absent, sizeof absent, "%s/absent.toml", d);
    r = st_vigie_sauvegarde(absent, "", 0, now, 0, &status, &e);
    C_CHECK(!r && status == 500 && e.len > 0, "sauvegarde : réglages absents, erreur");
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

/* Historique des mises à jour : marqueurs archivés, les plus récents d'abord. */
static void c_vigie_maj_historique(void)
{
    char *d = tmpdir();
    if (!d) return;
    sj *r = st_vigie_maj_history(d, 50);
    C_CHECK(r && sj_len(sj_get(r, "entries")) == 0 && sj_get(r, "error")->kind == SJ_NULL, "maj : sans historique, liste vide");
    sj_free(r);
    char p[600];
    snprintf(p, sizeof p, "%s/bin", d);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/bin/history", d);
    mkdir(p, 0755);
    struct {
        const char *name, *text;
        long t;
    } m[] = {{"a-pending.json", "{\"update_id\":9,\"version\":\"2.8.0\",\"applied_at_utc\":\"2026-10-21T09:00:00Z\"}", 100},
             {"b-rollback.json", "{\"update_id\":7,\"version\":\"2.7.3\",\"reason\":\"chaîne muette\"}", 200},
             {"c-pending.json", "{\"update_id\":0,\"origin\":\"manual\",\"version\":\"2.8.1\"}", 300},
             {"d-pending.json", "pas du json", 50},
             {"notes.txt", "x", 400}};
    for (size_t k = 0; k < sizeof m / sizeof m[0]; k++) {
        snprintf(p, sizeof p, "%s/bin/history/%s", d, m[k].name);
        FILE *f = fopen(p, "w");
        if (f) {
            fputs(m[k].text, f);
            fclose(f);
        }
        struct timespec ts[2] = {{m[k].t, 0}, {m[k].t, 0}};
        utimensat(AT_FDCWD, p, ts, 0);
    }
    snprintf(p, sizeof p, "%s/bin/history/e-pending.json", d);
    char q[600];
    snprintf(q, sizeof q, "%s/bin/history/a-pending.json", d);
    C_CHECK(symlink(q, p) == 0, "maj : lien posé");
    r = st_vigie_maj_history(d, 50);
    const sj *l = r ? sj_get(r, "entries") : nullptr;
    const char *c;
    size_t n;
    C_CHECK(sj_len(l) == 4, "maj : quatre marqueurs, ni le texte ni le lien");
    C_CHECK(sj_as_str(sj_get(sj_at(l, 0), "version"), &c, &n) && !strcmp(c, "2.8.1") &&
                sj_as_str(sj_get(sj_at(l, 0), "origin"), &c, &n) && !strcmp(c, "manual") &&
                sj_as_str(sj_get(sj_at(l, 0), "kind"), &c, &n) && !strcmp(c, "installed"),
            "maj : la plus récente d'abord, envoyée à la main");
    C_CHECK(sj_as_str(sj_get(sj_at(l, 1), "kind"), &c, &n) && !strcmp(c, "rolled_back") &&
                sj_as_str(sj_get(sj_at(l, 1), "reason"), &c, &n) && !strcmp(c, "chaîne muette"),
            "maj : retour arrière et sa raison");
    C_CHECK(!sj_get(sj_at(l, 3), "readable")->b && sj_get(sj_at(l, 3), "version")->kind == SJ_NULL, "maj : marqueur illisible signalé");
    sj_free(r);
    r = st_vigie_maj_history(d, 2);
    C_CHECK(r && sj_len(sj_get(r, "entries")) == 2 && sj_get(r, "partial")->b, "maj : limite, liste partielle");
    sj_free(r);
    rm_rf(d);
    free(d);
}

/* ==== Groupe « systeme » (suites) : accord aux mises à jour, conservation des journaux ==== */
static sj *parse(const char *t) { return sj_parse(t, strlen(t)); }

static bool decide(const st_vigie_settings *s, int64_t id, const char *v, const char *run, int minute, const char *needle)
{
    ge_ds why = {0};
    bool ok = st_vigie_maj_decide(s, id, v, run, minute, &why);
    bool good = needle ? (!ok && why.s && strstr(why.s, needle)) : ok;
    ge_ds_free(&why);
    return good;
}

static void c_vigie_maj_accord(void)
{
    st_vigie_settings s;
    st_vigie_settings_default(&s);
    /* défauts : écart voulu au Rust (nouveauté du C désactivée par défaut, REGLES.md § 7), aucune
     * offre ne s'installe sans l'accord de l'administrateur */
    C_CHECK(!strcmp(s.maj_auto, "jamais"), "maj : défaut = installation automatique « jamais »");
    C_CHECK(decide(&s, 7, "9.9.9", "0.1.0", 0, "attend votre accord") &&
                decide(&s, 7, "9.9.9", "0.1.0", 720, "attend votre accord") &&
                decide(&s, 7, "1.0.0-rc.1", "0.1.0", 720, "attend votre accord") &&
                decide(&s, 9, "0.1.1", "0.1.0", 0, "attend votre accord"),
            "maj : défauts, toute offre attend l'accord (même un correctif, à toute heure)");
    ge_ds e = {0};
    /* l'installation automatique reste possible quand on la choisit (comme le Rust, contrat 17) */
    sj *q = parse("{\"maj_auto\":\"toutes\"}");
    C_CHECK(q && st_vigie_settings_patch(&s, q, &e) && !strcmp(s.maj_auto, "toutes"), "maj : « toutes » choisi, accepté");
    sj_free(q);
    C_CHECK(decide(&s, 7, "9.9.9", "0.1.0", 0, nullptr) && decide(&s, 7, "1.0.0-rc.1", "0.1.0", 720, nullptr) &&
                decide(&s, 9, "0.1.1", "0.1.0", 300, nullptr),
            "maj : « toutes » choisi, l'offre passe sans accord (comme le Rust)");
    st_vigie_settings_default(&s); /* retour aux défauts pour la suite */
    sj *p = parse("{\"maj_auto\":\"jamais\",\"maj_canal\":\"stable\",\"maj_creneau\":\"03:00\"}");
    C_CHECK(p && st_vigie_settings_patch(&s, p, &e), "maj : préférences acceptées");
    sj_free(p);
    C_CHECK(decide(&s, 7, "9.9.9", "0.1.0", 200, "attend votre accord"), "maj : jamais, l'offre attend l'accord");
    C_CHECK(decide(&s, 7, "9.9.9-rc.1", "0.1.0", 200, "version d'essai"), "maj : canal Stable, la version d'essai attend");
    p = parse("{\"maj_accord\":{\"update_id\":7,\"version\":\"9.9.9\",\"creneau\":null}}");
    C_CHECK(p && st_vigie_settings_patch(&s, p, &e), "maj : accord « maintenant » accepté");
    sj_free(p);
    C_CHECK(decide(&s, 7, "9.9.9", "0.1.0", 0, nullptr), "maj : accord maintenant, passe hors créneau");
    C_CHECK(decide(&s, 8, "9.9.10", "0.1.0", 200, "attend votre accord"), "maj : l'accord ne vaut que pour son offre");
    p = parse("{\"maj_accord\":{\"update_id\":7,\"version\":\"9.9.9\",\"creneau\":\"05:00\"}}");
    C_CHECK(p && st_vigie_settings_patch(&s, p, &e), "maj : accord programmé accepté");
    sj_free(p);
    C_CHECK(decide(&s, 7, "9.9.9", "0.1.0", 200, "05:00") && decide(&s, 7, "9.9.9", "0.1.0", 300, nullptr) &&
                decide(&s, 7, "9.9.9", "0.1.0", 359, nullptr) && decide(&s, 7, "9.9.9", "0.1.0", 360, "05:00"),
            "maj : accord programmé, seulement de 05:00 à 05:59");
    p = parse("{\"maj_accord\":null,\"maj_auto\":\"correctifs\",\"maj_canal\":null,\"maj_creneau\":null}");
    C_CHECK(p && st_vigie_settings_patch(&s, p, &e) && s.maj_accord_id == 0 && s.maj_creneau == -1 && !s.maj_canal[0],
            "maj : accord retiré, canal et créneau remis");
    sj_free(p);
    C_CHECK(decide(&s, 9, "2.8.2", "2.8.1", 0, nullptr) && decide(&s, 9, "2.9.0", "2.8.1", 0, "pas un correctif") &&
                decide(&s, 9, "2.8.1", "2.8.1", 0, "pas un correctif") && decide(&s, 9, "x", "2.8.1", 0, "pas un correctif"),
            "maj : correctifs, même majeure et mineure, plus récente seulement");
    /* refus : valeurs hors liste, accord mal formé ; rien n'est changé */
    st_vigie_settings avant = s;
    static const char *const MAUVAIS[] = {
        "{\"maj_auto\":\"parfois\"}", "{\"maj_canal\":\"beta\"}", "{\"maj_creneau\":\"02:00\"}", "{\"maj_creneau\":3}",
        "{\"maj_accord\":{\"update_id\":0,\"version\":\"1\"}}", "{\"maj_accord\":{\"update_id\":3,\"version\":\"a b\"}}",
        "{\"maj_accord\":{\"update_id\":3,\"version\":\"1\",\"autre\":1}}", "{\"maj_accord\":[]}", "{\"maj_x\":1}",
        "{\"journaux_jours\":3}", "{\"journaux_jours\":3651}", "{\"journaux_jours\":-1}", "{\"journaux_jours\":\"30\"}"};
    size_t refus = 0;
    for (size_t k = 0; k < sizeof MAUVAIS / sizeof MAUVAIS[0]; k++) {
        p = parse(MAUVAIS[k]);
        ge_ds e2 = {0};
        if (p && !st_vigie_settings_patch(&s, p, &e2) && e2.s) refus++;
        ge_ds_free(&e2);
        sj_free(p);
    }
    C_CHECK(refus == sizeof MAUVAIS / sizeof MAUVAIS[0] && !memcmp(&avant, &s, sizeof s), "maj : treize réglages mal formés refusés, rien changé");
    /* aller-retour JSON */
    p = parse("{\"maj_auto\":\"jamais\",\"maj_canal\":\"essai\",\"maj_creneau\":\"01:00\",\"journaux_jours\":30,"
              "\"maj_accord\":{\"update_id\":12,\"version\":\"3.0.0\",\"creneau\":\"01:00\"}}");
    C_CHECK(p && st_vigie_settings_patch(&s, p, &e), "maj : réglages complets");
    sj_free(p);
    sj *j = st_vigie_settings_json(&s);
    st_vigie_settings r;
    st_vigie_settings_default(&r);
    sj *j2 = j && st_vigie_settings_patch(&r, j, &e) ? st_vigie_settings_json(&r) : nullptr;
    ge_ds t1 = {0}, t2 = {0};
    if (j) sj_write(&t1, j);
    if (j2) sj_write(&t2, j2);
    C_CHECK(j2 && t1.s && t2.s && !strcmp(t1.s, t2.s) && r.maj_accord_id == 12 && r.maj_accord_minute == 60 && r.journaux_jours == 30,
            "maj : aller-retour JSON exact");
    ge_ds_free(&t1);
    ge_ds_free(&t2);
    sj_free(j);
    sj_free(j2);
    ge_ds_free(&e);
}

static char *get_text(const char *d, const char *name)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", d, name);
    FILE *f = fopen(p, "r");
    if (!f) return nullptr;
    char *b = calloc(1, 65536);
    size_t n = b ? fread(b, 1, 65535, f) : 0;
    (void)n;
    fclose(f);
    return b;
}

static void c_vigie_journaux(void)
{
    /* filtre seul : datée et vieille ôtée ; sans date, illisible ou ligne finale coupée gardées */
    const char in[] = "{\"at_utc\":\"2020-01-01T00:00:00Z\",\"a\":1}\n{\"x\":1}\n{\"at_utc\":\"pas une date\"}\n"
                      "{\"at_utc\":\"2026-12-16T10:00:00+01:00\",\"b\":2}\n{\"at_utc\":\"2020-01-01T00:00:00Z\"";
    char out[sizeof in];
    size_t rm = 0, w = st_vigie_journal_filter(in, sizeof in - 1, 1796000000000LL, out, &rm);
    const char want[] = "{\"x\":1}\n{\"at_utc\":\"pas une date\"}\n{\"at_utc\":\"2026-12-16T10:00:00+01:00\",\"b\":2}\n"
                        "{\"at_utc\":\"2020-01-01T00:00:00Z\"";
    C_CHECK(rm == 1 && w == sizeof want - 1 && !memcmp(out, want, w), "journaux : une ligne vieille ôtée, le reste gardé");
    char *d = tmpdir();
    C_CHECK(d != nullptr, "journaux : dossier temporaire");
    if (!d) return;
    int64_t now = 1797000000000LL; /* 2026-12-11 */
    put_text(d, "journal-etats.jsonl", "{\"at_utc\":\"2026-10-01T00:00:00Z\",\"t\":\"vieux\"}\n{\"at_utc\":\"2026-12-10T00:00:00Z\",\"t\":\"neuf\"}\n");
    put_text(d, "reglages.jsonl", "{\"at_utc\":\"2026-11-01T00:00:00Z\",\"what\":\"vieux\"}\n");
    put_text(d, "autre.jsonl", "{\"at_utc\":\"2020-01-01T00:00:00Z\"}\n");
    size_t n = 0;
    C_CHECK(st_vigie_journaux_purge(d, 0, now, &n) && n == 0, "journaux : 0 jour, rien n'est touché");
    C_CHECK(st_vigie_journaux_purge(d, 30, now, &n) && n == 2, "journaux : 30 jours, deux lignes ôtées");
    char *a = get_text(d, "journal-etats.jsonl"), *b = get_text(d, "reglages.jsonl"), *c = get_text(d, "autre.jsonl");
    C_CHECK(a && !strstr(a, "vieux") && strstr(a, "neuf") && b && !b[0] && c && strstr(c, "2020"),
            "journaux : la ligne récente et les autres fichiers restent");
    free(a);
    free(b);
    free(c);
    /* réglage par st_vigie_apply : noté au journal des réglages et purge faite tout de suite */
    put_text(d, "journal-etats.jsonl", "{\"at_utc\":\"2000-01-01T00:00:00Z\",\"t\":\"tres-vieux\"}\n");
    st_vigie *v = st_vigie_new(d);
    sj *p = parse("{\"journaux_jours\":7,\"maj_auto\":\"jamais\"}");
    ge_ds e = {0};
    C_CHECK(v && p && st_vigie_apply(v, p, st_now_ms(), &e) && st_vigie_get_settings(v)->journaux_jours == 7,
            "journaux : réglage appliqué");
    ge_ds_free(&e);
    sj_free(p);
    st_vigie_free(v);
    a = get_text(d, "journal-etats.jsonl");
    b = get_text(d, ST_SETTINGS_JOURNAL);
    C_CHECK(a && !strstr(a, "tres-vieux") && strstr(a, "journaux gardés 7 jours"), "journaux : purge immédiate, notée au journal des états");
    C_CHECK(b && strstr(b, "journaux gardés 7 jours") && strstr(b, "installation automatique = jamais"),
            "journaux : changement noté au journal des réglages");
    free(a);
    free(b);
    /* relu au démarrage */
    v = st_vigie_new(d);
    C_CHECK(v && st_vigie_get_settings(v)->journaux_jours == 7 && !strcmp(st_vigie_get_settings(v)->maj_auto, "jamais"),
            "journaux : réglages relus depuis vigie.json");
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

/* Récepteurs expérimentaux (propre au C, REGLES.md § 7) : reconnaissance du Quectel LG290P par le
 * port série ou le message 1033, réglage coupé par défaut, clé `experimental` absente tant qu'il
 * est coupé (aucun changement des réponses existantes). */
static void c_rx_experimentaux(void)
{
    st_rx_exp_src src = ST_RXE_SRC_AUCUNE;
    C_CHECK(st_rx_exp_reconnaitre("/dev/serial/by-id/usb-Quectel_LG290P_0123-if00-port0", nullptr, &src) ==
                    ST_RXE_QUECTEL_LG290P && src == ST_RXE_SRC_PORT,
            "rx exp : LG290P reconnu par le port");
    C_CHECK(st_rx_exp_reconnaitre(nullptr, "QUECTEL lg290p", &src) == ST_RXE_QUECTEL_LG290P && src == ST_RXE_SRC_1033,
            "rx exp : LG290P reconnu par le 1033 (casse ignorée)");
    C_CHECK(st_rx_exp_reconnaitre("usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00", "SEPT MOSAIC-X5", &src) ==
                    ST_RXE_AUCUN && src == ST_RXE_SRC_AUCUNE,
            "rx exp : récepteurs connus non concernés");
    C_CHECK(st_rx_exp_reconnaitre("usb-Quectel_LC29H-if00", nullptr, &src) == ST_RXE_AUCUN,
            "rx exp : « Quectel » seul ne suffit pas");
    C_CHECK(st_rx_exp_reconnaitre("/dev/lg290p/ttyUSB0", nullptr, &src) == ST_RXE_AUCUN,
            "rx exp : seul le dernier élément du chemin compte");
    C_CHECK(st_rx_exp_reconnaitre(nullptr, "", &src) == ST_RXE_AUCUN && st_rx_exp_reconnaitre(nullptr, nullptr, nullptr) == ST_RXE_AUCUN,
            "rx exp : rien à lire");
    char longue[2048];
    memset(longue, 'x', sizeof longue - 7);
    memcpy(longue + sizeof longue - 7, "lg290p", 7);
    C_CHECK(st_rx_exp_reconnaitre(nullptr, longue, &src) == ST_RXE_AUCUN, "rx exp : lecture bornée à 512 octets");
    C_CHECK(st_rx_exp_reconnaitre(nullptr, "SEPT MOSAIC-G5 P3H", &src) == ST_RXE_SEPT_G5_P3H && src == ST_RXE_SRC_1033,
            "rx exp : mosaic-G5 P3H reconnu par le 1033");
    C_CHECK(st_rx_exp_reconnaitre("usb-Septentrio_mosaic-G5_P6_3456-if00", nullptr, &src) == ST_RXE_SEPT_G5_P6 &&
                src == ST_RXE_SRC_PORT,
            "rx exp : mosaic-G5 P6 reconnu par le port");
    C_CHECK(st_rx_exp_reconnaitre(nullptr, "SEPT MOSAIC-G5 P3", &src) == ST_RXE_AUCUN &&
                st_rx_exp_reconnaitre(nullptr, "SEPT MOSAIC-X5", &src) == ST_RXE_AUCUN &&
                st_rx_exp_reconnaitre("usb-Septentrio_P6-if00", nullptr, &src) == ST_RXE_AUCUN,
            "rx exp : mosaic-G5 P3, mosaic-X5 et « P6 » seul non concernés");
    C_CHECK(!strcmp(st_rx_exp_nom(ST_RXE_SEPT_G5_P6), "Septentrio mosaic-G5 P6") &&
                !strcmp(st_rx_exp_cle(ST_RXE_SEPT_G5_P3H), "septentrio_mosaic_g5_p3h"),
            "rx exp : noms Septentrio");
    C_CHECK(!strcmp(st_rx_exp_nom(ST_RXE_QUECTEL_LG290P), "Quectel LG290P") && st_rx_exp_nom(ST_RXE_AUCUN) == nullptr &&
                !strcmp(st_rx_exp_cle(ST_RXE_QUECTEL_LG290P), "quectel_lg290p") && st_rx_exp_src_nom(ST_RXE_SRC_AUCUNE) == nullptr,
            "rx exp : noms");

    char *d = tmpdir();
    if (!d) return;
    ge_ds e = {0};
    st_vigie_settings s;
    C_CHECK(st_vigie_settings_load(d, &s, &e) && !s.recepteurs_experimentaux, "rx exp : coupé par défaut");
    sj *sj0 = st_vigie_settings_json(&s);
    bool b = true;
    C_CHECK(sj0 && sj_as_bool(sj_get(sj0, "recepteurs_experimentaux"), &b) && !b, "rx exp : réglage rendu (faux)");
    sj_free(sj0);
    st_vigie *v = st_vigie_new(d);
    C_CHECK(v != nullptr, "rx exp : collecteur");
    if (v) {
        st_input in = {.kind = ST_IN_SERIAL, .device = "/dev/serial/by-id/usb-Quectel_LG290P_1-if00-port0"};
        st_pipeline pp[2] = {{.id = "base", .inputs = &in, .n_inputs = 1}, {.id = "b2"}};
        st_config cfg = {.pipelines = pp, .n_pipelines = 2};
        st_pipeline_status pst[1] = {{.id = "b2"}};
        pst[0].announced = (st_rcv_announced){.has = true, .at_ms = 1796000000000LL, .receiver = "LG290P"};
        sj *id = st_vigie_identity(v, &cfg, pst, 1, nullptr);
        const sj *ps = id ? sj_get(id, "pipelines") : nullptr;
        C_CHECK(ps && ps->kind == SJ_ARR && ps->a.n == 2 && !sj_get(ps->a.v[0], "experimental") &&
                    !sj_get(ps->a.v[1], "experimental"),
                "rx exp : coupé, aucune clé ajoutée");
        sj_free(id);
        sj *pt = sj_parse("{\"recepteurs_experimentaux\":true}", strlen("{\"recepteurs_experimentaux\":true}"));
        C_CHECK(st_vigie_apply(v, pt, 1796000000000LL, &e) && st_vigie_get_settings(v)->recepteurs_experimentaux,
                "rx exp : réglage activé");
        sj_free(pt);
        id = st_vigie_identity(v, &cfg, pst, 1, nullptr);
        ps = id ? sj_get(id, "pipelines") : nullptr;
        const char *c = nullptr;
        size_t n;
        if (ps && ps->kind == SJ_ARR && ps->a.n == 2) {
            const sj *x0 = sj_get(ps->a.v[0], "experimental"), *x1 = sj_get(ps->a.v[1], "experimental");
            bool cs = true;
            C_CHECK(sj_as_str(sj_get(x0, "model"), &c, &n) && !strcmp(c, "Quectel LG290P") &&
                        sj_as_str(sj_get(x0, "source"), &c, &n) && !strcmp(c, "port") &&
                        sj_as_str(sj_get(x0, "id"), &c, &n) && !strcmp(c, "quectel_lg290p") &&
                        sj_as_bool(sj_get(x0, "commands_sent"), &cs) && !cs,
                    "rx exp : activé, LG290P reconnu par le port, aucune commande");
            C_CHECK(sj_as_str(sj_get(x1, "source"), &c, &n) && !strcmp(c, "1033"), "rx exp : activé, reconnu par le 1033");
        } else {
            C_CHECK(false, "rx exp : identité rendue");
        }
        sj_free(id);
        pp[0].inputs = nullptr;
        pp[0].n_inputs = 0;
        cfg.n_pipelines = 1;
        id = st_vigie_identity(v, &cfg, nullptr, 0, nullptr);
        ps = id ? sj_get(id, "pipelines") : nullptr;
        C_CHECK(ps && ps->kind == SJ_ARR && ps->a.n == 1 && sj_is_null(sj_get(ps->a.v[0], "experimental")),
                "rx exp : activé, rien de reconnu : null");
        sj_free(id);
        st_vigie_free(v);
        st_vigie_settings r;
        C_CHECK(st_vigie_settings_load(d, &r, &e) && r.recepteurs_experimentaux, "rx exp : réglage relu");
    }
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

/* Âge maximal des données d'une sortie réseau (correctif du retard des destinations lentes, propre
 * au C) : actif d'origine à 10 s, borné à 2..600 s, enregistré dans vigie.json. */
static void c_age_max(void)
{
    char *d = tmpdir();
    if (!d) return;
    ge_ds e = {0};
    st_vigie_settings s;
    C_CHECK(st_vigie_settings_load(d, &s, &e) && s.age_max_s == ST_VIGIE_AGE_MAX_DEFAUT && s.age_max_s == 10,
            "âge max : 10 s par défaut");
    sj *j = st_vigie_settings_json(&s);
    uint64_t u = 0;
    C_CHECK(j && sj_as_u64(sj_get(j, "age_max_s"), &u) && u == 10, "âge max : rendu dans les réglages");
    sj_free(j);
    static const char *const refus[] = {"{\"age_max_s\":1}", "{\"age_max_s\":601}", "{\"age_max_s\":2.5}",
                                        "{\"age_max_s\":\"10\"}", "{\"age_max_s\":-3}", "{\"age_max_s\":null}"};
    for (size_t k = 0; k < sizeof refus / sizeof refus[0]; k++) {
        sj *pt = sj_parse(refus[k], strlen(refus[k]));
        st_vigie_settings t = s;
        e.len = 0;
        C_CHECK(pt && !st_vigie_settings_patch(&t, pt, &e) && e.len && t.age_max_s == 10, "âge max : valeur refusée");
        sj_free(pt);
    }
    st_vigie *v = st_vigie_new(d);
    C_CHECK(v != nullptr, "âge max : collecteur");
    if (v) {
        sj *pt = sj_parse("{\"age_max_s\":2}", strlen("{\"age_max_s\":2}"));
        C_CHECK(pt && st_vigie_apply(v, pt, 1796000000000LL, &e) && st_vigie_get_settings(v)->age_max_s == 2,
                "âge max : borne basse acceptée");
        sj_free(pt);
        pt = sj_parse("{\"age_max_s\":600}", strlen("{\"age_max_s\":600}"));
        C_CHECK(pt && st_vigie_apply(v, pt, 1796000000000LL, &e) && st_vigie_get_settings(v)->age_max_s == 600,
                "âge max : borne haute acceptée");
        sj_free(pt);
        st_vigie_free(v);
        st_vigie_settings r;
        C_CHECK(st_vigie_settings_load(d, &r, &e) && r.age_max_s == 600, "âge max : réglage relu");
    }
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

/* Remplissage du disque à partir duquel les plus anciens enregistrements sont effacés (st_place.h) : 95 % sans
 * réglage, 50 à 95 %, gardé hors de vigie.json seulement s'il a été changé. */
static void c_place_seuil(void)
{
    char *d = tmpdir();
    if (!d) return;
    ge_ds e = {0}, f = {0};
    st_vigie_settings s, r;
    sj *vide = sj_parse("{\"age_max_s\":20}", strlen("{\"age_max_s\":20}"));
    C_CHECK(st_vigie_settings_load(d, &s, &e) && s.enregistrements_max_pct == ST_PLACE_SEUIL_DEFAUT, "place : 95 % d'origine");
    /* réglages d'une Station existante, sans cette clé : tous gardés */
    C_CHECK(vide && st_vigie_settings_patch(&s, vide, &e) && s.age_max_s == 20 && s.enregistrements_max_pct == 95,
            "place : réglages existants gardés");
    sj_free(vide);
    st_ds_printf(&f, "%s/" ST_VIGIE_FILE, d);
    char lu[4096] = "";
    C_CHECK(st_vigie_settings_save(d, &s), "place : enregistrement");
    FILE *h = f.s ? fopen(f.s, "r") : nullptr;
    size_t n = h ? fread(lu, 1, sizeof lu - 1, h) : 0;
    if (h) fclose(h);
    C_CHECK(n && strstr(lu, "age_max_s") && !strstr(lu, "enregistrements_max_pct"), "place : valeur d'origine non écrite");
    static const char *const refus[] = {"{\"enregistrements_max_pct\":49}", "{\"enregistrements_max_pct\":96}",
                                        "{\"enregistrements_max_pct\":\"80\"}", "{\"enregistrements_max_pct\":null}"};
    for (size_t k = 0; k < sizeof refus / sizeof refus[0]; k++) {
        sj *pt = sj_parse(refus[k], strlen(refus[k]));
        st_vigie_settings t = s;
        e.len = 0;
        C_CHECK(pt && !st_vigie_settings_patch(&t, pt, &e) && e.len && t.enregistrements_max_pct == 95, "place : valeur refusée");
        sj_free(pt);
    }
    sj *pt = sj_parse("{\"enregistrements_max_pct\":80}", strlen("{\"enregistrements_max_pct\":80}"));
    C_CHECK(pt && st_vigie_settings_patch(&s, pt, &e) && st_vigie_settings_save(d, &s) && st_vigie_settings_load(d, &r, &e) &&
                r.enregistrements_max_pct == 80 && r.age_max_s == 20,
            "place : 80 % relus");
    sj_free(pt);
    ge_ds_free(&e);
    ge_ds_free(&f);
    rm_rf(d);
    free(d);
}

/* Que faire quand le disque des enregistrements est presque plein : choix d'origine sans réglage, ou si le fichier
 * est abîmé ; vigie.json reste celui que la 1.0.0-rc.2 sait relire, quoi qu'on ait choisi. */
static bool regle(st_vigie_settings *s, const char *t)
{
    ge_ds e = {0};
    sj *v = sj_parse(t, strlen(t));
    bool ok = v && st_vigie_settings_patch(s, v, &e);
    sj_free(v);
    ge_ds_free(&e);
    return ok;
}

static bool lit(const char *d, const char *nom, const char *mot)
{
    char *t = get_text(d, nom);
    bool ok = t && strstr(t, mot);
    free(t);
    return ok;
}

static void c_place_choix(void)
{
    char *d = tmpdir();
    if (!d) return;
    ge_ds e = {0};
    st_vigie_settings s, r;
    C_CHECK(st_vigie_settings_load(d, &s, &e) && s.enregistrements_plein == ST_PLACE_CHOIX_ORIGINE && !e.len, "carte pleine : choix d'origine");
    C_CHECK(!regle(&s, "{\"enregistrements_plein\":\"tout\"}") && !regle(&s, "{\"enregistrements_plein\":true}") &&
                !regle(&s, "{\"enregistrements_plein\":null}") && s.enregistrements_plein == ST_PLACE_CHOIX_ORIGINE,
            "carte pleine : valeur refusée, rien changé");
    C_CHECK(regle(&s, "{\"commune\":\"Essai\",\"age_max_s\":20}") && st_vigie_settings_save(d, &s) && !lit(d, ST_VIGIE_AJOUTS, "enregistrements"),
            "carte pleine : rien de choisi, rien d'écrit");
    char *avant = get_text(d, ST_VIGIE_FILE);
    /* Les deux réglages changés : vigie.json reste le même, à l'octet près. */
    C_CHECK(regle(&s, "{\"enregistrements_plein\":\"effacer\",\"enregistrements_max_pct\":80}") && st_vigie_settings_save(d, &s),
            "carte pleine : « effacer » enregistré");
    char *apres = get_text(d, ST_VIGIE_FILE);
    C_CHECK(avant && apres && !strcmp(avant, apres) && !strstr(apres, "enregistrements"), "carte pleine : vigie.json inchangé");
    free(apres);
    sj *rc2 = relire(d, ST_VIGIE_FILE);
    C_CHECK(lu_par_rc2(rc2), "carte pleine : vigie.json lisible par la 1.0.0-rc.2, les deux réglages changés");
    sj_free(rc2);
    C_CHECK(lit(d, ST_VIGIE_AJOUTS, "enregistrements_plein") && lit(d, ST_VIGIE_AJOUTS, "enregistrements_max_pct"),
            "carte pleine : les deux réglages sont dans vigie-ajouts.json");
    C_CHECK(st_vigie_settings_load(d, &r, &e) && r.enregistrements_plein == ST_PLACE_EFFACER && r.enregistrements_max_pct == 80 &&
                r.age_max_s == 20 && !strcmp(r.commune, "Essai") && !e.len,
            "carte pleine : « effacer » relu");
    /* Version plus ancienne, qui réécrit vigie.json seul, puis retour à celle-ci : le choix est toujours là. */
    put_text(d, ST_VIGIE_FILE, "{\"commune\":\"Autre\"}");
    C_CHECK(st_vigie_settings_load(d, &r, &e) && r.enregistrements_plein == ST_PLACE_EFFACER && !strcmp(r.commune, "Autre"),
            "carte pleine : choix gardé après un aller et retour de version");
    /* Clés posées dans vigie.json : passées dans vigie-ajouts.json dès le démarrage. */
    poser(d, ST_VIGIE_FILE, "{\"commune\":\"Autre\",\"enregistrements_plein\":\"pause\",\"enregistrements_max_pct\":70}");
    st_vigie_free(st_vigie_new(d));
    rc2 = relire(d, ST_VIGIE_FILE);
    C_CHECK(lu_par_rc2(rc2) && st_vigie_settings_load(d, &r, &e) && r.enregistrements_plein == ST_PLACE_PAUSER &&
                r.enregistrements_max_pct == 70 && !strcmp(r.commune, "Autre"),
            "carte pleine : clés retirées de vigie.json au démarrage");
    sj_free(rc2);
    /* Fichier abîmé, valeur inconnue : choix d'origine, les autres réglages restent, et c'est dit. */
    static const char *const MAL[] = {"", "{", "[]", "\"effacer\"", "{\"enregistrements_plein\":\"vider\"}", "{\"enregistrements_plein\":1}",
                                      "{\"enregistrements_plein\":null}", "{\"enregistrements_plein\":\"Effacer\"}"};
    for (size_t k = 0; k < sizeof MAL / sizeof MAL[0]; k++) {
        poser(d, ST_VIGIE_AJOUTS, MAL[k]);
        e.len = 0;
        C_CHECK(st_vigie_settings_load(d, &r, &e) && r.enregistrements_plein == ST_PLACE_CHOIX_ORIGINE && !r.enregistrements_plein_choisi &&
                    r.enregistrements_max_pct == 95 && !strcmp(r.commune, "Autre") && e.len,
                "carte pleine : fichier abîmé, choix d'origine");
    }
    poser(d, ST_VIGIE_AJOUTS, "{\"enregistrements_plein\":\"effacer\",\"enregistrements_max_pct\":20}");
    e.len = 0;
    C_CHECK(st_vigie_settings_load(d, &r, &e) && r.enregistrements_plein == ST_PLACE_EFFACER && r.enregistrements_max_pct == 95 && e.len,
            "carte pleine : seuil refusé, seuil d'origine");
    /* vigie.json abîmé : le choix, dans son fichier, reste. */
    put_text(d, ST_VIGIE_FILE, "{");
    C_CHECK(!st_vigie_settings_load(d, &r, &e) && r.enregistrements_plein == ST_PLACE_EFFACER && r.age_max_s == 10, "carte pleine : vigie.json abîmé, choix gardé");
    /* Choix d'origine fait exprès : écrit, il tient même si l'origine change un jour. */
    C_CHECK(regle(&r, "{\"enregistrements_plein\":\"pause\"}") && st_vigie_settings_save(d, &r) && lit(d, ST_VIGIE_AJOUTS, "\"pause\"") &&
                st_vigie_settings_load(d, &s, &e) && s.enregistrements_plein == ST_PLACE_PAUSER && s.enregistrements_plein_choisi,
            "carte pleine : « pause » choisi exprès");
    /* Fichier de réglages gardé ailleurs : rien de plus si personne n'a choisi. */
    st_vigie_settings_default(&s);
    sj *x = st_vigie_settings_export(&s), *y = st_vigie_settings_export(&r);
    C_CHECK(x && y && !sj_get(x, "enregistrements_plein") && !sj_get(x, "enregistrements_max_pct") && sj_get(y, "enregistrements_plein") &&
                !sj_get(y, "enregistrements_max_pct"),
            "carte pleine : export");
    sj_free(x);
    sj_free(y);
    /* Chaque passage à « effacer » se compte : l'avertissement repart. */
    put_text(d, ST_VIGIE_FILE, "{}");
    st_vigie *v = st_vigie_new(d);
    if (v) {
        const char *const T[] = {"{\"enregistrements_plein\":\"effacer\"}", "{\"enregistrements_plein\":\"effacer\"}",
                                 "{\"enregistrements_plein\":\"pause\"}", "{\"enregistrements_plein\":\"effacer\"}"};
        const uint32_t tours[] = {1, 1, 1, 2};
        for (size_t k = 0; k < 4; k++) {
            sj *pt = sj_parse(T[k], strlen(T[k]));
            C_CHECK(pt && st_vigie_apply(v, pt, 1796000000000LL, &e) && st_vigie_place(v).tour == tours[k] &&
                        st_vigie_place(v).choix == (k == 2 ? ST_PLACE_PAUSER : ST_PLACE_EFFACER),
                    "carte pleine : choix en vigueur");
            sj_free(pt);
        }
        st_vigie_free(v);
    }
    /* La date de chaque changement se garde avec le choix : l'avertissement repart, même après un redémarrage. */
    if ((v = st_vigie_new(d))) {
        const char *const T[] = {"{\"commune\":\"Ici\"}", "{\"enregistrements_plein\":\"pause\"}", "{\"enregistrements_plein\":\"effacer\"}",
                                 "{\"enregistrements_max_pct\":80}", "{\"enregistrements_max_pct\":80,\"enregistrements_choisi_ms\":5}",
                                 "{\"enregistrements_max_pct\":90}"};
        const bool change[] = {false, true, true, true, false, true};
        uint64_t avant_ms = st_vigie_place(v).choisi;
        for (size_t k = 0; k < sizeof T / sizeof *T; k++) {
            sj *pt = sj_parse(T[k], strlen(T[k]));
            C_CHECK(pt && st_vigie_apply(v, pt, 1796000000000LL, &e), "carte pleine : réglage enregistré");
            sj_free(pt);
            uint64_t ms = st_vigie_place(v).choisi;
            C_CHECK(change[k] ? ms > avant_ms : ms == avant_ms, "carte pleine : date du choix, neuve s'il a changé");
            C_CHECK(st_vigie_settings_load(d, &r, &e) && r.enregistrements_choisi_ms == ms, "carte pleine : date du choix gardée");
            avant_ms = ms;
        }
        sj *o = st_vigie_settings_export(st_vigie_get_settings(v)), *j = st_vigie_settings_json(st_vigie_get_settings(v));
        C_CHECK(o && j && !sj_get(o, "enregistrements_choisi_ms") && !sj_get(j, "enregistrements_choisi_ms"),
                "carte pleine : date du choix ni exportée ni montrée");
        sj_free(o);
        sj_free(j);
        st_vigie_free(v);
    }
    free(avant);
    ge_ds_free(&e);
    rm_rf(d);
    free(d);
}

/* Cinq minutes par point. La configuration et le ciel sont fictifs. */
static bool signal_state(st_vigie *v, const st_config *cfg, const char *state, double ref, double cn0)
{
    sj *o = st_vigie_identity(v, cfg, nullptr, 0, nullptr);
    const sj *pipes = o ? sj_get(o, "pipelines") : nullptr;
    const sj *w = pipes ? sj_get(sj_at(pipes, 0), "signal_watch") : nullptr;
    const char *s = nullptr;
    size_t n = 0;
    double m, r;
    bool ok = w && sj_as_str(sj_get(w, "state"), &s, &n) && n == strlen(state) && !memcmp(s, state, n) &&
              !sj_get(sj_at(pipes, 1), "signal_watch") &&
              (!ref || (sj_as_f64(sj_get(w, "reference"), &r) && r == ref)) &&
              (!cn0 || (sj_as_f64(sj_get(w, "cn0"), &m) && m == cn0));
    sj_free(o);
    return ok;
}

static void c_signal_watch(void)
{
    char *d = tmpdir();
    if (!d) return;
    st_vigie *v = st_vigie_new(d);
    C_CHECK(v != nullptr, "conseiller : initialisation");
    if (!v) { rm_rf(d); free(d); return; }
    st_input src[] = {{.kind = ST_IN_FILE, .path = "base.rtcm"}, {.kind = ST_IN_FILE, .path = "bis.rtcm"}};
    st_input lien = {.kind = ST_IN_CHAIN, .id = "base"};
    st_pipeline pp[] = {{.id = "base", .inputs = src, .n_inputs = 2},
                        {.id = "derivee", .inputs = &lien, .n_inputs = 1}};
    st_config cfg = {.pipelines = pp, .n_pipelines = 2};
    st_cnr m[] = {{"1C", 45}, {"2W", 60}};
    st_sat_view sky[] = {{.sat = "G01"}, {.sat = "G02"}, {.sat = "G03"}, {.sat = "G04"}};
    for (size_t j = 0; j < 4; ++j) {
        sky[j].sys = "G";
        sky[j].cnr = m;
        sky[j].n_cnr = 2;
    }
    st_input_status in[2] = {{.state = "receiving", .has_last_frame_ms = true},
                             {.state = "receiving", .has_last_frame_ms = true}};
    st_pipeline_status p = {.id = "base", .inputs = in, .n_inputs = 2, .has_active_input = true,
                            .n_sky = 4, .sky = sky};
    const int64_t t0 = 1796000100000LL;
    C_CHECK(signal_state(v, &cfg, "unknown", 0, 0), "conseiller : aucune mesure, aucun diagnostic de panne");
    const char *const states[] = {"learning", "stable", "watch", "watch", "minor", "minor", "minor", "major",
                                  "stable", "unknown", "unknown", "learning"};
    for (int k = 0; k <= 23 * 30; ++k) {
        int i = k / 30;
        int64_t t = t0 + k * ST_VIGIE_STEP_MS;
        m[0].cnr = i == 3 ? 54 : i >= 13 && i < 16 ? 40 : i >= 16 && i < 19 ? 35 : 45;
        p.active_input = i >= 21 ? 1 : 0;
        sky[0].has_el = i == 20;
        sky[0].el = 8;
        in[p.active_input].bytes++;
        in[p.active_input].last_frame_ms = i == 21 ? t - 120000 : t;
        st_vigie_sample(v, t, nullptr, &p, 1, nullptr);
        if (k % 30 == 0 && i >= 12) {
            double cn0 = i <= 13 || i == 20 || i == 23 ? 45 : i <= 16 ? 40 : i <= 19 ? 35 : 0;
            C_CHECK(signal_state(v, &cfg, states[i - 12], i >= 13 && i <= 20 ? 45 : 0, cn0),
                    "conseiller : médiane L1, persistance, rétablissement, élévation et changement de source");
        }
    }
    src[1].kind = ST_IN_NTRIP;
    sj *id = st_vigie_identity(v, &cfg, nullptr, 0, nullptr);
    const sj *remote = id ? sj_at(sj_get(id, "pipelines"), 0) : nullptr;
    bool neighbour = false;
    C_CHECK(remote && sj_as_bool(sj_get(remote, "neighbour"), &neighbour) && neighbour &&
                !sj_get(remote, "signal_watch"), "conseiller : pas de diagnostic local de la base voisine");
    sj_free(id);
    src[1].kind = ST_IN_FILE;
    st_vigie_clock_step(v, 4140000);
    C_CHECK(signal_state(v, &cfg, "unknown", 0, 0), "conseiller : référence invalidée au saut d'horloge");
    sj *patch = sj_obj();
    ge_ds e = {0};
    C_CHECK(patch && sj_set(patch, "historiques", sj_bool(false)) && st_vigie_apply(v, patch, t0 + 8640000, &e) &&
                signal_state(v, &cfg, "off", 0, 0), "conseiller : aucun apprentissage sans historiques");
    ge_ds_free(&e);
    sj_free(patch);
    st_vigie_free(v);
    rm_rf(d);
    free(d);
}

void run_c_vigie(void)
{
    c_signal_watch();
    c_age_max();
    c_place_seuil();
    c_place_choix();
    c_rx_experimentaux();
    c_reglages_lieu_duree();
    c_reglages_changements();
    c_vigie_ciel();
    c_vigie_constellations();
    c_vigie_24h();
    c_vigie_24h_remplacement();
    c_vigie_dispo();
    c_vigie_continuite();
    c_vigie_dispo_bornes();
    c_profiles();
    c_vigie_hub();
    c_histo_fichiers();
    c_vigie_reglages();
    c_vigie_retour_rc2();
    c_vigie_cle_inconnue();
    c_vigie_illisible();
    c_vigie_identite();
    c_vigie_envois();
    c_campagne();
    c_vigie_sauvegardes();
    c_vigie_purge();
    c_records_en_cours();
    c_vigie_purge_envois();
    c_vigie_acces();
    c_vigie_acces_connexions();
    c_vigie_effacements_separes();
    c_vigie_ecart();
    c_permanence();
    c_vigie_flux_compteurs(); /* groupe « flux » */
    c_vigie_flux_coupures();
    c_etat_gga();
    c_etat_rover();
    c_etat_references();
    c_vigie_purge_apercu();
    c_vigie_sauvegarde_creer();
    c_vigie_maj_historique();
    c_vigie_maj_accord();
    c_vigie_journaux();
}
