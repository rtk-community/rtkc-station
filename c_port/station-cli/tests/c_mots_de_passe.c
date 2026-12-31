/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Même API en service avec et sans récepteur. Toutes les adresses sont fournies
 * à st_api_handle, sans connexion ni socket. La configuration sans secret
 * et le mot de passe d'origine hérité d'une ancienne version sont distincts. */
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
#include "station/st_api.h"
#include "station/st_uiauth.h"

void c_mots_de_passe(void);

static const char LOCAL[] = "192.168.1.20", PUBLIC[] = "203.0.113.7";
#define CHOISI "motdepasse-de-l-essai"

typedef struct {
    const char *nom;
    st_api *api;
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
    st_api_handle(c->api, &r, &out);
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
    st_api_handle(c->api, &r, &out);
    bool ok = out.status == 200 && out.body.s && strstr(out.body.s, "\"logged_in\":false") && !strstr(out.body.s, "origine");
    st_resp_free(&out);
    return ok;
}

/* L'autorisation locale seule ne prouve plus qu'un cookie ou Basic a
 * été reconnu. Contrôler aussi la présence d'une session effective. */
static bool session(const cible *c, const entetes *h, bool attendue)
{
    st_req r = {.method = "GET", .path = "/api/login", .body = "", .peer_ip = LOCAL, .header = entete, .hctx = h};
    st_resp out;
    st_api_handle(c->api, &r, &out);
    bool ok = out.status == 200 && out.body.s &&
              strstr(out.body.s, attendue ? "\"has_session\":true" : "\"has_session\":false");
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
    DIT(session(c, &RIEN, false) && demander(c, "GET", c->reserve, nullptr, LOCAL, &RIEN, code, nullptr) == 200,
        "%s : accès local direct sans session", c->nom);
    DIT(demander(c, "POST", "/api/login/local", "{\"required\":true}", LOCAL, &RIEN, code, nullptr) == 422,
        "%s : aucun verrou local avec le mot de passe d'origine", c->nom);
    /* « admin » est connu de tous : il n'ouvre aucune session, même en local ; il faut choisir un mot de passe. */
    DIT(entrer(c, "admin", LOCAL, &RIEN, code, cookie) == 409 && !cookie[0] && !strcmp(code, "login_setup_required"),
        "%s : « admin » n'ouvre pas de session depuis le réseau local", c->nom);
    entetes ba = {.basic = "Basic YWRtaW46YWRtaW4="};
    DIT(session(c, &ba, false), "%s : Basic « admin » sans session", c->nom);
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
    DIT(entrer(c, "admin", LOCAL, &RIEN, code, cookie) == 409 && !strcmp(code, "login_setup_required"),
        "%s : vingt échecs distants ne bloquent pas le réseau local", c->nom);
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
    entetes ba = {.basic = "Basic YWRtaW46YWRtaW4="};
    C_CHECK(session(c, &ck, true) && session(c, &ba, false), "mot de passe changé : cookie reconnu en local, Basic « admin » non");
    /* Échecs distants, puis connexion locale ; échecs locaux : la limite habituelle. */
    for (int k = 0; k < 20; k++) {
        char ip[32];
        snprintf(ip, sizeof ip, "203.0.113.%d", 20 + k % 4);
        (void)entrer(c, "faux", ip, &RIEN, code, nullptr);
    }
    C_CHECK(entrer(c, CHOISI, LOCAL, &RIEN, code, cookie) == 200 && cookie[0], "connexion locale après vingt échecs distants");
    int st = 0;
    for (int k = 0; k < 12 && st != 429; k++) st = entrer(c, "faux", LOCAL, &RIEN, code, nullptr);
    C_CHECK(st == 429 && !strcmp(code, "login_locked"), "échecs locaux, attente");
}

static void retirer(const char *d)
{
    static const char *const N[] = {"secrets/ui-password", "secrets/sessions.json", "journal-etats.jsonl", "diag-demarrages.json", "acces-local.json", "chaines-en-service", "station.toml",
        /* Dossiers de la position, créés au démarrage : retirés seulement s'ils sont vides. */
        "position/surveillance/extraits", "position/surveillance/travail", "position/surveillance", "position/travail", "position"};
    char p[256];
    for (size_t k = 0; k < sizeof N / sizeof *N; k++) {
        snprintf(p, sizeof p, "%s/%s", d, N[k]);
        (void)remove(p); /* fichier, ou dossier vide */
    }
    snprintf(p, sizeof p, "%s/secrets", d);
    (void)rmdir(p);
    C_CHECK(rmdir(d) == 0, "dossier d'essai vide à la fin");
}

enum scenario { NEUVE, ANCIENNE_VIDE, ANCIENNE_REGLEE, APRES_CHOIX, OPTION_ACTIVE };

