/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Réglages gardés dans un fichier (st_restauration.h), sans réseau : aller-retour, fichier sans secret,
 * refus, chemins, secrets repris du boîtier, champs vides, coupures après chaque écriture, ports, RTKBase,
 * taille. Le reste (sessions, redémarrage, envois, journal) est dans banc/restauration.py.
 * Données inventées seulement. */
#define _DEFAULT_SOURCE /* syscall */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_appairage.h"
#include "station/st_cli.h"
#include "station/st_config.h"
#include "station/st_osnma.h"
#include "station/st_restauration.h"
#include "station/st_system.h"
#include "station/st_uiauth.h"
#include "station/st_vigie.h"
#include "../../station/src/st_util.h"

void c_restauration(void);

#define ID_A "/dev/serial/by-id/usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00"
#define ID_B "/dev/serial/by-id/usb-Septentrio_Septentrio_USB_Device_1234567-if02"
#define PEM "-----BEGIN CERTIFICATE-----\nTUlJQkNlcnRpZmljYXQ=\n-----END CERTIFICATE-----\n"
#define NOW 1766241120000 /* 2025-12-20T14:32:00Z */

/* Une valeur différente à chaque endroit où un secret peut se trouver. */
static const char COMPLET[] =
    "version = 1\n"
    "# note : CANARIcommentaire\n"
    "[station]\nname = \"Base du Verger\"\n"
    "[api]\nlisten = \"127.0.0.1:8080\"\nuser = \"admin\"\npassword_file = \"secrets/CANARIclefapi\"\n"
    "[[pipeline]]\nid = \"base\"\n"
    "[pipeline.station]\nstation_id = 12\nllh = [46.500000000, 2.500000000, 210.0000]\nantenna_height_m = 1.2500\n"
    "frame = \"RGF93 v2b\"\nantenna = \"TRM57971.00     NONE\"\nreceiver = \"u-blox ZED-F9P\"\n"
    "[[pipeline.input]]\nkind = \"serial\"\ndevice = \"" ID_A "\"\nbaud = 115200\n"
    "[[pipeline.input]]\nkind = \"ntrip\"\nrole = \"ephemeris\"\nhost = \"nom:CANARIhote@eph.exemple.net\"\nport = 2101\n"
    "mountpoint = \"EPH\"\nuser = \"u1\"\npassword_file = \"secrets/entree\"\n"
    "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"caster.exemple.net\"\nport = 443\nmountpoint = \"VERGER1\"\n"
    "version = 2\nuser = \"u2\"\npassword_file = \"CANARIclef\"\ntls = true\nca_file = \"secrets/autorite\"\n"
    "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"ntrip.exemple.org\"\nmountpoint = \"VERGER1\"\n"
    "password_env = \"RESTO_ENV_CASTER\"\n"
    "[[pipeline.output]]\nkind = \"ntrip_caster\"\nlisten = \"127.0.0.1:2102\"\nmountpoint = \"LOCAL\"\nuser = \"u3\"\n"
    "password_file = \"secrets/local\"\n"
    "[[pipeline]]\nid = \"deux\"\n"
    "[pipeline.station]\nstation_id = 13\necef = [4397000.123456, 192000.654321, 4603000.5]\n"
    "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"nom:CANARItcp@10.0.0.9:5000\"\n"
    "[hub]\nurl = \"https://hub.exemple.net\"\nca_file = \"secrets/autorite-hub\"\ntoken_file = \"secrets/jeton\"\npipeline = \"base\"\n"
    "[notify]\nntfy = \"https://ntfy.exemple.net/CANARIsujet\"\nntfy_token_file = \"secrets/ntfy\"\n"
    "webhook = \"https://crochet.exemple.net/CANARIcrochet\"\nwebhook_token_file = \"secrets/crochet\"\n"
    "telegram_chat_id = \"42\"\ntelegram_token_file = \"secrets/telegram\"\n"
    "email_to = \"base@exemple.net\"\nemail_smtp = \"smtps://courriel.exemple.net:465\"\nemail_user = \"base@exemple.net\"\n"
    "email_password_file = \"secrets/courriel\"\n"
    "[snmp]\nlisten = \"127.0.0.1:1161\"\ncommunity_env = \"RESTO_ENV_SNMP\"\n";
static const struct {
    const char *nom, *val;
} SECRETS[] = {{"secrets/entree", "CANARIentree\n"},     {"CANARIclef", "CANARIcaster"},
               {"secrets/local", "CANARIlocal"},         {"secrets/jeton", "CANARIjeton"},
               {"secrets/ntfy", "CANARIntfy"},           {"secrets/crochet", "CANARIjetoncrochet"},
               {"secrets/telegram", "CANARItelegram"},   {"secrets/courriel", "CANARIcourriel"},
               {"secrets/septentrio-login", "CANARIsept\nmotCANARIsept2\n"},
               {"secrets/ui-password", "CANARIpage"},    {"secrets/CANARIclefapi", "CANARIempreinteapi"},
               {"secrets/autorite-hub", PEM},
               {"secrets/autorite", PEM "-----BEGIN PRIVATE KEY-----\nCANARIclefprivee\n-----END PRIVATE KEY-----\n"}};

/* ---- Dossiers d'essai --------------------------------------------------------------------------- */
static char g_racine[160];
static int g_n;

static void ecrire(const char *d, const char *nom, const char *t)
{
    char p[400];
    snprintf(p, sizeof p, "%s/%s", d, nom);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    C_CHECK(fd >= 0 && write(fd, t, strlen(t)) == (ssize_t)strlen(t), "fichier d'essai");
    if (fd >= 0) close(fd);
}

/* Dossier de Station neuf ; station.toml si toml. */
static char *dossier(const char *toml)
{
    char *d = malloc(256), p[400];
    snprintf(d, 256, "%s/%d", g_racine, ++g_n);
    snprintf(p, sizeof p, "%s/secrets", d);
    C_CHECK(mkdir(d, 0700) == 0 && mkdir(p, 0700) == 0, "dossier d'essai");
    if (toml) ecrire(d, "station.toml", toml);
    return d;
}

static char *dossier_complet(void)
{
    char *d = dossier(COMPLET);
    for (size_t i = 0; i < sizeof SECRETS / sizeof *SECRETS; i++) ecrire(d, SECRETS[i].nom, SECRETS[i].val);
    return d;
}

static void effacer(char *d)
{
    char c[400];
    snprintf(c, sizeof c, "rm -rf '%s'", d);
    C_CHECK(system(c) == 0, "dossier d'essai effacé");
    free(d);
}

static char *lire(const char *d, const char *nom)
{
    char p[400];
    snprintf(p, sizeof p, "%s/%s", d, nom);
    return st_read_small(p, (size_t)1 << 20, nullptr);
}

/* Contenu de tout le dossier (noms et octets), sauf `sauf`. */
static void photo(const char *d, const char *sauf, ge_ds *o)
{
    struct dirent **l;
    int n = scandir(d, &l, nullptr, alphasort);
    for (int i = 0; i < n; i++) {
        if (strcmp(l[i]->d_name, ".") && strcmp(l[i]->d_name, "..") && !(sauf && !strcmp(sauf, l[i]->d_name))) {
            char p[600];
            struct stat st;
            snprintf(p, sizeof p, "%s/%s", d, l[i]->d_name);
            if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
                st_ds_printf(o, "[%s]\n", l[i]->d_name);
                photo(p, sauf, o);
            } else {
                char *t = st_read_small(p, (size_t)1 << 20, nullptr);
                st_ds_printf(o, "%s %o=%s\n", l[i]->d_name, (unsigned)st.st_mode & 0777, t ? t : "?");
                free(t);
            }
        }
        free(l[i]);
    }
    if (n >= 0) free(l);
}

static bool pareil(const ge_ds *a, const ge_ds *b) { return a->len == b->len && !memcmp(a->s, b->s, a->len); }

/* Clé remplacée par ce qu'elle désigne. */
static void contenu(const char *d, char **fichier, char **env)
{
    if (env && *env) {
        const char *v = getenv(*env);
        free(*fichier);
        *fichier = st_strdup(v ? v : "(absente)");
        free(*env);
        *env = nullptr;
    } else if (*fichier) {
        char *t = lire(d, *fichier);
        size_t n = t ? strlen(t) : 0;
        while (n && t[n - 1] == '\n') t[--n] = 0;
        free(*fichier);
        *fichier = t ? t : st_strdup("(absente)");
    }
}

/* Configuration et secrets d'un dossier, sans les noms de fichiers ni [api] : ce qui doit survivre. */
static char *sens(const char *d)
{
    char p[400];
    snprintf(p, sizeof p, "%s/station.toml", d);
    st_config c;
    ge_ds e = {0}, o = {0};
    if (st_config_load(p, &c, &e)) {
        ge_ds_free(&e);
        return st_strdup("(illisible)");
    }
    for (size_t i = 0; i < c.n_pipelines; i++) {
        for (size_t j = 0; j < c.pipelines[i].n_inputs; j++) {
            st_input *in = &c.pipelines[i].inputs[j];
            contenu(d, &in->secret.password_file, &in->secret.password_env);
            contenu(d, &in->ca_file, nullptr);
        }
        for (size_t j = 0; j < c.pipelines[i].n_outputs; j++) {
            st_output *u = &c.pipelines[i].outputs[j];
            contenu(d, &u->secret.password_file, &u->secret.password_env);
            contenu(d, &u->ca_file, nullptr);
            char *fin = u->ca_file ? strstr(u->ca_file, "-----END CERTIFICATE") : nullptr;
            if (fin) *fin = 0; /* la clé privée ne suit pas */
        }
    }
    for (size_t i = 0; i < c.n_hub; i++) contenu(d, &c.hub[i].token_file, nullptr), contenu(d, &c.hub[i].ca_file, nullptr);
    contenu(d, &c.notify.ntfy_token_file, nullptr);
    contenu(d, &c.notify.webhook_token_file, nullptr);
    contenu(d, &c.notify.telegram_token_file, nullptr);
    contenu(d, &c.notify.email_password_file, nullptr);
    contenu(d, &c.snmp.community_file, &c.snmp.community_env);
    free(c.api_user);
    free(c.api_password_file);
    c.api_user = c.api_password_file = nullptr;
    st_config_json(&o, &c);
    st_config_free(&c);
    return st_ds_take(&o);
}

