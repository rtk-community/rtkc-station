/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Secrets déjà enregistrés d'une Station sans mot de passe : voir st_preuve.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_preuve.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include "st_util.h"

/* Mots de passe donnés à tout le monde par les casters ouverts, ou d'origine : ils ne prouvent rien. */
static bool public_connu(const char *s)
{
    static const char *const P[] = {"centipede", "millipede", "admin", "password", "public", "private",
                                    "guest",     "anonymous", "user",  "none"};
    for (size_t i = 0; i < sizeof P / sizeof *P; i++)
        if (ge_sv_eq_ignore_ascii_case(ge_sv_cstr(s), ge_sv_cstr(P[i]))) return true;
    return !*s;
}

static bool empreinte(const char *s, size_t n, uint8_t out[32])
{
    unsigned int l = 0;
    return EVP_Digest(s, n, out, &l, EVP_sha256(), nullptr) == 1 && l == 32;
}

static void ajouter(st_preuves *p, const char *genre, const char *hote, const char *montage, const char *valeur)
{
    if (valeur && public_connu(valeur)) return;
    st_preuve *v = realloc(p->v, (p->n + 1) * sizeof *v);
    if (!v) {
        p->oom = true;
        return;
    }
    p->v = v;
    v = &p->v[p->n];
    *v = (st_preuve){.genre = genre};
    if ((hote && !(v->hote = st_strdup(hote))) || (montage && !(v->montage = st_strdup(montage)))) p->oom = true;
    size_t n = valeur ? strlen(valeur) : 0;
    v->saisissable = valeur && n <= ST_PREUVE_MAX && !strpbrk(valeur, "\r\n") && empreinte(valeur, n, v->empreinte);
    p->n++;
}

/* Secret d'un fichier ou d'une variable. Absent : il n'y a rien à protéger. Illisible : il compte quand même. */
static void lire(st_preuves *p, const char *base, const char *genre, const char *hote, const char *montage,
                 const char *fichier, const char *env)
{
    if (!fichier) {
        const char *v = env ? getenv(env) : nullptr;
        if (v) ajouter(p, genre, hote, montage, v);
        return;
    }
    ge_ds c = {0};
    if (*fichier != '/') st_ds_printf(&c, "%s/", *base ? base : ".");
    ge_ds_cat(&c, fichier);
    struct stat st = {0};
    if (c.oom) {
        p->oom = true;
    } else if (stat(c.s, &st) == 0 || errno != ENOENT) {
        size_t n = 0;
        char *t = S_ISREG(st.st_mode) ? st_read_small(c.s, 65536, &n) : nullptr;
        while (t && n && (t[n - 1] == '\n' || t[n - 1] == '\r')) t[--n] = 0;
        ajouter(p, genre, hote, montage, t);
        if (t) OPENSSL_cleanse(t, n);
        free(t);
    }
    ge_ds_free(&c);
}

static bool partage(const st_preuve *v) { return !strcmp(v->genre, "local_caster") || !strcmp(v->genre, "snmp"); }

static void liberer(st_preuve *v)
{
    free(v->hote);
    free(v->montage);
    OPENSSL_cleanse(v->empreinte, sizeof v->empreinte);
}

static bool finit(const char *n, const char *fin)
{
    size_t l = strlen(n), f = strlen(fin);
    return l > f && !strcmp(n + l - f, fin);
}

/* Fichiers de secrets/ que la configuration ne cite plus : une ancienne copie des réglages peut encore s'en
 * servir. Ni le mot de passe de la page, ni les sessions et autres états de la Station, ni les certificats, ni ce
 * que seule la machine écrit. */
