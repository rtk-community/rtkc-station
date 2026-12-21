/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Essais unitaires de la liste des antennes téléchargée (include/station/st_antennes.h) :
 * contrôle de l'adresse, antennes.toml (lecture, écriture, refus), traitement d'un fichier reçu,
 * antennes-igs.json (écriture puis relecture, refus), réglages de la page, vue. Sans réseau : le
 * seul téléchargement lancé vise 127.0.0.1:9 et est abandonné. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <event2/event.h>

#include "station/st_antennes.h"
#include "station/st_netc.h"
#include "station/st_system.h"

static int echecs, essais;
#define VERIFIE(c)                                                                                 \
    do {                                                                                           \
        essais++;                                                                                  \
        if (!(c)) {                                                                                \
            echecs++;                                                                              \
            fprintf(stderr, "%s:%d : échec : %s\n", __FILE__, __LINE__, #c);                       \
        }                                                                                          \
    } while (0)

static bool adresse(const char *s, const char *attendu)
{
    ge_ds n = {0}, e = {0};
    bool ok = st_ant_adresse_valide(s, strlen(s), &n, &e);
    bool bon = attendu ? ok && strcmp(n.s, attendu) == 0 && !e.len : !ok && e.len > 0;
    if (!bon) fprintf(stderr, "adresse %s : %s / %s\n", s, n.s ? n.s : "-", e.s ? e.s : "-");
    ge_ds_free(&n);
    ge_ds_free(&e);
    return bon;
}

static void essai_adresses(void)
{
    VERIFIE(adresse(ST_ANT_ADRESSE_DEFAUT, ST_ANT_ADRESSE_DEFAUT));
    VERIFIE(adresse("http://127.0.0.1:8080/igs20.atx", "http://127.0.0.1:8080/igs20.atx"));
    VERIFIE(adresse("HTTPS://Files.IGS.org/pub/station/general/igs20.atx",
                    "https://files.igs.org/pub/station/general/igs20.atx"));
    VERIFIE(adresse("https://[::1]:443/a.atx?v=1", "https://[::1]/a.atx?v=1"));
    VERIFIE(adresse("https://exemple.fr", "https://exemple.fr/"));
    VERIFIE(adresse("", nullptr));
    VERIFIE(adresse("ftp://files.igs.org/igs20.atx", nullptr));
    VERIFIE(adresse("file:///etc/passwd", nullptr));
    VERIFIE(adresse("javascript:alert(1)", nullptr));
    VERIFIE(adresse("files.igs.org/igs20.atx", nullptr));
    VERIFIE(adresse("https://", nullptr));
    VERIFIE(adresse("https:///x", "https://x/")); /* WHATWG : hôte « x » */
    VERIFIE(adresse("https://exemple.fr/a b", nullptr));
    VERIFIE(adresse("https://exemple.fr/\xc3\xa9", nullptr));
    VERIFIE(adresse("https://exemple.fr/\x01", nullptr));
    VERIFIE(adresse("https://moi:secret@exemple.fr/a", nullptr));
    VERIFIE(adresse("https://moi@exemple.fr/a", nullptr));
    VERIFIE(adresse("https://exemple.fr/a#b", nullptr));
    VERIFIE(adresse("https://exemple.fr:99999/a", nullptr));
    VERIFIE(adresse("https://exe mple.fr/a", nullptr));
    VERIFIE(adresse("https://[::1/a", nullptr));
    VERIFIE(adresse("https://256.0.0.1/a", nullptr));
    char longue[600];
    memset(longue, 'a', sizeof longue);
    memcpy(longue, "https://exemple.fr/", 19);
    longue[512] = '\0';
    VERIFIE(adresse(longue, longue));
    longue[512] = 'a';
    longue[513] = '\0';
    VERIFIE(adresse(longue, nullptr));
    /* Normalisée au-delà de 512 octets (« % » encodés) : refusée. */
    memset(longue + 19, '"', 493);
    longue[512] = '\0';
    VERIFIE(adresse(longue, nullptr));
}

static bool reglages(const char *t, bool ok_attendu, bool tele, const char *adr)
{
    st_ant_reglages r;
    st_ant_reglages_defaut(&r);
    ge_ds e = {0};
    bool ok = st_ant_reglages_texte_lire(t, strlen(t), &r, &e);
    bool bon = ok == ok_attendu && (!ok || (r.telechargement == tele && strcmp(r.adresse, adr) == 0)) &&
               (ok || e.len > 0);
    if (!bon) fprintf(stderr, "réglages %s : %d %s\n", t, ok, e.s ? e.s : "-");
    ge_ds_free(&e);
    return bon;
}

static void essai_reglages(const char *dir)
{
    VERIFIE(reglages("", true, false, ST_ANT_ADRESSE_DEFAUT));
    VERIFIE(reglages("telechargement = true\n", true, true, ST_ANT_ADRESSE_DEFAUT));
    VERIFIE(reglages("# c\ntelechargement = false\nadresse = \"http://127.0.0.1:1/x.atx\"\n", true, false,
                     "http://127.0.0.1:1/x.atx"));
    VERIFIE(reglages("telechargement = \"oui\"\n", false, false, ""));
    VERIFIE(reglages("telechargement = 1\n", false, false, ""));
    VERIFIE(reglages("adresse = 3\n", false, false, ""));
    VERIFIE(reglages("adresse = \"ftp://x/y\"\n", false, false, ""));
    VERIFIE(reglages("autre = 1\n", false, false, ""));
    VERIFIE(reglages("[antennes]\ntelechargement = true\n", false, false, ""));
    VERIFIE(reglages("telechargement = true\ntelechargement = false\n", false, false, ""));
    VERIFIE(reglages("telechargement = tru", false, false, ""));
    /* Écriture puis relecture ; absent : défauts. */
    st_ant_reglages r, l;
    ge_ds e = {0};
    VERIFIE(st_ant_reglages_lire(dir, &l, &e) && !l.telechargement && strcmp(l.adresse, ST_ANT_ADRESSE_DEFAUT) == 0);
    st_ant_reglages_defaut(&r);
    r.telechargement = true;
    strcpy(r.adresse, "https://exemple.fr/a?b=\"c\\d\"");
    ge_ds n = {0};
    VERIFIE(st_ant_adresse_valide(r.adresse, strlen(r.adresse), &n, &e));
    strcpy(r.adresse, n.s);
    ge_ds_free(&n);
    VERIFIE(st_ant_reglages_ecrire(dir, &r));
    VERIFIE(st_ant_reglages_lire(dir, &l, &e) && l.telechargement && strcmp(l.adresse, r.adresse) == 0);
    /* Illisible : faux, défauts (téléchargement éteint). */
    char chemin[600];
    snprintf(chemin, sizeof chemin, "%s/%s", dir, ST_ANT_REGLAGES);
    FILE *f = fopen(chemin, "w");
    if (f) {
        fputs("telechargement = true\ninconnu = 2\n", f);
        fclose(f);
    }
    VERIFIE(!st_ant_reglages_lire(dir, &l, &e) && !l.telechargement);
    VERIFIE(e.s && strstr(e.s, "inconnu"));
    unlink(chemin);
    ge_ds_free(&e);
}

/* Petit ANTEX fabriqué. */
static char *antex(const char *edition, size_t *n)
{
    char *b = malloc(4096);
    if (!b) abort();
    int k = snprintf(b, 4096,
                     "%-60s%s\n%-60s%s\n%-60s%s\n%-60s%s\n%-60s%s\n%-60s%s\n%-60s%s\n%-60s%s\n%-60s%s\n%-60s%s\n%-60s%s\n",
                     "     1.4            M", "ANTEX VERSION / SYST", edition, "COMMENT", "", "END OF HEADER", "",
                     "START OF ANTENNA", "TWIVSP6037L     NONE", "TYPE / SERIAL NO", "   G01", "START OF FREQUENCY",
                     "      0.35     -0.70     48.82", "NORTH / EAST / UP", "", "END OF ANTENNA", "",
                     "START OF ANTENNA", "AERAT1675_120   SPKE", "TYPE / SERIAL NO", "", "END OF ANTENNA");
    *n = (size_t)k;
    return b;
}

static void essai_traiter(const char *dir, struct event_base *base)
{
    st_antennes *a = st_antennes_new(base, dir);
    VERIFIE(a);
    if (!a) return;
    sj *v = st_antennes_vue(a);
    VERIFIE(v && sj_is_null(sj_get(v, "fichier")));
    bool b = true;
    VERIFIE(v && sj_as_bool(sj_get(v, "telechargement"), &b) && !b);
    sj_free(v);
    VERIFIE(st_antennes_liste(a) == nullptr);
    VERIFIE(st_antennes_lancer(a) == ST_ANT_ETEINT);
    /* Refus : rien n'est changé, aucune liste. */
    ge_ds e = {0};
    VERIFIE(!st_antennes_traiter(a, "http://x/igs20.atx", (const uint8_t *)"<html>404</html>", 16, true, &e));
    VERIFIE(e.s && strstr(e.s, "pas un fichier ANTEX"));
    VERIFIE(st_antennes_liste(a) == nullptr);
    e.len = 0;
    size_t n;
    char *t = antex("# igs20_2447.atx", &n);
    VERIFIE(!st_antennes_traiter(a, "http://x/igs20.atx", (const uint8_t *)t, n - 40, true, &e)); /* tronqué */
    VERIFIE(e.s && strstr(e.s, "tronqué"));
    e.len = 0;
    /* Accepté : liste, édition de l'en-tête, empreinte, enregistrée. */
    VERIFIE(st_antennes_traiter(a, "http://x/igs20.atx", (const uint8_t *)t, n, true, &e));
    sj *l = st_antennes_liste(a);
    const sj *ant = l ? sj_get(l, "antennes") : nullptr;
    VERIFIE(ant && sj_len(ant) == 2);
    double x = 0;
    VERIFIE(ant && sj_as_f64(sj_at(sj_get(ant, "TWIVSP6037L     NONE"), 2), &x) && x == 48.82);
    VERIFIE(ant && sj_is_null(sj_get(ant, "AERAT1675_120   SPKE")));
    v = st_antennes_vue(a);
    const sj *f = v ? sj_get(v, "fichier") : nullptr;
    const char *s = nullptr;
    size_t sn = 0;
    VERIFIE(f && sj_as_str(sj_get(f, "edition"), &s, &sn) && strcmp(s, "igs20_2447") == 0);
    VERIFIE(f && sj_as_str(sj_get(f, "sha256"), &s, &sn) && sn == 64);
    uint64_t u = 0;
    VERIFIE(f && sj_as_u64(sj_get(f, "octets"), &u) && u == n);
    VERIFIE(f && sj_as_u64(sj_get(f, "sans_g01"), &u) && u == 1);
    char sha[65];
    if (f && sj_as_str(sj_get(f, "sha256"), &s, &sn) && sn == 64) memcpy(sha, s, 65);
    sj_free(v);
    /* Relu par une nouvelle instance : même liste, même empreinte. */
    st_antennes *b2 = st_antennes_new(base, dir);
    sj *l2 = b2 ? st_antennes_liste(b2) : nullptr;
    VERIFIE(l && l2 && sj_eq(l, l2));
    v = b2 ? st_antennes_vue(b2) : nullptr;
    f = v ? sj_get(v, "fichier") : nullptr;
    VERIFIE(f && sj_as_str(sj_get(f, "sha256"), &s, &sn) && memcmp(s, sha, 64) == 0);
    sj_free(v);
    sj_free(l2);
    st_antennes_free(b2);
    sj_free(l);
    /* Sans édition dans l'en-tête : tirée de l'adresse. */
    free(t);
    t = antex("", &n);
    VERIFIE(st_antennes_traiter(a, "https://x/pub/igs20_2448.atx", (const uint8_t *)t, n, false, &e));
    v = st_antennes_vue(a);
    f = v ? sj_get(v, "fichier") : nullptr;
    VERIFIE(f && sj_as_str(sj_get(f, "edition"), &s, &sn) && strcmp(s, "igs20_2448") == 0);
    sj_free(v);
    VERIFIE(st_antennes_traiter(a, "https://x/igs20.atx", (const uint8_t *)t, n, false, &e));
    v = st_antennes_vue(a);
    f = v ? sj_get(v, "fichier") : nullptr;
    VERIFIE(f && sj_is_null(sj_get(f, "edition")));
    sj_free(v);
    free(t);
    ge_ds_free(&e);
    st_antennes_free(a);
}

static bool etat(st_antennes *a, const char *t)
{
    return st_antennes_etat_lire_texte(a, t, strlen(t));
}

static void essai_etat(const char *dir)
{
    st_antennes *a = st_antennes_new(nullptr, dir);
    VERIFIE(a);
    if (!a) return;
    const char *base = "{\"adresse\":\"https://x/igs20.atx\",\"edition\":\"igs20_2447\",\"version_antex\":\"1.4\","
                       "\"octets\":10,\"telecharge_le\":\"2026-12-14T00:00:00Z\",\"sha256\":\"%s\",\"antennes\":%s}";
    const char *sha = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    char b[1024];
    snprintf(b, sizeof b, base, sha, "{\"A B\":[1,2,3],\"C\":null}");
    VERIFIE(etat(a, b));
    snprintf(b, sizeof b, base, "0123", "{\"A\":null}");
    VERIFIE(!etat(a, b));
    snprintf(b, sizeof b, base, sha, "{}");
    VERIFIE(!etat(a, b));
    snprintf(b, sizeof b, base, sha, "{\"A\":[1,2]}");
    VERIFIE(!etat(a, b));
    snprintf(b, sizeof b, base, sha, "{\"A\":[1,2,\"3\"]}");
    VERIFIE(!etat(a, b));
    snprintf(b, sizeof b, base, sha, "{\"ABCDEFGHIJKLMNOPQRSTU\":null}");
    VERIFIE(!etat(a, b));
    snprintf(b, sizeof b, base, sha, "{\"A \":null}");
    VERIFIE(!etat(a, b));
    snprintf(b, sizeof b, base, sha, "{\"\\u00e9\":null}");
    VERIFIE(!etat(a, b));
    snprintf(b, sizeof b, base, sha, "[]");
    VERIFIE(!etat(a, b));
    VERIFIE(!etat(a, "{"));
    VERIFIE(!etat(a, ""));
    /* La liste reconnue en premier reste en service. */
    sj *l = st_antennes_liste(a);
    VERIFIE(l && sj_len(sj_get(l, "antennes")) == 2);
    sj_free(l);
    st_antennes_free(a);
}

static bool appliquer(st_antennes *a, const char *json, bool ok_attendu)
{
    sj *p = sj_parse(json, strlen(json));
    ge_ds e = {0};
    bool ok = p && st_antennes_appliquer(a, p, &e);
    if (ok != ok_attendu) fprintf(stderr, "appliquer %s : %d %s\n", json, ok, e.s ? e.s : "-");
    bool bon = ok == ok_attendu && (ok || e.len > 0);
    sj_free(p);
    ge_ds_free(&e);
    return bon;
}

static void essai_appliquer(const char *dir, struct event_base *base)
{
    st_antennes *a = st_antennes_new(base, dir);
    VERIFIE(a);
    if (!a) return;
    VERIFIE(appliquer(a, "[]", false));
    VERIFIE(appliquer(a, "{\"telechargement\":1}", false));
    VERIFIE(appliquer(a, "{\"adresse\":\"ftp://x/y\"}", false));
    VERIFIE(appliquer(a, "{\"adresse\":7}", false));
    VERIFIE(appliquer(a, "{\"adresse_defaut\":\"oui\"}", false));
    VERIFIE(appliquer(a, "{\"autre\":true}", false));
    char chemin[600];
    snprintf(chemin, sizeof chemin, "%s/%s", dir, ST_ANT_REGLAGES);
    struct stat st;
    VERIFIE(stat(chemin, &st) != 0); /* refusé : rien d'écrit */
    VERIFIE(appliquer(a, "{\"adresse\":\"http://127.0.0.1:9/igs20.atx\"}", true));
    VERIFIE(stat(chemin, &st) == 0);
    st_ant_reglages r;
    ge_ds e = {0};
    VERIFIE(st_ant_reglages_lire(dir, &r, &e) && !r.telechargement && strcmp(r.adresse, "http://127.0.0.1:9/igs20.atx") == 0);
    /* Allumé sans liste : le téléchargement part (vers 127.0.0.1:9), puis est abandonné. */
    VERIFIE(appliquer(a, "{\"telechargement\":true}", true));
    sj *v = st_antennes_vue(a);
    bool b = false;
    VERIFIE(v && sj_as_bool(sj_get(v, "en_cours"), &b) && b);
    sj_free(v);
    VERIFIE(st_antennes_lancer(a) == ST_ANT_EN_COURS);
    st_netc_abort_all();
    v = st_antennes_vue(a);
    const char *s = nullptr;
    size_t sn;
    VERIFIE(v && sj_as_bool(sj_get(v, "en_cours"), &b) && !b);
    VERIFIE(v && sj_as_str(sj_get(v, "erreur"), &s, &sn) && strstr(s, "abandon"));
    sj_free(v);
    /* Adresse par défaut, éteint. */
    VERIFIE(appliquer(a, "{\"adresse_defaut\":true,\"telechargement\":false,\"adresse\":\"http://autre/x\"}", true));
    VERIFIE(st_ant_reglages_lire(dir, &r, &e) && !r.telechargement && strcmp(r.adresse, ST_ANT_ADRESSE_DEFAUT) == 0);
    ge_ds_free(&e);
    st_antennes_free(a);
    unlink(chemin);
    /* Libération pendant un téléchargement : le résultat arrivé ensuite est ignoré. */
    a = st_antennes_new(base, dir);
    VERIFIE(a && appliquer(a, "{\"adresse\":\"http://127.0.0.1:9/x.atx\",\"telechargement\":true}", true));
    st_antennes_free(a);
    st_netc_abort_all();
    unlink(chemin);
}

int main(void)
{
    char dir[] = "/tmp/st-antennes-XXXXXX";
    if (!mkdtemp(dir)) return 2;
    struct event_base *base = event_base_new();
    if (!base) return 2;
    essai_adresses();
    essai_reglages(dir);
    essai_traiter(dir, base);
    essai_etat(dir);
    char chemin[600];
    snprintf(chemin, sizeof chemin, "%s/%s", dir, ST_ANT_ETAT);
    unlink(chemin);
    essai_appliquer(dir, base);
    snprintf(chemin, sizeof chemin, "%s/journal-etats.jsonl", dir);
    struct stat st;
    VERIFIE(stat(chemin, &st) == 0); /* changements notés au journal des états */
    unlink(chemin);
    event_base_free(base);
    st_netc_cleanup();
    st_log_clear(); /* journal en mémoire (global) rendu */
    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) fprintf(stderr, "nettoyage de %s impossible\n", dir);
    printf("st_antennes : %d vérifications, %d échec(s)\n", essais, echecs);
    return echecs ? 1 : 0;
}
