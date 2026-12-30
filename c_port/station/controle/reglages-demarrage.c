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
    apply("{\"op\":\"neighbor_add\",\"id\":\"voisine\",\"host\":\"127.0.0.1\",\"mountpoint\":\"TEST\"}",
          nullptr, nullptr);
    load(&cfg);
    CHECK(cfg.n_pipelines == 6 && st_config_receivers(&cfg) == 4);
    st_config_free(&cfg);
    apply(RECEIVER("e", "essai-5"), nullptr, "quatre récepteurs");

    /* Un secours NTRIP dans la chaîne principale laisse le quatrième
     * emplacement libre, comme une chaîne de voisin ou une copie. */
    create("station.toml", "version = 1\n[[pipeline]]\nid='base'\n"
           "[[pipeline.input]]\nkind='serial'\ndevice='essai-1'\n"
           "[[pipeline.input]]\nkind='ntrip'\nhost='127.0.0.1'\nmountpoint='SECOURS'\n");
    apply(RECEIVER("b", "essai-2"), RECEIVER("c", "essai-3"), nullptr);
    load(&cfg);
    CHECK(cfg.pipelines[0].n_inputs == 2 && st_config_receivers(&cfg) == 3);
    cfg.pipelines[0].inputs[1].kind = ST_IN_SERIAL;
    CHECK(st_config_receivers(&cfg) == 4); /* deux récepteurs dans la même chaîne */
    cfg.pipelines[0].inputs[1].role = ST_ROLE_EPHEMERIS;
    CHECK(st_config_receivers(&cfg) == 3);
    st_config_free(&cfg);
    apply(RECEIVER("d", "essai-4"), nullptr, nullptr);
    apply(RECEIVER("e", "essai-5"), nullptr, "quatre récepteurs");
    load(&cfg);
    CHECK(st_config_receivers(&cfg) == 4 && cfg.pipelines[0].inputs[1].kind == ST_IN_NTRIP);
    st_config_free(&cfg);

    /* Une Station déjà au-delà de quatre démarre et garde ses réglages.
     * Seul l'ajout d'un récepteur de plus est refusé. */
    create("station.toml", "version = 1\n[[pipeline]]\nid='a'\n"
           "[[pipeline.input]]\nkind='serial'\ndevice='essai-1'\n[[pipeline.input]]\nkind='serial'\ndevice='essai-2'\n"
           "[[pipeline.input]]\nkind='serial'\ndevice='essai-3'\n[[pipeline]]\nid='b'\n"
           "[[pipeline.input]]\nkind='serial'\ndevice='essai-4'\n[[pipeline.input]]\nkind='serial'\ndevice='essai-5'\n");
    load(&cfg);
    CHECK(st_config_receivers(&cfg) == 5 && st_config_validate(&cfg, ST_MODE_PRO, &err) == ST_VALID_OK);
    ge_ds_free(&err);
    st_config_free(&cfg);
    apply(RECEIVER("c", "essai-6"), nullptr, "quatre récepteurs");
    apply("{\"op\":\"station_name\",\"name\":\"Banc\"}", nullptr, nullptr);
    load(&cfg);
    CHECK(st_config_receivers(&cfg) == 5);
    st_config_free(&cfg);

    /* Ajout manuel du premier récepteur, sans ouvrir de connexion. */
    create("station.toml", empty);
    apply("{\"op\":\"receiver_add\",\"id\":\"manuel\",\"rinex\":true,\"input\":{\"kind\":\"tcp\","
          "\"address\":\"127.0.0.1:61000\"}}", nullptr, nullptr);
    load(&cfg);
    CHECK(cfg.n_pipelines == 1 && cfg.pipelines[0].n_outputs == 1);
    const st_output *manuel = cfg.pipelines[0].outputs;
    CHECK(manuel->kind == ST_OUT_RINEX && !strcmp(manuel->rinex_version, "3.04") &&
          manuel->period == ST_RINEX_DAILY && manuel->interval_s == 30);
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

    /* Numéro de station sur une chaîne neuve, puis sur une table existante. */
    apply("{\"op\":\"position_set\",\"pipeline\":\"base\",\"lat\":48,\"lon\":2,\"h\":120,"
          "\"station_id\":4096}", nullptr, "4095");
    apply("{\"op\":\"position_set\",\"pipeline\":\"base\",\"lat\":48,\"lon\":2,\"h\":120,"
          "\"station_id\":4095}", nullptr, nullptr);
    load(&cfg);
    CHECK(cfg.pipelines[0].has_station && cfg.pipelines[0].station.station_id == 4095);
    st_config_free(&cfg);
    apply("{\"op\":\"position_set\",\"pipeline\":\"base\",\"lat\":47,\"lon\":3,\"h\":99,"
          "\"station_id\":7}", nullptr, nullptr);
    apply("{\"op\":\"position_set\",\"pipeline\":\"b\",\"lat\":46,\"lon\":1,\"h\":100,"
          "\"station_id\":0}", nullptr, nullptr);
    load(&cfg);
    CHECK(cfg.pipelines[0].station.station_id == 4095 && cfg.pipelines[0].station.llh[2] == 99);
    CHECK(cfg.pipelines[1].has_station && cfg.pipelines[1].station.station_id == 0);
    st_config_free(&cfg);

    /* La clé publique de démonstration a le bon format. Aucun paquet n'est installé. */
