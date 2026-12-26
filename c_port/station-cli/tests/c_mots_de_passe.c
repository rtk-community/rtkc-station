/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Mot de passe d'origine (« admin ») reconnu depuis le réseau local seulement : la même suite contre
 * st_api_handle (Station en service) et st_setup_app_handle (assistant), sans réseau, avec l'adresse du
 * pair et les en-têtes choisis. Le reste (disque, journal, autres sites) est dans banc/mots_de_passe.py. */
#define _POSIX_C_SOURCE 200809L
#include <event2/event.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_config.h"
#include "station/st_shared.h"
#include "../src/cli_int.h"

void c_mots_de_passe(void);

static const char LOCAL[] = "192.168.1.20", PUBLIC[] = "203.0.113.7";
#define CHOISI "motdepasse-de-l-essai"

/* Station en service (api) ou assistant (app). */
typedef struct {
    const char *nom;
    st_api *api;
    st_setup_app *app;
    const char *reserve; /* lecture qui demande la session */
} cible;

typedef struct {
    const char *nom, *valeur; /* en-tête de relais, ou nullptr */
    const char *cookie, *basic;
} entetes;

static const char *entete(const void *ctx, const char *nom)
{
    const entetes *h = ctx;
    if (!strcmp(nom, "host")) return "192.168.1.2:8080";
    if (!strcmp(nom, "content-type")) return "application/json";
    if (!strcmp(nom, "cookie")) return h->cookie;
    if (!strcmp(nom, "authorization")) return h->basic;
    return h->nom && !strcmp(nom, h->nom) ? h->valeur : nullptr;
}

/* Statut ; code d'erreur dans code (32 octets), cookie de session dans cookie (256), si demandés. */
static int demander(const cible *c, const char *m, const char *chemin, const char *corps, const char *ip,
                    const entetes *h, char *code, char *cookie)
{
    st_req r = {.method = m, .path = chemin, .body = corps ? corps : "", .body_n = corps ? strlen(corps) : 0,
                .peer_ip = ip, .header = entete, .hctx = h};
    st_resp out;
    if (c->api)
        st_api_handle(c->api, &r, &out);
    else
        st_setup_app_handle(c->app, &r, &out);
    if (code) {
        code[0] = 0;
        const char *p = out.body.s ? strstr(out.body.s, "\"code\":\"") : nullptr;
        if (p) (void)sscanf(p + 8, "%31[a-z_]", code);
    }
    if (cookie) {
        cookie[0] = 0;
        for (size_t k = 0; k < out.nh; k++)
            if (!strcmp(out.h[k].name, "set-cookie")) snprintf(cookie, 256, "%.*s", (int)strcspn(out.h[k].value, ";"), out.h[k].value);
    }
    int st = out.status;
    st_resp_free(&out);
    return st;
}

static int entrer(const cible *c, const char *mdp, const char *ip, const entetes *h, char *code, char *cookie)
{
    char corps[128];
    snprintf(corps, sizeof corps, "{\"password\":\"%s\"}", mdp);
    return demander(c, "POST", "/api/login", corps, ip, h, code, cookie);
}

/* Une demande non locale, « admin » en service : connexion refusée avant tout contrôle, cookie et Basic
 * ignorés, GET /api/login muet sur l'origine. */
static bool refusee(const cible *c, const char *ip, const char *nom, const char *valeur, const char *cookie)
{
    char code[32];
    entetes nu = {.nom = nom, .valeur = valeur};
    entetes ck = {.nom = nom, .valeur = valeur, .cookie = cookie};
    entetes ba = {.nom = nom, .valeur = valeur, .basic = "Basic YWRtaW46YWRtaW4="}; /* admin:admin */
    if (entrer(c, "admin", ip, &nu, code, nullptr) != 403 || strcmp(code, "origine_locale") != 0) return false;
    if (demander(c, "POST", "/api/login", "illisible", ip, &nu, code, nullptr) != 403 || strcmp(code, "origine_locale") != 0) return false;
    if (demander(c, "GET", c->reserve, nullptr, ip, &ck, code, nullptr) != 401 || strcmp(code, "login_required") != 0) return false;
    if (demander(c, "GET", c->reserve, nullptr, ip, &ba, code, nullptr) != 401 || strcmp(code, "login_required") != 0) return false;
    st_req r = {.method = "GET", .path = "/api/login", .body = "", .peer_ip = ip, .header = entete, .hctx = &ck};
    st_resp out;
    if (c->api)
        st_api_handle(c->api, &r, &out);
    else
        st_setup_app_handle(c->app, &r, &out);
    bool ok = out.status == 200 && out.body.s && strstr(out.body.s, "\"logged_in\":false") && !strstr(out.body.s, "origine");
    st_resp_free(&out);
    return ok;
}