/* ---- Appels ------------------------------------------------------------------------------------- */
static sj *ports_de(const char *const *p)
{
    sj *a = sj_arr();
    for (; p && *p; p++) {
        sj *o = sj_obj();
        (void)sj_set(o, "path", sj_str(*p));
        (void)sj_set(o, "label", sj_str(*p));
        (void)sj_set(o, "device", !strcmp(*p, ID_A) ? sj_str("/dev/ttyACM0") : !strcmp(*p, ID_B) ? sj_str("/dev/ttyACM1") : sj_null());
        (void)sj_push(a, o);
    }
    return a;
}

static const char *const PORTS_A[] = {ID_A, nullptr};

typedef struct {
    char toml[400];
    sj *ports;
    st_resto_lieu l;
} lieu;

static void lieu_new(lieu *x, const char *d, bool neuf, const char *const *ports)
{
    snprintf(x->toml, sizeof x->toml, "%s/station.toml", d);
    x->ports = ports_de(ports);
    x->l = (st_resto_lieu){.config_path = x->toml, .neuf = neuf, .listen = neuf ? "127.0.0.1:8081" : nullptr, .effacer_sous = 1500000000, .ports = x->ports};
}

static char *exporter(const char *d, bool avec, char code[40])
{
    char p[400];
    snprintf(p, sizeof p, "%s/station.toml", d);
    ge_ds t = {0}, nom = {0};
    st_resto_refus e = {0};
    bool ok = st_resto_export(p, avec, NOW, &t, &nom, &e);
    if (code) snprintf(code, 40, "%s", e.code ? e.code : "");
    if (ok && avec) C_CHECK(!strcmp(nom.s, "rtkc-station-base-du-verger-20251220.json") || nom.len > 20, "nom du fichier");
    st_resto_refus_free(&e);
    ge_ds_free(&nom);
    return ok ? st_ds_take(&t) : nullptr;
}

/* Aperçu ; nullptr et le code du refus dans code. */
static sj *apercu(const char *d, bool neuf, const char *const *ports, const char *f, char code[40])
{
    lieu x;
    lieu_new(&x, d, neuf, ports);
    st_resto_refus e = {0};
    sj *o = st_resto_apercu(&x.l, f, strlen(f), &e);
    if (code) snprintf(code, 40, "%s", e.code ? e.code : "");
    st_resto_refus_free(&e);
    sj_free(x.ports);
    return o;
}

/* Aperçu puis application avec ces réponses : code du refus, ou "" ; `plus` : champ et raison du refus. */
static const char *appliquer(const char *d, bool neuf, const char *const *ports, const char *f, const char *choix, bool reprise)
{
    static char code[40];
    sj *a = apercu(d, neuf, ports, f, code);
    if (!a) return code;
    const char *h = "";
    size_t n;
    (void)sj_as_str(sj_get(a, "apercu"), &h, &n);
    lieu x;
    lieu_new(&x, d, neuf, ports);
    st_resto_refus e = {0};
    st_resto_bilan b;
    sj *c = sj_parse(choix, strlen(choix));
    bool ok = st_resto_appliquer(&x.l, f, strlen(f), h, c, &b, &e);
    snprintf(code, sizeof code, "%s", ok ? "" : e.code ? e.code : "?");
    ge_ds_free(&b.copie);
    st_resto_refus_free(&e);
    sj_free(c);
    sj_free(a);
    sj_free(x.ports);
    if (ok && reprise) st_resto_reprise(x.toml);
    return code;
}

/* Premier élément de `liste` portant ce code (et ce champ), ou nullptr. */
static const sj *trouver(const sj *a, const char *liste, const char *code, const char *k, const char *v)
{
    const sj *l = sj_get(a, liste);
    for (size_t i = 0; i < sj_len(l); i++) {
        const char *p;
        size_t n;
        if (!sj_as_str(sj_get(sj_at(l, i), "code"), &p, &n) || strcmp(p, code)) continue;
        if (!k) return sj_at(l, i);
        if (sj_as_str(sj_get(sj_at(l, i), k), &p, &n) && !strcmp(p, v)) return sj_at(l, i);
    }
    return nullptr;
}

static bool vaut(const sj *o, const char *k, const char *v)
{
    const char *p;
    size_t n;
    return sj_as_str(sj_get(o, k), &p, &n) && !strcmp(p, v);
}

/* ---- 1, 2 : aller-retour ------------------------------------------------------------------------ */
static void aller_retour(void)
{
    char *a = dossier_complet(), *b = dossier(nullptr);
    /* Préférences de la page et OSNMA, différentes de celles d'origine. */
    ecrire(a, ST_VIGIE_FILE, "{\"commune\":\"Exemple\",\"age_max_s\":33}\n");
    ecrire(a, ST_VIGIE_AJOUTS, "{\"enregistrements_plein\":\"effacer\",\"enregistrements_max_pct\":80}\n");
    ecrire(a, ST_OSNMA_FILE, "{\"actif\":true,\"delai_s\":777}\n");
    ge_ds p1 = {0}, p2 = {0};
    photo(a, nullptr, &p1);
    char *f = exporter(a, true, nullptr), *g = exporter(a, false, nullptr);
    photo(a, nullptr, &p2);
    C_CHECK(f && g && pareil(&p1, &p2), "export : rien n'est écrit sur le boîtier");
    sj *v = apercu(b, true, PORTS_A, f, nullptr);
    C_CHECK(v && !sj_len(sj_get(v, "a_completer")) && vaut(v, "envoi", "choix") && vaut(v, "kind", "station"),
            "aperçu complet : rien à compléter");
    const sj *po = trouver(v, "repris", "position", nullptr, nullptr), *xy = trouver(v, "repris", "position_xyz", nullptr, nullptr);
    C_CHECK(vaut(po, "lat", "46.500000000") && vaut(po, "lon", "2.500000000") &&
                vaut(trouver(v, "repris", "hauteur", nullptr, nullptr), "m", "210.0000") &&
                vaut(trouver(v, "repris", "h_antenne", nullptr, nullptr), "m", "1.2500") && vaut(xy, "x", "4397000.123456"),
            "aperçu : valeurs du fichier, sans arrondi");
    C_CHECK(vaut(trouver(v, "repris", "hub_fichier", nullptr, nullptr), "host", "hub.exemple.net"), "aperçu : le hub du fichier est nommé");
    uint64_t pct = 0;
    C_CHECK(sj_as_u64(sj_get(trouver(v, "repris", "place_effacer", nullptr, nullptr), "seuil"), &pct) && pct == 80,
            "aperçu : effacement des anciens jours et son seuil annoncés");
    C_CHECK(sj_as_u64(sj_get(trouver(v, "repris", "place_effacer", nullptr, nullptr), "sous"), &pct) && pct == 1500000000,
            "aperçu : et la place libre sous laquelle il commence sur ce boîtier");
    sj_free(v);
    C_CHECK(!strcmp(appliquer(b, true, PORTS_A, f, "{\"envoyer\":true}", true), ""), "application sur un dossier vide");
    char *sa = sens(a), *sb = sens(b);
    char *q = strstr(sa, "127.0.0.1:8080");
    if (q) q[13] = '1'; /* écoute : celle de l'assistant */
    C_CHECK(!strcmp(sa, sb), "aller-retour : configuration et secrets identiques");
    free(sa);
    free(sb);
    char *l1 = lire(a, "secrets/septentrio-login"), *l2 = lire(b, "secrets/septentrio-login"), *pw = lire(b, "secrets/ui-password");
    C_CHECK(l1 && l2 && !strcmp(l1, l2) && !pw, "utilisateur Septentrio repris, mot de passe de la page jamais");
    free(l1);
    free(l2);
    free(pw);
    st_vigie_settings vs;
    st_osnma_settings os;
    ge_ds e = {0};
    C_CHECK(st_vigie_settings_load(b, &vs, &e) && vs.age_max_s == 33 && !strcmp(vs.commune, "Exemple") &&
                st_osnma_settings_load(b, &os, &e) && os.actif && os.delai_s == 777,
            "préférences de la page et OSNMA reprises");
    C_CHECK(vs.enregistrements_plein == ST_PLACE_EFFACER && vs.enregistrements_max_pct == 80, "place des enregistrements reprise");
    char *vj = lire(b, ST_VIGIE_FILE), *pj = lire(b, ST_VIGIE_AJOUTS);
    C_CHECK(vj && pj && !strstr(vj, "enregistrements_"), "place des enregistrements : hors de vigie.json");
    /* Même fichier repris une seconde fois : choisi de nouveau, l'avertissement repart. */
    uint64_t date = vs.enregistrements_choisi_ms;
    C_CHECK(date && !strcmp(appliquer(b, false, PORTS_A, f, "{\"envoyer\":true}", true), "") && st_vigie_settings_load(b, &vs, &e) &&
                vs.enregistrements_choisi_ms > date,
            "place des enregistrements : chaque reprise est un nouveau choix");
    free(vj);
    free(pj);
    ge_ds_free(&e);
    char *at = lire(b, ST_RESTO_ATTENTE);
    C_CHECK(!at, "fichier d'attente effacé");
    free(at);
    free(f);
    free(g);
    ge_ds_free(&p1);
    ge_ds_free(&p2);
    effacer(a);
    effacer(b);
}

