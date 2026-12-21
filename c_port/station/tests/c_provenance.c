/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C : provenance d'une Station pour le programme unique (st_provenance.h). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "../src/st_util.h"
#include "station/st_mode.h"
#include "station/st_files.h"
#include "station/st_json.h"
#include "station/st_provenance.h"
#include "station/st_settings.h"
#include "station/st_valid.h"
#include "station/st_storage_lease.h"

#include "c_port/rtkc_noms.h"

void run_c_provenance(void);

static void ecrire(const char *path, const char *text, mode_t mode)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
        chmod(path, mode);
    }
}

static void c_fichier(void)
{
    C_CHECK(st_prov_parse_file("master\n", 7) == 1, "legacy-edition « master\\n »");
    C_CHECK(st_prov_parse_file("station\n", 8) == 0, "legacy-edition « station\\n »");
    C_CHECK(st_prov_parse_file("master", 6) == -1, "sans fin de ligne : ignoré");
    C_CHECK(st_prov_parse_file("Master\n", 7) == -1, "majuscule : ignoré");
    C_CHECK(st_prov_parse_file("master\n\n", 8) == -1, "ligne en trop : ignoré");
    C_CHECK(st_prov_parse_file("", 0) == -1 && st_prov_parse_file(nullptr, 0) == -1, "vide, nul");
    C_CHECK(st_prov_parse_file("master\0\n", 8) == -1, "octet nul : ignoré");
}

static void c_unite(void)
{
    static const char *const OUI[] = {
        "[Service]\nExecStart=/usr/local/libexec/rtkc/station-launcher.sh /usr/local/bin/rtkc-station-master\n",
        "ExecStart=/usr/local/bin/rtkc-station-master",
        "  ExecStart=/usr/local/bin/rtkc-station-master --config /etc/x.toml\n",
        "\tExecStart=rtkc-station-master\r\n",
        "ExecStart=/a/b/rtkc-station-master\t--x\n",
    };
    static const char *const NON[] = {
        "[Service]\nExecStart=/usr/local/libexec/rtkc/station-launcher.sh /usr/local/bin/rtkc-station\n",
        ("# Édition : rtkc-station (conviviale) ou rtkc-station-master (professionnelle).\n"
         "ExecStart=/usr/local/bin/rtkc-station\n"),
        "#ExecStart=/usr/local/bin/rtkc-station-master\n",
        "ExecStartPre=/usr/local/bin/rtkc-station-master\n",
        "ExecStart=/usr/local/bin/rtkc-station-master2\n",
        "ExecStart=/usr/local/bin/xrtkc-station-master\n",
        "Description=rtkc-station-master\n",
        "",
    };
    for (size_t i = 0; i < sizeof OUI / sizeof *OUI; i++)
        C_CHECK(st_prov_parse_unit(OUI[i], strlen(OUI[i])), "service d'une Master reconnu");
    for (size_t i = 0; i < sizeof NON / sizeof *NON; i++)
        C_CHECK(!st_prov_parse_unit(NON[i], strlen(NON[i])), "service non Master");
    C_CHECK(!st_prov_parse_unit(nullptr, 0), "service nul");
    /* Longueur donnée : le nom coupé par la longueur n'est pas reconnu. */
    const char *u = "ExecStart=/usr/local/bin/rtkc-station-master\n";
    C_CHECK(!st_prov_parse_unit(u, strlen(u) - 3), "nom tronqué par la longueur");
}

static void c_nom(void)
{
    C_CHECK(st_prov_argv0_master("rtkc-station-master"), "argv0 nu");
    C_CHECK(st_prov_argv0_master("/var/lib/rtkc-station/bin/.essai-x/rtkc-station-master"),
            "argv0 d'essai d'une ancienne Master");
    C_CHECK(!st_prov_argv0_master("/usr/local/bin/rtkc-station"), "argv0 Station");
    C_CHECK(!st_prov_argv0_master("rtkc-station-master/"), "dossier");
    C_CHECK(!st_prov_argv0_master(nullptr) && !st_prov_argv0_master(""), "argv0 nul ou vide");
    char *b = st_prov_base_dir("/etc/rtkc-station/station.toml", nullptr);
    C_CHECK(b && !strcmp(b, "/etc/rtkc-station"), "base : dossier de la configuration");
    free(b);
    b = st_prov_base_dir("station.toml", nullptr);
    C_CHECK(b && !strcmp(b, "."), "base : dossier courant");
    free(b);
    b = st_prov_base_dir("/etc/s.toml", "/var/lib/rtkc-station");
    C_CHECK(b && !strcmp(b, "/var/lib/rtkc-station"), "base : STATION_BASE_DIR");
    free(b);
}