static void verifier(const char *d, const char *toml, enum scenario cas)
{
    static const char vide[] = "version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = \"127.0.0.1:1\"\n";
    static const char reglee[] = "[api]\nlisten = \"127.0.0.1:1\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\n"
                                 "kind = \"tcp\"\naddress = \"127.0.0.1:9\"\n";
    const char *texte = cas <= ANCIENNE_VIDE ? vide : reglee;
    FILE *f = fopen(toml, "w");
    C_CHECK(f && fputs(texte, f) >= 0, "station.toml d'essai");
    if (f) (void)fclose(f);
    st_config cfg;
    C_CHECK(st_config_parse(texte, strlen(texte), &cfg), "configuration d'essai");
    st_shared *sh = st_shared_new(&cfg, d, ST_EDITION_STATION, 1700000000000);
    struct event_base *base = event_base_new();
    cible c = {.nom = cas <= ANCIENNE_VIDE ? "sans chaîne" : "en service",
               .api = st_api_new(base, &cfg, toml, ST_EDITION_STATION, sh), .reserve = "/api/vigie/mots-de-passe"};
    C_CHECK(c.api != nullptr, "Station en service");
    const entetes rien = {0};
    char code[32], cookie[256];
    if (c.api && cas == NEUVE) {
        C_CHECK(session(&c, &rien, false) && demander(&c, "GET", c.reserve, nullptr, LOCAL, &rien, code, nullptr) == 200,
                "Station neuve : accès direct sans mot de passe");
        C_CHECK(demander(&c, "GET", c.reserve, nullptr, PUBLIC, &rien, code, nullptr) == 401 &&
                demander(&c, "GET", c.reserve, nullptr, "10.88.0.1", &rien, code, nullptr) == 401,
                "Station neuve : lecture réservée refusée à distance et par le tunnel");
        C_CHECK(demander(&c, "POST", "/api/login/local", "{\"required\":true}", LOCAL, &rien, code, nullptr) == 422,
                "Station neuve : pas de verrou sans mot de passe choisi");
    }
    if (c.api && (cas == ANCIENNE_VIDE || cas == ANCIENNE_REGLEE)) suite(&c);
    if (c.api && cas == ANCIENNE_REGLEE) {
        /* Choisi depuis le réseau local seulement ; une seule fois. */
        static const char NEUF[] = "{\"password\":\"" CHOISI "\"}";
        C_CHECK(demander(&c, "POST", "/api/login/setup", NEUF, PUBLIC, &rien, code, nullptr) == 403 &&
                !strcmp(code, "login_setup_local_only"), "premier mot de passe refusé à distance");
        C_CHECK(demander(&c, "POST", "/api/login/setup", NEUF, "192.168.1.21", &rien, code, cookie) == 200 && cookie[0],
                "premier mot de passe choisi à la place d'« admin »");
        C_CHECK(demander(&c, "POST", "/api/login/setup", NEUF, LOCAL, &rien, code, nullptr) == 409 &&
                !strcmp(code, "login_exists"), "premier mot de passe : plus de second choix");
        apres_changement(&c);
    }
    if (c.api && cas == APRES_CHOIX) {
        C_CHECK(demander(&c, "GET", c.reserve, nullptr, LOCAL, &rien, code, nullptr) == 200,
                "mise à jour : libre localement même avec un mot de passe choisi");
        C_CHECK(demander(&c, "GET", c.reserve, nullptr, PUBLIC, &rien, code, nullptr) == 401,
                "mise à jour : accès distant toujours réservé");
        C_CHECK(demander(&c, "POST", "/api/login/local", "{\"required\":true}", LOCAL, &rien, code, nullptr) == 401,
                "option locale : refusée sans session dès qu'un mot de passe existe");
        C_CHECK(entrer(&c, CHOISI, LOCAL, &rien, code, cookie) == 200 && cookie[0] &&
                demander(&c, "POST", "/api/login/local", "{\"required\":true}", LOCAL, &(entetes){.cookie = cookie}, code, nullptr) == 200,
                "option locale activée avec un mot de passe choisi");
    }
    if (c.api && cas == OPTION_ACTIVE) {
        C_CHECK(demander(&c, "GET", c.reserve, nullptr, LOCAL, &rien, code, nullptr) == 401,
                "option locale conservée après redémarrage");
        C_CHECK(entrer(&c, CHOISI, LOCAL, &rien, code, cookie) == 200 && cookie[0] &&
                demander(&c, "GET", c.reserve, nullptr, LOCAL, &(entetes){.cookie = cookie}, code, nullptr) == 200,
                "option locale : accès avec le mot de passe choisi");
    }
    st_api_free(c.api);
    st_shared_free(sh);
    st_config_free(&cfg);
    event_base_free(base);
}

void c_mots_de_passe(void)
{
    char d[128], toml[160];
    const char *t = getenv("TMPDIR");
    snprintf(d, sizeof d, "%s/station-mdp-XXXXXX", t && strlen(t) < 100 ? t : "/tmp");
    C_CHECK(mkdtemp(d) != nullptr, "dossier d'essai");
    snprintf(toml, sizeof toml, "%s/station.toml", d);

    /* Le corpus de parité du même exécutable conserve son propre mode. */
    bool herite = st_mode_herite();
    st_mode_herite_set(false);
    verifier(d, toml, NEUVE);
    st_login *login = st_login_from_config(nullptr, false, d);
    ge_ds erreur = {0};
    C_CHECK(login && !st_login_configured(login), "Station neuve : aucun secret déposé");
    C_CHECK(login && st_login_poser_origine(login, &erreur), "préparation du mot de passe de la rc.2");
    ge_ds_free(&erreur);
    st_login_free(login);
    verifier(d, toml, ANCIENNE_VIDE);
    verifier(d, toml, ANCIENNE_REGLEE);
    verifier(d, toml, APRES_CHOIX);
    verifier(d, toml, OPTION_ACTIVE);
    st_mode_herite_set(herite);
    retirer(d);
}
