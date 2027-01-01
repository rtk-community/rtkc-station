/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C : modifier un enregistrement suspendu ne le remet pas en marche (écart
 * voulu avec le Rust, dont recording_set perd « enabled = false »). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_config.h"
#include "station/st_json.h"
#include "station/st_settings.h"
#include "st_th_dir.h"

void run_c_enregistrement(void);

/* Chaîne a : RINEX suspendu, RTCM brut suspendu, RINEX en marche ; chaîne b : RINEX suspendu. */
static const char CONF[] = "[station]\nname = \"Essai\"\n\n"
                           "[[pipeline]]\nid = \"a\"\n"
                           "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9001\"\n"
                           "[[pipeline.output]]\nkind = \"rinex\"\ndir = \"ra\"\nkeep_days = 90\nenabled = false\n"
                           "[[pipeline.output]]\nkind = \"file\"\ndir = \"fa\"\nkeep_days = 14\nenabled = false\n"
                           "[[pipeline.output]]\nkind = \"rinex\"\ndir = \"ra2\"\nkeep_days = 30\n"
                           "[[pipeline]]\nid = \"b\"\n"
                           "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9002\"\n"
                           "[[pipeline.output]]\nkind = \"rinex\"\ndir = \"rb\"\nkeep_days = 60\nenabled = false\n";

/* Applique `js` à station.toml, puis le relit ; faux si l'une des étapes échoue. */
static bool appliquer(const char *path, const char *js, st_config *lue)
{
    sj *v = sj_parse(js, strlen(js));
    st_change ch;
    bool ok = v && st_change_from_json(v, &ch);
    sj_free(v);
    if (!ok) return false;
    ge_ds b = {0}, w = {0}, e = {0};
    int r = st_settings_rewrite(path, ST_MODE_AUTO, &ch, &b, &w, &e);
    st_change_free(&ch);
    ge_ds_free(&b);
    ge_ds_free(&w);
    ge_ds_free(&e);
    if (r != 0) return false;
    size_t n = 0;
    char *t = st_read_small(path, 1 << 20, &n);
    ok = t && st_config_parse(t, n, lue);
    free(t);
    return ok;
}

/* Un enregistrement relu : genre, durée, en marche ou non. */
static bool est(const st_config *c, size_t p, size_t i, int kind, uint32_t jours, bool marche)
{
    if (p >= c->n_pipelines || i >= c->pipelines[p].n_outputs) return false;
    const st_output *o = &c->pipelines[p].outputs[i];
    return (int)o->kind == kind && o->keep_days == jours && st_output_enabled(o) == marche;
}

/* Repartir du même fichier pour chaque refus. Contrôler aussi les octets après l'appel. */
static void refuser_doublon(const char *path, const char *avant, const char *js, const char *quoi)
{
    FILE *f = fopen(path, "w");
    if (!f || fputs(avant, f) < 0 || fclose(f) != 0) {
        C_CHECK(false, "préparation du réglage RINEX");
        return;
    }
    sj *v = sj_parse(js, strlen(js));
    st_change ch;
    bool ok = v && st_change_from_json(v, &ch);
    sj_free(v);
    if (!ok) {
        C_CHECK(false, "demande de réglage RINEX lisible");
        return;
    }
    ge_ds b = {0}, w = {0}, e = {0};
    int r = st_settings_rewrite(path, ST_MODE_AUTO, &ch, &b, &w, &e);
    C_CHECK(r == -1 && e.s && strstr(e.s, "dossier") && strstr(e.s, "RINEX"), quoi);
    size_t n = 0;
    char *texte = st_read_small(path, 1 << 20, &n);
    C_CHECK(texte && n == strlen(avant) && !memcmp(texte, avant, n), "refus sans aucun changement de station.toml");
    free(texte);
    st_change_free(&ch);
    ge_ds_free(&e);
    ge_ds_free(&w);
    ge_ds_free(&b);
}