static void c_ordre(void)
{
    char tpl[] = "/tmp/st-prov-XXXXXX";
    char *d = mkdtemp(tpl);
    C_CHECK(d != nullptr, "dossier temporaire");
    if (!d) return;
    char unit[128], mt[128], le[192];
    snprintf(unit, sizeof unit, "%s/rtkc-station.service", d);
    snprintf(mt, sizeof mt, "%s/mode-transition", d);
    snprintf(le, sizeof le, "%s/legacy-edition", mt);
    ecrire(unit, "[Service]\nExecStart=/usr/local/libexec/rtkc/station-launcher.sh /usr/local/bin/rtkc-station-master\n",
           0644);
    bool m = true;
    C_CHECK(st_provenance(d, "/usr/local/bin/rtkc-station", nullptr, &m) == ST_PROV_DEFAUT && !m,
            "rien : Station");
    C_CHECK(st_provenance(d, "/usr/local/bin/rtkc-station", unit, &m) == ST_PROV_SERVICE && m,
            "service Master : Master");
    C_CHECK(st_provenance(d, "rtkc-station-master", unit, &m) == ST_PROV_NOM && m, "nom avant service");
    /* Fichier « station » (écrit comme st_mode_remember_edition) : il ne retire pas le mode pro
     * à une Station lancée comme Master (nom ou service), il compte seul sinon. */
    ge_ds err = {0};
    C_CHECK(st_mode_remember_edition(d, ST_MODE_SIMPLE, &err) == 0, "provenance « station » écrite");
    C_CHECK(st_provenance(d, "rtkc-station-master", unit, &m) == ST_PROV_NOM && m,
            "fichier « station », nom Master : Master");
    C_CHECK(st_provenance(d, "/usr/local/bin/rtkc-station", unit, &m) == ST_PROV_SERVICE && m,
            "fichier « station », service Master : Master");
    C_CHECK(st_provenance(d, "/usr/local/bin/rtkc-station", nullptr, &m) == ST_PROV_FICHIER && !m,
            "fichier « station » seul : Station");
    unlink(le);
    C_CHECK(st_mode_remember_edition(d, ST_MODE_PRO, &err) == 0, "provenance « master » écrite");
    struct stat sb;
    C_CHECK(stat(le, &sb) == 0 && (sb.st_mode & 0777) == 0600, "fichier privé (0600)");
    C_CHECK(st_provenance(d, "/usr/local/bin/rtkc-station", nullptr, &m) == ST_PROV_FICHIER && m,
            "fichier « master » sous le nom rtkc-station");
    /* Contenu inattendu : ignoré, on passe aux règles suivantes (rien n'est réécrit). */
    unlink(le);
    ecrire(le, "pro\n", 0600);
    C_CHECK(st_provenance(d, "/usr/local/bin/rtkc-station", unit, &m) == ST_PROV_SERVICE && m,
            "fichier illisible ignoré");
    /* Fichier lisible par d'autres ou lien : refusé par la lecture des secrets, ignoré. */
    unlink(le);
    ecrire(le, "master\n", 0644);
    st_provenance(d, nullptr, nullptr, &m);
    unlink(le);
    char cible[128];
    snprintf(cible, sizeof cible, "%s/ailleurs", d);
    ecrire(cible, "master\n", 0600);
    C_CHECK(symlink(cible, le) == 0, "lien");
    C_CHECK(st_provenance(d, nullptr, nullptr, &m) == ST_PROV_DEFAUT && !m, "lien refusé");
    unlink(le);
    unlink(cible);
    C_CHECK(st_provenance(nullptr, nullptr, nullptr, &m) == ST_PROV_DEFAUT && !m, "tout nul");
    /* Service trop gros : pas lu. */
    FILE *f = fopen(unit, "w");
    if (f) {
        for (int i = 0; i < 70000; i++) fputc('#', f);
        fputs("\nExecStart=/usr/local/bin/rtkc-station-master\n", f);
        fclose(f);
    }
    C_CHECK(st_provenance(d, nullptr, unit, &m) == ST_PROV_DEFAUT && !m, "service de plus de 64 Kio ignoré");
    /* Variables d'environnement : service lu seulement sous systemd (INVOCATION_ID). */
    ecrire(unit, "ExecStart=/usr/local/bin/rtkc-station-master\n", 0644);
    char conf[128];
    snprintf(conf, sizeof conf, "%s/station.toml", d);
    setenv("STATION_UNIT_FILE", unit, 1);
    unsetenv("INVOCATION_ID");
    unsetenv("STATION_BASE_DIR");
    C_CHECK(st_provenance_env(conf, "rtkc-station", &m) == ST_PROV_DEFAUT && !m, "hors systemd : service ignoré");
    setenv("INVOCATION_ID", "0123", 1);
    C_CHECK(st_provenance_env(conf, "rtkc-station", &m) == ST_PROV_SERVICE && m, "sous systemd : service lu");
    unsetenv("INVOCATION_ID");
    unsetenv("STATION_UNIT_FILE");
    unlink(unit);
    rmdir(mt);
    rmdir(d);
    ge_ds_free(&err);
    C_CHECK(strlen(st_prov_source_text(ST_PROV_DEFAUT)) > 0 && strlen(st_prov_source_text(ST_PROV_SERVICE)) > 0,
            "textes des sources");
}

