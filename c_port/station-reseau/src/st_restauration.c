/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Réglages gardés dans un fichier : voir include/station/st_restauration.h.
 *
 * Une seule préparation sert à l'aperçu et à l'application : le fichier devient un document station.toml
 * complet, en mémoire, avec la liste des secrets à poser. L'aperçu la montre ; l'application la refait avec
 * les réponses de l'exploitant, puis écrit. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_restauration.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "station/st_appairage.h"
#include "station/st_cli.h"
#include "station/st_correction.h"
#include "station/st_etats.h"
#include "station/st_files.h"
#include "station/st_monitor.h"
#include "station/st_osnma.h"
#include "station/st_rtkbase.h"
#include "station/st_rxlogin.h"
#include "station/st_tedit.h"
#include "station/st_update.h"
#include "station/st_valid.h"
#include "station/st_version.h"
#include "station/st_vigie.h"
#include "../../station/src/st_util.h"

#define SECRET_MAX ((size_t)64 << 10) /* un secret ou une autorité lus sur le boîtier */
#define SAISIE_MAX 1024u
#define ATTENTE_MAX ((uint64_t)512 << 10)
#define LOGIN_CLE "secrets/" ST_RXLOGIN_FILE

static void (*g_etape)(void);
void st_resto_etape_essai(void (*fn)(void)) { g_etape = fn; }
static void etape(void)
{
    if (g_etape) g_etape();
}

/* ---- Refus ----------------------------------------------------------------------------------- */
void st_resto_refus_free(st_resto_refus *e)
{
    ge_ds_free(&e->detail);
    ge_ds_free(&e->liste);
    *e = (st_resto_refus){0};
}

int st_resto_statut(const char *code)
{
    static const struct {
        const char *c;
        int s;
    } T[] = {{"existe", 409},     {"apercu_perime", 409}, {"fichier_trop_gros", 413},
             {"ecriture", 500},   {"reglages_illisibles", 500}, {"choix_inconnu", 400}};
    for (size_t i = 0; i < sizeof T / sizeof *T; i++)
        if (!strcmp(T[i].c, code)) return T[i].s;
    return 422;
}

static bool refus(st_resto_refus *e, const char *code, const char *detail)
{
    if (!e->code) {
        e->code = code;
        if (detail) ge_ds_cat(&e->detail, detail);
    }
    return false;
}

static bool refus_champ(st_resto_refus *e, const char *code, const char *champ)
{
    if (!e->code) snprintf(e->champ, sizeof e->champ, "%s", champ);
    return refus(e, code, nullptr);
}

/* ---- JSON ------------------------------------------------------------------------------------ */
void st_resto_json_efface(sj *v)
{
    if (!v) return;
    /* Profondeur bornée à 128 par la lecture. */
    if (v->kind == SJ_STR && v->s.p) OPENSSL_cleanse(v->s.p, v->s.n);
    if (v->kind == SJ_ARR)
        while (v->a.n) st_resto_json_efface(v->a.v[--v->a.n]);
    if (v->kind == SJ_OBJ)
        while (v->o.n) {
            sj_member *m = &v->o.m[--v->o.n];
            st_resto_json_efface(m->v);
            free(m->k);
        }
    sj_free(v);
}