static void restes(st_preuves *p, const st_config *cfg, const char *base)
{
    ge_ds c = {0};
    st_ds_printf(&c, "%s/secrets", *base ? base : ".");
    DIR *d = c.oom ? nullptr : opendir(c.s);
    ge_ds_free(&c);
    const char *page = cfg->api_password_file ? strrchr(cfg->api_password_file, '/') : nullptr;
    page = page ? page + 1 : cfg->api_password_file;
    for (struct dirent *x; d && (x = readdir(d));) {
        const char *n = x->d_name;
        if (*n == '.' || !strcmp(n, "ui-password") || !strcmp(n, "septentrio-login") || (page && !strcmp(n, page)) ||
            !strncmp(n, "hub-ca-", 7) || finit(n, ".json") || finit(n, ".etat") || finit(n, ".pem"))
            continue;
        ge_ds f = {0};
        st_ds_printf(&f, "secrets/%s", n);
        if (f.oom)
            p->oom = true;
        else
            lire(p, base, "old", n, nullptr, f.s, nullptr);
        ge_ds_free(&f);
    }
    if (d) closedir(d);
}

void st_preuves_lire(st_preuves *p, const st_config *cfg, const char *base)
{
    *p = (st_preuves){0};
    for (size_t i = 0; i < cfg->n_pipelines; i++) {
        const st_pipeline *q = &cfg->pipelines[i];
        for (size_t j = 0; j < q->n_inputs; j++) {
            const st_input *in = &q->inputs[j];
            if (in->kind == ST_IN_NTRIP)
                lire(p, base, "source", in->host, in->mountpoint, in->secret.password_file, in->secret.password_env);
        }
        for (size_t j = 0; j < q->n_outputs; j++) {
            const st_output *o = &q->outputs[j];
            if (o->kind == ST_OUT_NTRIP)
                lire(p, base, "caster", o->host, o->mountpoint, o->secret.password_file, o->secret.password_env);
            else if (o->kind == ST_OUT_NTRIP_CASTER)
                lire(p, base, "local_caster", o->listen, o->mountpoint, o->secret.password_file, o->secret.password_env);
        }
    }
    if (cfg->has_notify) {
        const st_notify_config *n = &cfg->notify;
        /* L'adresse d'un webhook ou d'un sujet ntfy suffit à publier. */
        if (n->ntfy) ajouter(p, "ntfy", nullptr, nullptr, n->ntfy);
        if (n->webhook) ajouter(p, "webhook", nullptr, nullptr, n->webhook);
        lire(p, base, "ntfy_token", nullptr, nullptr, n->ntfy_token_file, nullptr);
        lire(p, base, "webhook_token", nullptr, nullptr, n->webhook_token_file, nullptr);
        lire(p, base, "telegram", nullptr, nullptr, n->telegram_token_file, nullptr);
        lire(p, base, "email", n->email_smtp, nullptr, n->email_password_file, nullptr);
    }
    if (cfg->has_snmp) lire(p, base, "snmp", cfg->snmp.listen, nullptr, cfg->snmp.community_file, cfg->snmp.community_env);
    for (size_t i = 0; i < cfg->n_hub; i++)
        lire(p, base, "hub", cfg->hub[i].url, cfg->hub[i].pipeline, cfg->hub[i].token_file, nullptr);
    if (!p->n) restes(p, cfg, base);
    size_t k = 0, forts = 0;
    for (size_t i = 0; i < p->n; i++) forts += !partage(&p->v[i]);
    for (size_t i = 0; forts && i < p->n; i++) {
        if (partage(&p->v[i]))
            liberer(&p->v[i]);
        else
            p->v[k++] = p->v[i];
    }
    if (forts) p->n = k;
}

void st_preuves_free(st_preuves *p)
{
    for (size_t i = 0; i < p->n; i++) liberer(&p->v[i]);
    free(p->v);
    *p = (st_preuves){0};
}

bool st_preuves_requises(const st_preuves *p) { return p->n || p->oom; }

bool st_preuves_verifier(const st_preuves *p, const char *s, size_t n)
{
    uint8_t h[32];
    if (p->oom || !n || n > ST_PREUVE_MAX || !empreinte(s, n, h)) return false;
    unsigned bon = 0;
    for (size_t i = 0; i < p->n; i++)
        bon |= (unsigned)(CRYPTO_memcmp(h, p->v[i].empreinte, sizeof h) == 0) & (unsigned)p->v[i].saisissable;
    OPENSSL_cleanse(h, sizeof h);
    return bon != 0;
}