static void suite(const cible *c)
{
    char code[32], cookie[256], quoi[160];
    static const entetes RIEN = {0};
#define DIT(cond, ...)                                 \
    do {                                               \
        bool vrai = (cond);                           \
        snprintf(quoi, sizeof quoi, __VA_ARGS__);      \
        C_CHECK(vrai, quoi);                          \
    } while (0)
    DIT(entrer(c, "admin", LOCAL, &RIEN, code, cookie) == 200 && cookie[0], "%s : « admin » depuis le réseau local", c->nom);
    entetes ck = {.cookie = cookie}, ba = {.basic = "Basic YWRtaW46YWRtaW4="};
    DIT(demander(c, "GET", c->reserve, nullptr, LOCAL, &ck, code, nullptr) == 200, "%s : cookie local reconnu", c->nom);
    DIT(demander(c, "GET", c->reserve, nullptr, LOCAL, &ba, code, nullptr) == 200, "%s : Basic local reconnu", c->nom);
    /* Pair public, seul ou avec un en-tête qui prétend le contraire (10.88/16 : réseau des conteneurs). */
    static const char *const LOIN[] = {"203.0.113.7", "2001:db8::7", "10.88.0.1", "0.0.0.0", ""};
    for (size_t k = 0; k < sizeof LOIN / sizeof *LOIN; k++)
        DIT(refusee(c, LOIN[k], nullptr, nullptr, cookie), "%s : « admin » refusé depuis « %s »", c->nom, LOIN[k]);
    static const char *const PRES[] = {"192.168.1.20", "127.0.0.1", "10.0.0.2", "fd00::2"};
    static const char *const RELAIS[] = {"x-forwarded-for", "forwarded", "x-real-ip"};
    static const char *const VALEUR[] = {"", "127.0.0.1", "10.0.0.2"};
    for (size_t e = 0; e < 3; e++)
        for (size_t v = 0; v < 3; v++) {
            DIT(refusee(c, PUBLIC, RELAIS[e], VALEUR[v], cookie), "%s : pair public, %s: %s", c->nom, RELAIS[e], VALEUR[v]);
            for (size_t k = 0; k < sizeof PRES / sizeof *PRES; k++)
                DIT(refusee(c, PRES[k], RELAIS[e], VALEUR[v], cookie), "%s : %s, %s: %s", c->nom, PRES[k], RELAIS[e], VALEUR[v]);
        }
    /* Échecs distants : la connexion locale marche toujours. */
    bool tous = true;
    for (int k = 0; k < 20; k++) {
        char ip[32];
        snprintf(ip, sizeof ip, "203.0.113.%d", k % 4);
        tous = entrer(c, "faux", ip, &RIEN, code, nullptr) == 403 && !strcmp(code, "origine_locale") && tous;
    }
    DIT(tous, "%s : vingt échecs distants, tous « origine_locale »", c->nom);
    DIT(entrer(c, "admin", LOCAL, &RIEN, code, cookie) == 200, "%s : connexion locale après vingt échecs distants", c->nom);
    /* Échecs locaux : la limite habituelle. */
    int st = 0;
    for (int k = 0; k < 12 && st != 429; k++) st = entrer(c, "faux", LOCAL, &RIEN, code, nullptr);
    DIT(st == 429 && !strcmp(code, "login_locked"), "%s : échecs locaux, attente", c->nom);
#undef DIT
}