/* ---- 3 : aucun secret dans le fichier sans mots de passe ------------------------------------------ */
static void sans_secret(void)
{
    char *a = dossier_complet();
    char *f = exporter(a, false, nullptr), *g = exporter(a, true, nullptr);
    C_CHECK(f && g, "les deux exports");
    if (f && g) {
        C_CHECK(!strstr(f, "CANARI"), "sans mots de passe : aucun secret");
        /* « CANARI » en base64, aux trois alignements */
        C_CHECK(!strstr(f, "Q0FOQVJJ") && !strstr(f, "NBTkFSS") && !strstr(f, "DQU5BUk"), "ni en base64");
        C_CHECK(!strstr(f, "RESTO_ENV") && !strstr(f, "\"secrets\""), "ni nom de variable, ni liste de secrets");
        C_CHECK(strstr(f, "TUlJQkNlcnRpZmljYXQ=") && strstr(f, "46.5") && strstr(f, "base@exemple.net"),
                "certificat, position et adresse de courriel y restent");
        C_CHECK(strstr(f, "eph.exemple.net") && strstr(f, "10.0.0.9:5000"), "hôtes gardés, sans identifiants");
        for (size_t i = 0; i < 9; i++) {
            char v[64];
            snprintf(v, sizeof v, "%.*s", (int)strcspn(SECRETS[i].val, "\n"), SECRETS[i].val);
            C_CHECK(strstr(g, v), "avec mots de passe : chaque secret y est");
        }
        C_CHECK(strstr(g, "CANARIvariable1") && strstr(g, "CANARIvariable2"), "variables d'environnement comprises");
        sj *export = sj_parse(g, strlen(g));
        C_CHECK(export && vaut(export, "station_toml", COMPLET), "hors liaison : texte d'origine conservé à l'octet près");
        st_resto_json_efface(export);
        C_CHECK(!strstr(g, "CANARIpage") && !strstr(g, "CANARIempreinteapi") && !strstr(g, "CANARIclefprivee"),
                "jamais le mot de passe de la page ni une clé privée");
    }
    /* Fichier sans mots de passe sur une Station neuve : chaque manque est demandé, tout peut rester vide. */
    char *b = dossier(nullptr);
    sj *v = f ? apercu(b, true, PORTS_A, f, nullptr) : nullptr;
    C_CHECK(trouver(v, "a_completer", "mdp", "host", "caster.exemple.net") && trouver(v, "a_completer", "mdp", "host", "eph.exemple.net") &&
                trouver(v, "a_completer", "mdp_local", nullptr, nullptr) && trouver(v, "a_completer", "adresse_alerte", "canal", "ntfy") &&
                trouver(v, "a_completer", "adresse_alerte", "canal", "webhook") &&
                trouver(v, "a_completer", "mdp_alerte", "nom", "Telegram") &&
                trouver(v, "a_completer", "mdp_alerte", "nom", "base@exemple.net") && trouver(v, "a_completer", "mdp_snmp", nullptr, nullptr) &&
                trouver(v, "non_repris", "nr_hub", nullptr, nullptr) && trouver(v, "non_repris", "nr_sept", "raison", "saisir"),
            "sans mots de passe : tout ce qui manque est demandé ou annoncé");
    sj_free(v);
    C_CHECK(f && !strcmp(appliquer(b, true, PORTS_A, f, "{\"envoyer\":true}", true), ""), "tous les champs vides : accepté");
    char *t = lire(b, "station.toml");
    C_CHECK(t && !strstr(t, "[notify]") && !strstr(t, "[snmp]") && !strstr(t, "[hub]"), "alertes, SNMP et hub sans secret retirés");
    free(t);
    t = exporter(b, true, nullptr);
    C_CHECK(t, "un nouvel export marche ensuite");
    free(t);
    free(f);
    free(g);
    effacer(a);
    effacer(b);
}

/* ---- 5, 6, 16 : refus, chemins, taille ------------------------------------------------------------- */
#define SIMPLE "[api]\nlisten = \"127.0.0.1:1\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9\"\n"
#define SORTIE "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"h.exemple.net\"\nport = 2101\nmountpoint = \"M\"\nuser = \"u\"\n"

static char *json_de(const char *toml, unsigned version, const char *plus)
{
    ge_ds d = {0}, q = {0};
    sj *s = sj_str(toml);
    sj_write(&q, s);
    sj_free(s);
    st_ds_printf(&d, "{\"format\":\"" ST_RESTO_FORMAT "\",\"version\":%u,\"station_toml\":%s%s}", version, q.s, plus);
    ge_ds_free(&q);
    return st_ds_take(&d);
}

static void refuse(const char *d, const char *f, const char *attendu, bool raison)
{
    lieu x;
    lieu_new(&x, d, false, nullptr);
    st_resto_refus e = {0};
    ge_ds a = {0}, b = {0};
    photo(d, nullptr, &a);
    sj *o = st_resto_apercu(&x.l, f, strlen(f), &e);
    photo(d, nullptr, &b);
    if (e.code && strcmp(e.code, attendu)) fprintf(stderr, "refus %s au lieu de %s : %.60s\n", e.code, attendu, f);
    C_CHECK(!o && e.code && !strcmp(e.code, attendu) && (!raison || e.detail.len) && pareil(&a, &b), attendu);
    if (!strcmp(attendu, "fichier_plus_recent")) C_CHECK(e.version[0], "version du fichier donnée");
    sj_free(o);
    st_resto_refus_free(&e);
    sj_free(x.ports);
    ge_ds_free(&a);
    ge_ds_free(&b);
}

static void refus_chemins(void)
{
    char *d = dossier(SIMPLE);
    char *f = json_de(SIMPLE, 2, "");
    f[strlen(f) - 3] = 0;
    refuse(d, f, "fichier_abime", false);
    free(f);
    refuse(d, f = json_de(SIMPLE, 3, ",\"station_version\":\"9.0.0\""), "fichier_plus_recent", false), free(f);
    refuse(d, f = json_de(SIMPLE, 1, ",\"secrets\":[]"), "fichier_abime", false), free(f);
    refuse(d, f = json_de("inconnue = 1\n" SIMPLE, 2, ",\"station_version\":\"9.0.0\""), "fichier_plus_recent", false), free(f);
    refuse(d, f = json_de("inconnue = 1\n" SIMPLE, 2, ",\"station_version\":\"0.1.0\""), "fichier_refuse", true), free(f);
    refuse(d, f = json_de("version = 7\n" SIMPLE, 2, ""), "fichier_refuse", true), free(f);
    refuse(d, "age-encryption.org/v1\n-> X25519 x\n", "archive_cle", false);
    refuse(d, "-----BEGIN AGE ENCRYPTED FILE-----\n", "archive_cle", false);
    refuse(d, "bonjour\n", "fichier_inconnu", false);
    refuse(d, "{\"a\":1}", "fichier_inconnu", false);
    refuse(d, "", "fichier_inconnu", false);
    /* Un refus ne répète jamais un secret écrit au mauvais endroit. */
    lieu x;
    lieu_new(&x, d, false, nullptr);
    st_resto_refus e = {0};
    const char *mauvais = SIMPLE "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"nom:CANARI@h\"\nmountpoint = \"M\"\n";
    C_CHECK(!st_resto_apercu(&x.l, mauvais, strlen(mauvais), &e) && !strcmp(e.code, "fichier_refuse") &&
                !(e.detail.s && strstr(e.detail.s, "CANARI")),
            "refus sans secret");
    st_resto_refus_free(&e);
    sj_free(x.ports);
    /* Versions 1 et 2, et station.toml seul. */
    sj *o;
    C_CHECK((o = apercu(d, false, nullptr, f = json_de(SIMPLE, 1, ""), nullptr)), "version 1 acceptée");
    sj_free(o);
    free(f);
    C_CHECK((o = apercu(d, false, nullptr, f = json_de(SIMPLE, 2, ""), nullptr)), "version 2 acceptée");
    sj_free(o);
    free(f);
    C_CHECK((o = apercu(d, false, nullptr, "\xef\xbb\xbf" SIMPLE, nullptr)), "station.toml seul accepté");
    sj_free(o);
    /* 160 Kio acceptés, un octet de plus refusé. */
    char *gros = malloc(ST_RESTO_MAX + 2);
    size_t n = strlen(SIMPLE);
    memcpy(gros, SIMPLE, n);
    memset(gros + n, '\n', ST_RESTO_MAX + 1 - n);
    gros[ST_RESTO_MAX] = 0;
    C_CHECK((o = apercu(d, false, nullptr, gros, nullptr)), "160 Kio acceptés");
    sj_free(o);
    gros[ST_RESTO_MAX] = '\n';
    gros[ST_RESTO_MAX + 1] = 0;
    refuse(d, gros, "fichier_trop_gros", false);
    free(gros);

    /* Un chemin du fichier n'est jamais ouvert : ni « .. », ni absolu, ni lien ; rien n'est écrit ailleurs. */
    char voisin[400], lien[400];
    ecrire(g_racine, "voisin", "CANARIvoisin");
    snprintf(voisin, sizeof voisin, "%s/voisin", g_racine);
    snprintf(lien, sizeof lien, "%s/secrets/lien", d);
    C_CHECK(symlink(voisin, lien) == 0, "lien d'essai");
    const char *const REFS[] = {"../voisin", voisin, "secrets/lien", "secrets/../../voisin"};
    for (size_t i = 0; i < 4; i++) {
        ge_ds t = {0};
        st_ds_printf(&t, "%s" SORTIE "password_file = \"%s\"\ntls = true\nca_file = \"%s\"\n", SIMPLE, REFS[i], REFS[i]);
        o = apercu(d, false, nullptr, t.s, nullptr);
        C_CHECK(o && trouver(o, "a_completer", "mdp", nullptr, nullptr) && !trouver(o, "repris", "mdps_boitier", nullptr, nullptr),
                "chemin du fichier non lu : mot de passe demandé");
        sj_free(o);
        ge_ds pl = {0};
        st_ds_printf(&pl, ",\"secrets\":[{\"path\":\"%s\",\"value\":\"neuf\"}]", REFS[i]);
        f = json_de(t.s, 2, pl.s);
        C_CHECK(!strcmp(appliquer(d, false, nullptr, f, "{\"envoyer\":true}", true), ""), "chemin du fichier : simple étiquette");
        free(f);
        char *s = lire(d, "station.toml"), *w = lire(g_racine, "voisin");
        C_CHECK(s && strstr(s, "password_file = \"secrets/r-") && !strstr(s, "voisin\"") && w && !strcmp(w, "CANARIvoisin"),
                "secret écrit sous un nom neuf, rien ailleurs");
        free(s);
        free(w);
        ge_ds_free(&t);
        ge_ds_free(&pl);
    }
    effacer(d);
    /* secrets/ remplacé par un lien : refus, rien d'écrit derrière. */
    d = dossier(SIMPLE);
    char sec[400], cible[400];
    snprintf(sec, sizeof sec, "%s/secrets", d);
    snprintf(cible, sizeof cible, "%s/ailleurs", g_racine);
    C_CHECK(rmdir(sec) == 0 && mkdir(cible, 0700) == 0 && symlink(cible, sec) == 0, "secrets/ en lien");
    f = json_de(SIMPLE SORTIE "password_file = \"x\"\n", 2, ",\"secrets\":[{\"path\":\"x\",\"value\":\"v\"}]");
    ge_ds vide = {0};
    C_CHECK(!strcmp(appliquer(d, false, nullptr, f, "{\"envoyer\":true}", false), "ecriture"), "secrets/ en lien : refusé");
    photo(cible, nullptr, &vide);
    C_CHECK(!vide.len, "rien d'écrit derrière le lien");
    ge_ds_free(&vide);
    free(f);
    effacer(d);
}