/* Programme unique : mode pro dès le deuxième récepteur (ST_MODE_AUTO). */
static char *config_n(size_t chains, size_t direct, bool secours)
{
    ge_ds t = {0};
    ge_ds_cat(&t, "[station]\nname = 'Banc'\n");
    for (size_t c = 0; c < chains; c++) {
        char b[256];
        snprintf(b, sizeof b, "\n[[pipeline]]\nid = 'c%zu'\n", c);
        ge_ds_cat(&t, b);
        for (size_t i = 0; i < (c == 0 ? direct : 1); i++) {
            snprintf(b, sizeof b, "\n[[pipeline.input]]\nkind = 'tcp'\naddress = '127.0.0.1:%zu'\n", 12001 + 10 * c + i);
            ge_ds_cat(&t, b);
        }
        if (secours && c == 0 && chains > 1) ge_ds_cat(&t, "\n[[pipeline.input]]\nkind = 'chain'\nid = 'c1'\n");
        snprintf(b, sizeof b, "\n[[pipeline.output]]\nkind = 'file'\ndir = 'archives%zu'\n", c);
        ge_ds_cat(&t, b);
    }
    return st_ds_take(&t);
}

static void c_auto(void)
{
    static const struct {
        size_t chains, direct;
        bool secours;
        size_t receivers;
        st_mode mode;
        bool valid_station;
    } CAS[] = {
        {1, 1, false, 1, ST_MODE_SIMPLE, true}, /* un récepteur : simple */
        {2, 1, true, 2, ST_MODE_PRO, true},     /* deux chaînes, secours par chaîne : pro */
        {2, 1, false, 2, ST_MODE_PRO, true},    /* deuxième récepteur branché (chaîne ajoutée) */
        {1, 2, false, 2, ST_MODE_PRO, false},   /* deux récepteurs directs : refusé en Station */
        {1, 4, false, 4, ST_MODE_PRO, false},   /* quatre : pro */
    };
    for (size_t k = 0; k < sizeof CAS / sizeof *CAS; k++) {
        char *t = config_n(CAS[k].chains, CAS[k].direct, CAS[k].secours);
        st_config c;
        bool ok = t && st_config_parse(t, strlen(t), &c);
        C_CHECK(ok, "configuration d'essai lue");
        if (!ok) {
            free(t);
            continue;
        }
        C_CHECK(st_config_receivers(&c) == CAS[k].receivers, "récepteurs comptés (secours `chain` exclu)");
        C_CHECK(st_config_mode(&c, ST_MODE_AUTO) == CAS[k].mode, "mode automatique");
        C_CHECK(st_config_mode(&c, ST_MODE_SIMPLE) == ST_MODE_SIMPLE && st_config_mode(&c, ST_MODE_PRO) == ST_MODE_PRO,
                "éditions données : inchangé (parité Rust)");
        ge_ds e = {0};
        C_CHECK(st_config_validate(&c, ST_MODE_AUTO, &e) == ST_VALID_OK, "programme unique : accepté");
        ge_ds_free(&e);
        C_CHECK((st_config_validate(&c, ST_MODE_SIMPLE, &e) == ST_VALID_OK) == CAS[k].valid_station,
                "édition Station du Rust : inchangé");
        ge_ds_free(&e);
        st_config_free(&c);
        free(t);
    }
    /* Clé `mode` écrite par l'utilisateur : elle l'emporte. */
    char *t = config_n(2, 1, false);
    ge_ds m = {0};
    ge_ds_cat(&m, "mode = 'simple'\n");
    ge_ds_cat(&m, t);
    st_config c;
    if (st_config_parse(m.s, m.len, &c)) {
        C_CHECK(st_config_mode(&c, ST_MODE_AUTO) == ST_MODE_SIMPLE, "mode = 'simple' gardé malgré deux récepteurs");
        st_config_free(&c);
    } else {
        C_CHECK(false, "mode = 'simple' lu");
    }
    ge_ds_free(&m);
    free(t);
    /* Cinq récepteurs : refusés même en pro. */
    t = config_n(1, 5, false);
    if (t && st_config_parse(t, strlen(t), &c)) {
        ge_ds e = {0};
        C_CHECK(st_config_validate(&c, ST_MODE_AUTO, &e) == ST_VALID_ERR && e.s && strstr(e.s, "quatre au plus"),
                "cinq récepteurs refusés");
        ge_ds_free(&e);
        st_config_free(&c);
    }
    free(t);
    /* st_edition_mode : simple tant que le programme unique ne l'a pas demandé. */
    C_CHECK(st_edition_mode(false) == ST_MODE_SIMPLE && st_edition_mode(true) == ST_MODE_PRO, "sans programme unique");
    st_mode_auto_set(true);
    C_CHECK(st_edition_mode(false) == ST_MODE_AUTO && st_edition_mode(true) == ST_MODE_PRO, "programme unique");
    st_mode_auto_set(false);
    C_CHECK(st_edition_mode(false) == ST_MODE_SIMPLE, "remis");
    /* mode::load en mode automatique : station.toml jamais réécrit, provenance « station ». */
    char tpl[] = "/tmp/st-auto-XXXXXX";
    char *d = mkdtemp(tpl);
    if (!d) return;
    char path[128], le[160];
    snprintf(path, sizeof path, "%s/station.toml", d);
    snprintf(le, sizeof le, "%s/mode-transition/legacy-edition", d);
    t = config_n(2, 1, false);
    ecrire(path, t, 0600);
    ge_ds e = {0};
    st_valid v = st_mode_load(path, d, ST_MODE_AUTO, &c, &e);
    C_CHECK(v == ST_VALID_OK && st_config_mode(&c, ST_MODE_AUTO) == ST_MODE_PRO, "chargé en pro (deux récepteurs)");
    if (v == ST_VALID_OK) st_config_free(&c);
    size_t n = 0;
    char *back = st_read_small(path, 1 << 20, &n);
    C_CHECK(back && n == strlen(t) && !memcmp(back, t, n), "station.toml inchangé à l'octet");
    free(back);
    back = st_read_small(le, 64, &n);
    C_CHECK(back && n == 8 && !memcmp(back, "station\n", 8), "provenance « station » retenue");
    free(back);
    free(t);
    ge_ds_free(&e);
    unlink(le);
    char mt[160];
    snprintf(mt, sizeof mt, "%s/mode-transition", d);
    rmdir(mt);
    unlink(path);
    rmdir(d);
}