#define PUBLIC_KEY "ed25519:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="
    apply("{\"op\":\"update_signing_key\",\"key\":\"" PUBLIC_KEY "\"}", nullptr, nullptr);
    apply("{\"op\":\"update_signing_key\",\"key\":\"invalide\"}", nullptr, "Ed25519");
    load(&cfg);
    CHECK(cfg.update_signing_key && !strcmp(cfg.update_signing_key, PUBLIC_KEY));
    sj *settings = st_settings_view(&cfg, ST_MODE_PRO, false, ".", nullptr, nullptr, nullptr, nullptr);
    const char *key;
    size_t n;
    CHECK(settings && sj_as_str(sj_get(sj_get(settings, "station"), "update_signing_key"), &key, &n) &&
          n == sizeof PUBLIC_KEY - 1 && !memcmp(key, PUBLIC_KEY, n));
    sj_free(settings);
    st_config_free(&cfg);
    /* Modifier un délai depuis la vue qui masque les identifiants. */
    apply("{\"op\":\"notify_set\",\"telegram_chat_id\":\"874569012\",\"telegram_token\":\"essai\","
          "\"email_to\":\"a@example.invalid\",\"email_smtp\":\"smtps://127.0.0.1:465\",\"email_user\":\"b@example.invalid\","
          "\"email_password\":\"essai\"}", nullptr, nullptr);
    apply("{\"op\":\"notify_set\",\"quiet_s\":45,\"keep_telegram_chat_id\":true,\"keep_email_user\":true,"
          "\"email_to\":\"a@example.invalid\",\"email_smtp\":\"smtps://127.0.0.1:465\"}", nullptr, nullptr);
    load(&cfg);
    CHECK(cfg.has_notify && cfg.notify.quiet_s == 45 && cfg.notify.email_user && cfg.notify.telegram_chat_id &&
          !strcmp(cfg.notify.email_user, "b@example.invalid") && !strcmp(cfg.notify.telegram_chat_id, "874569012"));
    st_config_free(&cfg);
    /* La page locale ne garde que les champs masqués qui n'ont pas été touchés. */
    apply("{\"op\":\"notify_set\",\"telegram_chat_id\":null,\"keep_email_user\":true,"
          "\"email_to\":\"a@example.invalid\",\"email_smtp\":\"smtps://127.0.0.1:465\"}", nullptr, nullptr);
    load(&cfg);
    CHECK(!cfg.notify.telegram_chat_id && !cfg.notify.telegram_token_file &&
          cfg.notify.email_user && cfg.notify.email_password_file);
    st_config_free(&cfg);
    apply("{\"op\":\"notify_set\",\"email_user\":null,\"email_to\":\"a@example.invalid\","
          "\"email_from\":\"de@example.invalid\","
          "\"email_smtp\":\"smtps://127.0.0.1:465\"}", nullptr, nullptr);
    load(&cfg);
    CHECK(!cfg.notify.email_user && !cfg.notify.email_password_file && cfg.notify.email_to);
    st_config_free(&cfg);
    /* Toutes les adresses masquées à la fois ; en retirer une ne touche pas aux autres. */
    apply("{\"op\":\"notify_set\",\"ntfy\":\"https://ntfy.invalid/a\",\"webhook\":\"https://hook.invalid/b\",\"webhook_token\":\"essai\","
          "\"email_to\":\"a@example.invalid\",\"email_from\":\"de@example.invalid\",\"email_smtp\":\"smtps://127.0.0.1:465\"}", nullptr, nullptr);
    apply("{\"op\":\"notify_set\",\"quiet_s\":60,\"keep_ntfy\":true,\"keep_webhook\":true,\"keep_email_to\":true,"
          "\"keep_email_from\":true,\"email_smtp\":\"smtps://127.0.0.1:465\"}", nullptr, nullptr);
    load(&cfg);
    CHECK(cfg.notify.quiet_s == 60 && !strcmp(cfg.notify.ntfy, "https://ntfy.invalid/a") &&
          !strcmp(cfg.notify.webhook, "https://hook.invalid/b") && cfg.notify.webhook_token_file &&
          !strcmp(cfg.notify.email_to, "a@example.invalid") && !strcmp(cfg.notify.email_from, "de@example.invalid"));
    st_config_free(&cfg);
    apply("{\"op\":\"notify_set\",\"keep_ntfy\":true,\"webhook\":null}", nullptr, nullptr);
    load(&cfg);
    CHECK(cfg.notify.ntfy && !cfg.notify.webhook && !cfg.notify.webhook_token_file && !cfg.notify.email_to && !cfg.notify.email_from);
    st_config_free(&cfg);
    printf("Réglages de démarrage : %zu contrôles OK\n", checks);
    return 0;
}
