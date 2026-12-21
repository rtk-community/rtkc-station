/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Liste des antennes de l'IGS téléchargée par la Station C (include/station/st_antennes.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_antennes.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/evp.h>

#include "station/st_etats.h"
#include "station/st_netc.h"
#include "station/st_system.h"
#include "station/st_toml.h"
#include "station/st_url.h"
#include "../../station/src/st_util.h"

/* ---- Réglages ----------------------------------------------------------------------------- */
void st_ant_reglages_defaut(st_ant_reglages *r)
{
    *r = (st_ant_reglages){0};
    memcpy(r->adresse, ST_ANT_ADRESSE_DEFAUT, sizeof ST_ANT_ADRESSE_DEFAUT);
}

static bool commence(const char *s, size_t n, const char *pre)
{
    size_t m = strlen(pre);
    return n >= m && strncasecmp(s, pre, m) == 0;
}

bool st_ant_adresse_valide(const char *s, size_t n, ge_ds *norm, ge_ds *err)
{
    if (!s || n == 0) {
        ge_ds_cat(err, "adresse vide");
        return false;
    }
    if (n > ST_ANT_ADRESSE_MAX) {
        ge_ds_cat(err, "adresse trop longue (512 caractères au plus)");
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c <= 0x20 || c >= 0x7f) {
            ge_ds_cat(err, "caractère interdit dans l'adresse (espace, accent ou caractère de contrôle)");
            return false;
        }
    }
    if (!commence(s, n, "https://") && !commence(s, n, "http://")) {
        ge_ds_cat(err, "l'adresse doit commencer par https:// ou http://");
        return false;
    }
    st_url u;
    st_url_err e = st_url_parse(s, n, &u);
    if (e == ST_URL_OOM) {
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    if (e != ST_URL_OK) {
        ge_ds_cat(err, "adresse mal formée : ");
        ge_ds_cat(err, st_url_err_text(e));
        return false;
    }
    bool ok = false;
    ge_sv sch = st_url_scheme(&u), h, x;
    if (!ge_sv_eq_ignore_ascii_case(sch, ge_sv_cstr("https")) && !ge_sv_eq_ignore_ascii_case(sch, ge_sv_cstr("http")))
        ge_ds_cat(err, "l'adresse doit commencer par https:// ou http://");
    else if (!st_url_host_str(&u, &h) || h.n == 0)
        ge_ds_cat(err, "adresse mal formée : pas de nom de serveur");
    else if (st_url_username(&u).n || st_url_password(&u, &x))
        ge_ds_cat(err, "adresse avec un identifiant ou un mot de passe refusée");
    else if (st_url_fragment(&u, &x))
        ge_ds_cat(err, "adresse avec un fragment (#) refusée");
    else if (u.ser.len > ST_ANT_ADRESSE_MAX || u.ser.oom)
        ge_ds_cat(err, "adresse trop longue (512 caractères au plus)");
    else
        ok = true;
    if (ok) {
        norm->len = 0;
        ge_ds_catn(norm, u.ser.s, u.ser.len);
    }
    st_url_free(&u);
    return ok;
}