static void c_majour(void)
{
    /* Parité : sans le drapeau du vrai programme, chaque édition n'accepte que la sienne. */
    C_CHECK(!st_prov_unique(), "drapeau du programme unique éteint par défaut");
    C_CHECK(!strcmp(st_prov_update_edition(true, "master", 6), "master"), "Master : « master » accepté");
    C_CHECK(!strcmp(st_prov_update_edition(false, "station", 7), "station"), "Station : « station » accepté");
    C_CHECK(st_prov_update_edition(true, "station", 7) == nullptr, "Master hors programme unique : « station » refusé");
    C_CHECK(st_prov_update_edition(false, "master", 6) == nullptr, "Station : « master » refusé");
    st_prov_unique_set(true);
    C_CHECK(!strcmp(st_prov_update_edition(true, "station", 7), "station"), "programme unique : Master accepte « station »");
    C_CHECK(!strcmp(st_prov_update_edition(true, "master", 6), "master"), "programme unique : Master accepte « master »");
    C_CHECK(st_prov_update_edition(false, "master", 6) == nullptr, "programme unique : Station refuse toujours « master »");
    C_CHECK(st_prov_update_edition(true, "station\0", 8) == nullptr, "octet nul en trop refusé");
    C_CHECK(st_prov_update_edition(true, "statio", 6) == nullptr, "préfixe refusé");
    C_CHECK(st_prov_update_edition(true, "Station", 7) == nullptr, "majuscule refusée");
    C_CHECK(st_prov_update_edition(true, nullptr, 0) == nullptr, "édition absente refusée");
    C_CHECK(st_prov_update_edition(true, "", 0) == nullptr, "édition vide refusée");
    st_prov_unique_set(false);
}

static void c_noms(void)
{
    C_CHECK(!strcmp(st_prov_nom(true), "Station de RTK Community Master") && !strcmp(st_prov_nom(false), "Station de RTK Community"),
            "noms d'édition hors programme unique (parité)");
    C_CHECK(!strcmp(st_prov_texte("a", "b"), "a"), "texte d'édition hors programme unique");
    /* Deux récepteurs directs en mode simple : message d'édition, puis message du programme unique. */
    char *t = config_n(1, 2, false);
    ge_ds m = {0};
    ge_ds_cat(&m, "mode = 'simple'\n");
    if (t) ge_ds_cat(&m, t);
    st_config c;
    if (t && st_config_parse(m.s, m.len, &c)) {
        ge_ds e = {0};
        C_CHECK(st_config_validate(&c, ST_MODE_SIMPLE, &e) == ST_VALID_ERR && e.s && strstr(e.s, "Station Master"),
                "édition Station : texte du Rust");
        ge_ds_free(&e);
        st_prov_unique_set(true);
        C_CHECK(st_config_validate(&c, ST_MODE_AUTO, &e) == ST_VALID_ERR && e.s && strstr(e.s, "demandent le mode pro") &&
                    !strstr(e.s, "Master"),
                "programme unique : « mode pro », plus de « Master »");
        ge_ds_free(&e);
        C_CHECK(!strcmp(st_prov_nom(true), "RTKC Station") && !strcmp(st_prov_nom(false), "RTKC Station"),
                "programme unique : un seul nom, « RTKC Station »");
        C_CHECK(!strcmp(st_prov_texte("a", "b"), "b"), "programme unique : texte unifié");
        st_prov_unique_set(false);
        st_config_free(&c);
    } else {
        C_CHECK(false, "configuration à deux récepteurs lue");
    }
    ge_ds_free(&m);
    free(t);
}