sj *st_preuves_json(const st_preuves *p)
{
    sj *l = sj_arr();
    for (size_t i = 0; l && i < p->n; i++) {
        const st_preuve *v = &p->v[i];
        sj *o = sj_obj();
        if (!o || !sj_set(o, "kind", sj_str(v->genre)) || !sj_set(o, "host", v->hote ? sj_str(v->hote) : sj_null()) ||
            !sj_set(o, "mountpoint", v->montage ? sj_str(v->montage) : sj_null()) ||
            !sj_set(o, "typeable", sj_bool(v->saisissable))) {
            sj_free(o);
            sj_free(l);
            return nullptr;
        }
        if (!sj_push(l, o)) {
            sj_free(l);
            return nullptr;
        }
    }
    return l;
}

/* ---- Mêmes secrets aux mêmes endroits ------------------------------------------------------- */
typedef struct {
    char **v;
    size_t n;
    bool oom;
} lignes;

/* Longueur puis texte : aucun séparateur ne trompe. */
static void champ(ge_ds *d, const char *x) { st_ds_printf(d, "%zu:%s;", x ? strlen(x) + 1 : 0, x ? x : ""); }

static void ligne(lignes *l, ge_ds *d)
{
    char **v = d->oom ? nullptr : realloc(l->v, (l->n + 1) * sizeof *v);
    if (v) l->v = v;
    char *s = v ? st_ds_take(d) : nullptr;
    if (s)
        l->v[l->n++] = s;
    else
        l->oom = true;
    ge_ds_free(d);
}

/* Le montage et l'utilisateur peuvent changer : le secret reste envoyé au même serveur. */
static void reseau(lignes *l, const char *genre, const char *host, uint16_t port, const st_secret *s, bool tls,
                   const char *ca)
{
    if (!st_secret_is_set(s)) return;
    ge_ds d = {0};
    champ(&d, genre);
    champ(&d, host);
    st_ds_printf(&d, "%u;%d;", (unsigned)port, tls);
    champ(&d, s->password_file);
    champ(&d, s->password_env);
    champ(&d, ca);
    ligne(l, &d);
}