bool st_ant_reglages_texte_lire(const char *t, size_t n, st_ant_reglages *r, ge_ds *err)
{
    st_ant_reglages v;
    st_ant_reglages_defaut(&v);
    st_tv *root = st_toml_parse(t, n);
    if (!root) {
        ge_ds_cat(err, ST_ANT_REGLAGES " : texte TOML illisible");
        return false;
    }
    bool ok = root->kind == ST_TV_TAB;
    for (size_t i = 0; ok && i < root->nk; i++) {
        const st_tkv *kv = &root->kv[i];
        if (kv->kn == 14 && memcmp(kv->k, "telechargement", 14) == 0) {
            if (kv->v->kind != ST_TV_BOOL) {
                ge_ds_cat(err, ST_ANT_REGLAGES " : telechargement doit valoir true ou false");
                ok = false;
            } else {
                v.telechargement = kv->v->b;
            }
        } else if (kv->kn == 7 && memcmp(kv->k, "adresse", 7) == 0) {
            ge_ds norm = {0}, e = {0};
            if (kv->v->kind != ST_TV_STR) {
                ge_ds_cat(err, ST_ANT_REGLAGES " : adresse doit être un texte");
                ok = false;
            } else if (!st_ant_adresse_valide(kv->v->s, kv->v->sn, &norm, &e)) {
                ge_ds_cat(err, ST_ANT_REGLAGES " : ");
                ge_ds_cat(err, e.s ? e.s : "adresse refusée");
                ok = false;
            } else {
                memcpy(v.adresse, norm.s, norm.len + 1);
            }
            ge_ds_free(&norm);
            ge_ds_free(&e);
        } else {
            ge_ds_cat(err, ST_ANT_REGLAGES " : clé inconnue « ");
            ge_ds_catn(err, kv->k, kv->kn);
            ge_ds_cat(err, " »");
            ok = false;
        }
    }
    st_tv_free(root);
    if (ok) *r = v;
    return ok;
}

void st_ant_reglages_texte(ge_ds *d, const st_ant_reglages *r)
{
    ge_ds_cat(d, "# Liste des antennes de l'IGS (International GNSS Service) pour la page « Position et antenne »\n"
                 "# de la Station : téléchargement du fichier d'antennes ANTEX de l'IGS.\n"
                 "# telechargement = false : aucun contact extérieur (saisie libre du nom d'antenne).\n"
                 "# adresse : http:// ou https:// ; défaut " ST_ANT_ADRESSE_DEFAUT "\n");
    ge_ds_cat(d, r->telechargement ? "telechargement = true\n" : "telechargement = false\n");
    ge_ds_cat(d, "adresse = \"");
    for (const char *p = r->adresse; *p; p++) {
        if (*p == '"' || *p == '\\') ge_ds_ch(d, '\\');
        ge_ds_ch(d, *p);
    }
    ge_ds_cat(d, "\"\n");
}

/* Lecture bornée d'un fichier du dossier : 0 lu, 1 absent, -1 illisible ou trop gros. */
static int lire_fichier(const char *dir, const char *nom, size_t max, char **out, size_t *n)
{
    *out = nullptr;
    *n = 0;
    ge_ds chemin = {0};
    ge_ds_cat(&chemin, dir);
    ge_ds_ch(&chemin, '/');
    ge_ds_cat(&chemin, nom);
    if (chemin.oom) {
        ge_ds_free(&chemin);
        return -1;
    }
    int fd = open(chemin.s, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    ge_ds_free(&chemin);
    if (fd < 0) return errno == ENOENT ? 1 : -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (uint64_t)st.st_size > max) {
        close(fd);
        return -1;
    }
    size_t cap = (size_t)st.st_size + 1;
    char *b = malloc(cap);
    size_t k = 0;
    while (b && k < cap) {
        ssize_t r = read(fd, b + k, cap - k);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        k += (size_t)r;
    }
    close(fd);
    if (!b || k >= cap) { /* grossi pendant la lecture : refusé */
        free(b);
        return -1;
    }
    b[k] = '\0';
    *out = b;
    *n = k;
    return 0;
}

static bool ecrire_tout(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

/* Écriture atomique (fichier temporaire, fsync, renommage), 0644. */
static bool ecrire_fichier(const char *dir, const char *nom, const char *p, size_t n)
{
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d < 0) return false;
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".%s.tmp", nom);
    (void)unlinkat(d, tmp, 0);
    int fd = openat(d, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    bool ok = fd >= 0 && ecrire_tout(fd, p, n) && fsync(fd) == 0;
    if (fd >= 0) ok = close(fd) == 0 && ok;
    ok = ok && renameat(d, tmp, d, nom) == 0;
    if (!ok) (void)unlinkat(d, tmp, 0);
    if (ok) (void)fsync(d);
    close(d);
    return ok;
}