/* ---- 7, 8 : secrets et clés de ce boîtier ----------------------------------------------------------- */
#define CLE1 "ed25519:cFGnW0wlNvEuCRrgKIDY5rl8lkYPewl8DDHeE6zMxyM="
#define CLE2 "ed25519:5jwTIjSDM4+Z2HYnh3dbXEiEgc46EZBEuT5WMfwGluc="

static void boitier(void)
{
    static const char ICI[] = SIMPLE SORTIE "password_file = \"secrets/a\"\ntls = true\nca_file = \"secrets/ca\"\n";
    static const struct {
        const char *de, *vers;
    } V[] = {{"", ""},
             {"h.exemple.net", "autre.exemple.net"},
             {"port = 2101", "port = 2102"},
             {"\"M\"", "\"N\""},
             {"user = \"u\"", "user = \"v\""},
             {"tls = true", "tls = false"},
             {"kind = \"ntrip\"", nullptr}};
    char *d = dossier(ICI);
    ecrire(d, "secrets/a", "motdupasse");
    ecrire(d, "secrets/ca", PEM);
    for (size_t i = 0; i < sizeof V / sizeof *V; i++) {
        ge_ds t = {0};
        if (!V[i].vers) { /* même destinataire, mais en entrée */
            ge_ds_cat(&t, SIMPLE "[[pipeline.input]]\nkind = \"ntrip\"\nrole = \"ephemeris\"\nhost = \"h.exemple.net\"\nport = 2101\n"
                                 "mountpoint = \"M\"\nuser = \"u\"\npassword_file = \"secrets/a\"\ntls = true\nca_file = \"secrets/ca\"\n");
        } else {
            const char *p = *V[i].de ? strstr(ICI, V[i].de) : ICI;
            ge_ds_catn(&t, ICI, (size_t)(p - ICI));
            ge_ds_cat(&t, V[i].vers);
            ge_ds_cat(&t, p + strlen(V[i].de));
        }
        sj *o = apercu(d, false, nullptr, t.s, nullptr);
        bool repris = trouver(o, "repris", "mdps_boitier", nullptr, nullptr), demande = trouver(o, "a_completer", "mdp", nullptr, nullptr);
        C_CHECK(o && repris == (i == 0) && demande == (i != 0), "secret du boîtier : destinataire identique seulement");
        sj_free(o);
        ge_ds_free(&t);
    }
    /* Autre certificat dans le fichier. */
    char *f = json_de(ICI, 2, ",\"ca\":[{\"path\":\"secrets/ca\",\"value\":\"-----BEGIN CERTIFICATE-----\\nQVVUUkU=\\n-----END CERTIFICATE-----\\n\"}]");
    sj *o = apercu(d, false, nullptr, f, nullptr);
    C_CHECK(trouver(o, "a_completer", "mdp", nullptr, nullptr), "autre autorité : mot de passe demandé");
    sj_free(o);
    free(f);
    effacer(d);

    /* Clé des mises à jour, [api], [backup]. */
    d = dossier("[station]\nupdate_signing_key = \"" CLE1 "\"\n" SIMPLE);
    static const char AUTRE[] = "[station]\nname = \"X\"\nupdate_signing_key = \"" CLE2 "\"\n[api]\nlisten = \"0.0.0.0:9999\"\nuser = \"pirate\"\n"
                                "password_file = \"secrets/pirate\"\n[backup]\nremote = \"depot:base\"\n"
                                "recipients = [\"age1t7rxyev2z3rw82stdlrrepyc39nvn86l5078zqkf5uasdy86jp6svpy7pa\"]\n"
                                "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9\"\n";
    o = apercu(d, false, nullptr, AUTRE, nullptr);
    const sj *au = trouver(o, "repris", "auto", nullptr, nullptr);
    C_CHECK(trouver(o, "non_repris", "nr_cle", nullptr, nullptr) && trouver(o, "non_repris", "nr_rclone", nullptr, nullptr) &&
                vaut(au, "destination", "depot:base") && sj_get(au, "cle_differente") && vaut(o, "envoi", "aucun"),
            "clé des mises à jour et sauvegarde automatique annoncées");
    sj_free(o);
    C_CHECK(!strcmp(appliquer(d, false, nullptr, AUTRE, "{}", true), ""), "application sans envoi");
    char *t = lire(d, "station.toml");
    C_CHECK(t && strstr(t, CLE1) && !strstr(t, CLE2) && strstr(t, "127.0.0.1:1") && !strstr(t, "pirate") && !strstr(t, "9999") &&
                strstr(t, "depot:base"),
            "clé et accès de ce boîtier gardés");
    free(t);
    effacer(d);
    d = dossier(nullptr);
    C_CHECK(!strcmp(appliquer(d, true, nullptr, AUTRE, "{}", true), ""), "Station neuve");
    t = lire(d, "station.toml");
    C_CHECK(t && !strstr(t, "update_signing_key") && !strstr(t, "pirate") && strstr(t, "127.0.0.1:8081"), "clé du fichier retirée");
    free(t);
    C_CHECK(!strcmp(appliquer(d, true, nullptr, AUTRE, "{}", true), "existe"), "station.toml jamais remplacé par l'assistant");
    effacer(d);
}

/* Liaison au hub de ce boîtier : gardée telle quelle, jamais remplacée par celle du fichier. */
static void hub_du_boitier(void)
{
    static const char ICI[] = SIMPLE "[hub]\nurl = \"https://ici.exemple.net\"\ntoken_file = \"secrets/jeton\"\npipeline = \"base\"\n"
                                     "ca_file = \"secrets/ca-ici\"\nupdate_signing_key = \"" CLE1 "\"\n";
#define AUTRE_HUB(id)                                                                                                  \
    "[api]\nlisten = \"127.0.0.1:1\"\n[[pipeline]]\nid = \"" id "\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9\"\n" \
    "[hub]\nurl = \"https://ailleurs.exemple.net\"\ntoken_file = \"secrets/jeton\"\nupdate_signing_key = \"" CLE2 "\"\n"
    for (int i = 0; i < 2; i++) {
        char *d = dossier(ICI);
        ecrire(d, "secrets/jeton", "jeton-ici");
        ecrire(d, "secrets/ca-ici", PEM);
        char *f = json_de(i ? AUTRE_HUB("autre") : AUTRE_HUB("base"), 2, ",\"secrets\":[{\"path\":\"secrets/jeton\",\"value\":\"jeton-ailleurs\"}]");
        sj *o = apercu(d, false, nullptr, f, nullptr);
        C_CHECK(o && trouver(o, "non_repris", "nr_cle", nullptr, nullptr) &&
                    (trouver(o, "non_repris", "nr_hub", nullptr, nullptr) != nullptr) == (i == 1) && vaut(o, "envoi", "aucun"),
                i ? "hub du boîtier : chaîne disparue, annoncé" : "hub du boîtier : clé différente annoncée");
        sj_free(o);
        C_CHECK(!strcmp(appliquer(d, false, nullptr, f, "{}", true), ""), "hub du boîtier : appliqué");
        char *t = lire(d, "station.toml"), *j = lire(d, "secrets/jeton");
        C_CHECK(t && !strstr(t, "ailleurs") && !strstr(t, CLE2) && (strstr(t, "https://ici.exemple.net") != nullptr) == (i == 0) &&
                    (strstr(t, CLE1) != nullptr) == (i == 0),
                "hub du boîtier : jamais celui du fichier");
        C_CHECK(j && !strcmp(j, "jeton-ici"), "hub du boîtier : jeton intact");
        free(t);
        free(j);
        free(f);
        effacer(d);
    }
#undef AUTRE_HUB
}