/* Interrupteur « mode » de la page Réglages (programme unique). */
static int changer_mode(const char *path, const char *mode, ge_ds *e)
{
    char js[96];
    snprintf(js, sizeof js, "{\"op\":\"mode_set\",\"mode\":\"%s\"}", mode);
    sj *v = sj_parse(js, strlen(js));
    st_change ch;
    bool ok = v && st_change_from_json(v, &ch);
    sj_free(v);
    if (!ok) return 99;
    ge_ds b = {0}, w = {0};
    int r = st_settings_rewrite(path, ST_MODE_AUTO, &ch, &b, &w, e);
    st_change_free(&ch);
    ge_ds_free(&b);
    ge_ds_free(&w);
    return r;
}

static char *lire(const char *path)
{
    size_t n = 0;
    return st_read_small(path, 1 << 20, &n);
}

static void c_interrupteur(void)
{
    const char *js = "{\"op\":\"mode_set\",\"mode\":\"pro\"}";
    sj *v = sj_parse(js, strlen(js));
    st_change ch;
    C_CHECK(v && !st_change_from_json(v, &ch), "mode_set refusé hors programme unique (le Rust ne le connaît pas)");
    sj_free(v);
    char d[] = "/tmp/st-interrupteur-XXXXXX";
    if (!mkdtemp(d)) {
        C_CHECK(false, "dossier temporaire");
        return;
    }
    char path[128];
    snprintf(path, sizeof path, "%s/station.toml", d);
    char *t = config_n(1, 2, false); /* deux récepteurs directs : pro seulement */
    ecrire(path, t ? t : "", 0600);
    free(t);
    st_prov_unique_set(true);
    ge_ds e = {0};
    C_CHECK(changer_mode(path, "pro", &e) == 0, "mode pro écrit");
    ge_ds_free(&e);
    char *x = lire(path);
    st_config c;
    C_CHECK(x && !strncmp(x, "mode = \"pro\"\n", 13), "clé `mode` en tête de station.toml");
    if (x && st_config_parse(x, strlen(x), &c)) {
        C_CHECK(c.mode == ST_MODE_PRO, "station.toml relu : mode pro");
        st_config_free(&c);
    } else {
        C_CHECK(false, "station.toml relu");
    }
    int rs = changer_mode(path, "simple", &e);
    C_CHECK(rs == -1 && e.s && strstr(e.s, "mode pro"),
            "mode simple refusé pour deux récepteurs directs, raison donnée");
    ge_ds_free(&e);
    char *y = lire(path);
    C_CHECK(x && y && !strcmp(x, y), "refus : station.toml inchangé");
    free(y);
    free(x);
    C_CHECK(changer_mode(path, "Pro", &e) == -1, "valeur inconnue refusée");
    ge_ds_free(&e);
    C_CHECK(changer_mode(path, "auto", &e) == 0, "retour au mode automatique");
    ge_ds_free(&e);
    x = lire(path);
    C_CHECK(x && !strstr(x, "mode ="), "mode automatique : clé retirée");
    if (x && st_config_parse(x, strlen(x), &c)) {
        C_CHECK(c.mode == ST_MODE_NONE && st_config_mode(&c, ST_MODE_AUTO) == ST_MODE_PRO,
                "automatique : pro (deux récepteurs)");
        st_config_free(&c);
    }
    free(x);
    st_prov_unique_set(false);
    char cmd[160];
    snprintf(cmd, sizeof cmd, "rm -rf -- '%s'", d);
    C_CHECK(system(cmd) == 0, "nettoyage");
}

/* Exemple de configuration livré (deploy/station/station.example.toml) : UN récepteur, mode simple
 * par défaut (AGENTS.md § 1), valide dans les deux modes, et sans le vocabulaire des deux éditions.
 * Lancé depuis c_port/ (make) ; absent (export sans deploy/) : ignoré, dit à voix haute. */
static void c_exemple_un_recepteur(void)
{
    ge_ds t = {0};
    FILE *f = fopen("../deploy/station/station.example.toml", "rb");
    if (!f) {
        fprintf(stderr, "c_provenance : exemple de configuration absent, essai ignoré\n");
        return;
    }
    char buf[4096];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0) ge_ds_sv(&t, (ge_sv){buf, got});
    fclose(f);
    st_config c;
    bool ok = st_config_parse(t.s, t.len, &c);
    C_CHECK(ok, "exemple de configuration lu");
    if (ok) {
        C_CHECK(st_config_receivers(&c) == 1 && c.n_pipelines == 1, "exemple : une seule chaîne, un seul récepteur");
        C_CHECK(c.mode == ST_MODE_NONE, "exemple : pas de clé `mode` active (automatique)");
        C_CHECK(st_config_mode(&c, ST_MODE_AUTO) == ST_MODE_SIMPLE, "exemple : mode simple par défaut");
        ge_ds e = {0};
        C_CHECK(st_config_validate(&c, ST_MODE_AUTO, &e) == ST_VALID_OK, "exemple : valide en automatique");
        ge_ds_free(&e);
        C_CHECK(st_config_validate(&c, ST_MODE_SIMPLE, &e) == ST_VALID_OK, "exemple : valide en mode simple");
        ge_ds_free(&e);
        st_config_free(&c);
    }
    C_CHECK(t.s && !strstr(t.s, "deux éditions") && !strstr(t.s, "Master seulement"),
            "exemple : plus de vocabulaire des deux éditions");
    ge_ds_free(&t);
}