bool st_ant_reglages_lire(const char *dir, st_ant_reglages *r, ge_ds *err)
{
    st_ant_reglages_defaut(r);
    char *t;
    size_t n;
    int k = lire_fichier(dir, ST_ANT_REGLAGES, 65536, &t, &n);
    if (k == 1) return true;
    if (k < 0) {
        ge_ds_cat(err, ST_ANT_REGLAGES " : illisible ou trop gros");
        return false;
    }
    bool ok = st_ant_reglages_texte_lire(t, n, r, err);
    free(t);
    if (!ok) st_ant_reglages_defaut(r);
    return ok;
}

bool st_ant_reglages_ecrire(const char *dir, const st_ant_reglages *r)
{
    ge_ds t = {0};
    st_ant_reglages_texte(&t, r);
    bool ok = !t.oom && t.s && ecrire_fichier(dir, ST_ANT_REGLAGES, t.s, t.len);
    ge_ds_free(&t);
    return ok;
}

/* ---- Liste et téléchargement -------------------------------------------------------------- */
typedef struct dl dl;

struct st_antennes {
    struct event_base *base;
    char *dir;
    st_ant_reglages r;
    /* Liste en service (antennes-igs.json) */
    bool a_liste;
    st_atx_antenne *ant;
    size_t n;
    char edition[ST_ATX_EDITION + 1], version[9], sha[65], date[48];
    char adresse[ST_ANT_ADRESSE_MAX + 1];
    uint64_t octets;
    /* Téléchargement */
    dl *dl;
    char *erreur;     /* dernière erreur, ou nullptr */
    char essai_le[48]; /* fin du dernier essai, ou vide */
    struct event *depart;
};

struct dl {
    st_antennes *a; /* nullptr : abandonné (st_antennes_free) */
    char url[ST_ANT_ADRESSE_MAX + 1];
    int sauts;
};

static void date_maintenant(char *out, size_t cap)
{
    int64_t ms = st_now_ms();
    ge_ds d = {0};
    st_rfc3339(&d, ms / 1000, 0);
    snprintf(out, cap, "%s", d.s ? d.s : "");
    ge_ds_free(&d);
}

static void poser_erreur(st_antennes *a, const char *msg)
{
    free(a->erreur);
    a->erreur = msg ? st_strdup(msg) : nullptr;
    date_maintenant(a->essai_le, sizeof a->essai_le);
    if (msg) st_log("warn", "station_core", "liste des antennes de l'IGS : %s", msg);
}

static bool nom_valide(const char *p, size_t n)
{
    if (n == 0 || n > ST_ATX_NOM || p[n - 1] == ' ') return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)p[i] < 0x20 || (unsigned char)p[i] > 0x7e) return false;
    return true;
}

static bool hex64(const char *p, size_t n)
{
    if (n != 64) return false;
    for (size_t i = 0; i < n; i++)
        if (!((p[i] >= '0' && p[i] <= '9') || (p[i] >= 'a' && p[i] <= 'f'))) return false;
    return true;
}

static sj *liste_json(const st_atx_antenne *ant, size_t n)
{
    sj *o = sj_obj();
    for (size_t i = 0; o && i < n; i++) {
        sj *v;
        if (ant[i].g01) {
            v = sj_arr();
            for (size_t j = 0; v && j < 3; j++)
                if (!sj_push(v, sj_f64(ant[i].neu[j]))) {
                    sj_free(v);
                    v = nullptr;
                }
        } else {
            v = sj_null();
        }
        if (!v || !sj_set(o, ant[i].nom, v)) {
            sj_free(o);
            return nullptr;
        }
    }
    return o;
}

static sj *etat_json(const st_antennes *a)
{
    sj *o = sj_obj(), *l = liste_json(a->ant, a->n);
    if (o && l && sj_set(o, "source", sj_str("IGS (International GNSS Service)")) &&
        sj_set(o, "adresse", sj_str(a->adresse)) && sj_set(o, "edition", sj_str(a->edition)) &&
        sj_set(o, "version_antex", sj_str(a->version)) && sj_set(o, "sha256", sj_str(a->sha)) &&
        sj_set(o, "octets", sj_u64(a->octets)) && sj_set(o, "telecharge_le", sj_str(a->date)) &&
        sj_set(o, "antennes", l))
        return o;
    sj_free(o);
    return nullptr;
}