/* Le fichier d'une Station liée peut servir à deux autres boîtiers sans les identifier à sa place. */
#define PUBLICATION "secrets/liaison-source-base-h-exemple-net-m"
#define JETON_LOCAL "secrets/liaison-base-token"
static const char LIEE[] = SIMPLE SORTIE "password_file = \"" PUBLICATION "\"\n"
    "[hub]\nurl = \"https://hub.exemple.net\"\ntoken_file = \"" JETON_LOCAL "\"\npipeline = \"base\"\n"
    "ca_file = \"secrets/liaison-base-ca.pem\"\n"
    "[notify]\nntfy = \"https://ntfy.exemple.net/topic\"\nntfy_token_file = \"secrets/ordinaire\"\n"
    "telegram_chat_id = \"123\"\ntelegram_token_file = \".station-ed25519\"\n";

static void restaurer_sans_identite(const char *f, const char *locale)
{
    char *d = dossier(nullptr);
    ecrire(d, ".station-ed25519", locale);
    sj *o = apercu(d, true, nullptr, f, nullptr);
    C_CHECK(o && trouver(o, "non_repris", "nr_hub", nullptr, nullptr) &&
                !trouver(o, "repris", "hub_fichier", nullptr, nullptr), "liaison : le hub n'est pas proposé");
    sj_free(o);
    C_CHECK(!strcmp(appliquer(d, true, nullptr, f, "{\"envoyer\":true}", true), ""), "liaison : restauration complète");
    char *cle = lire(d, ".station-ed25519"), *toml = lire(d, "station.toml");
    C_CHECK(cle && !strcmp(cle, locale), "liaison : la clé locale du boîtier reste intacte");
    st_config c;
    bool lu = toml && st_config_parse(toml, strlen(toml), &c);
    C_CHECK(lu && !c.n_hub && c.n_pipelines == 1 && c.pipelines[0].n_outputs == 1 &&
                !c.pipelines[0].outputs[0].enabled, "liaison : ni jeton de hub ni publication active du fichier");
    if (lu) st_config_free(&c);
    ge_ds fichiers = {0};
    photo(d, nullptr, &fichiers);
    C_CHECK(fichiers.s && !strstr(fichiers.s, "TEMOIN_LIAISON") && !strstr(fichiers.s, "TEMOIN_CLE"),
            "liaison : aucune copie des identifiants de la Station d'origine");
    ge_ds_free(&fichiers);
    free(cle);
    free(toml);
    effacer(d);
}