/* Décision du 16/12/2026 : plus de mode simple/pro, tout est pro d'origine. Ces contrôles tournent
 * SANS le mode hérité (comportement de production) ; les contrôles ci-dessus, eux, gardent le mode
 * hérité qui sert à la parité avec l'oracle Rust (qui applique encore simple/pro). */
static void c_exemple_tout_pro(void)
{
    FILE *f = fopen("../deploy/station/station.example.toml", "rb");
    if (!f) return; /* déjà signalé par c_exemple_un_recepteur */
    ge_ds t = {0};
    char buf[4096];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0) ge_ds_sv(&t, (ge_sv){buf, got});
    fclose(f);
    st_config c;
    if (st_config_parse(t.s, t.len, &c)) {
        ge_ds e = {0};
        C_CHECK(st_config_receivers(&c) == 1 && st_config_mode(&c, ST_MODE_AUTO) == ST_MODE_PRO &&
                    st_config_validate(&c, ST_MODE_AUTO, &e) == ST_VALID_OK,
                "tout pro : l'exemple (un récepteur au départ) est valide, sans notion de mode");
        ge_ds_free(&e);
        st_config_free(&c);
    } else {
        C_CHECK(false, "tout pro : exemple lu");
    }
    C_CHECK(t.s && !strstr(t.s, "mode simple") && !strstr(t.s, "mode pro") && !strstr(t.s, "Master"),
            "tout pro : l'exemple ne parle plus de mode ni de Master");
    ge_ds_free(&t);
}

static void c_tout_pro(void)
{
    C_CHECK(!st_mode_herite(), "essai : comportement de production");
    static const struct {
        size_t chains, direct;
        bool secours, valide;
    } CAS[] = {
        {1, 1, false, true},  /* un récepteur : départ de toute installation neuve */
        {2, 1, true, true},   /* deux chaînes, secours par chaîne */
        {1, 2, false, true},  /* deux récepteurs directs : refusé en « Station » du Rust, permis d'origine */
        {1, 4, false, true},  /* quatre */
        {1, 5, false, false}, /* cinq : refusé pour tous */
    };
    for (size_t k = 0; k < sizeof CAS / sizeof *CAS; k++) {
        char *t = config_n(CAS[k].chains, CAS[k].direct, CAS[k].secours);
        st_config c;
        bool ok = t && st_config_parse(t, strlen(t), &c);
        C_CHECK(ok, "tout pro : configuration d'essai lue");
        if (!ok) {
            free(t);
            continue;
        }
        ge_ds e = {0};
        C_CHECK(st_config_mode(&c, ST_MODE_SIMPLE) == ST_MODE_PRO && st_config_mode(&c, ST_MODE_AUTO) == ST_MODE_PRO &&
                    st_config_mode(&c, ST_MODE_PRO) == ST_MODE_PRO,
                "tout pro : le mode effectif est toujours pro, quelle que soit l'édition demandée");
        C_CHECK((st_config_validate(&c, ST_MODE_SIMPLE, &e) == ST_VALID_OK) == CAS[k].valide &&
                    (!CAS[k].valide ? e.s && strstr(e.s, "quatre au plus") : true),
                "tout pro : limite unique de 4 récepteurs, même avec l'ancienne édition « simple »");
        ge_ds_free(&e);
        st_config_free(&c);
        free(t);
    }
    C_CHECK(st_edition_mode(false) == ST_MODE_PRO && st_edition_mode(true) == ST_MODE_PRO, "tout pro : st_edition_mode");
    /* Ancienne clé `mode = "simple"` : acceptée, sans effet, deux récepteurs directs toujours permis. */
    char *t = config_n(1, 2, false);
    ge_ds m = {0};
    ge_ds_cat(&m, "mode = 'simple'\n");
    if (t) ge_ds_cat(&m, t);
    st_config c;
    if (t && st_config_parse(m.s, m.len, &c)) {
        ge_ds e = {0};
        C_CHECK(st_config_mode(&c, ST_MODE_AUTO) == ST_MODE_PRO, "tout pro : mode = 'simple' ignoré");
        C_CHECK(st_config_validate(&c, ST_MODE_AUTO, &e) == ST_VALID_OK, "tout pro : mode = 'simple' + 2 récepteurs : valide");
        ge_ds_free(&e);
        /* Vue des réglages : « pro », pas de carte du mode, pas de plafond de casters, pas d'ajout automatique. */
        sj *v = st_settings_view(&c, ST_MODE_SIMPLE, false, "/tmp", nullptr, nullptr, nullptr, nullptr);
        const char *ms;
        size_t mn;
        C_CHECK(v && sj_as_str(sj_get(v, "mode"), &ms, &mn) && mn == 3 && !memcmp(ms, "pro", 3),
                "tout pro : /api/settings dit « pro »");
        C_CHECK(v && !sj_get(v, "mode_setting"), "tout pro : plus de carte « Mode de la Station » (mode_setting absent)");
        C_CHECK(v && sj_get(v, "max_outputs") && sj_is_null(sj_get(v, "max_outputs")), "tout pro : pas de plafond de casters");
        bool b = true;
        C_CHECK(v && sj_as_bool(sj_get(v, "auto_receivers"), &b) && !b,
                "tout pro : auto_receivers faux (un récepteur branché est proposé, jamais ajouté seul)");
        sj_free(v);
        st_config_free(&c);
    } else {
        C_CHECK(false, "tout pro : configuration à clé mode lue");
    }
    ge_ds_free(&m);
    free(t);
    /* Chargement au démarrage : la clé ancienne ne bloque rien, la configuration reste complète. */
    char tpl[] = "/tmp/st-toutpro-XXXXXX";
    char *d = mkdtemp(tpl);
    if (d) {
        char path[128], le[160], mt[160];
        snprintf(path, sizeof path, "%s/station.toml", d);
        snprintf(le, sizeof le, "%s/mode-transition/legacy-edition", d);
        snprintf(mt, sizeof mt, "%s/mode-transition", d);
        t = config_n(1, 4, false);
        m = (ge_ds){0};
        ge_ds_cat(&m, "mode = 'simple'\n");
        ge_ds_cat(&m, t);
        ecrire(path, m.s, 0600);
        ge_ds e = {0};
        st_valid v = st_mode_load(path, d, ST_MODE_SIMPLE, &c, &e);
        C_CHECK(v == ST_VALID_OK && st_config_receivers(&c) == 4, "tout pro : démarrage avec mode = 'simple' et 4 récepteurs");
        if (v == ST_VALID_OK) st_config_free(&c);
        size_t n = 0;
        char *back = st_read_small(path, 1 << 20, &n);
        C_CHECK(back && n == m.len && !memcmp(back, m.s, n), "tout pro : station.toml jamais réécrit au démarrage");
        free(back);
        ge_ds_free(&e);
        ge_ds_free(&m);
        free(t);
        unlink(le);
        rmdir(mt);
        unlink(path);
        rmdir(d);
    }
    /* L'ancien réglage « mode » est refusé (le fichier reste tel quel). */
    char d2[] = "/tmp/st-toutpro2-XXXXXX";
    if (mkdtemp(d2)) {
        char path[128];
        snprintf(path, sizeof path, "%s/station.toml", d2);
        t = config_n(1, 1, false);
        ecrire(path, t ? t : "", 0600);
        free(t);
        ge_ds e = {0};
        st_prov_unique_set(true); /* `mode_set` n'est lu que par le programme unique */
        int r = changer_mode(path, "simple", &e);
        st_prov_unique_set(false);
        C_CHECK(r == -1 && e.s && strstr(e.s, "plus de mode"), "tout pro : mode_set refusé, raison donnée");
        ge_ds_free(&e);
        char cmd[160];
        snprintf(cmd, sizeof cmd, "rm -rf -- '%s'", d2);
        C_CHECK(system(cmd) == 0, "nettoyage");
    }
}

