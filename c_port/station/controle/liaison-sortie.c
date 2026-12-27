/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Remplacement sur disque dans le répertoire jetable du banc. Aucun port ouvert. */
#include "station/st_settings.h"
#include "station/st_provenance.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void load(st_config *cfg)
{
    ge_ds err = {0};
    assert(!st_config_load("station.toml", cfg, &err));
    ge_ds_free(&err);
}

static void pair(char *url, char *host, char *mount, bool local, bool replace, bool conflict)
{
    char fp[65];
    st_config cfg;
    load(&cfg);
    assert(st_config_fingerprint(&cfg, fp));
    st_config_free(&cfg);
    st_hub_caster c = {.pipeline = "base", .host = host, .port = 2101, .mountpoint = mount,
                       .user = replace ? "nouveau" : "ancien", .password = "fictif"};
    st_hub_paired p = {.pipeline = c.pipeline, .url = url, .token = "st1.banc",
                       .ca_pem = "-----BEGIN CERTIFICATE-----",
                       .signing_key = "ed25519:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=",
                       .replace = replace, .local_identity = local, .expected_config = fp,
                       .casters = &c, .n_casters = 1};
    ge_ds backup = {0}, what = {0}, err = {0};
    int rc = st_settings_rewrite_paired("station.toml", ST_MODE_PRO, &p, &backup, &what, &err);
    if (conflict) {
        assert(rc == -1 && err.s && strstr(err.s, "déjà alimenté") && !backup.len);
        load(&cfg);
        char after[65];
        assert(st_config_fingerprint(&cfg, after) && !strcmp(fp, after));
        st_config_free(&cfg);
    } else {
        assert(rc == 0 && backup.len && what.len);
    }
    ge_ds_free(&backup);
    ge_ds_free(&what);
    ge_ds_free(&err);
}

/* Le plafond historique est actif uniquement pendant ce contrôle. La même
 * réponse n'ajoute pas une quatrième sortie et ne perd pas la troisième. */
static void limit(const st_config *cfg, char *url, char *host)
{
    char *id = "base";
    st_pair_base base = {.pipeline = id, .mountpoint = "PLAFOND", .token = "st1.banc",
                         .source_user = "nouveau", .source_password = "fictif"};
    st_pair_binding b = {.url = url, .ca_pem = "-----BEGIN CERTIFICATE-----",
                         .update_signing_key = "ed25519:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=",
                         .bases = &base, .n_bases = 1, .caster_port = 2101};
    char fp[65];
    st_mode_herite_set(true);
    assert(st_config_mode(cfg, ST_MODE_SIMPLE) == ST_MODE_SIMPLE);
    assert(st_config_fingerprint(cfg, fp));
    st_hub_paired p;
    assert(st_pair_paired_change(cfg, ST_MODE_SIMPLE, &id, 1, true, fp, &b, &p) == 1);
    assert(!p.n_casters && !p.local_identity);
    st_hub_paired_free(&p);
    st_config unlinked = *cfg;
    unlinked.n_hub = 0;
    assert(st_pair_paired_local(&unlinked, ST_MODE_SIMPLE, &id, 1, true, fp, &b, &p) == 1);
    assert(!p.n_casters);
    st_hub_paired_free(&p);
    assert(st_pair_paired_local(cfg, ST_MODE_SIMPLE, &id, 1, true, fp, &b, &p) == 1);
    assert(p.n_casters == 1 && p.local_identity && !strcmp(p.casters[0].host, host));
    ge_ds backup = {0}, what = {0}, err = {0};
    assert(!st_settings_rewrite_paired("station.toml", ST_MODE_SIMPLE, &p, &backup, &what, &err));
    st_hub_paired_free(&p);
    st_config after;
    load(&after);
    assert(after.n_pipelines == 2 && after.pipelines[0].n_outputs == 3);
    const st_output *o = after.pipelines[0].outputs;
    assert(!strcmp(o[0].user, "tiers") && !strcmp(o[1].user, "manuel") && !o[1].enabled);
    assert(!strcmp(o[2].host, host) && !strcmp(o[2].mountpoint, "PLAFOND"));
    st_config_free(&after);
    ge_ds_free(&backup);
    ge_ds_free(&what);
    ge_ds_free(&err);
    st_mode_herite_set(false);
}

/* La sortie de la liaison porte un nom, un filtre et un chiffrement choisis par l'utilisateur.
 * same : l'adresse du hub ne change pas. moved : l'utilisateur a déjà mis la nouvelle adresse
 * à la main, l'ancienne liaison ne la désigne plus. */
static void renamed(bool same, bool moved)
{
    FILE *f = fopen("station.toml", "w");
    assert(f);
    assert(fprintf(f, "version=1\n[station]\n[api]\nlisten='127.0.0.1:22790'\n"
                      "[[pipeline]]\nid='base'\n[[pipeline.input]]\nkind='tcp'\naddress='127.0.0.1:23001'\n"
                      "[[pipeline.output]]\nkind='ntrip'\nname='Mon hub'\nhost='%s'\nport=2101\nmountpoint='BASE'\n"
                      "user='ancien'\npassword_file='secrets/caster-base-ancien'\nversion=2\ntls=true\ndrop_types=[1019]\n"
                      "[[hub]]\npipeline='base'\nurl='https://127.0.0.1:8443'\nca_file='secrets/a.pem'\n"
                      "token_file='secrets/a'\n", moved ? "hub.test" : "127.0.0.1") > 0);
    assert(!fclose(f));
    char *host = same ? "127.0.0.1" : "hub.test";
    pair(same ? "https://127.0.0.1:8443" : "https://hub.test", host, "BASE", true, true, false);
    st_config after;
    load(&after);
    assert(after.n_hub == 1 && after.pipelines[0].n_outputs == 1);
    const st_output *o = after.pipelines[0].outputs;
    assert(!strcmp(o->host, host) && !strcmp(o->user, "nouveau") && !strcmp(o->name, "Mon hub"));
    assert(o->tls && o->n_drop == 1 && o->drop_types[0] == 1019);
    assert(!strncmp(o->secret.password_file, "secrets/liaison-source-", 23));
    st_config_free(&after);
}