static sj *code_obj(const char *code)
{
    sj *o = sj_obj();
    if (o && !sj_set(o, "code", sj_str(code))) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

static void mettre(bool *bon, sj *o, const char *k, sj *v)
{
    if (!sj_set(o, k, v)) *bon = false;
}

static void texte(bool *bon, sj *o, const char *k, const char *s)
{
    if (s) mettre(bon, o, k, sj_str(s));
}

static void poser(bool *bon, sj *arr, sj *o)
{
    if (!o || !sj_push(arr, o)) *bon = false;
}

/* Texte d'un champ (sans NUL), ou nullptr. */
static const char *champ_txt(const sj *o, const char *k)
{
    const char *p;
    size_t n;
    return sj_as_str(sj_get(o, k), &p, &n) && strlen(p) == n ? p : nullptr;
}

/* ---- Petits outils --------------------------------------------------------------------------- */
static void dossier_de(const char *config_path, ge_ds *d)
{
    const char *s = strrchr(config_path, '/');
    if (!s)
        ge_ds_ch(d, '.');
    else
        ge_ds_catn(d, config_path, s == config_path ? 1 : (size_t)(s - config_path));
}

static const char *nom_de(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

/* La clé et les deux secrets de la liaison en un clic restent attachés à leur boîtier.
 * Les anciens « pairing-… », « caster-… » et les certificats publics restent portables. */
static bool identite_locale(const char *ref)
{
    if (!ref) return false;
    const char *nom = nom_de(ref);
    if (!strcmp(nom, ".station-ed25519") || !strcmp(nom, ".station-liaison.json")) return true;
    size_t dir = (size_t)(nom - ref), n = strlen(nom);
    if (dir < 8 || memcmp(nom - 8, "secrets/", 8) || (dir > 8 && nom[-9] != '/')) return false;
    return !strncmp(nom, "liaison-source-", 15) ||
           (n > 14 && !strncmp(nom, "liaison-", 8) && !strcmp(nom + n - 6, "-token"));
}

/* Fichier du boîtier désigné par sa propre configuration : 0, ou -errno (-EILSEQ : pas de l'UTF-8). */
static int lire_boitier(const char *base, const char *ref, ge_ds *out)
{
    ge_ds p = {0};
    if (ref[0] != '/') st_ds_printf(&p, "%s/", base);
    ge_ds_cat(&p, ref);
    int fd = p.oom ? -1 : open(p.s, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    int r = p.oom ? -ENOMEM : fd < 0 ? -errno : 0;
    ge_ds_free(&p);
    if (r) return r;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) r = -EINVAL;
    char b[4096];
    while (!r) {
        ssize_t k = read(fd, b, sizeof b);
        if (k < 0) r = errno == EINTR ? 0 : -errno;
        if (k == 0) break;
        if (k > 0) ge_ds_catn(out, b, (size_t)k);
        if (out->len > SECRET_MAX) r = -EFBIG;
        if (out->oom) r = -ENOMEM;
    }
    OPENSSL_cleanse(b, sizeof b);
    close(fd);
    if (!r && !ge_utf8_valid(out->s ? out->s : "", out->len)) r = -EILSEQ;
    if (r) st_secret_free(out);
    return r;
}

/* Valeur d'un secret du boîtier, sans ses fins de ligne (comme st_secret_load) ; -ENOENT s'il n'existe pas. */
static int secret_boitier(const char *base, const char *fichier, const char *env, ge_ds *out)
{
    if (fichier) {
        int r = lire_boitier(base, fichier, out);
        while (!r && out->len && (out->s[out->len - 1] == '\n' || out->s[out->len - 1] == '\r')) out->s[--out->len] = 0;
        return r;
    }
    const char *v = env ? getenv(env) : nullptr;
    if (!v) return -ENOENT;
    if (!ge_utf8_valid(v, strlen(v))) return -EILSEQ;
    ge_ds_cat(out, v);
    return 0;
}

/* Blocs CERTIFICATE d'un texte PEM, et rien d'autre (une clé privée rangée là ne sort pas). */
static void certificats(const char *s, size_t n, ge_ds *out)
{
    static const char D[] = "-----BEGIN CERTIFICATE-----", F[] = "-----END CERTIFICATE-----";
    bool dans = false;
    size_t debut = out->len;
    for (size_t i = 0; i < n;) {
        size_t j = i;
        while (j < n && s[j] != '\n') j++;
        size_t k = j;
        while (k > i && (s[k - 1] == '\r' || s[k - 1] == ' ')) k--;
        size_t l = k - i;
        if (l == sizeof D - 1 && !memcmp(s + i, D, l)) {
            dans = true;
            out->len = debut;
            st_ds_printf(out, "%s\n", D);
        } else if (dans && l == sizeof F - 1 && !memcmp(s + i, F, l)) {
            st_ds_printf(out, "%s\n", F);
            dans = false;
            debut = out->len;
        } else if (dans) {
            bool b64 = true;
            for (size_t q = i; q < k && b64; q++)
                b64 = (s[q] >= 'A' && s[q] <= 'Z') || (s[q] >= 'a' && s[q] <= 'z') || (s[q] >= '0' && s[q] <= '9') ||
                      s[q] == '+' || s[q] == '/' || s[q] == '=';
            if (b64 && l) {
                ge_ds_catn(out, s + i, l);
                ge_ds_ch(out, '\n');
            } else if (l) {
                dans = false;
                out->len = debut;
            }
        }
        i = j + 1;
    }
    if (out->len != debut) out->len = debut;
    if (out->s) out->s[out->len] = 0;
}

/* Hôte sans identifiants : après le dernier « @ », jusqu'à « / », « ? » ou « # ». */
static char *hote_net(const char *h)
{
    const char *a = strrchr(h, '@');
    if (a) h = a + 1;
    return st_strndup(h, strcspn(h, "/?#"));
}

static void hote(bool *bon, sj *o, const char *k, const char *h)
{
    char *s = h ? hote_net(h) : nullptr;
    if (s) mettre(bon, o, k, sj_str(s));
    free(s);
}

static const char *env_de(const st_secret *s) { return s->password_file ? nullptr : s->password_env; }

/* ---- Tables du document ---------------------------------------------------------------------- */
/* Élément i d'un tableau de tables, écrit `[[k]]`, `k = [{…}]` ou `[k]`. */
static st_te *element(const st_te *t, const char *k, size_t i)
{
    st_te *v = t ? st_te_get(t, k) : nullptr;
    if (!v) return nullptr;
    if (v->kind == ST_TE_AOT || v->kind == ST_TE_ARR) return i < v->n ? v->el[i] : nullptr;
    return i ? nullptr : v;
}

static bool te_txt(st_te *t, const char *k, const char *s)
{
    return t && st_te_insert(t, k, st_te_str(s, strlen(s)));
}

/* Nombre tel qu'il est écrit dans le fichier, sans arrondi. */
static char *te_nombre(const st_te *v)
{
    ge_ds d = {0};
    if (v && v->repr.has && v->repr.s) {
        for (size_t i = 0; i < v->repr.n; i++)
            if (v->repr.s[i] != '_' && v->repr.s[i] != '+' && v->repr.s[i] != ' ') ge_ds_ch(&d, v->repr.s[i]);
    } else if (v && v->kind == ST_TE_INT) {
        st_ds_i(&d, v->i);
    } else if (v && v->kind == ST_TE_FLOAT) {
        ge_ds_disp(&d, v->f);
    }
    return st_ds_take(&d);
}

/* ---- Secrets d'une configuration --------------------------------------------------------------- */
typedef enum { DE_NULLE_PART, DU_FICHIER, DE_LA_SAISIE, DU_BOITIER } origine;
typedef enum { S_ENTREE, S_SORTIE, S_LOCAL, S_NTFY_URL, S_WEBHOOK_URL, S_NTFY, S_WEBHOOK, S_TELEGRAM, S_COURRIEL, S_SNMP, S_HUB } sorte;

typedef struct {
    sorte quoi;
    char id[16];
    st_te *tab; /* table du document, ou nullptr */
    const char *cle, *cle_env;
    const char *fichier, *env; /* texte de la clé en place */
    const char *hote, *montage;
    ge_ds dest; /* destinataire complet */
    ge_ds val;
    origine or;
} secret;

typedef struct {
    secret *v;
    size_t n;
    bool oom;
} secrets;

static void secrets_free(secrets *l)
{
    for (size_t i = 0; i < l->n; i++) {
        ge_ds_free(&l->v[i].dest);
        st_secret_free(&l->v[i].val);
    }
    free(l->v);
    *l = (secrets){0};
}

static secret *secret_new(secrets *l, sorte quoi, st_te *tab, const char *cle, const char *cle_env, const char *fichier,
                          const char *env)
{
    secret *v = realloc(l->v, (l->n + 1) * sizeof *v);
    if (!v) {
        l->oom = true;
        return nullptr;
    }
    l->v = v;
    v = &l->v[l->n++];
    *v = (secret){.quoi = quoi, .tab = tab, .cle = cle, .cle_env = cle_env, .fichier = fichier, .env = env};
    snprintf(v->id, sizeof v->id, "s%zu", l->n);
    return v;
}

/* Champ d'un destinataire : longueur puis texte, pour qu'aucun séparateur ne trompe. */
static void dest(secret *s, const char *x)
{
    if (s) st_ds_printf(&s->dest, "%zu:%s;", x ? strlen(x) + 1 : 0, x ? x : "");
}

/* Autorité de certification : rend le contenu désigné par `ref`, ou faux. */
typedef bool (*ca_fn)(void *ctx, const char *ref, ge_ds *out);

static void dest_reseau(secret *s, const char *host, uint16_t port, const char *mnt, const char *user, bool tls,
                        const char *ca_file, ca_fn ca, void *ctx)
{
    if (!s) return;
    char p[24];
    snprintf(p, sizeof p, "%u %s", (unsigned)port, tls ? "tls" : "clair");
    dest(s, host);
    dest(s, p);
    dest(s, mnt);
    dest(s, user);
    ge_ds c = {0};
    if (!ca_file)
        dest(s, nullptr);
    else if (ca(ctx, ca_file, &c))
        dest(s, c.s);
    else
        ge_ds_free(&s->dest); /* destinataire inconnu : ne ressemble à aucun autre */
    ge_ds_free(&c);
}

/* Tous les secrets de la configuration, dans l'ordre du document. `hub` : avec les liaisons au hub. */
static void enumerer(secrets *l, const st_config *c, const st_te *racine, bool hub, ca_fn ca, void *ctx)
{
    for (size_t i = 0; i < c->n_pipelines; i++) {
        const st_pipeline *p = &c->pipelines[i];
        const st_te *tp = element(racine, "pipeline", i);
        for (size_t j = 0; j < p->n_inputs; j++) {
            const st_input *in = &p->inputs[j];
            if (in->kind != ST_IN_NTRIP) continue;
            if (!st_secret_is_set(&in->secret)) continue;
            secret *s = secret_new(l, S_ENTREE, element(tp, "input", j), "password_file", "password_env",
                                   in->secret.password_file, env_de(&in->secret));
            dest(s, "entree");
            dest_reseau(s, in->host, in->port, in->mountpoint, in->user, in->tls, in->ca_file, ca, ctx);
            if (s) s->hote = in->host, s->montage = in->mountpoint;
        }
        for (size_t j = 0; j < p->n_outputs; j++) {
            const st_output *o = &p->outputs[j];
            bool local = o->kind == ST_OUT_NTRIP_CASTER;
            if ((o->kind != ST_OUT_NTRIP && !local) || !st_secret_is_set(&o->secret)) continue;
            secret *s = secret_new(l, local ? S_LOCAL : S_SORTIE, element(tp, "output", j), "password_file",
                                   "password_env", o->secret.password_file, env_de(&o->secret));
            dest(s, local ? "local" : "sortie");
            if (local) {
                dest(s, o->listen);
                dest(s, o->mountpoint);
                dest(s, o->user);
            } else {
                dest_reseau(s, o->host, o->port, o->mountpoint, o->user, o->tls, o->ca_file, ca, ctx);
            }
            if (s) s->hote = local ? o->listen : o->host, s->montage = o->mountpoint;
        }
    }
    if (c->has_notify) {
        const st_notify_config *n = &c->notify;
        st_te *t = racine ? st_te_get(racine, "notify") : nullptr;
        secret *s;
        if (n->ntfy_token_file && (s = secret_new(l, S_NTFY, t, "ntfy_token_file", nullptr, n->ntfy_token_file, nullptr)))
            dest(s, "ntfy"), dest(s, n->ntfy);
        if (n->webhook_token_file &&
            (s = secret_new(l, S_WEBHOOK, t, "webhook_token_file", nullptr, n->webhook_token_file, nullptr)))
            dest(s, "webhook"), dest(s, n->webhook);
        if (n->telegram_token_file &&
            (s = secret_new(l, S_TELEGRAM, t, "telegram_token_file", nullptr, n->telegram_token_file, nullptr)))
            dest(s, "telegram"), dest(s, n->telegram_chat_id);
        if (n->email_password_file &&
            (s = secret_new(l, S_COURRIEL, t, "email_password_file", nullptr, n->email_password_file, nullptr))) {
            dest(s, "courriel");
            dest(s, n->email_smtp);
            dest(s, n->email_user);
            s->hote = n->email_to;
        }
    }
    if (c->has_snmp && (c->snmp.community_file || c->snmp.community_env)) {
        secret *s = secret_new(l, S_SNMP, racine ? st_te_get(racine, "snmp") : nullptr, "community_file", "community_env",
                               c->snmp.community_file, c->snmp.community_file ? nullptr : c->snmp.community_env);
        dest(s, "snmp");
        dest(s, c->snmp.listen);
    }
    for (size_t i = 0; hub && i < c->n_hub; i++) {
        const st_hub_config *h = &c->hub[i];
        if (!h->token_file) continue;
        secret *s = secret_new(l, S_HUB, element(racine, "hub", i), "token_file", nullptr, h->token_file, nullptr);
        dest(s, "hub");
        dest_reseau(s, h->url, 0, h->pipeline, nullptr, false, h->ca_file, ca, ctx);
        if (s) s->hote = h->url;
    }
}

/* ---- Réglages de ce boîtier ------------------------------------------------------------------ */
typedef struct {
    ge_ds base, texte;
    st_config cfg;
    st_te_doc doc;
    bool a_cfg, a_doc;
    secrets s;
} boitier;

static bool ca_boitier(void *ctx, const char *ref, ge_ds *out)
{
    const boitier *b = ctx;
    ge_ds t = {0};
    if (lire_boitier(b->base.s, ref, &t)) return false;
    certificats(t.s ? t.s : "", t.len, out);
    st_secret_free(&t);
    return out->len > 0;
}

static void boitier_free(boitier *b)
{
    secrets_free(&b->s);
    if (b->a_cfg) st_config_free(&b->cfg);
    if (b->a_doc) st_te_doc_free(&b->doc);
    ge_ds_free(&b->base);
    ge_ds_free(&b->texte);
    *b = (boitier){0};
}

/* `texte` : station.toml en place, déjà lu ; nullptr sur une Station neuve. */
static bool boitier_ouvrir(boitier *b, const char *config_path, const char *t, size_t n, st_resto_refus *e)
{
    *b = (boitier){0};
    dossier_de(config_path, &b->base);
    if (b->base.oom || !b->base.s) return refus(e, "ecriture", "mémoire épuisée");
    if (!t) return true;
    ge_ds_catn(&b->texte, t, n);
    if (b->texte.oom) return refus(e, "ecriture", "mémoire épuisée");
    b->a_cfg = st_config_parse(b->texte.s ? b->texte.s : "", b->texte.len, &b->cfg);
    if (!b->a_cfg) return refus(e, "reglages_illisibles", "station.toml de cette Station illisible");
    b->a_doc = st_te_parse(b->texte.s ? b->texte.s : "", b->texte.len, &b->doc) == 0;
    if (!b->a_doc) return refus(e, "reglages_illisibles", "station.toml de cette Station illisible");
    return true;
}

/* Copie du texte en place, sans verrou (rien n'est créé) : 1 lu, 0 absent, -1 illisible. */
static int texte_en_place(const char *config_path, ge_ds *out)
{
    struct stat st;
    if (lstat(config_path, &st) != 0) return errno == ENOENT ? 0 : -1;
    ge_ds p = {0};
    if (!strchr(config_path, '/')) ge_ds_cat(&p, "./");
    ge_ds_cat(&p, config_path);
    int r = p.oom ? -1 : st_cf_read_secret(p.s, ST_CONFIG_MAX_BYTES, out);
    ge_ds_free(&p);
    return r ? -1 : 1;
}

/* ---- Fichier à télécharger ------------------------------------------------------------------- */
typedef struct {
    st_resto_refus *e;
    sj *ca, *secrets;
    const char *base;
    size_t n; /* secrets/a-saisir-<n> */
    bool avec, bon;
} export;

static bool deja(const sj *arr, const char *path)
{
    for (size_t i = 0; i < sj_len(arr); i++) {
        const char *p = champ_txt(sj_at(arr, i), "path");
        if (p && !strcmp(p, path)) return true;
    }
    return false;
}

static void ajouter(export *x, sj *arr, const char *path, const ge_ds *v)
{
    sj *o = sj_obj();
    if (!o) {
        x->bon = false;
        return;
    }
    mettre(&x->bon, o, "path", sj_str(path));
    mettre(&x->bon, o, "value", sj_strn(v->s ? v->s : "", v->len));
    poser(&x->bon, arr, o);
}

static void illisible(export *x, const char *quoi, const char *ou)
{
    char *h = ou ? hote_net(ou) : nullptr;
    if (x->e->liste.len) ge_ds_cat(&x->e->liste, ", ");
    ge_ds_cat(&x->e->liste, quoi);
    if (h && *h) st_ds_printf(&x->e->liste, " (%s)", h);
    free(h);
}

/* Clé remplacée dans une copie de la configuration : le texte d'origine ne sort pas. */
static void renommer(export *x, char **fichier, char **env)
{
    if (!*fichier && !(env && *env)) return;
    char n[40];
    snprintf(n, sizeof n, "secrets/a-saisir-%zu", ++x->n);
    free(*fichier);
    *fichier = st_strdup(n);
    if (!*fichier) x->bon = false;
    if (env) {
        free(*env);
        *env = nullptr;
    }
}

static void exporter_secret(export *x, char **fichier, char **env, const char *quoi, const char *ou)
{
    const char *cle = *fichier ? *fichier : env ? *env : nullptr;
    if (!cle) return;
    /* Une sauvegarde de réglages ne duplique pas la Station, même avec les mots de passe. */
    if (!x->avec || identite_locale(*fichier)) {
        renommer(x, fichier, env);
        return;
    }
    if (deja(x->secrets, cle)) return;
    ge_ds v = {0};
    int r = secret_boitier(x->base, *fichier, *fichier ? nullptr : cle, &v);
    if (!r)
        ajouter(x, x->secrets, cle, &v);
    else if (r != -ENOENT)
        illisible(x, quoi, ou);
    st_secret_free(&v);
}

static void exporter_ca(export *x, char **ca_file, const char *ou)
{
    if (!*ca_file) return;
    if (identite_locale(*ca_file)) {
        renommer(x, ca_file, nullptr);
        return;
    }
    ge_ds t = {0}, c = {0};
    int r = lire_boitier(x->base, *ca_file, &t);
    if (!r) certificats(t.s ? t.s : "", t.len, &c);
    st_secret_free(&t);
    /* Un certificat hors UTF-8 (DER) ne tient pas dans ce fichier : il sera à remettre, comme un absent. */
    if (r && r != -ENOENT && r != -EILSEQ) illisible(x, "certificat", ou);
    if (!x->avec) renommer(x, ca_file, nullptr);
    if (c.len && *ca_file && !deja(x->ca, *ca_file)) ajouter(x, x->ca, *ca_file, &c);
    ge_ds_free(&c);
}

static void sans_identifiants(export *x, char **h)
{
    if (!*h) return;
    char *n = hote_net(*h);
    if (!n) {
        x->bon = false;
        return;
    }
    free(*h);
    *h = n;
}

static void retirer(char **s, sj *manque, const char *nom, bool *bon)
{
    if (!*s) return;
    OPENSSL_cleanse(*s, strlen(*s));
    free(*s);
    *s = nullptr;
    poser(bon, manque, sj_str(nom));
}

/* Nom de la base réduit à [a-z0-9-]. */
static void nom_fichier(ge_ds *d, const char *nom)
{
    size_t n0 = d->len;
    for (const char *p = nom ? nom : ""; *p && d->len - n0 < 40; p++) {
        char c = *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            ge_ds_ch(d, c);
        else if (((unsigned char)c < 0x80 || (unsigned char)c >= 0xc0) && d->len > n0 && d->s[d->len - 1] != '-')
            ge_ds_ch(d, '-');
    }
    while (d->len > n0 && d->s[d->len - 1] == '-') d->s[--d->len] = 0;
    if (d->len == n0) ge_ds_cat(d, "base");
}

bool st_resto_export(const char *config_path, bool avec, int64_t now_ms, ge_ds *out, ge_ds *nom, st_resto_refus *e)
{
    ge_ds t = {0}, toml = {0}, at = {0};
    boitier b = {0};
    export x = {.e = e, .avec = avec, .bon = true, .ca = sj_arr(), .secrets = sj_arr()};
    sj *manque = sj_arr(), *o = sj_obj();
    bool ok = false;
    if (!x.ca || !x.secrets || !manque || !o) {
        refus(e, "reglages_illisibles", "mémoire épuisée");
        goto out;
    }
    if (texte_en_place(config_path, &t) != 1) {
        refus(e, "reglages_illisibles", "station.toml illisible");
        goto out;
    }
    if (!boitier_ouvrir(&b, config_path, t.s ? t.s : "", t.len, e)) goto out;
    x.base = b.base.s;
    st_config *c = &b.cfg;
    for (size_t i = 0; i < c->n_pipelines; i++) {
        st_pipeline *p = &c->pipelines[i];
        for (size_t j = 0; j < p->n_inputs; j++) {
            st_input *in = &p->inputs[j];
            exporter_secret(&x, &in->secret.password_file, &in->secret.password_env, "entrée", in->host);
            exporter_ca(&x, &in->ca_file, in->host);
            if (!avec) sans_identifiants(&x, &in->host), sans_identifiants(&x, &in->address);
        }
        for (size_t j = 0; j < p->n_outputs; j++) {
            st_output *q = &p->outputs[j];
            exporter_secret(&x, &q->secret.password_file, &q->secret.password_env, "caster",
                            q->host ? q->host : q->mountpoint);
            exporter_ca(&x, &q->ca_file, q->host);
            if (!avec) sans_identifiants(&x, &q->host);
        }
    }
    for (size_t i = 0; i < c->n_hub; i++) {
        exporter_secret(&x, &c->hub[i].token_file, nullptr, "liaison au hub", nullptr);
        exporter_ca(&x, &c->hub[i].ca_file, nullptr);
    }
    if (c->has_notify) {
        st_notify_config *n = &c->notify;
        exporter_secret(&x, &n->ntfy_token_file, nullptr, "ntfy", nullptr);
        exporter_secret(&x, &n->webhook_token_file, nullptr, "webhook", nullptr);
        exporter_secret(&x, &n->telegram_token_file, nullptr, "telegram", nullptr);
        exporter_secret(&x, &n->email_password_file, nullptr, "courriel", nullptr);
        if (!avec) {
            retirer(&n->ntfy, manque, "ntfy", &x.bon);
            retirer(&n->webhook, manque, "webhook", &x.bon);
        }
    }
    if (c->has_snmp) exporter_secret(&x, &c->snmp.community_file, &c->snmp.community_env, "SNMP", nullptr);
    {
        ge_ds v = {0};
        int r = lire_boitier(x.base, LOGIN_CLE, &v);
        if (r && r != -ENOENT)
            illisible(&x, "récepteur Septentrio", nullptr);
        else if (!r && !avec)
            poser(&x.bon, manque, sj_str("septentrio"));
        else if (!r)
            ajouter(&x, x.secrets, LOGIN_CLE, &v);
        st_secret_free(&v);
    }
    if (e->liste.len) {
        refus(e, "secret_illisible", nullptr);
        goto out;
    }
    /* S'il y a eu un renommage, recopier le texte initial rétablirait les références locales. */
    if (avec && identite_locale(c->api_password_file)) renommer(&x, &c->api_password_file, nullptr);
    if (avec && !x.n) {
        ge_ds_catn(&toml, t.s ? t.s : "", t.len);
    } else {
        if (!avec) {
            free(c->api_user);
            free(c->api_password_file);
            c->api_user = c->api_password_file = nullptr;
        }
        if (!st_config_toml_pretty(c, &toml)) x.bon = false;
    }
    st_vigie_settings vs;
    st_osnma_settings os;
    ge_ds ign = {0};
    st_mon_rfc3339_secs_z(&at, now_ms);
    mettre(&x.bon, o, "format", sj_str(ST_RESTO_FORMAT));
    mettre(&x.bon, o, "version", sj_u64(ST_RESTO_VERSION));
    mettre(&x.bon, o, "station_version", sj_str(ST_VERSION));
    mettre(&x.bon, o, "exported_at", sj_str(at.s ? at.s : ""));
    mettre(&x.bon, o, "station_toml", sj_strn(toml.s ? toml.s : "", toml.len));
    if (st_vigie_settings_load(x.base, &vs, &ign)) mettre(&x.bon, o, "vigie", st_vigie_settings_export(&vs));
    if (st_osnma_settings_load(x.base, &os, &ign)) mettre(&x.bon, o, "osnma", st_osnma_settings_json(&os));
    ge_ds_free(&ign);
    mettre(&x.bon, o, "missing", manque);
    mettre(&x.bon, o, "ca", x.ca);
    manque = x.ca = nullptr;
    if (avec) {
        mettre(&x.bon, o, "secrets", x.secrets);
        x.secrets = nullptr;
    }
    sj_write_pretty(out, o);
    ge_ds_ch(out, '\n');
    if (!x.bon || out->oom || toml.oom || at.oom) {
        refus(e, "reglages_illisibles", "mémoire épuisée");
        goto out;
    }
    if (out->len > ST_RESTO_MAX) {
        refus(e, "fichier_trop_gros", nullptr);
        goto out;
    }
    time_t s = (time_t)(now_ms / 1000);
    struct tm tm;
    char j[16] = "";
    if (localtime_r(&s, &tm)) strftime(j, sizeof j, "%Y%m%d", &tm);
    ge_ds_cat(nom, "rtkc-station-");
    nom_fichier(nom, c->name);
    st_ds_printf(nom, "-%s%s.json", j, avec ? "" : "-sans-mots-de-passe");
    ok = !nom->oom;
out:
    if (!ok) st_secret_free(out);
    st_resto_json_efface(o);
    st_resto_json_efface(x.secrets);
    sj_free(x.ca);
    sj_free(manque);
    boitier_free(&b);
    ge_ds_free(&t);
    ge_ds_free(&toml);
    ge_ds_free(&at);
    return ok;
}

/* ---- Fichier reçu ---------------------------------------------------------------------------- */
#define N_CASTERS 6
typedef struct {
    char id[8]; /* ntrip_a … ntrip_f */
    const char *hote, *montage;
    bool propose, doublon;
} rtk_caster;

typedef struct {
    bool rtkbase, a_date, sans_position;
    int64_t date_ms;
    char version[48]; /* station_version du fichier */
    sj *racine;       /* fichier de la Station */
    ge_ds toml;
    const sj *vigie, *osnma, *manque;
    st_rtk_settings rs;
    st_rtk_import imp;
    rtk_caster casters[N_CASTERS];
} fichier;

static void fichier_free(fichier *f)
{
    st_resto_json_efface(f->racine);
    for (size_t i = 0; i < f->rs.n; i++)
        for (size_t j = 0; j < f->rs.s[i].n; j++)
            if (f->rs.s[i].kv[j].v) OPENSSL_cleanse(f->rs.s[i].kv[j].v, strlen(f->rs.s[i].kv[j].v));
    st_rtk_settings_free(&f->rs);
    st_rtk_import_free(&f->imp);
    st_secret_free(&f->toml);
    *f = (fichier){0};
}

/* Valeur gardée dans le fichier sous ce texte de clé. */
static bool valeur_fichier(const fichier *f, const char *liste, const char *path, const char **p, size_t *n)
{
    const sj *l = sj_get(f->racine, liste);
    for (size_t i = 0; i < sj_len(l); i++) {
        const sj *o = sj_at(l, i);
        const char *k = champ_txt(o, "path");
        if (k && !strcmp(k, path)) return sj_as_str(sj_get(o, "value"), p, n);
    }
    return false;
}

static bool secret_fichier(const fichier *f, const char *path, const char **p, size_t *n)
{
    if (identite_locale(path)) return false;
    if (!f->rtkbase) return valeur_fichier(f, "secrets", path, p, n);
    if (strncmp(path, "secrets/", 8)) return false;
    for (size_t i = 0; i < f->imp.n_secrets; i++)
        if (!strcmp(f->imp.secrets[i].name, path + 8)) {
            *p = f->imp.secrets[i].content;
            *n = strlen(*p);
            return true;
        }
    return false;
}

static bool plus_recent(const fichier *f)
{
    st_semver a, b;
    return f->version[0] && st_semver_parse(f->version, strlen(f->version), &a) &&
           st_semver_parse(ST_VERSION, strlen(ST_VERSION), &b) && st_semver_cmp_precedence(&a, &b) > 0;
}

static bool refus_recent(const fichier *f, st_resto_refus *e)
{
    snprintf(e->version, sizeof e->version, "%s", f->version[0] ? f->version : "?");
    return refus(e, "fichier_plus_recent", nullptr);
}

/* Raison d'un refus : tue si elle peut contenir un secret du fichier. */
static bool refus_reglages(const fichier *f, st_resto_refus *e, const char *raison)
{
    if (plus_recent(f)) return refus_recent(f, e);
    bool sur = raison && !strchr(raison, '@');
    const sj *l = sj_get(f->racine, "secrets");
    for (size_t i = 0; sur && i < sj_len(l); i++) {
        const char *v = champ_txt(sj_at(l, i), "value"), *k = champ_txt(sj_at(l, i), "path");
        sur = !(v && *v && strstr(raison, v)) && !(k && *k && strstr(raison, k));
    }
    for (size_t i = 0; sur && i < f->imp.n_secrets; i++)
        sur = !(*f->imp.secrets[i].content && strstr(raison, f->imp.secrets[i].content));
    return refus(e, "fichier_refuse", sur ? raison : nullptr);
}

/* Tableau de {path, value}, textes tous les deux. */
static bool paires(const sj *l)
{
    if (!l) return true;
    if (l->kind != SJ_ARR) return false;
    for (size_t i = 0; i < sj_len(l); i++) {
        const sj *o = sj_at(l, i);
        const char *p;
        size_t n;
        if (!o || o->kind != SJ_OBJ || o->o.n != 2 || !champ_txt(o, "path") || !sj_as_str(sj_get(o, "value"), &p, &n))
            return false;
    }
    return true;
}

static bool lire_station(fichier *f, const char *p, size_t n, st_resto_refus *e)
{
    f->racine = sj_parse(p, n);
    if (!f->racine) {
        for (size_t i = 0; i + sizeof ST_RESTO_FORMAT - 1 <= n; i++)
            if (!memcmp(p + i, ST_RESTO_FORMAT, sizeof ST_RESTO_FORMAT - 1)) return refus(e, "fichier_abime", nullptr);
        return refus(e, "fichier_inconnu", nullptr);
    }
    const sj *r = f->racine;
    const char *fmt = champ_txt(r, "format"), *v = champ_txt(r, "station_version"), *d = champ_txt(r, "exported_at");
    if (r->kind != SJ_OBJ || !fmt || strcmp(fmt, ST_RESTO_FORMAT)) return refus(e, "fichier_inconnu", nullptr);
    if (v && strlen(v) < sizeof f->version && st_semver_parse(v, strlen(v), &(st_semver){0})) strcpy(f->version, v);
    uint64_t ver;
    if (!sj_as_u64(sj_get(r, "version"), &ver) || !ver) return refus(e, "fichier_abime", nullptr);
    if (ver > ST_RESTO_VERSION) return refus_recent(f, e);
    static const char *const K[] = {"format", "version", "station_version", "exported_at", "station_toml",
                                    "vigie",  "osnma",   "missing",         "ca",          "secrets"};
    for (size_t i = 0; i < r->o.n; i++) {
        bool connu = false;
        for (size_t k = 0; k < sizeof K / sizeof *K; k++) connu |= !strcmp(K[k], r->o.m[i].k);
        if (!connu) return plus_recent(f) ? refus_recent(f, e) : refus(e, "fichier_abime", nullptr);
    }
    const char *t;
    size_t tn;
    f->vigie = sj_get(r, "vigie");
    f->osnma = sj_get(r, "osnma");
    f->manque = sj_get(r, "missing");
    if (!sj_as_str(sj_get(r, "station_toml"), &t, &tn) || (ver == 1 && sj_get(r, "secrets")) ||
        (f->vigie && f->vigie->kind != SJ_OBJ) || (f->osnma && f->osnma->kind != SJ_OBJ) ||
        (f->manque && f->manque->kind != SJ_ARR) || !paires(sj_get(r, "ca")) || !paires(sj_get(r, "secrets")))
        return refus(e, "fichier_abime", nullptr);
    ge_ds_catn(&f->toml, t, tn);
    int32_t dec;
    f->a_date = d && st_parse_rfc3339(d, strlen(d), &f->date_ms, &dec);
    ge_ds err = {0};
    st_vigie_settings vs;
    st_osnma_settings os;
    st_vigie_settings_default(&vs);
    st_osnma_settings_default(&os);
    bool ok = (!f->vigie || st_vigie_settings_patch(&vs, f->vigie, &err)) &&
              (!f->osnma || st_osnma_settings_patch(&os, f->osnma, &err));
    if (!ok) refus_reglages(f, e, err.s);
    ge_ds_free(&err);
    return ok;
}

static bool importer(fichier *f, const bool allume[N_CASTERS], st_resto_refus *e)
{
    st_rtk_import_free(&f->imp);
    static const char *const TOUS[] = {"all"};
    st_rtk_options o = {.has_enabled = true, .rtcm_ready = TOUS, .n_rtcm_ready = 1, .master = true};
    for (size_t i = 0; i < N_CASTERS; i++) o.enabled.ntrip[i] = allume[i];
    ge_ds err = {0};
    bool ok = st_rtk_import_run(&f->rs, &o, &f->imp, &err);
    if (!ok) refus(e, "rtkbase_sans_recepteur", nullptr);
    if (ok && f->imp.n_blocking) ok = refus_reglages(f, e, f->imp.blocking[0]);
    ge_ds_free(&err);
    return ok;
}

static bool lire_rtkbase(fichier *f, const char *p, size_t n, const sj *choix, st_resto_refus *e)
{
    f->rtkbase = true;
    if (!st_rtk_parse_settings(&f->rs, p, n)) return refus(e, "ecriture", "mémoire épuisée");
    bool tous[N_CASTERS] = {0}, garde[N_CASTERS] = {0};
    for (size_t i = 0; i < N_CASTERS; i++) {
        rtk_caster *c = &f->casters[i];
        char sec[8], k[16];
        const char l = (char)('a' + i);
        snprintf(c->id, sizeof c->id, "ntrip_%c", l);
        snprintf(sec, sizeof sec, "ntrip_%c", (char)('A' + i));
        snprintf(k, sizeof k, "svr_addr_%c", l);
        c->hote = st_rtk_get(&f->rs, sec, k);
        snprintf(k, sizeof k, "mnt_name_%c", l);
        c->montage = st_rtk_get(&f->rs, sec, k);
        /* Montage choisi : le caster servait, même s'il manque le reste (nr_caster). Vide ou d'origine : rien. */
        ge_sv m = ge_sv_trim(ge_sv_cstr(c->montage ? c->montage : ""));
        tous[i] = m.n && !ge_sv_eq(m, "Your_mount_name");
    }
    if (!importer(f, tous, e)) return false;
    for (size_t i = 0; i < f->imp.n_codes; i++) {
        const st_rtk_code *c = &f->imp.codes[i];
        if (!strcmp(c->code, "position_absente")) f->sans_position = true;
        for (size_t j = 0; j < N_CASTERS && !strcmp(c->code, "doublon"); j++)
            if (c->nom && !strcmp(c->nom, f->casters[j].id)) f->casters[j].doublon = true;
    }
    for (size_t i = 0; i < f->imp.n_secrets; i++)
        for (size_t j = 0; j < N_CASTERS; j++)
            if (!strcmp(f->imp.secrets[i].name, f->casters[j].id)) f->casters[j].propose = true;
    const sj *cs = sj_get(choix, "casters");
    for (size_t i = 0; i < sj_len(cs); i++) {
        bool v, connu = false;
        for (size_t j = 0; j < N_CASTERS; j++) connu |= f->casters[j].propose && !strcmp(f->casters[j].id, cs->o.m[i].k);
        if (!connu || !sj_as_bool(cs->o.m[i].v, &v)) return refus(e, "choix_inconnu", nullptr);
    }
    for (size_t i = 0; i < N_CASTERS; i++) {
        garde[i] = f->casters[i].propose && !f->casters[i].doublon;
        const sj *v = sj_get(cs, f->casters[i].id);
        if (v) (void)sj_as_bool(v, &garde[i]);
    }
    /* Les codes de l'aperçu viennent de la première lecture, où tout est allumé. */
    st_rtk_code *codes = f->imp.codes;
    size_t nc = f->imp.n_codes;
    f->imp.codes = nullptr;
    f->imp.n_codes = 0;
    bool ok = importer(f, garde, e);
    for (size_t i = 0; i < f->imp.n_codes; i++) free(f->imp.codes[i].nom);
    free(f->imp.codes);
    f->imp.codes = codes;
    f->imp.n_codes = nc;
    if (ok) ge_ds_catn(&f->toml, f->imp.toml.s, f->imp.toml.len);
    return ok;
}

/* Ligne « [main] » : fichier de RTKBase. « [[pipeline » ou « pipeline = » : station.toml. */
static bool a_ligne(const char *p, size_t n, const char *debut, bool entiere)
{
    size_t l = strlen(debut);
    for (size_t i = 0; i < n;) {
        size_t j = i;
        while (j < n && p[j] != '\n') j++;
        ge_sv s = ge_sv_trim(ge_sv_of(p + i, j - i));
        if (s.n >= l && !memcmp(s.p, debut, l) && (!entiere || s.n == l)) return true;
        i = j + 1;
    }
    return false;
}

static bool commence(const char *p, size_t n, const char *s) { return n >= strlen(s) && !memcmp(p, s, strlen(s)); }

static bool lire_fichier(fichier *f, const char *p, size_t n, const sj *choix, st_resto_refus *e)
{
    *f = (fichier){0};
    if (n > ST_RESTO_MAX) return refus(e, "fichier_trop_gros", nullptr);
    if (commence(p, n, "\xef\xbb\xbf")) p += 3, n -= 3;
    if (commence(p, n, "age-encryption.org/") || commence(p, n, "-----BEGIN AGE ENCRYPTED FILE-----"))
        return refus(e, "archive_cle", nullptr);
    if (!n || memchr(p, 0, n) || !ge_utf8_valid(p, n)) return refus(e, "fichier_inconnu", nullptr);
    ge_sv s = ge_sv_trim(ge_sv_of(p, n));
    if (s.n && s.p[0] == '{') return lire_station(f, p, n, e);
    st_te_doc d = {0};
    int r = st_te_parse(p, n, &d);
    bool toml = r == 0 && st_te_get(d.root, "pipeline");
    if (r == 0) st_te_doc_free(&d);
    if (r < 0) return refus(e, "ecriture", "mémoire épuisée");
    if (!toml && a_ligne(p, n, "[main]", true)) return lire_rtkbase(f, p, n, choix, e);
    if (!toml) return refus(e, a_ligne(p, n, "[[pipeline]]", false) ? "fichier_abime" : "fichier_inconnu", nullptr);
    ge_ds_catn(&f->toml, p, n);
    return f->toml.oom ? refus(e, "ecriture", "mémoire épuisée") : true;
}

/* ---- Préparation ----------------------------------------------------------------------------- */
typedef struct {
    char nom[64]; /* dans secrets/ */
    ge_ds val;
} a_ecrire;

typedef struct {
    char id[96];      /* « chaîne/indice » */
    const char *chaine, *port;
    st_te *tab;
    bool garde; /* by-id branché ici */
} port_rx;

typedef struct {
    const st_resto_lieu *l;
    const sj *choix; /* nullptr : aperçu */
    bool envoyer;
    fichier f;
    boitier b;
    st_te_doc doc;
    st_config cfg; /* fichier, avant tout changement */
    bool a_doc, a_cfg;
    secrets s;
    port_rx *ports;
    size_t n_ports;
    a_ecrire *w;
    size_t nw;
    char hexa[17];
    ge_ds texte; /* station.toml final */
    char login[64]; /* nom d'attente de secrets/septentrio-login, ou vide */
    const char *hub_url;      /* liaison remise depuis le fichier */
    sj *hub_droits;           /* droits de mise à jour que le fichier donne à un hub */
    bool hub_accord;          /* droits cochés par l'utilisateur */
    const char *envoi, *sept; /* sept : « garde », « saisir » ou nullptr */
    bool hub_boitier, hub_fichier, nr_hub, hub_retire, nr_cle, nr_cle_page, nr_cle_hub, bon;
    bool manque_ntfy, manque_webhook;
    char *ntfy, *webhook; /* adresses saisies */
} prep;

static void prep_free(prep *p)
{
    secrets_free(&p->s);
    sj_free(p->hub_droits);
    free(p->ports);
    for (size_t i = 0; i < p->nw; i++) st_secret_free(&p->w[i].val);
    free(p->w);
    if (p->a_doc) st_te_doc_free(&p->doc);
    if (p->a_cfg) st_config_free(&p->cfg);
    st_secret_free(&p->texte);
    boitier_free(&p->b);
    fichier_free(&p->f);
    *p = (prep){0};
}

/* Certificat cité par le fichier : dans le fichier, sinon sur le boîtier si sa configuration dit le même texte. */
static bool ca_fichier(void *ctx, const char *ref, ge_ds *out)
{
    prep *p = ctx;
    const char *v;
    size_t n;
    if (valeur_fichier(&p->f, "ca", ref, &v, &n)) {
        certificats(v, n, out);
        return out->len > 0;
    }
    if (!p->b.a_cfg) return false;
    bool cite = false;
    for (size_t i = 0; i < p->b.cfg.n_pipelines; i++) {
        const st_pipeline *q = &p->b.cfg.pipelines[i];
        for (size_t j = 0; j < q->n_inputs; j++) cite |= q->inputs[j].ca_file && !strcmp(q->inputs[j].ca_file, ref);
        for (size_t j = 0; j < q->n_outputs; j++) cite |= q->outputs[j].ca_file && !strcmp(q->outputs[j].ca_file, ref);
    }
    for (size_t i = 0; i < p->b.cfg.n_hub; i++) cite |= p->b.cfg.hub[i].ca_file && !strcmp(p->b.cfg.hub[i].ca_file, ref);
    return cite && ca_boitier(&p->b, ref, out);
}

static bool nom_neuf(prep *p, char nom[64])
{
    if (!p->hexa[0]) {
        unsigned char r[8];
        if (RAND_bytes(r, sizeof r) != 1) return p->bon = false;
        for (size_t i = 0; i < sizeof r; i++) snprintf(p->hexa + 2 * i, 3, "%02x", r[i]);
    }
    a_ecrire *w = realloc(p->w, (p->nw + 1) * sizeof *w);
    if (!w) return p->bon = false;
    p->w = w;
    w[p->nw] = (a_ecrire){0};
    snprintf(nom, 64, "r-%s-%zu", p->hexa, p->nw + 1);
    snprintf(w[p->nw++].nom, sizeof w->nom, "%s", nom);
    return true;
}

/* Clé pointée vers un nom neuf ; sans valeur, le fichier n'est pas créé. */
static void poser_secret(prep *p, st_te *tab, const char *cle, const char *cle_env, const char *v, size_t n)
{
    char nom[64], ref[80];
    if (!tab || !nom_neuf(p, nom)) {
        p->bon = false;
        return;
    }
    snprintf(ref, sizeof ref, "secrets/%s", nom);
    if (!te_txt(tab, cle, ref)) p->bon = false;
    if (cle_env) st_te_remove(tab, cle_env);
    if (v) {
        ge_ds_catn(&p->w[p->nw - 1].val, v, n);
        if (p->w[p->nw - 1].val.oom) p->bon = false;
    } else {
        p->nw--;        /* rien à écrire */
        p->hexa[0] = 0; /* le nom ne servira à personne d'autre */
    }
}

/* Copie d'une table du boîtier dans le document ; retirée s'il n'en a pas. */
static void garder_du_boitier(prep *p, const char *k)
{
    st_te_remove(p->doc.root, k);
    const st_te *v = p->b.a_doc ? st_te_get(p->b.doc.root, k) : nullptr;
    if (v && !st_te_insert(p->doc.root, k, st_te_clone(v))) p->bon = false;
}

static bool chaine_connue(const prep *p, const char *id)
{
    for (size_t i = 0; i < p->cfg.n_pipelines; i++)
        if (!strcmp(p->cfg.pipelines[i].id, id)) return true;
    return false;
}

static void retirer_hub(prep *p, size_t i)
{
    st_te *h = st_te_get(p->doc.root, "hub");
    if (h && (h->kind == ST_TE_AOT || h->kind == ST_TE_ARR)) {
        st_te_free(st_te_take_at(h, i));
        if (h->n) return;
    }
    st_te_remove(p->doc.root, "hub");
}

static bool cles_differentes(const char *a, const char *b) { return a && (!b || strcmp(a, b)); }

/* Droit de mise à jour d'une liaison venue du fichier : montré par l'aperçu (hub, programme ou récepteur,
 * clé), et coupé avec sa clé tant que l'utilisateur ne l'a pas coché. La liaison elle-même (adresse,
 * jeton) est reprise. */
static void droit_du_hub(prep *p, const st_hub_config *h, st_te *t)
{
    if (!h->update_signing_key) return; /* sans clé, aucune mise à jour */
    if (!h->update && !h->receiver_updates) { /* aucun droit à montrer ni à cocher : la clé n'est pas reprise */
        st_te_remove(t, "update_signing_key");
        st_te_remove(t, "update_key_history");
        p->nr_cle_hub = true;
        return;
    }
    sj *o = sj_obj();
    if (!p->hub_droits) p->hub_droits = sj_arr();
    if (!o || !p->hub_droits) {
        sj_free(o);
        p->bon = false;
        return;
    }
    const char *u = strstr(h->url, "://");
    hote(&p->bon, o, "host", u ? u + 3 : h->url);
    mettre(&p->bon, o, "programme", sj_bool(h->update));
    mettre(&p->bon, o, "recepteur", sj_bool(h->receiver_updates));
    texte(&p->bon, o, "cle", h->update_signing_key);
    /* Une base à plusieurs chaînes a souvent la même liaison pour chacune : une seule ligne. */
    ge_ds a = {0};
    sj_write(&a, o);
    bool vu = false;
    for (size_t i = 0; !vu && i < sj_len(p->hub_droits); i++) {
        ge_ds b = {0};
        sj_write(&b, sj_at(p->hub_droits, i));
        vu = a.s && b.s && !strcmp(a.s, b.s);
        ge_ds_free(&b);
    }
    ge_ds_free(&a);
    if (vu)
        sj_free(o);
    else if (!sj_push(p->hub_droits, o))
        p->bon = false;
    if (!p->choix || p->hub_accord) return;
    st_te_remove(t, "update_signing_key");
    st_te_remove(t, "update_key_history");
    if (!st_te_insert(t, "update", st_te_bool(false)) || !st_te_insert(t, "receiver_updates", st_te_bool(false))) p->bon = false;
}

static void preparer_hub(prep *p)
{
    if (p->choix) (void)sj_as_bool(sj_get(p->choix, "hub_maj"), &p->hub_accord);
    if (p->b.a_cfg && p->b.cfg.n_hub) {
        for (size_t i = 0; i < p->cfg.n_hub; i++)
            p->nr_cle |= cles_differentes(p->cfg.hub[i].update_signing_key, p->b.cfg.hub[0].update_signing_key);
        garder_du_boitier(p, "hub");
        for (size_t i = p->b.cfg.n_hub; i-- > 0;) {
            const char *c = p->b.cfg.hub[i].pipeline;
            if (!c || chaine_connue(p, c)) {
                p->hub_boitier = true;
                continue;
            }
            p->nr_hub = true;
            retirer_hub(p, i);
        }
        return;
    }
    for (size_t i = p->cfg.n_hub; i-- > 0;) {
        const st_hub_config *h = &p->cfg.hub[i];
        const char *v = nullptr;
        size_t n = 0;
        ge_ds ca = {0};
        bool ok = h->token_file && secret_fichier(&p->f, h->token_file, &v, &n) && n &&
                  (!h->ca_file || ca_fichier(p, h->ca_file, &ca));
        if (ok && p->choix && !p->envoyer) p->hub_retire = true;
        if (!ok) p->nr_hub = true;
        if (!ok || (p->choix && !p->envoyer)) {
            retirer_hub(p, i);
        } else {
            st_te *t = element(p->doc.root, "hub", i);
            poser_secret(p, t, "token_file", nullptr, v, n);
            if (h->ca_file) poser_secret(p, t, "ca_file", nullptr, ca.s, ca.len);
            droit_du_hub(p, h, t);
            p->hub_fichier = true;
            p->hub_url = h->url;
        }
        ge_ds_free(&ca);
    }
}

/* Ce que le fichier ne change pas : accès à la page, clé des mises à jour. */
static void preparer_boitier(prep *p)
{
    garder_du_boitier(p, "api");
    if (p->l->neuf && p->l->listen) {
        st_te *t = st_te_table();
        if (!te_txt(t, "listen", p->l->listen)) {
            st_te_free(t);
            p->bon = false;
        } else if (!st_te_insert(p->doc.root, "api", t)) {
            p->bon = false;
        }
    }
    const char *ici = p->b.a_cfg ? p->b.cfg.update_signing_key : nullptr;
    p->nr_cle_page = cles_differentes(p->cfg.update_signing_key, ici);
    p->nr_cle |= p->nr_cle_page;
    st_te *st = st_te_get(p->doc.root, "station");
    if (st) st_te_remove(st, "update_signing_key");
    if (ici) {
        if (!st && (!st_te_insert(p->doc.root, "station", st_te_table()) || !(st = st_te_get(p->doc.root, "station")))) {
            p->bon = false;
            return;
        }
        if (!te_txt(st, "update_signing_key", ici)) p->bon = false;
    }
}

/* Certificats des entrées et des sorties, sous des noms neufs. */
static void preparer_ca(prep *p)
{
    for (size_t i = 0; i < p->cfg.n_pipelines; i++) {
        const st_pipeline *q = &p->cfg.pipelines[i];
        const st_te *tp = element(p->doc.root, "pipeline", i);
        for (size_t j = 0; j < q->n_inputs + q->n_outputs; j++) {
            bool in = j < q->n_inputs;
            size_t k = in ? j : j - q->n_inputs;
            const char *ref = in ? q->inputs[k].ca_file : q->outputs[k].ca_file;
            if (!ref) continue;
            ge_ds ca = {0};
            bool ok = ca_fichier(p, ref, &ca);
            poser_secret(p, element(tp, in ? "input" : "output", k), "ca_file", nullptr, ok ? ca.s : nullptr, ca.len);
            ge_ds_free(&ca);
        }
    }
}

/* Réponse saisie pour le champ `id` : texte d'une ligne ; faux et *e sinon. */
static bool saisie(const sj *choix, const char *id, const char **p, size_t *n, st_resto_refus *e)
{
    *p = nullptr;
    *n = 0;
    const sj *v = sj_get(sj_get(choix, "secrets"), id);
    if (!v) return true;
    if (!sj_as_str(v, p, n) || *n > SAISIE_MAX) return refus(e, "choix_inconnu", nullptr);
    for (size_t i = 0; i < *n; i++)
        if ((unsigned char)(*p)[i] < 0x20 || (*p)[i] == 0x7f) return refus(e, "choix_inconnu", nullptr);
    if (!*n) *p = nullptr;
    return true;
}

static bool manque(const fichier *f, const char *nom)
{
    for (size_t i = 0; i < sj_len(f->manque); i++) {
        const char *p;
        size_t n;
        if (sj_as_str(sj_at(f->manque, i), &p, &n) && n == strlen(nom) && !memcmp(p, nom, n)) return true;
    }
    return false;
}

/* Adresses d'alerte retirées du fichier « sans mots de passe » : à saisir, avant tout le reste. */
static bool preparer_adresses(prep *p, st_resto_refus *e)
{
    if (!p->cfg.has_notify) return true;
    p->manque_ntfy = !p->cfg.notify.ntfy && manque(&p->f, "ntfy");
    p->manque_webhook = !p->cfg.notify.webhook && manque(&p->f, "webhook");
    st_te *t = st_te_get(p->doc.root, "notify");
    const char *v;
    size_t n;
    if (p->manque_ntfy && !saisie(p->choix, "ntfy", &v, &n, e)) return false;
    if (p->manque_ntfy && v) {
        if (!(p->cfg.notify.ntfy = st_strndup(v, n)) || !te_txt(t, "ntfy", p->cfg.notify.ntfy)) p->bon = false;
    }
    if (p->manque_webhook && !saisie(p->choix, "webhook", &v, &n, e)) return false;
    if (p->manque_webhook && v) {
        if (!(p->cfg.notify.webhook = st_strndup(v, n)) || !te_txt(t, "webhook", p->cfg.notify.webhook)) p->bon = false;
    }
    return true;
}

static void retirer_cles(st_te *t, const char *const *k)
{
    for (; t && *k; k++) st_te_remove(t, *k);
}

/* Champ laissé vide : ce qui en dépend s'arrête, le reste est restauré. */
static void champ_vide(prep *p, secret *s)
{
    static const char *const NTFY[] = {"ntfy", "ntfy_token_file", nullptr},
                             *const WEBHOOK[] = {"webhook", "webhook_token_file", nullptr},
                             *const TELEGRAM[] = {"telegram_chat_id", "telegram_token_file", nullptr},
                             *const COURRIEL[] = {"email_to",            "email_smtp", "email_user",
                                                  "email_password_file", "email_from", nullptr};
    switch (s->quoi) {
    case S_ENTREE: poser_secret(p, s->tab, s->cle, s->cle_env, "", 0); break;
    case S_SORTIE:
    case S_LOCAL:
        poser_secret(p, s->tab, s->cle, s->cle_env, nullptr, 0);
        if (!s->tab || !st_te_insert(s->tab, "enabled", st_te_bool(false))) p->bon = false;
        break;
    case S_NTFY: retirer_cles(s->tab, NTFY); break;
    case S_WEBHOOK: retirer_cles(s->tab, WEBHOOK); break;
    case S_TELEGRAM: retirer_cles(s->tab, TELEGRAM); break;
    case S_COURRIEL: retirer_cles(s->tab, COURRIEL); break;
    case S_SNMP: st_te_remove(p->doc.root, "snmp"); break;
    case S_NTFY_URL:
    case S_WEBHOOK_URL:
    case S_HUB: break;
    }
}

static bool preparer_secrets(prep *p, st_resto_refus *e)
{
    if (p->b.a_cfg) {
        enumerer(&p->b.s, &p->b.cfg, nullptr, false, ca_boitier, &p->b);
        for (size_t i = 0; i < p->b.s.n; i++) {
            secret *s = &p->b.s.v[i];
            if (identite_locale(s->fichier) &&
                (s->quoi != S_SORTIE || strncmp(nom_de(s->fichier), "liaison-source-", 15))) continue;
            if (!secret_boitier(p->b.base.s, s->fichier, s->env, &s->val)) s->or = DU_BOITIER;
        }
    }
    if (!preparer_adresses(p, e)) return false;
    enumerer(&p->s, &p->cfg, p->doc.root, false, ca_fichier, p);
    if (p->s.oom || p->b.s.oom) p->bon = false;
    for (size_t i = 0; i < p->s.n; i++) {
        secret *s = &p->s.v[i];
        const char *v = nullptr;
        size_t n = 0;
        if (secret_fichier(&p->f, s->fichier ? s->fichier : s->env, &v, &n) && (n || s->quoi == S_ENTREE))
            s->or = DU_FICHIER;
        else
            v = nullptr;
        const char *q;
        size_t qn;
        if (!saisie(p->choix, s->id, &q, &qn, e)) return false;
        if (!v && q) v = q, n = qn, s->or = DE_LA_SAISIE;
        const char *publication_locale = nullptr;
        for (size_t j = 0; !v && s->dest.len && j < p->b.s.n; j++) {
            const secret *b = &p->b.s.v[j];
            if (b->or != DU_BOITIER || !b->val.len || b->dest.len != s->dest.len || memcmp(b->dest.s, s->dest.s, s->dest.len))
                continue;
            /* Même destination, même boîtier : garder sa référence. Une copie sous un nom
             * générique rendrait le mot de passe transmissible au prochain export. */
            if (identite_locale(b->fichier)) {
                publication_locale = b->fichier;
                s->or = DU_BOITIER;
                break;
            }
            v = b->val.s, n = b->val.len, s->or = DU_BOITIER;
        }
        if (publication_locale) {
            if (!s->tab || !te_txt(s->tab, s->cle, publication_locale)) p->bon = false;
            else if (s->cle_env) st_te_remove(s->tab, s->cle_env);
        } else if (v)
            poser_secret(p, s->tab, s->cle, s->cle_env, v, n);
        else
            champ_vide(p, s);
    }
    /* Plus aucun canal : la table entière part, la validation la refuserait. */
    const st_te *t = st_te_get(p->doc.root, "notify");
    if (t) {
        if (!st_te_get(t, "ntfy")) st_te_remove(st_te_get(p->doc.root, "notify"), "ntfy_token_file");
        if (!st_te_get(t, "webhook")) st_te_remove(st_te_get(p->doc.root, "notify"), "webhook_token_file");
        if (!st_te_get(t, "ntfy") && !st_te_get(t, "webhook") && !st_te_get(t, "telegram_chat_id") &&
            !st_te_get(t, "email_to"))
            st_te_remove(p->doc.root, "notify");
    }
    return true;
}

static const sj *port_branche(const prep *p, const char *path)
{
    for (size_t i = 0; i < sj_len(p->l->ports); i++) {
        const char *q = champ_txt(sj_at(p->l->ports, i), "path");
        if (q && !strcmp(q, path)) return sj_at(p->l->ports, i);
    }
    return nullptr;
}

static bool by_id(const char *path) { return !strncmp(path, "/dev/serial/by-id/", 18); }

/* Même appareil, sous le même nom ou sous un autre. */
static bool meme_port(const prep *p, const char *a, const char *b)
{
    if (!strcmp(a, b)) return true;
    const sj *x = port_branche(p, a), *y = port_branche(p, b);
    const char *da = x ? champ_txt(x, "device") : nullptr, *db = y ? champ_txt(y, "device") : nullptr;
    return !strcmp(da ? da : a, db ? db : b);
}

static bool preparer_ports(prep *p, st_resto_refus *e)
{
    size_t n = 0;
    for (size_t i = 0; i < p->cfg.n_pipelines; i++) n += p->cfg.pipelines[i].n_inputs;
    p->ports = calloc(n + 1, sizeof *p->ports);
    if (!p->ports) return p->bon = false;
    const sj *ch = sj_get(p->choix, "ports");
    bool *choisi = calloc(n + 1, sizeof *choisi);
    if (!choisi) return p->bon = false;
    bool ok = true;
    for (size_t i = 0; i < p->cfg.n_pipelines; i++)
        for (size_t j = 0; j < p->cfg.pipelines[i].n_inputs; j++) {
            const st_input *in = &p->cfg.pipelines[i].inputs[j];
            if (in->kind != ST_IN_SERIAL) continue;
            port_rx *x = &p->ports[p->n_ports++];
            *x = (port_rx){.chaine = p->cfg.pipelines[i].id, .port = in->device,
                           .tab = element(element(p->doc.root, "pipeline", i), "input", j)};
            snprintf(x->id, sizeof x->id, "%.60s/%zu", x->chaine, j);
            x->garde = by_id(in->device) && port_branche(p, in->device);
        }
    for (size_t i = 0; ok && i < sj_len(ch); i++) {
        port_rx *x = nullptr;
        for (size_t j = 0; j < p->n_ports; j++)
            if (!strcmp(p->ports[j].id, ch->o.m[i].k)) x = &p->ports[j];
        const char *v;
        size_t vn;
        if (!x || !sj_as_str(ch->o.m[i].v, &v, &vn) || strlen(v) != vn) {
            ok = refus(e, "choix_inconnu", nullptr);
        } else if (*v) { /* vide : « Plus tard », le port du fichier reste */
            if (!port_branche(p, v))
                ok = refus_champ(e, "port_absent", x->id);
            else if (!te_txt(x->tab, "device", v))
                p->bon = false;
            x->port = v;
            choisi[x - p->ports] = true;
        }
    }
    for (size_t i = 0; ok && i < p->n_ports; i++)
        for (size_t j = 0; ok && j < p->n_ports; j++)
            if (i != j && choisi[i] && (!choisi[j] || j < i) && meme_port(p, p->ports[i].port, p->ports[j].port))
                ok = refus_champ(e, "port_double", p->ports[i].id);
    free(choisi);
    return ok;
}

/* Utilisateur du récepteur Septentrio : écrit seulement s'il n'y en a pas ici. */
static void preparer_septentrio(prep *p)
{
    const char *v = nullptr;
    size_t n = 0;
    ge_ds ici = {0};
    int r = lire_boitier(p->b.base.s, LOGIN_CLE, &ici);
    bool absent = r == -ENOENT;
    if (secret_fichier(&p->f, LOGIN_CLE, &v, &n)) {
        if (absent) {
            if (nom_neuf(p, p->login)) {
                ge_ds_catn(&p->w[p->nw - 1].val, v, n);
                if (p->w[p->nw - 1].val.oom) p->bon = false;
            }
        } else if (r || ici.len != n || (n && memcmp(ici.s, v, n))) {
            p->sept = "garde";
        }
    } else if (absent && manque(&p->f, "septentrio")) {
        p->sept = "saisir";
    }
    st_secret_free(&ici);
}

static void sorties_arretees(prep *p)
{
    for (size_t i = 0; i < p->cfg.n_pipelines; i++)
        for (size_t j = 0; j < p->cfg.pipelines[i].n_outputs; j++) {
            if (p->cfg.pipelines[i].outputs[j].kind != ST_OUT_NTRIP) continue;
            st_te *t = element(element(p->doc.root, "pipeline", i), "output", j);
            if (!t || !st_te_insert(t, "enabled", st_te_bool(false))) p->bon = false;
        }
}

/* Clés du premier niveau, et de chaque partie : une question que l'aperçu n'a pas posée est refusée. */
static bool choix_connus(const prep *p, st_resto_refus *e)
{
    static const char *const K[] = {"ports", "secrets", "casters", "envoyer", "hub_maj"};
    const sj *c = p->choix;
    if (!c) return true;
    if (c->kind != SJ_OBJ) return refus(e, "choix_inconnu", nullptr);
    for (size_t i = 0; i < c->o.n; i++) {
        size_t k = 0;
        while (k < 5 && strcmp(K[k], c->o.m[i].k)) k++;
        if (k == 5 || c->o.m[i].v->kind != (k >= 3 ? SJ_BOOL : SJ_OBJ)) return refus(e, "choix_inconnu", nullptr);
    }
    return p->f.rtkbase || !sj_len(sj_get(c, "casters")) ? true : refus(e, "choix_inconnu", nullptr);
}

static bool demande(const secret *s) { return s->or == DE_NULLE_PART || s->or == DE_LA_SAISIE; }

static bool saisies_connues(const prep *p, st_resto_refus *e)
{
    const sj *l = sj_get(p->choix, "secrets");
    for (size_t i = 0; i < sj_len(l); i++) {
        const char *k = l->o.m[i].k;
        bool connu = (p->manque_ntfy && !strcmp(k, "ntfy")) || (p->manque_webhook && !strcmp(k, "webhook"));
        for (size_t j = 0; j < p->s.n; j++) connu |= demande(&p->s.v[j]) && !strcmp(p->s.v[j].id, k);
        if (!connu) return refus(e, "choix_inconnu", nullptr);
    }
    return true;
}

static bool envoi_repondu(prep *p, st_resto_refus *e)
{
    size_t n = 0;
    if (p->f.rtkbase) {
        for (size_t i = 0; i < N_CASTERS; i++) n += p->f.casters[i].propose;
    } else {
        for (size_t i = 0; i < p->cfg.n_pipelines; i++)
            for (size_t j = 0; j < p->cfg.pipelines[i].n_outputs; j++)
                n += p->cfg.pipelines[i].outputs[j].kind == ST_OUT_NTRIP && p->cfg.pipelines[i].outputs[j].enabled;
        if (!(p->b.a_cfg && p->b.cfg.n_hub))
            for (size_t i = 0; i < p->cfg.n_hub; i++) {
                const char *v;
                size_t vn;
                n += p->cfg.hub[i].token_file && secret_fichier(&p->f, p->cfg.hub[i].token_file, &v, &vn) && vn;
            }
    }
    p->envoi = p->f.sans_position ? "sans" : n ? "choix" : "aucun";
    p->envoyer = true;
    if (!p->choix) return true;
    if (!sj_as_bool(sj_get(p->choix, "envoyer"), &p->envoyer))
        return !strcmp(p->envoi, "aucun") ? true : refus(e, "envoi_sans_reponse", nullptr);
    if (p->envoyer && p->f.sans_position) return refus(e, "position_manquante", nullptr);
    return true;
}

static bool preparer(prep *p, const st_resto_lieu *l, const char *t, size_t tn, const char *fic, size_t n, const sj *choix,
                     st_resto_refus *e)
{
    p->l = l;
    p->choix = choix;
    p->bon = true;
    if (!lire_fichier(&p->f, fic, n, choix, e) || !choix_connus(p, e) || !boitier_ouvrir(&p->b, l->config_path, t, tn, e))
        return false;
    p->a_cfg = st_config_parse(p->f.toml.s ? p->f.toml.s : "", p->f.toml.len, &p->cfg);
    if (!p->a_cfg) return refus_reglages(&p->f, e, "station.toml : clé inconnue ou valeur inattendue");
    if (!p->cfg.n_pipelines)
        return refus_reglages(&p->f, e, "Ce fichier ne contient aucun récepteur ; rien n'a été changé.");
    p->a_doc = st_te_parse(p->f.toml.s, p->f.toml.len, &p->doc) == 0;
    if (!p->a_doc) return refus_reglages(&p->f, e, "station.toml illisible");
    if (!envoi_repondu(p, e) || !preparer_secrets(p, e) || !saisies_connues(p, e) || !preparer_ports(p, e)) return false;
    preparer_ca(p);
    preparer_hub(p);
    /* Un droit coché que l'aperçu n'a pas proposé. */
    if (p->hub_accord && p->envoyer && !p->hub_droits) return refus(e, "choix_inconnu", nullptr);
    preparer_boitier(p);
    preparer_septentrio(p);
    if (choix && !p->envoyer) sorties_arretees(p);
    if (!st_te_display(&p->doc, &p->texte) || !p->bon) return refus(e, "ecriture", "mémoire épuisée");
    st_config fin;
    if (!st_config_parse(p->texte.s, p->texte.len, &fin)) return refus_reglages(&p->f, e, "station.toml illisible");
    ge_ds err = {0};
    st_valid v = st_config_validate(&fin, st_edition_mode(false), &err);
    bool ok = v == ST_VALID_OK && fin.n_pipelines == p->cfg.n_pipelines;
    st_config_free(&fin);
    if (!ok) refus_reglages(&p->f, e, err.s);
    ge_ds_free(&err);
    return ok;
}

/* ---- Aperçu ---------------------------------------------------------------------------------- */
static void empreinte(const char *fic, size_t n, const char *t, size_t tn, char out[65])
{
    ge_ds d = {0};
    ge_ds_catn(&d, fic, n);
    ge_ds_catn(&d, t ? t : "", tn);
    st_sha256_hex(d.oom ? "" : d.s ? d.s : "", d.oom ? 0 : d.len, out);
    st_secret_free(&d);
}

static void nombre(bool *bon, sj *o, const char *k, const st_te *v)
{
    char *s = te_nombre(v);
    mettre(bon, o, k, s ? sj_str(s) : nullptr);
    free(s);
}

static sj *partie(bool *bon, sj *arr, const char *code, const char *id)
{
    sj *o = code_obj(code);
    if (!o || !sj_push(arr, o)) {
        *bon = false;
        return nullptr;
    }
    texte(bon, o, "id", id);
    return o;
}

static void repris_chaine(prep *p, sj *arr, size_t i)
{
    bool *bon = &p->bon;
    const st_pipeline *q = &p->cfg.pipelines[i];
    const st_station_rewrite *s = &q->station;
    const st_te *t = st_te_get(element(p->doc.root, "pipeline", i), "station");
    sj *o;
    if (q->has_station && s->has_llh) {
        const st_te *a = st_te_get(t, "llh");
        if ((o = partie(bon, arr, "position", q->id)) && a && a->n == 3) {
            nombre(bon, o, "lat", a->el[0]);
            nombre(bon, o, "lon", a->el[1]);
            if ((o = partie(bon, arr, "hauteur", q->id))) nombre(bon, o, "m", a->el[2]);
        }
    } else if (q->has_station && s->has_ecef) {
        const st_te *a = st_te_get(t, "ecef");
        if ((o = partie(bon, arr, "position_xyz", q->id)) && a && a->n == 3) {
            nombre(bon, o, "x", a->el[0]);
            nombre(bon, o, "y", a->el[1]);
            nombre(bon, o, "z", a->el[2]);
        }
    } else if (!p->f.rtkbase) {
        (void)partie(bon, arr, "position_rx", q->id);
    }
    if (q->has_station && s->has_antenna_height && (o = partie(bon, arr, "h_antenne", q->id)))
        nombre(bon, o, "m", st_te_get(t, "antenna_height_m"));
    if (q->has_station && s->frame && (o = partie(bon, arr, "repere", q->id))) texte(bon, o, "nom", s->frame);
    if (q->has_station && s->antenna && (o = partie(bon, arr, "antenne", q->id))) texte(bon, o, "nom", s->antenna);
    bool nomme = false;
    for (size_t j = 0; j < q->n_inputs; j++) {
        const st_input *in = &q->inputs[j];
        if (in->kind == ST_IN_CHAIN || st_input_role_of(in) != ST_ROLE_RECEIVER || !(o = partie(bon, arr, "recepteur", q->id)))
            continue;
        if (!nomme && q->has_station) texte(bon, o, "nom", s->receiver);
        nomme = true;
        if (in->kind == ST_IN_SERIAL) mettre(bon, o, "vitesse", sj_u64(in->baud));
        if (in->kind == ST_IN_TCP) hote(bon, o, "adresse", in->address);
        if (in->kind == ST_IN_NTRIP) hote(bon, o, "adresse", in->host);
    }
    for (size_t j = 0; j < q->n_outputs; j++) {
        const st_output *u = &q->outputs[j];
        bool local = u->kind == ST_OUT_NTRIP_CASTER;
        if ((u->kind == ST_OUT_NTRIP && !p->f.rtkbase) || local) {
            if (!(o = partie(bon, arr, "caster", q->id))) continue;
            hote(bon, o, "host", local ? u->listen : u->host);
            texte(bon, o, "mountpoint", u->mountpoint);
            if (!u->enabled) mettre(bon, o, "arret", sj_bool(true));
        } else if (u->kind == ST_OUT_FILE || u->kind == ST_OUT_RINEX) {
            if (!(o = partie(bon, arr, "enreg", q->id))) continue;
            texte(bon, o, "sorte", u->kind == ST_OUT_FILE ? "RTCM 3" : "RINEX");
            if (u->kind == ST_OUT_RINEX) texte(bon, o, "version", u->rinex_version);
        }
    }
}

static void repris(prep *p, sj *arr)
{
    bool *bon = &p->bon;
    sj *o = partie(bon, arr, "base", nullptr);
    texte(bon, o, "nom", p->cfg.name ? p->cfg.name : "");
    for (size_t i = 0; i < p->cfg.n_pipelines; i++) repris_chaine(p, arr, i);
    if (p->cfg.has_notify) {
        const st_notify_config *n = &p->cfg.notify;
        const struct {
            const char *v, *nom;
        } C[] = {{n->ntfy, "ntfy"}, {n->webhook, "webhook"}, {n->telegram_chat_id, "Telegram"}, {n->email_to, nullptr}};
        for (size_t i = 0; i < 4; i++)
            if (C[i].v && (o = partie(bon, arr, "alertes", nullptr))) texte(bon, o, "nom", C[i].nom ? C[i].nom : C[i].v);
    }
    st_vigie_settings vs;
    ge_ds err = {0};
    st_vigie_settings_default(&vs);
    if (p->f.vigie && st_vigie_settings_patch(&vs, p->f.vigie, &err) && vs.enregistrements_plein == ST_PLACE_EFFACER &&
        (o = partie(bon, arr, "place_effacer", nullptr))) {
        mettre(bon, o, "seuil", sj_u64(vs.enregistrements_max_pct));
        if (p->l->effacer_sous) mettre(bon, o, "sous", sj_u64(p->l->effacer_sous));
    }
    ge_ds_free(&err);
    bool f = false, b = false;
    for (size_t i = 0; i < p->s.n; i++) f |= p->s.v[i].or == DU_FICHIER, b |= p->s.v[i].or == DU_BOITIER;
    if (f) (void)partie(bon, arr, "mdps_fichier", nullptr);
    if (b) (void)partie(bon, arr, "mdps_boitier", nullptr);
    if (p->hub_boitier) (void)partie(bon, arr, "hub_boitier", nullptr);
    if (p->hub_fichier && (o = partie(bon, arr, "hub_fichier", nullptr)) && p->hub_url) {
        /* À qui la base sera reliée : un fichier venu d'ailleurs peut viser un autre hub. */
        const char *h = strstr(p->hub_url, "://");
        hote(bon, o, "host", h ? h + 3 : p->hub_url);
    }
    if (p->cfg.has_backup && (o = partie(bon, arr, "auto", nullptr))) {
        const st_backup_config *n = &p->cfg.backup, *v = p->b.a_cfg && p->b.cfg.has_backup ? &p->b.cfg.backup : nullptr;
        texte(bon, o, "destination", n->remote ? n->remote : n->dir);
        bool autre = !p->l->neuf && (!v || v->n_recipients != n->n_recipients);
        for (size_t i = 0; v && !autre && i < n->n_recipients; i++) autre = strcmp(v->recipients[i], n->recipients[i]) != 0;
        autre |= !p->l->neuf && v && strcmp(v->remote ? v->remote : "", n->remote ? n->remote : "");
        if (autre) mettre(bon, o, "cle_differente", sj_bool(true));
    }
}

static void a_completer(prep *p, sj *arr)
{
    bool *bon = &p->bon;
    sj *o;
    static const char *const NOTES[] = {"position_absente", "meme_antenne", "vitesse", "caster_port", "format_rx"};
    for (size_t k = 0; k < sizeof NOTES / sizeof *NOTES; k++)
        for (size_t i = 0; i < p->f.imp.n_codes; i++)
            if (!strcmp(p->f.imp.codes[i].code, NOTES[k]) && (o = partie(bon, arr, NOTES[k], nullptr)))
                (k == 3 ? hote : texte)(bon, o, "nom", p->f.imp.codes[i].nom);
    for (size_t i = 0; i < p->n_ports; i++) {
        if (p->ports[i].garde) continue;
        if ((o = partie(bon, arr, "port", p->ports[i].id)) && p->n_ports > 1) texte(bon, o, "nom", p->ports[i].chaine);
    }
    for (size_t i = 0; i < N_CASTERS && p->f.rtkbase; i++) {
        const rtk_caster *c = &p->f.casters[i];
        if (!c->propose || !(o = partie(bon, arr, "caster_choix", c->id))) continue;
        hote(bon, o, "host", c->hote);
        texte(bon, o, "mountpoint", c->montage);
        if (c->doublon) mettre(bon, o, "doublon", sj_bool(true));
    }
    if (p->manque_ntfy && (o = partie(bon, arr, "adresse_alerte", "ntfy"))) texte(bon, o, "canal", "ntfy");
    if (p->manque_webhook && (o = partie(bon, arr, "adresse_alerte", "webhook"))) texte(bon, o, "canal", "webhook");
    for (size_t i = 0; i < p->s.n; i++) {
        const secret *s = &p->s.v[i];
        if (s->or != DE_NULLE_PART) continue;
        switch (s->quoi) {
        case S_ENTREE:
        case S_SORTIE:
            if (!(o = partie(bon, arr, "mdp", s->id))) break;
            hote(bon, o, "host", s->hote);
            texte(bon, o, "mountpoint", s->montage);
            break;
        case S_LOCAL:
            if ((o = partie(bon, arr, "mdp_local", s->id))) texte(bon, o, "mountpoint", s->montage);
            break;
        case S_SNMP: (void)partie(bon, arr, "mdp_snmp", s->id); break;
        case S_COURRIEL:
        case S_NTFY:
        case S_WEBHOOK:
        case S_TELEGRAM:
            if ((o = partie(bon, arr, "mdp_alerte", s->id)))
                texte(bon, o, "nom",
                      s->quoi == S_NTFY ? "ntfy" : s->quoi == S_WEBHOOK ? "webhook" : s->quoi == S_TELEGRAM ? "Telegram"
                                                                            : s->hote ? s->hote : "");
            break;
        case S_NTFY_URL:
        case S_WEBHOOK_URL:
        case S_HUB: break;
        }
    }
}

static bool rempli(const st_rtk_settings *s, const char *sec, const char *k, const char *origine_)
{
    const char *v = st_rtk_get(s, sec, k);
    ge_sv t = ge_sv_trim(ge_sv_cstr(v ? v : ""));
    return t.n && !(origine_ && ge_sv_eq(t, origine_));
}

static void non_repris(prep *p, sj *arr)
{
    bool *bon = &p->bon;
    sj *o;
    if (!p->f.rtkbase) (void)partie(bon, arr, "nr_page", nullptr);
    if (p->nr_hub) (void)partie(bon, arr, "nr_hub", nullptr);
    if (p->nr_cle && (o = partie(bon, arr, "nr_cle", nullptr)) && p->nr_cle_page) mettre(bon, o, "page", sj_bool(true));
    if (p->nr_cle_hub && (o = partie(bon, arr, "nr_cle", nullptr))) mettre(bon, o, "hub", sj_bool(true));
    if (p->cfg.has_backup && p->cfg.backup.remote) (void)partie(bon, arr, "nr_rclone", nullptr);
    if (p->sept && (o = partie(bon, arr, "nr_sept", nullptr))) texte(bon, o, "raison", p->sept);
    if (!p->f.rtkbase) return;
    const st_rtk_settings *s = &p->f.rs;
    if (rempli(s, "local_ntrip_caster", "local_ntripc_mnt_name", "Your_mount_name") ||
        rempli(s, "local_ntrip_caster", "local_ntripc_user", nullptr) ||
        rempli(s, "local_ntrip_caster", "local_ntripc_pwd", nullptr) || rempli(s, "rtcm_svr", "rtcm_svr_port", nullptr))
        (void)partie(bon, arr, "nr_local", nullptr);
    for (size_t i = 0; i < s->n; i++) {
        if (strcmp(s->s[i].name, "local_storage")) continue;
        for (size_t j = 0; j < s->s[i].n; j++)
            if (ge_sv_trim(ge_sv_cstr(s->s[i].kv[j].v)).n) {
                (void)partie(bon, arr, "nr_enr", nullptr);
                break;
            }
    }
    for (size_t i = 0; i < N_CASTERS; i++) {
        char sec[8], k[16];
        snprintf(sec, sizeof sec, "ntrip_%c", (char)('A' + i));
        snprintf(k, sizeof k, "rtcm_msg_%c", (char)('a' + i));
        if (!p->f.casters[i].propose || !rempli(s, sec, k, nullptr)) continue;
        (void)partie(bon, arr, "nr_msgs", nullptr);
        break;
    }
    static const char *const C[] = {"nr_options", "nr_recepteur", "nr_caster", "nr_sept"};
    for (size_t k = 0; k < 4; k++)
        for (size_t i = 0; i < p->f.imp.n_codes; i++) {
            if (strcmp(p->f.imp.codes[i].code, C[k])) continue;
            if (!(o = partie(bon, arr, C[k], nullptr))) return;
            if (k == 1) texte(bon, o, "nom", p->f.imp.codes[i].nom);
            if (k == 2) hote(bon, o, "nom", p->f.imp.codes[i].nom);
            if (k == 0 || k == 3) break;
        }
}

static sj *ports_json(prep *p)
{
    sj *arr = sj_arr();
    size_t demandes = 0, libres = 0;
    for (size_t i = 0; i < p->n_ports; i++) demandes += !p->ports[i].garde;
    bool *libre = calloc(sj_len(p->l->ports) + 1, sizeof *libre);
    if (!arr || !libre) p->bon = false;
    for (size_t i = 0; libre && i < sj_len(p->l->ports); i++) {
        const char *q = champ_txt(sj_at(p->l->ports, i), "path");
        libre[i] = q && by_id(q);
        for (size_t j = 0; q && j < p->n_ports; j++) libre[i] &= !p->ports[j].garde || !meme_port(p, p->ports[j].port, q);
        libres += libre[i];
    }
    for (size_t i = 0; arr && libre && i < sj_len(p->l->ports); i++) {
        const sj *x = sj_at(p->l->ports, i);
        sj *o = sj_obj();
        if (!o) break;
        texte(&p->bon, o, "path", champ_txt(x, "path"));
        texte(&p->bon, o, "label", champ_txt(x, "label"));
        if (demandes == 1 && libres == 1 && libre[i]) mettre(&p->bon, o, "sur", sj_bool(true));
        poser(&p->bon, arr, o);
    }
    free(libre);
    return arr;
}

/* station.toml en place, selon le lieu ; *t reste vide sur une Station neuve. */
static bool lire_en_place(const st_resto_lieu *l, ge_ds *t, st_resto_refus *e)
{
    int r = texte_en_place(l->config_path, t);
    if (l->neuf) return r == 0 ? true : refus(e, "existe", nullptr);
    return r == 1 ? true : refus(e, "reglages_illisibles", "station.toml de cette Station illisible");
}

sj *st_resto_apercu(const st_resto_lieu *l, const char *fic, size_t n, st_resto_refus *e)
{
    ge_ds t = {0};
    prep p = {0};
    sj *o = nullptr;
    if (!lire_en_place(l, &t, e) || !preparer(&p, l, l->neuf ? nullptr : t.s ? t.s : "", t.len, fic, n, nullptr, e)) goto out;
    char h[65];
    empreinte(fic, n, t.s, t.len, h);
    o = sj_obj();
    sj *f = sj_obj(), *a = sj_arr(), *b = sj_arr(), *c = sj_arr();
    if (!f || !a || !b || !c || !o) p.bon = false;
    if (f && p.f.a_date) mettre(&p.bon, f, "date_ms", sj_i64(p.f.date_ms));
    if (f && p.f.version[0]) texte(&p.bon, f, "station_version", p.f.version);
    if (a) repris(&p, a);
    if (b) a_completer(&p, b);
    if (c) non_repris(&p, c);
    mettre(&p.bon, o, "apercu", sj_str(h));
    mettre(&p.bon, o, "kind", sj_str(p.f.rtkbase ? "rtkbase" : "station"));
    mettre(&p.bon, o, "first_setup", sj_bool(l->neuf));
    mettre(&p.bon, o, "envoi", sj_str(p.envoi));
    mettre(&p.bon, o, "file", f);
    mettre(&p.bon, o, "repris", a);
    mettre(&p.bon, o, "a_completer", b);
    mettre(&p.bon, o, "non_repris", c);
    mettre(&p.bon, o, "ports", ports_json(&p));
    mettre(&p.bon, o, "hub_maj", p.hub_droits ? p.hub_droits : sj_arr());
    p.hub_droits = nullptr;
    if (!p.bon) {
        sj_free(o);
        o = nullptr;
        refus(e, "ecriture", "mémoire épuisée");
    }
out:
    prep_free(&p);
    ge_ds_free(&t);
    return o;
}

/* ---- Application ----------------------------------------------------------------------------- */
/* Secrets « r-… » d'anciennes restaurations que ni station.toml ni aucune copie ne cite. Un texte illisible :
 * rien n'est supprimé. */
static void nettoyer(const char *base, const char *config_path)
{
    ge_ds tout = {0}, sd = {0};
    bool sur = true;
    DIR *d = opendir(base);
    if (!d) return;
    const char *cf = nom_de(config_path);
    for (struct dirent *x; sur && (x = readdir(d));) {
        if (strcmp(x->d_name, cf) && !st_copy_name_ok(cf, x->d_name)) continue;
        ge_ds p = {0}, t = {0};
        st_ds_printf(&p, "%s/%s", base, x->d_name);
        sur = !p.oom && st_cf_read_secret(p.s, ST_CONFIG_MAX_BYTES, &t) == 0;
        ge_ds_catn(&tout, t.s ? t.s : "", t.len);
        ge_ds_ch(&tout, '\n');
        ge_ds_free(&t);
        ge_ds_free(&p);
    }
    closedir(d);
    st_ds_printf(&sd, "%s/secrets", base);
    int fd = sur && !tout.oom && !sd.oom ? open(sd.s, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    d = fd >= 0 ? fdopendir(fd) : nullptr;
    if (!d && fd >= 0) close(fd);
    for (struct dirent *x; d && (x = readdir(d));) {
        if (strncmp(x->d_name, "r-", 2)) continue;
        /* « r-…-1 » est aussi le début de « r-…-12 » : la clé citée finit par un guillemet. */
        bool cite = false;
        size_t n = strlen(x->d_name);
        for (const char *q = tout.s; q && !cite && (q = strstr(q, x->d_name)); q += n) cite = q[n] < '0' || q[n] > '9';
        if (!cite) (void)unlinkat(dirfd(d), x->d_name, 0);
    }
    if (d) closedir(d);
    ge_ds_free(&tout);
    ge_ds_free(&sd);
}

static void chemin(ge_ds *d, const char *base, const char *nom) { st_ds_printf(d, "%s/%s", base, nom); }

/* Date du choix fait par cette reprise pour les enregistrements : notée avant, la même si la reprise recommence. */
static uint64_t date_reprise(const char *base)
{
    st_vigie_settings vs;
    ge_ds ign = {0};
    (void)st_vigie_settings_load(base, &vs, &ign);
    ge_ds_free(&ign);
    return vs.enregistrements_choisi_ms + 1;
}

static bool ecrire_attente(const prep *p, const char *path)
{
    bool bon = true;
    char h[65];
    st_sha256_hex(p->texte.s, p->texte.len, h);
    sj *o = sj_obj();
    if (!o) return false;
    mettre(&bon, o, "station_sha256", sj_str(h));
    if (p->f.vigie) mettre(&bon, o, "vigie", sj_clone(p->f.vigie));
    if (p->f.vigie) mettre(&bon, o, "place_ms", sj_u64(date_reprise(p->b.base.s)));
    if (p->f.osnma) mettre(&bon, o, "osnma", sj_clone(p->f.osnma));
    if (p->login[0]) mettre(&bon, o, "septentrio", sj_str(p->login));
    ge_ds t = {0};
    sj_write(&t, o);
    sj_free(o);
    bon = bon && !t.oom && t.s && st_cf_publish(path, t.s, t.len, true) == 0;
    ge_ds_free(&t);
    return bon;
}

/* station.toml porte-t-il déjà le nouveau texte ? */
static bool deja_en_place(const prep *p)
{
    ge_ds t = {0};
    bool oui = texte_en_place(p->l->config_path, &t) == 1 && t.len == p->texte.len && t.len && !memcmp(t.s, p->texte.s, t.len);
    ge_ds_free(&t);
    return oui;
}

static bool ecrire(prep *p, st_snapshot *sn, st_resto_bilan *b, st_resto_refus *e)
{
    const char *base = p->b.base.s;
    ge_ds at = {0};
    chemin(&at, base, ST_RESTO_ATTENTE);
    if (p->l->neuf) {
        int d = st_ad_create(base);
        if (d >= 0) close(d);
    }
    nettoyer(base, p->l->config_path);
    size_t i = 0;
    int r = at.oom ? -ENOMEM : 0;
    for (; !r && i < p->nw; i++) {
        ge_ds c = {0};
        st_ds_printf(&c, "%s/secrets/%s", base, p->w[i].nom);
        r = c.oom ? -ENOMEM : st_cf_create_secret(c.s, p->w[i].val.s ? p->w[i].val.s : "", p->w[i].val.len);
        ge_ds_free(&c);
        if (!r) etape();
    }
    if (!r && !ecrire_attente(p, at.s)) r = -EIO;
    if (!r) {
        etape();
        r = p->l->neuf ? st_cf_publish(p->l->config_path, p->texte.s, p->texte.len, false)
                       : st_snapshot_commit(sn, p->texte.s, p->texte.len, "reglage", &b->copie);
        /* Erreur du disque après la bascule (fsync du dossier) : les nouveaux réglages sont là, leurs secrets
         * doivent rester. */
        if (r && deja_en_place(p)) r = 0;
    }
    if (!r) {
        etape();
    } else {
        for (size_t j = 0; j < i; j++) {
            ge_ds c = {0};
            st_ds_printf(&c, "%s/secrets/%s", base, p->w[j].nom);
            if (!c.oom) (void)st_cf_remove_secret(c.s);
            ge_ds_free(&c);
        }
        if (at.s) (void)unlink(at.s);
        if (r == -EEXIST && p->l->neuf)
            refus(e, "existe", nullptr);
        else if (r == -EAGAIN)
            refus(e, "apercu_perime", nullptr);
        else
            refus(e, "ecriture", strerror(-r));
    }
    ge_ds_free(&at);
    return !r;
}

bool st_resto_appliquer(const st_resto_lieu *l, const char *fic, size_t n, const char *apercu, const sj *choix,
                        st_resto_bilan *b, st_resto_refus *e)
{
    *b = (st_resto_bilan){0};
    st_snapshot sn;
    prep p = {0};
    bool ouvert = false, ok = false;
    const char *t = nullptr;
    size_t tn = 0;
    if (l->neuf) {
        ge_ds x = {0};
        bool libre = lire_en_place(l, &x, e);
        ge_ds_free(&x);
        if (!libre) return false;
    } else {
        int r = st_snapshot_open(&sn, l->config_path);
        if (r) return refus(e, "ecriture", strerror(-r));
        ouvert = true;
        t = sn.text.s ? sn.text.s : "";
        tn = sn.text.len;
    }
    char h[65];
    empreinte(fic, n, t, tn, h);
    if (!apercu || strcmp(apercu, h)) {
        refus(e, "apercu_perime", nullptr);
        goto out;
    }
    sj *vide = nullptr;
    if (!choix && !(choix = vide = sj_obj())) {
        refus(e, "ecriture", "mémoire épuisée");
        goto out;
    }
    ok = preparer(&p, l, t, tn, fic, n, choix, e) && ecrire(&p, ouvert ? &sn : nullptr, b, e);
    sj_free(vide);
    b->sorties_arretees = !p.envoyer && p.envoi && strcmp(p.envoi, "aucun");
    b->hub_non_remis = p.hub_retire;
    b->hub_maj = p.hub_accord && p.hub_droits;
    for (size_t i = 0; i < p.s.n; i++) b->mots_de_passe |= p.s.v[i].or == DU_FICHIER;
out:
    prep_free(&p);
    if (ouvert) st_snapshot_close(&sn);
    return ok;
}

/* ---- Reprise au démarrage -------------------------------------------------------------------- */
static bool nom_attente_ok(const char *s)
{
    if (strncmp(s, "r-", 2)) return false;
    size_t h = strspn(s + 2, "0123456789abcdef");
    if (h != 16 || s[18] != '-') return false;
    size_t d = strspn(s + 19, "0123456789");
    return d > 0 && d < 6 && !s[19 + d];
}

void st_resto_reprise(const char *config_path)
{
    ge_ds base = {0}, at = {0}, t = {0}, toml = {0}, e = {0}, de = {0}, vers = {0};
    dossier_de(config_path, &base);
    chemin(&at, base.s ? base.s : ".", ST_RESTO_ATTENTE);
    struct stat st;
    if (base.oom || at.oom || lstat(at.s, &st) != 0) goto out;
    sj *o = S_ISREG(st.st_mode) && st_cf_read_secret(at.s, ATTENTE_MAX, &t) == 0 ? sj_parse(t.s ? t.s : "", t.len) : nullptr;
    const char *h = champ_txt(o, "station_sha256"), *sp = champ_txt(o, "septentrio");
    char ici[65] = "";
    int r = texte_en_place(config_path, &toml);
    if (r == 1) st_sha256_hex(toml.s ? toml.s : "", toml.len, ici);
    bool bonne = h && ici[0] && !strcmp(h, ici), fait = r >= 0;
    if (sp && nom_attente_ok(sp)) {
        st_ds_printf(&de, "%s/secrets/%s", base.s, sp);
        st_ds_printf(&vers, "%s/%s", base.s, LOGIN_CLE);
    }
    if (bonne) {
        const sj *v = sj_get(o, "vigie"), *q = sj_get(o, "osnma");
        st_vigie_settings vs;
        st_osnma_settings os;
        (void)st_vigie_settings_load(base.s, &vs, &e); /* `vs` porte tout ce qui est lisible */
        if (!st_osnma_settings_load(base.s, &os, &e)) st_osnma_settings_default(&os);
        /* Un fichier repris est un nouveau choix, même s'il dit la même chose : 24 heures d'avertissement nouvelles. */
        uint64_t ici_ms = vs.enregistrements_choisi_ms, ms;
        if (!sj_as_u64(sj_get(o, "place_ms"), &ms) || ms < ici_ms) ms = ici_ms + 1;
        if (v) st_vigie_place_origine(&vs);
        bool pris = v && st_vigie_settings_patch(&vs, v, &e);
        vs.enregistrements_choisi_ms = ms;
        if (pris) fait = st_vigie_settings_save(base.s, &vs) && fait;
        etape();
        if (q && st_osnma_settings_patch(&os, q, &e)) fait = st_osnma_settings_save(base.s, &os) && fait;
        etape();
        ge_ds l = {0};
        if (de.s && !de.oom && !vers.oom && st_cf_read_secret(de.s, SECRET_MAX, &l) == 0) {
            int c = st_cf_create_secret(vers.s, l.s ? l.s : "", l.len);
            fait = (!c || c == -EEXIST) && fait;
            etape();
        }
        st_secret_free(&l);
    }
    if (fait) {
        /* Le login d'attente part avant : sans lui, une reprise recommencée ne change plus rien. */
        if (de.s && !de.oom) (void)st_cf_remove_secret(de.s);
        etape();
        (void)unlink(at.s);
        etape();
    } else {
        fputs("restauration : réglages de la page ou OSNMA non écrits, nouvel essai au prochain démarrage\n", stderr);
    }
    sj_free(o);
out:
    ge_ds_free(&base);
    ge_ds_free(&at);
    ge_ds_free(&t);
    ge_ds_free(&toml);
    ge_ds_free(&e);
    ge_ds_free(&de);
    ge_ds_free(&vers);
}