/* Renommage rtkc (docs/renommage-rtkc.md) : nouveau nom d'appel, anciennes variables, anciens
 * chemins acceptés ; contre-épreuve à chaque fois. */
/* Ancien et nouveau nom de la Station, chacun dans une seule constante. Dans la copie publiée
 * (rtkc-station), la marque a remplacé l'ancien nom par le nouveau : les deux sont égaux, la copie
 * n'a pas d'ancien nom, et les contrôles du repli vérifient ce qui vaut là (le nouveau nom seul). */
static const char NOM_ANCIEN[] = "rtkc-station";
static const char NOM_NOUVEAU[] = "rtkc-station";

static void c_rtkc_noms(void)
{
    const bool sans_ancien = !strcmp(NOM_ANCIEN, NOM_NOUVEAU);
    C_CHECK(st_prov_argv0_rtkc(NOM_NOUVEAU) && st_prov_argv0_rtkc("/usr/local/bin/rtkc-station"),
            "rtkc-station : nouveau nom d'appel reconnu");
    C_CHECK(!st_prov_argv0_rtkc("rtkc-station-master") && !st_prov_argv0_rtkc("/x/rtkc-station2") &&
                !st_prov_argv0_rtkc("xrtkc-station") && !st_prov_argv0_rtkc(nullptr),
            "rtkc-station : mot entier seulement");
    if (!sans_ancien)
        C_CHECK(!st_prov_argv0_rtkc(NOM_ANCIEN), "rtkc-station : l'ancien nom d'appel n'est pas le nouveau");
    C_CHECK(!st_prov_argv0_master("rtkc-station"), "rtkc-station n'est pas un nom Master");

    /* Variables : RTKC_STORAGE_* lues sous l'ancien nom, RTKC_STORAGE_* d'abord. */
    char base[] = "/tmp/c-rtkc-XXXXXX";
    C_CHECK(mkdtemp(base) != nullptr, "dossier jetable");
    char baux[96], p[128];
    snprintf(baux, sizeof baux, "%s/baux", base);
    C_CHECK(mkdir(baux, 0700) == 0, "dossier de baux");
    static const char *const IDS[] = {"maintenance-gate", "archives"};
    for (size_t i = 0; i < 2; i++) {
        snprintf(p, sizeof p, "%s/%s.lock", baux, IDS[i]);
        ecrire(p, "", 0600);
    }
    unsetenv("RTKC_STORAGE_LOCK_DIR");
    unsetenv("RTKC_STORAGE_DATASETS");
    unsetenv("RTKC_STORAGE_LOCK_DIR");
    unsetenv("RTKC_STORAGE_DATASETS");
    ge_ds e = {0};
    C_CHECK(st_storage_leases_from_environment(&e) == 0, "aucune variable : aucun bail");
    setenv("RTKC_STORAGE_LOCK_DIR", baux, 1);
    C_CHECK(st_storage_leases_from_environment(&e) == -1 && e.s && strstr(e.s, "both storage lease settings"),
            "ancien nom seul du dossier : lu (réglage incomplet)");
    ge_ds_free(&e);
    setenv("RTKC_STORAGE_DATASETS", "archives", 1);
    C_CHECK(st_storage_leases_from_environment(&e) == 1, "anciens noms : baux pris");
    st_storage_leases_release();
    ge_ds_free(&e);
    /* contre-épreuve : le nouveau nom passe avant l'ancien (dossier absent : refus) */
    snprintf(p, sizeof p, "%s/absent", base);
    setenv("RTKC_STORAGE_LOCK_DIR", p, 1);
    C_CHECK(st_storage_leases_from_environment(&e) == -1, "RTKC_STORAGE_LOCK_DIR prioritaire");
    ge_ds_free(&e);
    setenv("RTKC_STORAGE_LOCK_DIR", baux, 1);
    setenv("RTKC_STORAGE_DATASETS", "missing", 1);
    C_CHECK(st_storage_leases_from_environment(&e) == -1, "RTKC_STORAGE_DATASETS prioritaire");
    ge_ds_free(&e);
    setenv("RTKC_STORAGE_DATASETS", "archives", 1);
    C_CHECK(st_storage_leases_from_environment(&e) == 1, "nouveaux noms : baux pris");
    st_storage_leases_release();
    ge_ds_free(&e);
    unsetenv("RTKC_STORAGE_LOCK_DIR");
    unsetenv("RTKC_STORAGE_DATASETS");
    unsetenv("RTKC_STORAGE_LOCK_DIR");
    unsetenv("RTKC_STORAGE_DATASETS");

    /* Chemins de la Station (rtkc_chemin_repli) : le nouveau s'il existe, sinon l'ancien. */
    char nouveau[96], ancien[96];
    snprintf(nouveau, sizeof nouveau, "%s/%s", base, NOM_NOUVEAU);
    snprintf(ancien, sizeof ancien, "%s/%s", base, NOM_ANCIEN);
    bool averti = false;
    C_CHECK(!strcmp(rtkc_chemin_repli(nouveau, ancien, &averti), ancien) && !averti,
            "ni l'un ni l'autre : l'ancien défaut (comme le Rust), sans avertissement");
    if (sans_ancien) {
        /* Copie publiée : un seul nom, donc un seul dossier ; présent, il est pris sans avertissement. */
        C_CHECK(!strcmp(rtkc_chemin_repli(nouveau, nouveau, &averti), nouveau) && !averti,
                "sans ancien nom, rien : le chemin du nouveau nom, sans avertissement");
        C_CHECK(mkdir(nouveau, 0700) == 0, "dossier du nouveau nom");
        C_CHECK(!strcmp(rtkc_chemin_repli(nouveau, nouveau, &averti), nouveau) && !averti,
                "sans ancien nom, dossier présent : pris, sans avertissement");
    } else {
        C_CHECK(mkdir(ancien, 0700) == 0, "ancien dossier");
        C_CHECK(!strcmp(rtkc_chemin_repli(nouveau, ancien, &averti), ancien) && averti, "ancien seul : repli averti");
        C_CHECK(mkdir(nouveau, 0700) == 0, "nouveau dossier");
        C_CHECK(!strcmp(rtkc_chemin_repli(nouveau, ancien, &averti), nouveau), "les deux : le nouveau passe");
        rmdir(ancien);
    }
    rmdir(nouveau);
    for (size_t i = 0; i < 2; i++) {
        snprintf(p, sizeof p, "%s/%s.lock", baux, IDS[i]);
        unlink(p);
    }
    rmdir(baux);
    rmdir(base);
}

void run_c_provenance(void)
{
    c_exemple_un_recepteur();
    c_interrupteur();
    c_noms();
    c_majour();
    c_auto();
    c_fichier();
    c_unite();
    c_nom();
    c_ordre();
    c_rtkc_noms();
    st_mode_herite_set(false);
    c_tout_pro();
    c_exemple_tout_pro();
    st_mode_herite_set(true);
}