static bool texte_de(const sj *o, const char *k, size_t max, char *out)
{
    const char *p;
    size_t n;
    if (!sj_as_str(sj_get(o, k), &p, &n) || n > max || memchr(p, '\0', n)) return false;
    memcpy(out, p, n);
    out[n] = '\0';
    return true;
}

bool st_antennes_etat_lire_texte(st_antennes *a, const char *t, size_t n)
{
    sj *o = n <= ST_ANT_ETAT_MAX ? sj_parse(t, n) : nullptr;
    const sj *l = o ? sj_get(o, "antennes") : nullptr;
    char edition[ST_ATX_EDITION + 1], version[9], sha[65], date[48], adresse[ST_ANT_ADRESSE_MAX + 1];
    uint64_t octets = 0;
    bool ok = l && l->kind == SJ_OBJ && texte_de(o, "edition", ST_ATX_EDITION, edition) &&
              texte_de(o, "version_antex", 8, version) && texte_de(o, "sha256", 64, sha) && hex64(sha, strlen(sha)) &&
              texte_de(o, "telecharge_le", 47, date) && texte_de(o, "adresse", ST_ANT_ADRESSE_MAX, adresse) &&
              sj_as_u64(sj_get(o, "octets"), &octets) && octets <= ST_ATX_MAX_OCTETS && l->o.n > 0 &&
              l->o.n <= ST_ATX_MAX_ANTENNES;
    st_atx_antenne *ant = ok ? calloc(l->o.n, sizeof *ant) : nullptr;
    ok = ok && ant;
    for (size_t i = 0; ok && i < l->o.n; i++) {
        const sj_member *m = &l->o.m[i];
        ok = nom_valide(m->k, m->kn);
        if (!ok) break;
        memcpy(ant[i].nom, m->k, m->kn);
        ant[i].nom[m->kn] = '\0';
        if (sj_is_null(m->v)) continue;
        ok = m->v->kind == SJ_ARR && sj_len(m->v) == 3;
        for (size_t j = 0; ok && j < 3; j++) ok = sj_as_f64(sj_at(m->v, j), &ant[i].neu[j]) && isfinite(ant[i].neu[j]);
        ant[i].g01 = ok;
    }
    if (ok) {
        free(a->ant);
        a->ant = ant;
        a->n = l->o.n;
        a->a_liste = true;
        memcpy(a->edition, edition, sizeof edition);
        memcpy(a->version, version, sizeof version);
        memcpy(a->sha, sha, sizeof sha);
        memcpy(a->date, date, sizeof date);
        memcpy(a->adresse, adresse, sizeof adresse);
        a->octets = octets;
    } else {
        free(ant);
    }
    sj_free(o);
    return ok;
}