static int ordre(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void lignes_de(lignes *l, const st_config *c)
{
    for (size_t i = 0; i < c->n_pipelines; i++) {
        const st_pipeline *p = &c->pipelines[i];
        for (size_t j = 0; j < p->n_inputs; j++) {
            const st_input *in = &p->inputs[j];
            if (in->kind == ST_IN_NTRIP)
                reseau(l, "entree", in->host, in->port, &in->secret, in->tls, in->ca_file);
        }
        for (size_t j = 0; j < p->n_outputs; j++) {
            const st_output *o = &p->outputs[j];
            if (o->kind == ST_OUT_NTRIP)
                reseau(l, "sortie", o->host, o->port, &o->secret, o->tls, o->ca_file);
            else if (o->kind == ST_OUT_NTRIP_CASTER)
                reseau(l, "local", o->listen, 0, &o->secret, false, nullptr);
        }
    }
    if (c->has_notify) {
        const st_notify_config *n = &c->notify;
        const char *const t[] = {n->ntfy,  n->ntfy_token_file,     n->webhook, n->webhook_token_file, n->telegram_chat_id, n->telegram_token_file,
                                 n->email_to, n->email_smtp, n->email_user, n->email_password_file, n->email_from};
        ge_ds d = {0};
        champ(&d, "alertes");
        for (size_t i = 0; i < sizeof t / sizeof *t; i++) champ(&d, t[i]);
        ligne(l, &d);
    }
    for (size_t i = 0; i < c->n_hub; i++) {
        const st_hub_config *h = &c->hub[i];
        const char *const t[] = {"hub", h->url, h->pipeline, h->ca_file, h->token_file};
        ge_ds d = {0};
        for (size_t k = 0; k < sizeof t / sizeof *t; k++) champ(&d, t[k]);
        ligne(l, &d);
    }
    if (c->has_snmp) {
        const char *const t[] = {"snmp", c->snmp.listen, c->snmp.community_file, c->snmp.community_env};
        ge_ds d = {0};
        for (size_t k = 0; k < sizeof t / sizeof *t; k++) champ(&d, t[k]);
        ligne(l, &d);
    }
    if (l->n) qsort(l->v, l->n, sizeof *l->v, ordre);
}

bool st_preuves_memes_acces(const st_config *a, const st_config *b)
{
    lignes la = {0}, lb = {0};
    lignes_de(&la, a);
    lignes_de(&lb, b);
    bool memes = !la.oom && !lb.oom && la.n == lb.n;
    for (size_t i = 0; memes && i < la.n; i++) memes = strcmp(la.v[i], lb.v[i]) == 0;
    for (size_t i = 0; i < la.n; i++) free(la.v[i]);
    for (size_t i = 0; i < lb.n; i++) free(lb.v[i]);
    free(la.v);
    free(lb.v);
    return memes;
}

/* ---- Essais comptés pour toute la Station ---------------------------------------------------- */
static void chemin_essais(ge_ds *d, const char *base, const char *fin)
{
    st_ds_printf(d, "%s/premier-mot-de-passe.essais%s", *base ? base : ".", fin);
}

void st_preuve_essais_lire(st_preuve_essais *e, const char *base, uint64_t now)
{
    *e = (st_preuve_essais){.essais = 0, .depuis = now};
    ge_ds c = {0};
    chemin_essais(&c, base, "");
    struct stat st;
    if (!c.oom && lstat(c.s, &st) != 0 && errno == ENOENT) {
        ge_ds_free(&c);
        return;
    }
    /* Présent mais illisible ou abîmé : la pause s'applique. */
    e->essais = ST_PREUVE_LIBRES;
    size_t n = 0;
    char *t = !c.oom && S_ISREG(st.st_mode) ? st_read_small(c.s, 16, &n) : nullptr;
    if (t && n == 2 && t[0] >= '0' && t[0] < '0' + (int)ST_PREUVE_LIBRES && t[1] == '\n') e->essais = (unsigned)(t[0] - '0');
    free(t);
    ge_ds_free(&c);
}

uint64_t st_preuve_essais_attente(const st_preuve_essais *e, uint64_t now)
{
    const uint64_t pause = ST_PREUVE_PAUSE_S * 1000000000ull;
    uint64_t passe = now > e->depuis ? now - e->depuis : 0;
    if (e->essais < ST_PREUVE_LIBRES || passe >= pause) return 0;
    return (pause - passe + 999999999ull) / 1000000000ull;
}

bool st_preuve_essais_compter(st_preuve_essais *e, const char *base, uint64_t now)
{
    if (e->essais < ST_PREUVE_LIBRES) {
        ge_ds c = {0}, t = {0};
        chemin_essais(&c, base, "");
        chemin_essais(&t, base, ".tmp");
        FILE *f = c.oom || t.oom ? nullptr : fopen(t.s, "wb");
        bool ok = f && fprintf(f, "%u\n", e->essais + 1) == 2 && fflush(f) == 0 && fsync(fileno(f)) == 0;
        if (f && fclose(f) != 0) ok = false;
        ok = ok && rename(t.s, c.s) == 0;
        if (!ok && f) (void)unlink(t.s);
        ge_ds_free(&c);
        ge_ds_free(&t);
        if (!ok) return false;
        e->essais++;
    }
    e->depuis = now;
    return true;
}

void st_preuve_essais_effacer(st_preuve_essais *e, const char *base)
{
    ge_ds c = {0};
    chemin_essais(&c, base, "");
    if (!c.oom && (unlink(c.s) == 0 || errno == ENOENT)) e->essais = 0;
    ge_ds_free(&c);
}
