/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Contrôles propres au C : modifier un enregistrement suspendu ne le remet pas en marche (écart
 * voulu avec le Rust, dont recording_set perd « enabled = false »). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static void ecrire(const char *path, const char *texte)
{
    FILE *f = fopen(path, "w");
    C_CHECK(f && fputs(texte, f) >= 0 && fclose(f) == 0, "station.toml de l'essai écrit");
}

/* Essaie `js` ; le message de refus dans *err (à libérer). */
static int essayer(const char *path, const char *js, ge_ds *err)
{
    sj *v = sj_parse(js, strlen(js));
    st_change ch;
    bool ok = v && st_change_from_json(v, &ch);
    sj_free(v);
    if (!ok) return -9;
    ge_ds b = {0}, w = {0};
    int r = st_settings_rewrite(path, ST_MODE_AUTO, &ch, &b, &w, err);
    st_change_free(&ch);
    ge_ds_free(&b);
    ge_ds_free(&w);
    return r;
}

#define CHAINE_A                                                                                                       \
    "[station]\nname = \"Essai\"\n\n[[pipeline]]\nid = \"a\"\n[[pipeline.input]]\nkind = \"tcp\"\n"                     \
    "address = \"127.0.0.1:9001\"\n[pipeline.station]\n"
#define CASTER_NUL                                                                                                     \
    "{\"op\":\"caster_set\",\"pipeline\":\"a\",\"host\":\"caster.example.org\",\"port\":2101,\"mountpoint\":\"ESSAI\""  \
    ",\"version\":1,\"password\":\"pw\",\"antenna\":\"null\"}"

/* ADVNULLANTENNA avec une position déclarée, sans centre de phase : accepté (le comportement hérité,
 * gardé pour la parité, refuse). Une configuration refusée l'est avec sa raison. */
static void antenne_nulle(const char *path)
{
    static const char POSITION[] = CHAINE_A "llh = [45.0, 3.0, 400.0]\n", FAUX[] = CHAINE_A "station_id = 5000\n";
    bool avant = st_mode_herite();
    for (int herite = 1; herite >= 0; herite--) {
        st_mode_herite_set(herite == 1);
        ge_ds e = {0};
        ecrire(path, FAUX);
        C_CHECK(essayer(path, CASTER_NUL, &e) != 0 && e.s && strstr(e.s, "configuration modifiée refusée") &&
                    (strstr(e.s, "station_id au-delà de 4095") != nullptr) == (herite == 0),
                "configuration refusée : la raison est donnée");
        size_t n = 0;
        char *t = st_read_small(path, 1 << 20, &n);
        C_CHECK(t && !strcmp(t, FAUX), "configuration refusée : station.toml inchangé");
        free(t);
        ge_ds_free(&e);
        ecrire(path, POSITION);
        C_CHECK((essayer(path, CASTER_NUL, &e) == 0) == (herite == 0), "ADVNULLANTENNA sans centre de phase : accepté");
        ge_ds_free(&e);
    }
    st_mode_herite_set(avant);
    size_t n = 0;
    char *t = st_read_small(path, 1 << 20, &n);
    C_CHECK(t && strstr(t, "antenna = \"null\"") && strstr(t, "ESSAI"), "ADVNULLANTENNA : sortie enregistrée");
    free(t);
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
    antenne_nulle(path);
    th_rm_rf(d);
}