bool st_antennes_traiter(st_antennes *a, const char *adresse, const uint8_t *p, size_t n, bool ecrire, ge_ds *err)
{
    if (n > ST_ATX_MAX_OCTETS) {
        ge_ds_cat(err, st_atx_message(ST_ATX_TROP_GROS));
        return false;
    }
    st_atx_liste l;
    st_atx_err e = st_atx_lire(p, n, &l);
    if (e == ST_ATX_OK) e = st_atx_verifier(p, n, &l);
    if (e != ST_ATX_OK) {
        ge_ds_cat(err, st_atx_message(e));
        if (l.ligne_err) {
            char b[48];
            snprintf(b, sizeof b, " (ligne %zu)", l.ligne_err);
            ge_ds_cat(err, b);
        }
        st_atx_liberer(&l);
        return false;
    }
    unsigned char h[EVP_MAX_MD_SIZE];
    unsigned hn = 0;
    if (EVP_Digest(p ? p : (const uint8_t *)"", n, h, &hn, EVP_sha256(), nullptr) != 1 || hn != 32) {
        ge_ds_cat(err, "empreinte SHA-256 impossible");
        st_atx_liberer(&l);
        return false;
    }
    for (size_t i = 0; i < l.n; i++)
        for (size_t j = 0; l.a[i].g01 && j < 3; j++) l.a[i].neu[j] = st_atx_arrondi2(l.a[i].neu[j]);
    free(a->ant);
    a->ant = l.a;
    a->n = l.n;
    l.a = nullptr;
    a->a_liste = true;
    for (unsigned i = 0; i < 32; i++) snprintf(a->sha + 2 * i, 3, "%02x", h[i]);
    if (l.edition[0])
        memcpy(a->edition, l.edition, sizeof l.edition);
    else if (!st_atx_edition(adresse, strlen(adresse), a->edition))
        a->edition[0] = '\0';
    memcpy(a->version, l.version, sizeof l.version);
    snprintf(a->adresse, sizeof a->adresse, "%s", adresse);
    a->octets = n;
    date_maintenant(a->date, sizeof a->date);
    st_atx_liberer(&l);
    if (ecrire) {
        sj *o = etat_json(a);
        ge_ds t = {0};
        if (o) sj_write(&t, o);
        sj_free(o);
        bool ok = o && !t.oom && t.s && ecrire_fichier(a->dir, ST_ANT_ETAT, t.s, t.len);
        ge_ds_free(&t);
        if (!ok) {
            ge_ds_cat(err, "liste lue mais non enregistrée (" ST_ANT_ETAT ")");
            return false;
        }
    }
    return true;
}

static bool demarrer(st_antennes *a, const char *url, int sauts);

static void fin_dl(void *ctx, st_http_result *r)
{
    dl *d = ctx;
    st_antennes *a = d->a;
    if (!a) {
        free(d);
        return;
    }
    a->dl = nullptr;
    ge_ds m = {0};
    if (r->kind == ST_HTTP_STATUS && r->status >= 300 && r->status < 400 && r->status != 304 && r->location) {
        /* Redirection : adresse absolue, ou chemin absolu sur le même serveur. */
        ge_ds cible = {0}, norm = {0}, e = {0};
        const char *loc = r->location;
        if (loc[0] == '/' && loc[1] != '/') {
            st_url u;
            if (st_url_parse(d->url, strlen(d->url), &u) == ST_URL_OK) {
                ge_ds_catn(&cible, u.ser.s, u.path_start);
                ge_ds_cat(&cible, loc);
                st_url_free(&u);
            }
        } else {
            ge_ds_cat(&cible, loc);
        }
        if (d->sauts >= ST_ANT_REDIRECTIONS) {
            ge_ds_cat(&m, "trop de redirections");
        } else if (!cible.s || !st_ant_adresse_valide(cible.s, cible.len, &norm, &e)) {
            ge_ds_cat(&m, "redirection refusée : ");
            ge_ds_cat(&m, e.s ? e.s : "adresse illisible");
        } else if (commence(d->url, strlen(d->url), "https://") && !commence(norm.s, norm.len, "https://")) {
            ge_ds_cat(&m, "redirection de https vers http refusée");
        } else if (!demarrer(a, norm.s, d->sauts + 1)) {
            ge_ds_cat(&m, "mémoire épuisée");
        }
        ge_ds_free(&cible);
        ge_ds_free(&norm);
        ge_ds_free(&e);
    } else if (r->kind == ST_HTTP_REQUEST || r->kind == ST_HTTP_BUILDER) {
        ge_ds_cat(&m, "téléchargement impossible : ");
        ge_ds_cat(&m, r->chain.s && r->chain.len ? r->chain.s : "erreur réseau");
    } else if (r->kind == ST_HTTP_STATUS) {
        char b[64];
        snprintf(b, sizeof b, "le serveur répond %d", r->status);
        ge_ds_cat(&m, b);
    } else if (r->too_large) {
        ge_ds_cat(&m, st_atx_message(ST_ATX_TROP_GROS));
    } else if (!r->body_ok) {
        ge_ds_cat(&m, "fichier incomplet (connexion coupée avant la fin)");
    } else if (st_antennes_traiter(a, d->url, (const uint8_t *)r->body.s, r->body.len, true, &m)) {
        poser_erreur(a, nullptr);
        st_log("info", "station_core", "liste des antennes de l'IGS mise à jour : %zu antennes, %s, SHA-256 %s", a->n,
               a->edition[0] ? a->edition : "édition non nommée", a->sha);
    }
    if (m.len || m.oom) poser_erreur(a, m.s ? m.s : "mémoire épuisée");
    ge_ds_free(&m);
    free(d);
}