static void identite_locale(void)
{
    char *a = dossier(LIEE);
    ecrire(a, ".station-ed25519", "TEMOIN_CLE_000000000000000000000");
    ecrire(a, PUBLICATION, "TEMOIN_LIAISON_MDP");
    ecrire(a, JETON_LOCAL, "TEMOIN_LIAISON_JETON");
    ecrire(a, "secrets/liaison-base-ca.pem", PEM);
    ecrire(a, "secrets/ordinaire", "TEMOIN_ORDINAIRE");
    char *avec = exporter(a, true, nullptr), *sans = exporter(a, false, nullptr);
    C_CHECK(avec && sans && !strstr(avec, "TEMOIN_LIAISON") && !strstr(avec, "TEMOIN_CLE") &&
                !strstr(avec, PUBLICATION) && !strstr(avec, JETON_LOCAL) && !strstr(avec, ".station-ed25519") &&
                !strstr(sans, "TEMOIN_"),
            "liaison : aucune clé, aucun jeton ni référence de publication dans les deux exports");
    C_CHECK(avec && strstr(avec, "TEMOIN_ORDINAIRE") && strstr(avec, "TUlJQkNlcnRpZmljYXQ="),
            "liaison : le secret ordinaire et le certificat public restent exportés");
    if (avec) {
        restaurer_sans_identite(avec, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
        restaurer_sans_identite(avec, "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB");
    }
    free(avec);
    free(sans);
    effacer(a);
    /* Une sauvegarde antérieure ne doit pas non plus remettre la liaison sous un nom générique. */
    char *ancien = json_de(LIEE, 2,
        ",\"secrets\":[{\"path\":\"" PUBLICATION "\",\"value\":\"TEMOIN_LIAISON_MDP\"},"
        "{\"path\":\"" JETON_LOCAL "\",\"value\":\"TEMOIN_LIAISON_JETON\"}],"
        "\"ca\":[{\"path\":\"secrets/liaison-base-ca.pem\",\"value\":\"-----BEGIN CERTIFICATE-----\\n"
        "TUlJQkNlcnRpZmljYXQ=\\n-----END CERTIFICATE-----\\n\"}]");
    restaurer_sans_identite(ancien, "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC");
    free(ancien);
    /* Si le destinataire possède sa propre liaison, elle ne devient pas exportable après restauration. */
    char *b = dossier(LIEE);
    ecrire(b, PUBLICATION, "TEMOIN_LIAISON_LOCALE");
    ecrire(b, JETON_LOCAL, "TEMOIN_LIAISON_LOCALE_HUB");
    ecrire(b, "secrets/liaison-base-ca.pem", PEM);
    char *copie = exporter(b, true, nullptr);
    C_CHECK(copie && !strcmp(appliquer(b, false, nullptr, copie, "{\"envoyer\":true}", true), ""),
            "liaison : restauration sur place");
    char *apres = exporter(b, true, nullptr);
    C_CHECK(apres && !strstr(apres, "TEMOIN_LIAISON"), "liaison : la restauration préserve le caractère local");
    char *t = lire(b, "station.toml");
    C_CHECK(t && strstr(t, PUBLICATION) && strstr(t, JETON_LOCAL), "liaison : références locales conservées sur place");
    free(t);
    free(copie);
    free(apres);
    effacer(b);
}
#undef PUBLICATION
#undef JETON_LOCAL

/* ---- 9 : réponses ------------------------------------------------------------------------------------- */
static void reponses(void)
{
    static const char F[] = SIMPLE SORTIE "password_file = \"a\"\n[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"g.exemple.net\"\n"
                                          "mountpoint = \"G\"\npassword_file = \"b\"\n";
    char *d = dossier(SIMPLE);
    ge_ds a = {0}, b = {0};
    photo(d, nullptr, &a);
    static const struct {
        const char *choix, *code;
    } R[] = {{"{}", "envoi_sans_reponse"},
             {"{\"envoyer\":1}", "choix_inconnu"},
             {"{\"envoyer\":true,\"x\":{}}", "choix_inconnu"},
             {"{\"envoyer\":true,\"secrets\":{\"s9\":\"v\"}}", "choix_inconnu"},
             {"{\"envoyer\":true,\"secrets\":{\"s1\":\"v\\n\"}}", "choix_inconnu"},
             {"{\"envoyer\":true,\"casters\":{\"ntrip_a\":true}}", "choix_inconnu"},
             {"{\"envoyer\":true,\"ports\":{\"base/0\":\"/dev/ttyACM0\"}}", "choix_inconnu"}};
    for (size_t i = 0; i < sizeof R / sizeof *R; i++) C_CHECK(!strcmp(appliquer(d, false, nullptr, F, R[i].choix, false), R[i].code), R[i].choix);
    photo(d, ".station.toml.write.lock", &b);
    C_CHECK(pareil(&a, &b), "réponse refusée : rien d'écrit");
    C_CHECK(st_resto_statut("choix_inconnu") == 400 && st_resto_statut("existe") == 409 && st_resto_statut("fichier_trop_gros") == 413 &&
                st_resto_statut("ecriture") == 500 && st_resto_statut("envoi_sans_reponse") == 422,
            "statuts des refus");
    /* Un champ rempli, l'autre vide : la première sortie envoie, la seconde est éteinte. */
    C_CHECK(!strcmp(appliquer(d, false, nullptr, F, "{\"envoyer\":true,\"secrets\":{\"s1\":\"saisi\"}}", true), ""), "champ vide accepté");
    st_config c;
    char p[400];
    snprintf(p, sizeof p, "%s/station.toml", d);
    ge_ds e = {0};
    C_CHECK(st_config_load(p, &c, &e) == 0, "station.toml relu");
    C_CHECK(c.pipelines[0].outputs[0].enabled && !c.pipelines[0].outputs[1].enabled, "sortie sans mot de passe éteinte, l'autre allumée");
    char *v = lire(d, c.pipelines[0].outputs[0].secret.password_file);
    struct stat st;
    snprintf(p, sizeof p, "%s/%s", d, c.pipelines[0].outputs[0].secret.password_file);
    C_CHECK(v && !strcmp(v, "saisi") && stat(p, &st) == 0 && (st.st_mode & 0777) == 0600, "mot de passe saisi, 0600");
    free(v);
    st_config_free(&c);
    ge_ds_free(&e);
    /* Sans envoyer : toutes les sorties vers un caster éteintes. */
    C_CHECK(!strcmp(appliquer(d, false, nullptr, F, "{\"envoyer\":false,\"secrets\":{\"s2\":\"x\"}}", true), ""), "sans envoyer");
    char *t = lire(d, "station.toml");
    const char *q = t ? strstr(t, "enabled = false") : nullptr;
    C_CHECK(q && strstr(q + 1, "enabled = false") && !strstr(t, "enabled = true"), "toutes les sorties éteintes");
    free(t);
    /* Aperçu périmé. */
    lieu x;
    lieu_new(&x, d, false, nullptr);
    st_resto_refus r = {0};
    st_resto_bilan bi;
    C_CHECK(!st_resto_appliquer(&x.l, F, strlen(F), "0000", nullptr, &bi, &r) && !strcmp(r.code, "apercu_perime"), "aperçu périmé");
    st_resto_refus_free(&r);
    sj_free(x.ports);
    ge_ds_free(&a);
    ge_ds_free(&b);
    effacer(d);
}

/* ---- 11 : coupure après chaque écriture ----------------------------------------------------------------- */
static int g_etapes, g_coupe;
static void compter(void)
{
    if (++g_etapes == g_coupe) (void)kill(getpid(), SIGKILL);
}

/* État complet d'un dossier : réglages, secrets, page, OSNMA, Septentrio. */
static char *etat(const char *d)
{
    ge_ds o = {0};
    char *s = sens(d);
    ge_ds_cat(&o, s);
    free(s);
    static const char *const F[] = {ST_VIGIE_FILE, ST_VIGIE_AJOUTS, ST_OSNMA_FILE, "secrets/septentrio-login"};
    for (size_t i = 0; i < sizeof F / sizeof *F; i++) {
        char *t = lire(d, F[i]);
        st_ds_printf(&o, "\n%s=%s", F[i], t ? t : "(absent)");
        free(t);
    }
    return st_ds_take(&o);
}

/* Dans un autre processus, coupé à la k-ième écriture ; vrai si la coupure a eu lieu. */
static bool couper(int k, const char *d, bool neuf, const char *f)
{
    fflush(stdout);
    fflush(stderr);
    /* Coupure : arrêt net, sans rien ranger. L'enfant qui va au bout l'écrit d'abord dans le tube. */
    int tube[2];
    if (pipe(tube)) {
        C_CHECK(false, "tube");
        return false;
    }
    pid_t p = fork();
    if (p == 0) {
        g_etapes = 0;
        g_coupe = k;
        st_resto_etape_essai(compter);
        if (f) {
            (void)appliquer(d, neuf, PORTS_A, f, "{\"envoyer\":true}", false);
        } else {
            char t[400];
            snprintf(t, sizeof t, "%s/station.toml", d);
            st_resto_reprise(t);
        }
        (void)!write(tube[1], "f", 1);
        (void)kill(getpid(), SIGKILL);
    }
    close(tube[1]);
    char fini = 0;
    ssize_t lu = read(tube[0], &fini, 1);
    close(tube[0]);
    int s = 0;
    C_CHECK(p > 0 && waitpid(p, &s, 0) == p && WIFSIGNALED(s) && WTERMSIG(s) == SIGKILL && lu >= 0, "coupure simulée");
    return lu == 0;
}

static char *avant_coupure(bool neuf)
{
    char *d = dossier(neuf ? nullptr : SIMPLE SORTIE "password_file = \"secrets/vieux\"\n");
    if (!neuf) ecrire(d, "secrets/vieux", "vieux");
    ecrire(d, ST_VIGIE_FILE, "{\"commune\":\"Avant\"}\n");
    ecrire(d, ST_VIGIE_AJOUTS, "{\"reglage_futur\":\"garde\"}\n");
    return d;
}

static void coupures(void)
{
    char *a = dossier_complet();
    ecrire(a, ST_VIGIE_FILE, "{\"commune\":\"Apres\",\"age_max_s\":33}\n");
    ecrire(a, ST_VIGIE_AJOUTS, "{\"enregistrements_plein\":\"effacer\"}\n");
    ecrire(a, ST_OSNMA_FILE, "{\"actif\":true,\"delai_s\":777}\n");
    char *f = exporter(a, true, nullptr);
    for (int neuf = 0; f && neuf < 2; neuf++) {
        char *d = avant_coupure(neuf), *vieil = etat(d);
        C_CHECK(!strcmp(appliquer(d, neuf, PORTS_A, f, "{\"envoyer\":true}", true), ""), "restauration sans coupure");
        char *nouvel = etat(d);
        effacer(d);
        C_CHECK(strcmp(vieil, nouvel) && strstr(nouvel, "Apres") && strstr(nouvel, "777"), "les deux états diffèrent");
        C_CHECK(strstr(nouvel, "\"reglage_futur\": \"garde\""), "réglage inconnu gardé par la restauration");
        int vus[2] = {0};
        bool encore = true;
        for (int k = 1; encore && k < 60; k++) {
            for (int j = 1; j < 12; j++) {
                d = avant_coupure(neuf);
                encore = couper(k, d, neuf, f);
                bool coupee = couper(j, d, neuf, nullptr); /* coupure pendant la reprise aussi */
                char t[400];
                snprintf(t, sizeof t, "%s/station.toml", d);
                st_resto_reprise(t);
                char *e = etat(d), *att = lire(d, ST_RESTO_ATTENTE);
                bool v = !strcmp(e, vieil), n = !strcmp(e, nouvel);
                C_CHECK((v || n) && !att, "ancien état complet ou nouvel état complet");
                vus[0] += v;
                vus[1] += n;
                free(e);
                free(att);
                effacer(d);
                if (!coupee) break;
            }
        }
        C_CHECK(!encore && vus[0] > 5 && vus[1] > 2, "toutes les écritures ont été coupées");
        free(vieil);
        free(nouvel);
    }
    /* Attente d'une autre configuration : effacée, sans rien appliquer. */
    char *d = avant_coupure(false), t[400];
    snprintf(t, sizeof t, "%s/station.toml", d);
    ecrire(d, ST_RESTO_ATTENTE, "{\"station_sha256\":\"00\",\"vigie\":{\"commune\":\"Piege\"}}");
    st_resto_reprise(t);
    char *v = lire(d, ST_VIGIE_FILE), *w = lire(d, ST_RESTO_ATTENTE);
    C_CHECK(v && !strstr(v, "Piege") && !w, "attente d'une autre configuration ignorée");
    free(v);
    free(w);
    effacer(d);
    /* vigie.json illisible au moment de la reprise : les réglages lisibles à côté restent. */
    d = avant_coupure(false);
    snprintf(t, sizeof t, "%s/station.toml", d);
    ecrire(d, ST_VIGIE_FILE, "{\"commune\":");
    ecrire(d, ST_VIGIE_AJOUTS, "{\"update_check_daily\":false}\n");
    char *toml = lire(d, "station.toml"), h[65] = "", attente[200];
    st_sha256_hex(toml ? toml : "", toml ? strlen(toml) : 0, h);
    snprintf(attente, sizeof attente, "{\"station_sha256\":\"%s\",\"vigie\":{\"commune\":\"Apres\"}}", h);
    ecrire(d, ST_RESTO_ATTENTE, attente);
    st_resto_reprise(t);
    st_vigie_settings vs;
    ge_ds e = {0};
    w = lire(d, ST_RESTO_ATTENTE);
    C_CHECK(!w && st_vigie_settings_load(d, &vs, &e) && !e.len && !strcmp(vs.commune, "Apres") && !vs.update_check_daily,
            "reprise avec vigie.json illisible : réglages lisibles gardés");
    ge_ds_free(&e);
    st_log_clear(); /* journal en mémoire (global) rendu */
    free(toml);
    free(w);
    effacer(d);
    free(f);
    effacer(a);
}

/* ---- 11 : erreur du disque à chaque fsync ----------------------------------------------------------------- */
static int g_fsync, g_fsync_faux;
/* Remplace celui de la bibliothèque C dans ce programme : la g_fsync_faux-ième demande échoue. */
int fsync(int fd)
{
    if (g_fsync_faux && ++g_fsync == g_fsync_faux) {
        errno = EIO;
        return -1;
    }
    return (int)syscall(SYS_fsync, fd);
}

static int compter_r(const char *d);
static void disque(void)
{
    char *a = dossier_complet();
    char *f = exporter(a, true, nullptr);
    for (int neuf = 0; f && neuf < 2; neuf++) {
        char *d = avant_coupure(neuf), *vieil = etat(d);
        C_CHECK(!strcmp(appliquer(d, neuf, PORTS_A, f, "{\"envoyer\":true}", true), ""), "restauration sans erreur");
        char *nouvel = etat(d);
        effacer(d);
        int refus = 0, faits = 0;
        for (int k = 1; k < 200; k++) {
            d = avant_coupure(neuf);
            g_fsync = 0;
            g_fsync_faux = k;
            bool fait = !*appliquer(d, neuf, PORTS_A, f, "{\"envoyer\":true}", false);
            bool atteint = g_fsync >= k;
            g_fsync_faux = 0;
            char *att = lire(d, ST_RESTO_ATTENTE), t[400];
            C_CHECK((att != nullptr) == fait && (fait || !compter_r(d)), "refus : ni attente, ni secret laissé");
            snprintf(t, sizeof t, "%s/station.toml", d);
            st_resto_reprise(t);
            char *e = etat(d);
            C_CHECK(!strcmp(e, fait ? nouvel : vieil), "erreur du disque : nouvel état complet si accepté, ancien si refusé");
            refus += !fait;
            faits += fait;
            free(e);
            free(att);
            effacer(d);
            if (!atteint) break;
        }
        C_CHECK(refus > 10 && faits == 2, "chaque fsync a échoué une fois, dont celui d'après la bascule");
        free(vieil);
        free(nouvel);
    }
    free(f);
    effacer(a);
}

/* ---- 13 : anciens secrets ----------------------------------------------------------------------------------- */
static int compter_r(const char *d)
{
    char p[400];
    snprintf(p, sizeof p, "%s/secrets", d);
    DIR *x = opendir(p);
    int n = 0;
    for (struct dirent *e; x && (e = readdir(x));) n += !strncmp(e->d_name, "r-", 2);
    if (x) closedir(x);
    return n;
}

static void menage(void)
{
    char *d = dossier(SIMPLE);
    char *f = json_de(SIMPLE SORTIE "password_file = \"x\"\n", 2, ",\"secrets\":[{\"path\":\"x\",\"value\":\"v\"}]");
    ecrire(d, "secrets/r-0123456789abcdef-1", "orphelin");
    for (int i = 0; i < 3; i++) C_CHECK(!strcmp(appliquer(d, false, nullptr, f, "{\"envoyer\":true}", true), ""), "restaurations de suite");
    C_CHECK(compter_r(d) == 3, "chaque copie garde ses secrets, l'orphelin part");
    /* Copie illisible : rien n'est supprimé. */
    ecrire(d, "secrets/r-0123456789abcdef-1", "orphelin");
    char p[400];
    snprintf(p, sizeof p, "%s/station.toml.avant-reglage-20250101T000000Z-00000000-0000-4000-8000-000000000000", d);
    C_CHECK(symlink("absent", p) == 0, "copie illisible");
    C_CHECK(!strcmp(appliquer(d, false, nullptr, f, "{\"envoyer\":true}", true), "") && compter_r(d) == 5, "copie illisible : rien supprimé");
    free(f);
    effacer(d);
}

/* ---- 14 : ports ------------------------------------------------------------------------------------------------ */
#define SERIE(id, dev) "[[pipeline]]\nid = \"" id "\"\n[[pipeline.input]]\nkind = \"serial\"\ndevice = \"" dev "\"\n"

static void ports(void)
{
    static const char *const P[] = {ID_A, "/dev/ttyUSB0", nullptr}, *const DEUX[] = {ID_A, ID_B, "/dev/ttyAMA0", nullptr},
                             *const BROCHES[] = {"/dev/ttyAMA0", nullptr};
    char *d = dossier(nullptr);
    sj *o = apercu(d, true, P, SERIE("base", "/dev/ttyUSB0"), nullptr);
    const sj *pl = sj_get(o, "ports");
    bool sur;
    C_CHECK(trouver(o, "a_completer", "port", "id", "base/0") && sj_len(pl) == 2, "ttyUSB0 présent : demandé quand même");
    C_CHECK(sj_as_bool(sj_get(sj_at(pl, 0), "sur"), &sur) && sur && !sj_get(sj_at(pl, 1), "sur"), "un seul by-id : présélectionné");
    sj_free(o);
    o = apercu(d, true, P, SERIE("base", ID_A), nullptr);
    C_CHECK(o && !trouver(o, "a_completer", "port", nullptr, nullptr), "by-id présent : gardé");
    sj_free(o);
    o = apercu(d, true, DEUX, SERIE("base", ID_A "x"), nullptr);
    C_CHECK(trouver(o, "a_completer", "port", nullptr, nullptr) && !sj_get(sj_at(sj_get(o, "ports"), 0), "sur"), "deux by-id : « Choisir… »");
    sj_free(o);
    o = apercu(d, true, BROCHES, SERIE("base", "/dev/ttyAMA0"), nullptr);
    C_CHECK(o && !sj_get(sj_at(sj_get(o, "ports"), 0), "sur"), "ttyAMA0 jamais présélectionné");
    sj_free(o);
    static const char DEUX_RX[] = SERIE("base", "/dev/ttyUSB0") SERIE("deux", "/dev/ttyUSB1");
    C_CHECK(!strcmp(appliquer(d, true, DEUX, DEUX_RX, "{\"ports\":{\"base/0\":\"" ID_A "\",\"deux/0\":\"" ID_A "\"}}", false), "port_double"),
            "même port deux fois refusé");
    C_CHECK(!strcmp(appliquer(d, true, DEUX, SERIE("base", ID_A) SERIE("deux", "/dev/ttyUSB1"), "{\"ports\":{\"deux/0\":\"" ID_A "\"}}", false),
                    "port_double"),
            "port déjà gardé par un autre récepteur refusé");
    C_CHECK(!strcmp(appliquer(d, true, DEUX, DEUX_RX, "{\"ports\":{\"base/0\":\"/dev/ttyUSB7\"}}", false), "port_absent"), "port débranché");
    C_CHECK(!strcmp(appliquer(d, true, DEUX, DEUX_RX, "{\"ports\":{\"base/0\":\"" ID_A "\",\"deux/0\":\"\"}}", true), ""), "« Plus tard »");
    char *t = lire(d, "station.toml");
    C_CHECK(t && strstr(t, ID_A) && !strstr(t, "ttyUSB0") && strstr(t, "ttyUSB1"), "port choisi écrit, l'autre gardé");
    free(t);
    effacer(d);
}

/* ---- 15 : RTKBase ------------------------------------------------------------------------------------------------- */
#define RTK(com, reglage, format, pos, casters)                                                                              \
    "[general]\nversion=2.6.0\n[main]\nposition='" pos "'\ncom_port='" com "'\ncom_port_settings='" reglage                     \
    "'\nreceiver='u-blox_ZED-F9P'\nreceiver_format='" format "'\nantenna_info='ADVNULLANTENNA'\n" casters
#define CASTER(L, l, h, p, m, w, plus)                                                                                        \
    "[ntrip_" L "]\nsvr_addr_" l "='" h "'\nsvr_port_" l "='" p "'\nsvr_pwd_" l "='" w "'\nmnt_name_" l "='" m "'\n" plus
#define POS "46.5 2.5 210.0"
#define C1 CASTER("A", "a", "caster.exemple.net", "2101", "FERME1", "CANARImdp", "rtcm_msg_a='1005(10)'\n")

static void rtkbase_un(const char *d, const char *nom, const char *f, const char *liste, const char *code, const char *envoi)
{
    char r[40];
    sj *o = apercu(d, true, nullptr, f, r);
    ge_ds t = {0};
    if (o) sj_write(&t, o);
    C_CHECK(o && vaut(o, "kind", "rtkbase") && (!code || trouver(o, liste, code, nullptr, nullptr)) && vaut(o, "envoi", envoi), nom);
    C_CHECK(!t.s || !strstr(t.s, "CANARI"), "aperçu RTKBase sans secret");
    ge_ds_free(&t);
    sj_free(o);
}

static void rtkbase(void)
{
    char *d = dossier(nullptr);
    rtkbase_un(d, "u-blox", RTK("ttyGNSS", "115200:8:n:1", "ubx", POS, C1), "a_completer", "port", "choix");
    rtkbase_un(d, "caster proposé", RTK("ttyGNSS", "115200:8:n:1", "ubx", POS, C1), "a_completer", "caster_choix", "choix");
    rtkbase_un(d, "messages par caster", RTK("ttyGNSS", "115200:8:n:1", "ubx", POS, C1), "non_repris", "nr_msgs", "choix");
    rtkbase_un(d, "septentrio", RTK("ttyGNSS", "115200:8:n:1", "sbf", POS, C1) "[x]\n", "a_completer", "port", "choix");
    rtkbase_un(d, "unicore", RTK("ttyGNSS", "115200:8:n:1", "unicore", POS, C1), "a_completer", "format_rx", "choix");
    rtkbase_un(d, "caster d'origine, vide", RTK("ttyGNSS", "115200", "ubx", POS, CASTER("A", "a", "caster.exemple.net", "2101", "Your_mount_name", "", "")),
               "repris", "position", "aucun");
    rtkbase_un(d, "caster incomplet", RTK("ttyGNSS", "115200", "ubx", POS, CASTER("A", "a", "caster.exemple.net", "2101", "F", "", "")), "non_repris",
               "nr_caster", "aucun");
    rtkbase_un(d, "options", RTK("ttyGNSS", "115200", "ubx", POS, CASTER("A", "a", "c.exemple.net", "2101", "F", "CANARI", "ntrip_a_receiver_options='-TADJ=1'\n")),
               "non_repris", "nr_options", "choix");
    rtkbase_un(d, "port de caster illisible", RTK("ttyGNSS", "115200", "ubx", POS, CASTER("A", "a", "c.exemple.net", "99999", "F", "CANARI", "")),
               "a_completer", "caster_port", "choix");
    rtkbase_un(d, "vitesse illisible", RTK("ttyGNSS", "vite", "ubx", POS, C1), "a_completer", "vitesse", "choix");
    rtkbase_un(d, "caster local", RTK("ttyGNSS", "115200", "ubx", POS, C1 "[local_ntrip_caster]\nlocal_ntripc_mnt_name='X'\n"), "non_repris", "nr_local", "choix");
    rtkbase_un(d, "enregistrement", RTK("ttyGNSS", "115200", "ubx", POS, C1 "[local_storage]\ndatadir='/x'\n"), "non_repris", "nr_enr", "choix");
    static const char *const POSITIONS[] = {
        RTK("ttyGNSS", "115200", "ubx", "0 0 0", C1), RTK("ttyGNSS", "115200", "ubx", "46,5 2,5 210,0", C1),
        RTK("ttyGNSS", "115200", "ubx", "4397000.1 192000.6 4603000.5", C1), RTK("ttyGNSS", "115200", "ubx", "46.5 2.5", C1),
        RTK("ttyGNSS", "115200", "ubx", "", C1)};
    for (size_t i = 0; i < sizeof POSITIONS / sizeof *POSITIONS; i++) {
        rtkbase_un(d, "position illisible", POSITIONS[i], "a_completer", "position_absente", "sans");
        C_CHECK(!strcmp(appliquer(d, true, nullptr, POSITIONS[i], "{\"envoyer\":true}", false), "position_manquante"), "envois refusés");
    }
    char r[40];
    C_CHECK(!apercu(d, true, nullptr, RTK("", "115200", "ubx", POS, C1), r) && !strcmp(r, "rtkbase_sans_recepteur"), "sans récepteur");
    /* Casters identiques : le second est éteint d'office. */
    static const char DOUBLE[] = RTK("ttyGNSS", "115200", "ubx", POS, C1 CASTER("B", "b", "CASTER.exemple.net", "2101", "FERME1", "CANARIb", ""));
    sj *o = apercu(d, true, nullptr, DOUBLE, nullptr);
    C_CHECK(!sj_get(trouver(o, "a_completer", "caster_choix", "id", "ntrip_a"), "doublon") &&
                sj_get(trouver(o, "a_completer", "caster_choix", "id", "ntrip_b"), "doublon"),
            "casters identiques : doublon");
    sj_free(o);
    /* Plusieurs récepteurs : même antenne, un sans port. */
    static const char PLUSIEURS[] =
        RTK("ttyGNSS", "115200", "ubx", POS, C1) "[receiver_stream_2]\nstream_2_label='Second'\nstream_2_device='/dev/ttyUSB1'\n"
                                                 "stream_2_baudrate='115200'\nstream_2_format='ubx'\n"
                                                 "[receiver_stream_3]\nstream_3_label='Sansport'\nstream_3_device=''\n";
    rtkbase_un(d, "même antenne", PLUSIEURS, "a_completer", "meme_antenne", "choix");
    rtkbase_un(d, "récepteur sans port", PLUSIEURS, "non_repris", "nr_recepteur", "choix");
    /* Fins de ligne Windows, puis application : second caster rallumé à la main, premier éteint. */
    ge_ds w = {0};
    for (const char *p = DOUBLE; *p; p++) {
        if (*p == '\n') ge_ds_ch(&w, '\r');
        ge_ds_ch(&w, *p);
    }
    C_CHECK(!strcmp(appliquer(d, true, PORTS_A, w.s, "{\"envoyer\":true,\"ports\":{\"base/0\":\"" ID_A "\"},\"casters\":{\"ntrip_a\":false,\"ntrip_b\":true}}", true), ""),
            "RTKBase appliqué, fins de ligne Windows");
    ge_ds_free(&w);
    char *t = lire(d, "station.toml"), *s = sens(d);
    C_CHECK(t && strstr(t, "host = \"CASTER.exemple.net\"") && !strstr(t, "caster.exemple.net") && strstr(t, ID_A) && !strstr(t, "CANARI"),
            "casters choisis");
    C_CHECK(strstr(s, "CANARIb"), "mot de passe du caster repris");
    free(t);
    free(s);
    effacer(d);
}

/* Droit de mise à jour d'un hub venu du fichier : annoncé, et coupé tant qu'il n'est pas coché. */
static void hub_du_fichier(void)
{
#define DEUX_CHAINES SIMPLE "[[pipeline]]\nid = \"deux\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:10\"\n"
#define LIAISON(ch) "[[hub]]\nurl = \"https://hub.exemple.net\"\ntoken_file = \"secrets/jeton-" ch "\"\nca_file = \"secrets/ac\"\npipeline = \"" ch "\"\nupdate_signing_key = \"" CLE2 "\"\n"
    ge_ds plus = {0};
    sj *ac = sj_str(PEM);
    ge_ds_cat(&plus, ",\"secrets\":[{\"path\":\"secrets/jeton-base\",\"value\":\"jeton-un\"},{\"path\":\"secrets/jeton-deux\","
                     "\"value\":\"jeton-deux\"}],\"ca\":[{\"path\":\"secrets/ac\",\"value\":");
    sj_write(&plus, ac);
    ge_ds_cat(&plus, "}]");
    sj_free(ac);
    char *f = json_de(DEUX_CHAINES LIAISON("base") "update = true\nreceiver_updates = true\n" LIAISON("deux") "update = true\nreceiver_updates = true\n", 2, plus.s);
    char *d = dossier(SIMPLE);
    sj *o = apercu(d, false, nullptr, f, nullptr);
    const sj *l = sj_get(o, "hub_maj"), *x = sj_at(l, 0);
    bool prog = false, rec = false;
    C_CHECK(o && sj_len(l) == 1 && vaut(x, "host", "hub.exemple.net") && vaut(x, "cle", CLE2) && sj_as_bool(sj_get(x, "programme"), &prog) &&
                prog && sj_as_bool(sj_get(x, "recepteur"), &rec) && rec,
            "hub du fichier : l'aperçu dit le hub, ses droits et sa clé, une fois");
    C_CHECK(!trouver(o, "non_repris", "nr_cle", nullptr, nullptr), "hub du fichier : rien d'annoncé comme gardé du boîtier");
    sj_free(o);
    /* Sans réponse, comme décoché : la liaison est reprise, sans aucun droit ni clé. */
    static const char *const CHOIX[] = {"{\"envoyer\":true}", "{\"envoyer\":true,\"hub_maj\":false}", "{\"envoyer\":true,\"hub_maj\":true}"};
    for (int i = 0; i < 3; i++) {
        char *dd = dossier(SIMPLE);
        C_CHECK(!strcmp(appliquer(dd, false, nullptr, f, CHOIX[i], true), ""), "hub du fichier : appliqué");
        char *t = lire(dd, "station.toml");
        st_config c;
        bool lu = t && st_config_parse(t, strlen(t), &c);
        C_CHECK(lu && c.n_hub == 2, "hub du fichier : liaisons reprises");
        for (size_t k = 0; lu && k < c.n_hub; k++) {
            const st_hub_config *h = &c.hub[k];
            C_CHECK(!strcmp(h->url, "https://hub.exemple.net") && h->token_file, "hub du fichier : adresse et jeton");
            C_CHECK(i == 2 ? h->update && h->receiver_updates && h->update_signing_key && !strcmp(h->update_signing_key, CLE2)
                           : !h->update && !h->receiver_updates && !h->update_signing_key && !h->update_key_history,
                    i == 2 ? "hub du fichier : droit coché, gardé" : "hub du fichier : droit non coché, coupé avec sa clé");
        }
        if (lu) st_config_free(&c);
        free(t);
        effacer(dd);
    }
    C_CHECK(!strcmp(appliquer(d, false, nullptr, f, "{\"envoyer\":true,\"hub_maj\":1}", true), "choix_inconnu"), "hub du fichier : réponse illisible refusée");
    free(f);
    /* Clé sans droit : rien à cocher ; un droit coché que l'aperçu n'a pas montré est refusé. */
    f = json_de(SIMPLE LIAISON("base") "update = false\n", 2, plus.s);
    o = apercu(d, false, nullptr, f, nullptr);
    C_CHECK(o && !sj_len(sj_get(o, "hub_maj")), "hub du fichier sans droit : rien à cocher");
    const sj *nc = trouver(o, "non_repris", "nr_cle", nullptr, nullptr);
    C_CHECK(nc && sj_get(nc, "hub") && !sj_get(nc, "page"), "hub du fichier sans droit : clé annoncée comme non reprise");
    sj_free(o);
    char *ds = dossier(SIMPLE);
    C_CHECK(!strcmp(appliquer(ds, false, nullptr, f, "{\"envoyer\":true}", true), ""), "hub du fichier sans droit : appliqué");
    char *ts = lire(ds, "station.toml");
    C_CHECK(ts && strstr(ts, "hub.exemple.net") && !strstr(ts, "update_signing_key"), "hub du fichier sans droit : liaison reprise sans la clé");
    free(ts);
    effacer(ds);
    C_CHECK(!strcmp(appliquer(d, false, nullptr, f, "{\"envoyer\":true,\"hub_maj\":true}", true), "choix_inconnu"),
            "hub du fichier sans droit : droit jamais ajouté");
    free(f);
    ge_ds_free(&plus);
    effacer(d);
#undef LIAISON
#undef DEUX_CHAINES
}

void c_restauration(void)
{
    const char *t = getenv("TMPDIR");
    snprintf(g_racine, sizeof g_racine, "%s/station-resto-XXXXXX", t && strlen(t) < 100 ? t : "/tmp");
    C_CHECK(mkdtemp(g_racine) != nullptr, "dossier d'essai");
    (void)setenv("RESTO_ENV_CASTER", "CANARIvariable1", 1);
    (void)setenv("RESTO_ENV_SNMP", "CANARIvariable2", 1);
    aller_retour();
    sans_secret();
    refus_chemins();
    boitier();
    hub_du_boitier();
    hub_du_fichier();
    identite_locale();
    reponses();
    coupures();
    disque();
    menage();
    ports();
    rtkbase();
    (void)unsetenv("RESTO_ENV_CASTER");
    (void)unsetenv("RESTO_ENV_SNMP");
    effacer(st_strdup(g_racine));
}