static void check(bool legacy, bool to_dns, bool rename, bool conflict)
{
    char *ip = "127.0.0.1", *dns = "hub.test";
    char *ip_url = "https://127.0.0.1:8443", *dns_url = "https://hub.test";
    char *host = to_dns ? ip : dns, *next = to_dns ? dns : ip;
    char *url = to_dns ? ip_url : dns_url, *next_url = to_dns ? dns_url : ip_url;
    char *mount = rename ? "BASE-2" : "BASE";
    /* Même point ailleurs, puis même hôte et autre point, puis second récepteur. */
    char *other = conflict ? next : "ailleurs.test";
    FILE *f = fopen("station.toml", "w");
    assert(f);
    assert(fprintf(f, "version=1\n[station]\n[api]\nlisten='127.0.0.1:22790'\n"
                      "[[pipeline]]\nid='base'\n[[pipeline.input]]\nkind='tcp'\naddress='127.0.0.1:23001'\n"
                      "[[pipeline.output]]\nkind='ntrip'\nhost='%s'\nport=2101\nmountpoint='BASE'\n"
                      "user='tiers'\npassword_file='secrets/tiers'\nversion=2\ndrop_types=[1019]\n"
                      "[[pipeline.output]]\nkind='ntrip'\nhost='%s'\nport=2101\nmountpoint='LIBRE'\n"
                      "user='manuel'\npassword_file='secrets/caster-base-manuel'\nversion=2\nenabled=false\n"
                      "[[pipeline]]\nid='toit'\n[[pipeline.input]]\nkind='tcp'\naddress='127.0.0.1:23002'\n"
                      "[[pipeline.output]]\nkind='ntrip'\nhost='%s'\nport=2101\nmountpoint='TOIT'\n"
                      "user='toit'\npassword_file='secrets/liaison-source-toit'\nversion=2\n"
                      "[[hub]]\npipeline='toit'\nurl='%s'\nca_file='secrets/toit.pem'\ntoken_file='secrets/toit'\n",
                   other, host, host, url) > 0);
    assert(!fclose(f));
    /* L'écriture historique et celle de la liaison en un clic ont des fichiers distincts. */
    st_prov_unique_set(!legacy || to_dns);
    pair(url, host, "BASE", !legacy, false, false);
    st_prov_unique_set(true);
    st_config before, after;
    load(&before);
    assert(before.n_pipelines == 2 && before.n_hub == 2 && before.pipelines[0].n_outputs == 3);
    const char *path = before.pipelines[0].outputs[2].secret.password_file;
    const char *prefix = legacy ? "secrets/caster-" : "secrets/liaison-source-";
    assert(path && !strncmp(path, prefix, strlen(prefix)));
    pair(next_url, next, mount, true, true, conflict);
    if (!conflict) {
        load(&after);
        assert(after.n_pipelines == 2 && after.n_hub == 2);
        assert(after.pipelines[0].n_outputs == 3 && after.pipelines[1].n_outputs == 1);
        const st_output *a = after.pipelines[0].outputs, *b = after.pipelines[1].outputs;
        assert(!strcmp(a[0].host, other) && !strcmp(a[0].mountpoint, "BASE") && !strcmp(a[0].user, "tiers"));
        assert(!strcmp(a[0].secret.password_file, "secrets/tiers") && a[0].n_drop == 1 && a[0].drop_types[0] == 1019);
        assert(!strcmp(a[1].host, host) && !strcmp(a[1].mountpoint, "LIBRE") && !a[1].enabled);
        assert(!strcmp(a[1].secret.password_file, "secrets/caster-base-manuel") && !strcmp(a[1].user, "manuel"));
        assert(!strcmp(a[2].host, next) && a[2].port == 2101 && !strcmp(a[2].mountpoint, mount));
        assert(!strcmp(a[2].user, "nouveau") && strcmp(a[2].secret.password_file, path));
        assert(!strcmp(b->host, host) && !strcmp(b->mountpoint, "TOIT") && !strcmp(b->user, "toit"));
        assert(!strcmp(b->secret.password_file, "secrets/liaison-source-toit"));
        assert(!strcmp(after.hub[0].pipeline, "toit") && !strcmp(after.hub[0].url, url));
        assert(!strcmp(after.hub[1].pipeline, "base") && !strcmp(after.hub[1].url, next_url));
        if (!legacy && to_dns) limit(&after, url, host);
        st_config_free(&after);
    }
    st_config_free(&before);
}

int main(void)
{
    check(false, true, false, false);
    check(false, false, false, false);
    check(true, true, false, false);
    check(true, false, false, false);
    check(true, true, true, false);
    check(false, true, false, true);
    renamed(true, false);
    renamed(false, false);
    renamed(false, true);
    puts("Liaison NTRIP, changement d’adresse, plafond, migration et conflit vérifiés.");
    return 0;
}