static void dossiers(const char *d, const char *path)
{
    refuser_doublon(path, CONF, "{\"op\":\"recording_set\",\"pipeline\":\"a\",\"kind\":\"rinex\",\"dir\":\"ra2\"}",
                    "même récepteur et même dossier RINEX");
    refuser_doublon(path, CONF, "{\"op\":\"recording_set\",\"pipeline\":\"b\",\"kind\":\"rinex\",\"dir\":\"./ra2//.\"}",
                    "autre récepteur, même dossier avant création");
    char cible[128], lien[128], js[256];
    snprintf(cible, sizeof cible, "%s/ra2", d);
    snprintf(lien, sizeof lien, "%s/alias", d);
    snprintf(js, sizeof js, "{\"op\":\"recording_set\",\"pipeline\":\"a\",\"kind\":\"rinex\",\"dir\":\"%s\"}", cible);
    refuser_doublon(path, CONF, js, "même dossier en chemin absolu");
    C_CHECK(symlink(".", lien) == 0, "alias du dossier parent");
    refuser_doublon(path, CONF, "{\"op\":\"recording_set\",\"pipeline\":\"b\",\"kind\":\"rinex\",\"dir\":\"alias/ra2\"}",
                    "même dossier à créer sous deux noms du parent");
    C_CHECK(unlink(lien) == 0, "fin du cas du parent");
    C_CHECK(mkdir(cible, 0700) == 0 && symlink(cible, lien) == 0, "alias du dossier en service");
    refuser_doublon(path, CONF, "{\"op\":\"recording_set\",\"pipeline\":\"b\",\"kind\":\"rinex\",\"dir\":\"alias\"}",
                    "même dossier existant par un lien");
    refuser_doublon(path, CONF, "{\"op\":\"recording_set\",\"pipeline\":\"a\",\"index\":2,\"kind\":\"rinex\",\"dir\":\"rb\"}",
                    "un RINEX suspendu garde son dossier");

    char ancien[sizeof CONF + 128];
    snprintf(ancien, sizeof ancien, "%s[[pipeline.output]]\nkind=\"rinex\"\ndir=\"ra2\"\nenabled=false\n", CONF);
    refuser_doublon(path, ancien, "{\"op\":\"output_enable\",\"pipeline\":\"b\",\"index\":1,\"enabled\":true}",
                    "ne pas remettre en service deux sorties dans un ancien dossier partagé");
    st_config c;
    if (appliquer(path, "{\"op\":\"recording_set\",\"pipeline\":\"a\",\"index\":2,\"kind\":\"rinex\","
                        "\"dir\":\"ra2\",\"keep_days\":4}", &c)) {
        C_CHECK(est(&c, 0, 2, ST_OUT_RINEX, 4, true), "un ancien chevauchement ne bloque pas une autre modification");
        st_config_free(&c);
    } else C_CHECK(false, "modifier la durée d'un ancien enregistrement");
    if (appliquer(path, "{\"op\":\"recording_set\",\"pipeline\":\"b\",\"index\":1,\"kind\":\"rinex\","
                        "\"dir\":\"nouveau\",\"keep_days\":9}", &c)) {
        C_CHECK(est(&c, 1, 1, ST_OUT_RINEX, 9, false) && !strcmp(c.pipelines[1].outputs[1].dir, "nouveau"),
                "séparer les dossiers sans rallumer une sortie");
        st_config_free(&c);
    } else C_CHECK(false, "séparer les dossiers d'un ancien réglage");
}

void run_c_enregistrement(void)
{
    char d[] = "/tmp/st-enregistrement-XXXXXX", path[64];
    if (!mkdtemp(d)) {
        C_CHECK(false, "dossier temporaire");
        return;
    }
    snprintf(path, sizeof path, "%s/station.toml", d);
    FILE *f = fopen(path, "w");
    C_CHECK(f && fputs(CONF, f) >= 0 && fclose(f) == 0, "station.toml écrit");
    st_config c;
    if (appliquer(path,
                  "{\"op\":\"recording_set\",\"pipeline\":\"a\",\"index\":0,\"kind\":\"rinex\",\"dir\":\"ra\""
                  ",\"keep_days\":7}",
                  &c)) {
        C_CHECK(est(&c, 0, 0, ST_OUT_RINEX, 7, false), "durée changée : l'enregistrement suspendu le reste");
        C_CHECK(est(&c, 0, 1, ST_OUT_FILE, 14, false) && est(&c, 0, 2, ST_OUT_RINEX, 30, true) &&
                    est(&c, 1, 0, ST_OUT_RINEX, 60, false),
                "durée changée : les autres enregistrements sont gardés tels quels");
        st_config_free(&c);
    } else {
        C_CHECK(false, "durée d'un enregistrement suspendu");
    }
    if (appliquer(path,
                  "{\"op\":\"recording_set\",\"pipeline\":\"a\",\"index\":1,\"kind\":\"rinex\",\"dir\":\"fa\""
                  ",\"keep_days\":14}",
                  &c)) {
        C_CHECK(est(&c, 0, 1, ST_OUT_RINEX, 14, false), "format changé : l'enregistrement suspendu le reste");
        st_config_free(&c);
    } else {
        C_CHECK(false, "format d'un enregistrement suspendu");
    }
    if (appliquer(path,
                  "{\"op\":\"recording_set\",\"pipeline\":\"a\",\"index\":2,\"kind\":\"rinex\",\"dir\":\"ra2\""
                  ",\"keep_days\":8}",
                  &c)) {
        C_CHECK(est(&c, 0, 2, ST_OUT_RINEX, 8, true), "enregistrement en marche : il le reste");
        st_config_free(&c);
    } else {
        C_CHECK(false, "durée d'un enregistrement en marche");
    }
    if (appliquer(path,
                  "{\"op\":\"recording_set\",\"pipeline\":\"b\",\"kind\":\"rtcm\",\"dir\":\"fb\""
                  ",\"keep_days\":5}",
                  &c)) {
        C_CHECK(est(&c, 1, 1, ST_OUT_FILE, 5, true), "enregistrement ajouté : en marche");
        st_config_free(&c);
    } else {
        C_CHECK(false, "enregistrement ajouté");
    }
    if (appliquer(path,
                  "{\"op\":\"output_enable\",\"pipeline\":\"a\",\"index\":0"
                  ",\"enabled\":true}",
                  &c)) {
        C_CHECK(est(&c, 0, 0, ST_OUT_RINEX, 7, true), "reprise demandée (output_enable) : en marche");
        st_config_free(&c);
    } else {
        C_CHECK(false, "reprise d'un enregistrement");
    }
    dossiers(d, path);
    th_rm_rf(d);
}