/* Mot de passe changé : tout redevient possible de loin. */
static void apres_changement(const cible *c)
{
    char code[32], cookie[256];
    static const entetes RIEN = {0};
    C_CHECK(entrer(c, CHOISI, PUBLIC, &RIEN, code, cookie) == 200 && cookie[0], "mot de passe changé : connexion distante");
    entetes ck = {.cookie = cookie};
    C_CHECK(demander(c, "GET", c->reserve, nullptr, PUBLIC, &ck, code, nullptr) == 200, "mot de passe changé : cookie distant");
    C_CHECK(entrer(c, "admin", PUBLIC, &RIEN, code, nullptr) == 403 && !strcmp(code, "login_refused"),
            "mot de passe changé : « admin » n'est plus qu'un mauvais mot de passe");
}

static void retirer(const char *d)
{
    static const char *const N[] = {"secrets/ui-password", "secrets/sessions.json", "journal-etats.jsonl", "diag-demarrages.json", "station.toml"};
    char p[256];
    for (size_t k = 0; k < sizeof N / sizeof *N; k++) {
        snprintf(p, sizeof p, "%s/%s", d, N[k]);
        (void)unlink(p);
    }
    snprintf(p, sizeof p, "%s/secrets", d);
    (void)rmdir(p);
    C_CHECK(rmdir(d) == 0, "dossier d'essai vide à la fin");
}

void c_mots_de_passe(void)
{
    char d[128], toml[160];
    const char *t = getenv("TMPDIR");
    snprintf(d, sizeof d, "%s/station-mdp-XXXXXX", t && strlen(t) < 100 ? t : "/tmp");
    C_CHECK(mkdtemp(d) != nullptr, "dossier d'essai");
    snprintf(toml, sizeof toml, "%s/station.toml", d);

    st_err e = {0};
    st_setup_app *app = st_setup_app_new(toml, "127.0.0.1:0", false, false, &e);
    C_CHECK(app != nullptr, "assistant d'une Station neuve");
    if (app) suite(&(cible){.nom = "assistant", .app = app, .reserve = "/api/setup/ports"});
    st_setup_app_free(app);
    st_err_free(&e);

    /* Le même dossier, une fois réglé : ui-password est celui qu'a posé l'assistant. */
    static const char T[] = "[api]\nlisten = \"127.0.0.1:1\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\n"
                            "kind = \"tcp\"\naddress = \"127.0.0.1:9\"\n";
    FILE *f = fopen(toml, "w");
    C_CHECK(f && fputs(T, f) >= 0, "station.toml d'essai");
    if (f) (void)fclose(f);
    st_config cfg;
    C_CHECK(st_config_parse(T, sizeof T - 1, &cfg), "configuration d'essai");
    st_shared *sh = st_shared_new(&cfg, d, ST_EDITION_STATION, 1700000000000);
    struct event_base *base = event_base_new();
    cible c = {.nom = "en service", .api = st_api_new(base, &cfg, toml, ST_EDITION_STATION, sh), .reserve = "/api/vigie/mots-de-passe"};
    C_CHECK(c.api != nullptr, "Station en service");
    if (c.api) {
        suite(&c);
        /* Changé depuis une autre adresse locale (la première attend). */
        char code[32], cookie[256];
        C_CHECK(entrer(&c, "admin", "192.168.1.21", &(entetes){0}, code, cookie) == 200, "connexion avant le changement");
        C_CHECK(demander(&c, "POST", "/api/settings/apply",
                         "{\"change\":{\"op\":\"ui_password_set\",\"password\":\"" CHOISI "\",\"current\":\"admin\"}}",
                         "192.168.1.21", &(entetes){.cookie = cookie}, code, nullptr) == 200, "changement du mot de passe");
        apres_changement(&c);
        st_api_close(c.api);
        st_api_free(c.api);
    }
    st_shared_free(sh);
    st_config_free(&cfg);
    event_base_free(base);
    retirer(d);
}