static bool demarrer(st_antennes *a, const char *url, int sauts)
{
    dl *d = calloc(1, sizeof *d);
    if (!d) return false;
    d->a = a;
    d->sauts = sauts;
    snprintf(d->url, sizeof d->url, "%s", url);
    st_http_req rq = {.method = "GET", .url = d->url, .accept_any = true, .timeout_s = ST_ANT_DELAI_S,
                      .limit = ST_ATX_MAX_OCTETS};
    a->dl = d;
    if (!st_http_request(a->base, &rq, fin_dl, d)) {
        a->dl = nullptr;
        free(d);
        return false;
    }
    return true;
}

st_ant_lancer st_antennes_lancer(st_antennes *a)
{
    if (!a->r.telechargement) return ST_ANT_ETEINT;
    if (a->dl) return ST_ANT_EN_COURS;
    if (!demarrer(a, a->r.adresse, 0)) return ST_ANT_ECHEC;
    st_log("info", "station_core", "liste des antennes de l'IGS : téléchargement de %s", a->r.adresse);
    return ST_ANT_LANCE;
}

static void au_depart(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_antennes *a = arg;
    if (a->r.telechargement && !a->a_liste && !a->dl) (void)st_antennes_lancer(a);
}

st_antennes *st_antennes_new(struct event_base *base, const char *dir)
{
    st_antennes *a = calloc(1, sizeof *a);
    if (!a) return nullptr;
    a->base = base;
    a->dir = st_strdup(dir);
    if (!a->dir) {
        free(a);
        return nullptr;
    }
    ge_ds e = {0};
    if (!st_ant_reglages_lire(dir, &a->r, &e))
        st_log("warn", "station_core", "liste des antennes de l'IGS : %s ; téléchargement éteint", e.s ? e.s : "");
    ge_ds_free(&e);
    char *t;
    size_t n;
    int k = lire_fichier(dir, ST_ANT_ETAT, ST_ANT_ETAT_MAX, &t, &n);
    if (k == 0) {
        if (!st_antennes_etat_lire_texte(a, t, n))
            st_log("warn", "station_core", "liste des antennes de l'IGS : " ST_ANT_ETAT " illisible, ignoré");
        free(t);
    } else if (k < 0) {
        st_log("warn", "station_core", "liste des antennes de l'IGS : " ST_ANT_ETAT " illisible, ignoré");
    }
    if (base && a->r.telechargement && !a->a_liste) {
        a->depart = evtimer_new(base, au_depart, a);
        struct timeval tv = {2, 0};
        if (!a->depart || evtimer_add(a->depart, &tv) != 0)
            st_log("warn", "station_core", "liste des antennes de l'IGS : téléchargement au démarrage impossible");
    }
    return a;
}

void st_antennes_free(st_antennes *a)
{
    if (!a) return;
    if (a->dl) a->dl->a = nullptr;
    if (a->depart) event_free(a->depart);
    free(a->ant);
    free(a->erreur);
    free(a->dir);
    free(a);
}

