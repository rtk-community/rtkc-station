/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Fichiers jetables dans le dossier du banc. Aucun port n'est ouvert. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_settings.h"
#include "station/st_state.h"
#include "station/st_valid.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char empty[] = "version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = \"127.0.0.1:22790\"\n";
static size_t checks;
#define CHECK(test) do { assert(test); checks++; } while (0)
#define RECEIVER(id, port) "{\"op\":\"receiver_add\",\"id\":\"" id "\",\"input\":{\"kind\":\"serial\",\"device\":\"" port "\"}}"

static void validate(const char *text, bool expected)
{
    st_config c;
    ge_ds e = {0};
    assert(st_config_parse(text, strlen(text), &c));
    CHECK((st_config_validate(&c, ST_MODE_PRO, &e) == ST_VALID_OK) == expected);
    if (!expected) CHECK(e.s && !strcmp(e.s, "aucune chaîne [[pipeline]] déclarée"));
    ge_ds_free(&e);
    st_config_free(&c);
}

static void create(const char *file, const char *content)
{
    FILE *f = fopen(file, "w");
    assert(f && fputs(content, f) >= 0 && !fclose(f));
}

static size_t contents(char *buf, size_t cap)
{
    FILE *f = fopen("station.toml", "r");
    assert(f);
    size_t n = fread(buf, 1, cap, f);
    assert(n < cap && feof(f) && !fclose(f));
    return n;
}

static void load(st_config *c)
{
    char buf[8192];
    size_t n = contents(buf, sizeof buf);
    assert(st_config_parse(buf, n, c));
}

static void parse(const char *text, st_change *c)
{
    sj *o = sj_parse(text, strlen(text));
    assert(o && st_change_from_json(o, c));
    sj_free(o);
}

static void apply(const char *one, const char *two, const char *refusal)
{
    st_change c[2];
    ge_ds backup = {0}, what = {0}, err = {0};
    char before[8192], after[8192];
    size_t n = contents(before, sizeof before);
    parse(one, c);
    if (two) parse(two, c + 1);
    int rc = two ? st_settings_rewrite_many("station.toml", ST_MODE_PRO, c, 2, nullptr, 0, &backup, &what, &err)
                 : st_settings_rewrite("station.toml", ST_MODE_PRO, c, &backup, &what, &err);
    if (refusal) {
        CHECK(rc == -1 && err.s && strstr(err.s, refusal));
        CHECK(!backup.len && contents(after, sizeof after) == n && !memcmp(before, after, n));
    } else {
        if (rc) fprintf(stderr, "%s\n", err.s ? err.s : "écriture impossible");
        CHECK(!rc && backup.len && what.len);
    }
    st_change_free(c);
    if (two) st_change_free(c + 1);
    ge_ds_free(&backup);
    ge_ds_free(&what);
    ge_ds_free(&err);
}

int main(void)
{
    st_mode_herite_set(true);
    validate(empty, false);
    st_mode_herite_set(false);
    validate(empty, true);
    validate("version=1\n", false);
    validate("[station]\nauto_receivers=false\n", false);
    validate("[station]\nauto_receivers=true\n[hub]\nurl='http://127.0.0.1:22005'\ntoken_file='absent'\n", false);
    st_health h;
    CHECK(st_overall_health(nullptr, 0, 0, &h));
    CHECK(!strcmp(h.why, "aucun récepteur : branchez-en un"));
    free(h.why);
    create("station.toml", empty);
    create("station.toml.neuve", empty);
    st_config cfg;
    load(&cfg);
    ge_ds text = {0}, err = {0};
    CHECK(!st_settings_factory_text(&cfg, &text, &err) && !text.len && err.s && !strcmp(err.s, "aucun récepteur à garder"));
    ge_ds_free(&text);
    ge_ds_free(&err);
    st_config_free(&cfg);

    apply("{\"op\":\"receiver_add\",\"input\":{\"kind\":\"serial\",\"device\":\"essai-1\"}}", nullptr, nullptr);
    load(&cfg);
    CHECK(cfg.n_pipelines == 1 && !strcmp(cfg.pipelines[0].id, "base"));
    CHECK(!cfg.pipelines[0].has_station && !cfg.pipelines[0].n_outputs);
    st_config_free(&cfg);
    apply("{\"op\":\"config_restore\",\"name\":\"station.toml.neuve\"}", nullptr, "aucun récepteur");
    apply("{\"op\":\"experimental_add\",\"id\":\"copie\",\"source\":\"base\"}", nullptr, nullptr);
    apply(RECEIVER("b", "essai-2"), RECEIVER("c", "essai-3"), nullptr);
    apply(RECEIVER("d", "essai-4"), RECEIVER("e", "essai-5"), "quatre récepteurs");
    apply(RECEIVER("d", "essai-4"), nullptr, nullptr);
    apply(RECEIVER("e", "essai-5"), nullptr, "quatre récepteurs");
    load(&cfg);
    CHECK(cfg.n_pipelines == 5 && st_config_receivers(&cfg) == 4);
    st_config_free(&cfg);

    /* Choix sur Station neuve, puis clic devenu périmé après le premier ajout. */
    create("station.toml", empty);
    apply("{\"op\":\"receiver_add\",\"rinex\":true,\"input\":{\"kind\":\"serial\","
          "\"device\":\"essai-1\",\"baud\":38400}}", nullptr, nullptr);
    load(&cfg);
    CHECK(cfg.n_pipelines == 1 && !cfg.n_hub && !strcmp(cfg.pipelines[0].id, "base"));
    const st_pipeline *p = &cfg.pipelines[0];
    CHECK(!p->has_station && p->n_inputs == 1 && p->inputs[0].baud == 38400 && p->n_outputs == 1);
    const st_output *o = &p->outputs[0];
    CHECK(o->kind == ST_OUT_RINEX && !strcmp(o->rinex_version, "3.04") && !strcmp(o->dir, "enregistrements/base"));
    CHECK(o->enabled && o->period == ST_RINEX_DAILY && o->interval_s == 30 && o->keep_days == 30);
    CHECK(o->gzip && !o->hatanaka && !o->push);
    st_config_free(&cfg);
    apply("{\"op\":\"receiver_add\",\"rinex\":true,\"input\":{\"kind\":\"serial\","
          "\"device\":\"essai-2\"}}", nullptr, "premier récepteur");
    apply(RECEIVER("b", "essai-2"), nullptr, nullptr);
    load(&cfg);
    CHECK(cfg.n_pipelines == 2 && !cfg.pipelines[1].n_outputs);
    st_config_free(&cfg);
    printf("Réglages de démarrage : %zu contrôles OK\n", checks);
    return 0;
}