sj *st_antennes_vue(const st_antennes *a)
{
    sj *o = sj_obj(), *f = nullptr;
    if (a->a_liste) {
        size_t sans = 0;
        for (size_t i = 0; i < a->n; i++) sans += !a->ant[i].g01;
        f = sj_obj();
        if (!f || !sj_set(f, "edition", a->edition[0] ? sj_str(a->edition) : sj_null()) ||
            !sj_set(f, "version_antex", sj_str(a->version)) || !sj_set(f, "sha256", sj_str(a->sha)) ||
            !sj_set(f, "octets", sj_u64(a->octets)) || !sj_set(f, "telecharge_le", sj_str(a->date)) ||
            !sj_set(f, "adresse", sj_str(a->adresse)) || !sj_set(f, "antennes", sj_u64(a->n)) ||
            !sj_set(f, "sans_g01", sj_u64(sans))) {
            sj_free(f);
            sj_free(o);
            return nullptr;
        }
    } else {
        f = sj_null();
    }
    if (o && sj_set(o, "telechargement", sj_bool(a->r.telechargement)) && sj_set(o, "adresse", sj_str(a->r.adresse)) &&
        sj_set(o, "adresse_defaut", sj_str(ST_ANT_ADRESSE_DEFAUT)) &&
        sj_set(o, "source", sj_str("IGS (International GNSS Service)")) && sj_set(o, "fichier", f) &&
        sj_set(o, "en_cours", sj_bool(a->dl != nullptr)) &&
        sj_set(o, "erreur", a->erreur ? sj_str(a->erreur) : sj_null()) &&
        sj_set(o, "essai_le", a->essai_le[0] ? sj_str(a->essai_le) : sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

sj *st_antennes_liste(const st_antennes *a)
{
    if (!a->a_liste) return nullptr;
    sj *o = sj_obj(), *l = liste_json(a->ant, a->n);
    if (o && l && sj_set(o, "antennes", l)) return o;
    sj_free(o);
    return nullptr;
}

bool st_antennes_appliquer(st_antennes *a, const sj *patch, ge_ds *err)
{
    if (!patch || patch->kind != SJ_OBJ) {
        ge_ds_cat(err, "objet JSON attendu");
        return false;
    }
    st_ant_reglages n = a->r;
    bool defaut = false;
    for (size_t i = 0; i < patch->o.n; i++) {
        const sj_member *m = &patch->o.m[i];
        if (m->kn == 14 && memcmp(m->k, "telechargement", 14) == 0) {
            if (!sj_as_bool(m->v, &n.telechargement)) {
                ge_ds_cat(err, "telechargement : vrai ou faux attendu");
                return false;
            }
        } else if (m->kn == 7 && memcmp(m->k, "adresse", 7) == 0) {
            const char *p;
            size_t pn;
            ge_ds norm = {0};
            if (!sj_as_str(m->v, &p, &pn)) {
                ge_ds_cat(err, "adresse : texte attendu");
                return false;
            }
            if (!st_ant_adresse_valide(p, pn, &norm, err)) {
                ge_ds_free(&norm);
                return false;
            }
            memcpy(n.adresse, norm.s, norm.len + 1);
            ge_ds_free(&norm);
        } else if (m->kn == 14 && memcmp(m->k, "adresse_defaut", 14) == 0) {
            if (!sj_as_bool(m->v, &defaut)) {
                ge_ds_cat(err, "adresse_defaut : vrai ou faux attendu");
                return false;
            }
        } else {
            ge_ds_cat(err, "réglage inconnu : ");
            ge_ds_catn(err, m->k, m->kn);
            return false;
        }
    }
    if (defaut) memcpy(n.adresse, ST_ANT_ADRESSE_DEFAUT, sizeof ST_ANT_ADRESSE_DEFAUT);
    if (!st_ant_reglages_ecrire(a->dir, &n)) {
        ge_ds_cat(err, ST_ANT_REGLAGES " : écriture impossible");
        return false;
    }
    ge_ds why = {0};
    ge_ds_cat(&why, n.telechargement ? "téléchargement allumé" : "téléchargement éteint");
    ge_ds_cat(&why, " ; adresse ");
    ge_ds_cat(&why, n.adresse);
    bool allume = n.telechargement && !a->r.telechargement;
    a->r = n;
    char at[48];
    date_maintenant(at, sizeof at);
    st_etats_record_event_at(a->dir, "Station", "good", "Liste des antennes de l'IGS : réglage changé",
                             why.s ? why.s : "", "changement fait depuis la page", "", st_now_ms(), at);
    ge_ds_free(&why);
    if (allume && !a->a_liste) (void)st_antennes_lancer(a);
    return true;
}
