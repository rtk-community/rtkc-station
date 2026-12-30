/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Démarrage quand station.toml est refusé (voir st_secours.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_secours.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "gnss_codec/gc_geo.h"
#include "station/st_files.h"
#include "station/st_settings.h"
#include "station/st_etats.h"
#include "station/st_toml.h"
#include "station/st_uiauth.h"
#include "station/st_valid.h"
#include "st_util.h"

#define BONNE "derniere-bonne" /* nom de cette copie pour la page */

static struct {
    st_secours_mode mode;
    const char *code; /* syntaxe, reglage, valeurs, illisible, absent */
    unsigned ligne;
    char *cle, *detail, *fichier, *date;
    sj *copies;
    char *demandee, *ouverte, *cause;
    ge_ds texte[2];
    bool locale, doute; /* doute : la position ne se lit pas, ou plus, dans le fichier refusé */
    sj *quarantaine;    /* chaînes qui ne diffusent plus (evaluer) */
} S;

void st_secours_clear(void)
{
    free(S.cle);
    free(S.detail);
    free(S.fichier);
    free(S.date);
    sj_free(S.copies);
    sj_free(S.quarantaine);
    free(S.demandee);
    free(S.ouverte);
    free(S.cause);
    ge_ds_free(&S.texte[0]);
    ge_ds_free(&S.texte[1]);
    memset(&S, 0, sizeof S);
}

static const char *nom_de(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* Chemin d'une copie : même dossier que `path`. */
static void chemin(ge_ds *d, const char *path, const char *copie)
{
    const char *n = nom_de(path);
    ge_ds_catn(d, path, (size_t)(n - path));
    if (strcmp(copie, BONNE) == 0)
        st_ds_printf(d, ".%s." BONNE, n);
    else
        ge_ds_cat(d, copie);
}

/* « .station.toml.<suffixe> », à côté de `path`. */
static void chemin_de(ge_ds *d, const char *path, const char *suffixe)
{
    const char *n = nom_de(path);
    ge_ds_catn(d, path, (size_t)(n - path));
    st_ds_printf(d, ".%s.%s", n, suffixe);
}

static bool lisible(const char *path, ge_ds *t)
{
    return st_cf_read_external(path, t) == 0 && ge_utf8_valid(t->s ? t->s : "", t->len);
}

/* ---- où est l'erreur ---------------------------------------------------------------------- */
static bool toml_ok(const char *s, size_t n)
{
    st_tv *t = st_toml_parse(s, n);
    st_tv_free(t);
    return t != nullptr;
}

/* Première ligne après le plus long début de fichier encore correct (un tableau écrit sur plusieurs lignes
 * est désigné par sa première ligne). */
static unsigned ligne_syntaxe(const char *s, size_t n)
{
    unsigned bonne = 0, k = 0;
    size_t debut = 0;
    while (debut < n) {
        const char *f = memchr(s + debut, '\n', n - debut);
        size_t fin = f ? (size_t)(f - s) + 1 : n;
        k++;
        if (toml_ok(s, fin)) bonne = k;
        debut = fin;
    }
    return bonne + 1;
}

/* Ligne « clé = … » sans laquelle le fichier est accepté : réglage inconnu, ou valeur d'un autre genre.
 * Seul le nom du réglage est rendu, jamais sa valeur. */
static unsigned ligne_reglage(const char *s, size_t n, char **cle)
{
    char *t = malloc(n + 1);
    if (!t) return 0;
    unsigned k = 0, trouve = 0;
    size_t debut = 0;
    while (debut < n && !trouve) {
        const char *f = memchr(s + debut, '\n', n - debut);
        size_t fin = f ? (size_t)(f - s) : n, a = debut;
        k++;
        while (a < fin && (s[a] == ' ' || s[a] == '\t')) a++;
        size_t b = a;
        while (b < fin && ((s[b] >= 'a' && s[b] <= 'z') || (s[b] >= 'A' && s[b] <= 'Z') || (s[b] >= '0' && s[b] <= '9') ||
                           s[b] == '_' || s[b] == '-'))
            b++;
        if (b > a && b - a <= 64) {
            memcpy(t, s, n);
            memset(t + debut, ' ', fin - debut);
            st_config c;
            if (st_config_parse(t, n, &c)) {
                st_config_free(&c);
                trouve = k;
                *cle = st_strndup(s + a, b - a);
            }
        }
        debut = fin + 1;
    }
    free(t);
    return trouve;
}

static void expliquer(const char *path, const ge_ds *t, bool lu, const char *raison)
{
    struct stat st;
    S.fichier = st_strdup(nom_de(path));
    const char *s = t->s ? t->s : "";
    /* recherche bornée : un très gros fichier garde la raison générale */
    bool court = t->len <= 262144;
    st_config c;
    if (!lu) {
        S.code = lstat(path, &st) != 0 && errno == ENOENT ? "absent" : "illisible";
    } else if (!toml_ok(s, t->len)) {
        S.code = "syntaxe";
        if (court) S.ligne = ligne_syntaxe(s, t->len);
    } else if (!st_config_parse(s, t->len, &c)) {
        S.code = "reglage";
        if (court) S.ligne = ligne_reglage(s, t->len, &S.cle);
    } else {
        st_config_free(&c);
        S.code = "valeurs";
        S.detail = st_strdup(raison);
    }
}

/* Phrase du journal et des alertes. */
static void phrase(ge_ds *d)
{
    st_ds_printf(d, "%s ", S.fichier ? S.fichier : "station.toml");
    if (!strcmp(S.code, "absent"))
        ge_ds_cat(d, "est absent");
    else if (!strcmp(S.code, "illisible"))
        ge_ds_cat(d, "est illisible (droits, lien ou carte abîmée)");
    else
        ge_ds_cat(d, "est refusé");
    if (S.ligne) st_ds_printf(d, " (ligne %u)", S.ligne);
    if (!strcmp(S.code, "syntaxe")) ge_ds_cat(d, " : écriture incorrecte");
    if (!strcmp(S.code, "reglage")) st_ds_printf(d, " : réglage inconnu ou valeur inattendue%s%s", S.cle ? ", " : "", S.cle ? S.cle : "");
    if (S.detail) st_ds_printf(d, " : %s", S.detail);
}

/* ---- copies valables ---------------------------------------------------------------------- */
static bool charger_copie(const char *path, const char *base, st_mode m, const char *copie, st_config *c)
{
    ge_ds p = {0}, e = {0};
    chemin(&p, path, copie);
    bool ok = !p.oom && st_mode_load(p.s, base, m, c, &e) == ST_VALID_OK;
    ge_ds_free(&p);
    ge_ds_free(&e);
    return ok;
}

static char *date_de(const char *path, const char *copie)
{
    ge_ds p = {0}, d = {0};
    struct stat st;
    chemin(&p, path, copie);
    if (!p.oom && stat(p.s, &st) == 0) st_rfc3339(&d, (int64_t)st.st_mtim.tv_sec, 0);
    ge_ds_free(&p);
    return st_ds_take(&d);
}

static void inscrire(sj *l, const char *path, const char *base, st_mode m, const char *copie)
{
    st_config c;
    if (!charger_copie(path, base, m, copie, &c)) return;
    char *date = date_de(path, copie);
    sj *o = sj_obj();
    if (!(o && date && sj_set(o, "name", sj_str(copie)) && sj_set(o, "date_utc", sj_str(date)) &&
          sj_set(o, "pipelines", sj_u64(c.n_pipelines)) && sj_push(l, o)))
        sj_free(o);
    free(date);
    st_config_free(&c);
}

/* La dernière bonne, puis les dix copies valables les plus récentes. */
static void inventaire(const char *path, const char *base, st_mode m)
{
    S.copies = sj_arr();
    if (!S.copies) return;
    inscrire(S.copies, path, base, m, BONNE);
    sj *l = st_settings_copies(path);
    for (size_t i = 0; i < sj_len(l) && sj_len(S.copies) < 11; i++) {
        const char *n;
        size_t k;
        if (sj_as_str(sj_get(sj_at(l, i), "name"), &n, &k)) inscrire(S.copies, path, base, m, n);
    }
    sj_free(l);
}

/* ---- page seule --------------------------------------------------------------------------- */
/* Lignes de la table `[nom]` du texte. Faux si le titre qui la ferme est abîmé : il a pu être un réglage. */
static bool table_texte(const ge_ds *t, const char *nom, ge_ds *d)
{
    const char *l = t->s ? t->s : "", *fin = l + t->len;
    const size_t k = strlen(nom);
    bool dedans = false, entiere = true;
    while (l < fin) {
        const char *f = memchr(l, '\n', (size_t)(fin - l));
        const char *e = f ? f + 1 : fin, *a = l;
        while (a < e && (*a == ' ' || *a == '\t')) a++;
        if (a < e && *a == '[') {
            if (dedans) entiere &= toml_ok(a, (size_t)(e - a));
            dedans = (size_t)(e - a) >= k && !strncmp(a, nom, k);
        }
        if (dedans) ge_ds_catn(d, l, (size_t)(e - l));
        l = e;
    }
    return entiere && d->len && !d->oom;
}

/* Table [api] du fichier refusé : vrai si elle se lit et donne elle-même l'adresse de la page. Perdue, abîmée ou sans
 * adresse, elle ne dit pas à qui la page peut s'ouvrir. */
static bool table_api(const ge_ds *t, st_config *out)
{
    ge_ds d = {0};
    bool ok = false;
    if (table_texte(t, "[api]", &d)) {
        st_tv *v = st_toml_parse(d.s, d.len);
        const st_tv *a = v ? st_tv_get(v, "api") : nullptr;
        ok = a && st_tv_get(a, "listen") && st_config_parse(d.s, d.len, out);
        st_tv_free(v);
        if (ok && !st_rust_socket_addr_ok(out->listen, strlen(out->listen))) {
            st_config_free(out);
            ok = false;
        }
    }
    ge_ds_free(&d);
    return ok;
}

/* Page seule : les alertes gardent leurs canaux quand la table [notify] du fichier refusé se lit et se valide seule. */
static void table_notify(const ge_ds *t, st_config *out)
{
    ge_ds d = {0}, e = {0};
    st_config c;
    if (table_texte(t, "[notify]", &d) && st_config_parse(d.s, d.len, &c)) {
        if (c.has_notify && st_notify_validate(&c.notify, &e)) {
            const st_notify_config v = out->notify;
            const bool avait = out->has_notify;
            out->notify = c.notify;
            out->has_notify = true;
            c.notify = v;
            c.has_notify = avait;
        }
        st_config_free(&c);
    }
    ge_ds_free(&d);
    ge_ds_free(&e);
}

/* Un mot de passe est réglé mais son fichier a disparu, ou ce fichier existe et le réglage a disparu. */
static bool secret_perdu(const char *path, const st_config *c)
{
    ge_ds p = {0};
    struct stat st;
    const bool regle = c->api_user || c->api_password_file;
    const char *f = c->api_password_file ? c->api_password_file : ST_UI_SECRET_FILE;
    if (f[0] != '/') ge_ds_catn(&p, path, (size_t)(nom_de(path) - path));
    ge_ds_cat(&p, f);
    bool perdu = p.oom || (lstat(p.s, &st) == 0) != regle;
    ge_ds_free(&p);
    return perdu;
}

/* Une copie peut dater d'avant un réglage plus strict : elle ne dit pas à qui la page peut s'ouvrir. */
static bool page_seule(const char *path, const ge_ds *t, bool lu, st_config *out)
{
    static const char LOCAL[] = "[api]\nlisten = \"127.0.0.1:8080\"\n";
    if (lu && table_api(t, out)) {
        if (!secret_perdu(path, out)) return true;
        st_config_free(out);
    }
    S.locale = true;
    return st_config_parse(LOCAL, sizeof LOCAL - 1, out);
}

/* À qui la page s'ouvre : 0 la machine, 1 une adresse, 2 toutes. */
static int portee(const char *listen)
{
    if (!strncmp(listen, "127.", 4) || !strncmp(listen, "[::1]:", 6)) return 0;
    return !strncmp(listen, "0.0.0.0:", 8) || !strncmp(listen, "[::]:", 5) ? 2 : 1;
}

/* Dernière bonne : l'accès à la page suit le fichier refusé quand il est plus strict. */
static void acces_strict(const ge_ds *t, st_config *out)
{
    st_config a;
    if (!table_api(t, &a)) return;
    if ((a.api_user && !out->api_user) || portee(a.listen) < portee(out->listen)) {
        st_config v = *out;
        out->listen = a.listen;
        out->api_user = a.api_user;
        out->api_password_file = a.api_password_file;
        a.listen = v.listen;
        a.api_user = v.api_user;
        a.api_password_file = v.api_password_file;
    }
    out->admin_without_code &= a.admin_without_code;
    out->local_without_code &= a.local_without_code;
    st_config_free(&a);
}

/* ---- position et quarantaine -------------------------------------------------------------- */
/* Une antenne ailleurs que ce qui est diffusé fausse toutes les corrections : la chaîne se tait. Sous un centimètre,
 * c'est une autre façon d'écrire la même position (arrondi, ECEF ou géographique) ou un calcul affiné. */
#define ECART_M 0.01
#define QUARANTAINE "quarantaine"

typedef struct {
    bool vue, douteux; /* chaîne trouvée ; un de ces réglages est écrit mais ne se lit pas */
    bool pos, haut, pco;
    double ecef[3], h, p[3];
    char ant[64]; /* espaces réduits ; vide : aucune */
} lieu;

typedef enum { MEME, DOUTE, AUTRE } ecart;

static void lieu_lire(lieu *l, const st_station_rewrite *s)
{
    if (s->has_ecef || (s->has_llh && !l->pos)) l->pos = st_station_position_ecef(s, l->ecef);
    if (s->has_antenna_height) l->haut = true, l->h = s->antenna_height_m;
    if (s->has_pco) l->pco = true, memcpy(l->p, s->antenna_pco_l1_neu_mm, sizeof l->p);
    size_t n = 0;
    for (const char *a = s->antenna ? s->antenna : ""; *a && n + 1 < sizeof l->ant; a++)
        if (*a != ' ' || (n && l->ant[n - 1] != ' ')) l->ant[n++] = *a;
    if (n && l->ant[n - 1] == ' ') n--;
    if (n) l->ant[n] = 0;
}

static double distance(const lieu *a, const lieu *b)
{
    return gc_ecef_distance((gc_ecef){a->ecef[0], a->ecef[1], a->ecef[2]}, (gc_ecef){b->ecef[0], b->ecef[1], b->ecef[2]});
}

/* `a` : ce qui est diffusé ; `b` : ce que dit le fichier refusé. */
static ecart comparer(const lieu *a, const lieu *b)
{
    bool doute = b->douteux || a->pos != b->pos || (a->haut && !b->haut && fabs(a->h) > ECART_M) || (!a->ant[0]) != (!b->ant[0]) ||
                 a->pco != b->pco;
    /* écrit pour qu'une valeur qui n'est pas un nombre compte comme différente */
    if (a->pos && b->pos && !(distance(a, b) <= ECART_M)) return AUTRE;
    if (b->haut && !(fabs(b->h - (a->haut ? a->h : 0)) <= ECART_M)) return AUTRE;
    if (a->ant[0] && b->ant[0] && strcmp(a->ant, b->ant) != 0) return AUTRE;
    for (int k = 0; a->pco && b->pco && k < 3; k++)
        if (!(fabs(a->p[k] - b->p[k]) <= ECART_M * 1000)) return AUTRE;
    return doute ? DOUTE : MEME;
}

/* Réglage de position `cle = valeur` lu seul. */
static void lieu_cle(lieu *l, const char *s, size_t n)
{
    ge_ds d = {0};
    st_config c;
    ge_ds_cat(&d, "[[pipeline]]\nid = \"a\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:1\"\n[pipeline.station]\n");
    ge_ds_catn(&d, s, n);
    ge_ds_cat(&d, "\n");
    if (!d.oom && st_config_parse(d.s, d.len, &c)) {
        lieu_lire(l, &c.pipelines[0].station);
        st_config_free(&c);
    } else {
        l->douteux = true;
    }
    ge_ds_free(&d);
}

static bool debute(const char *a, const char *e, const char *mot)
{
    const size_t n = strlen(mot);
    return (size_t)(e - a) >= n && !strncmp(a, mot, n);
}

/* Position de la chaîne `id` dans un texte que le TOML refuse : ligne par ligne, chaque réglage à part. Un titre abîmé ou
 * inconnu ferme la chaîne : la suite est peut-être à une autre. */
static void lieu_texte(const ge_ds *t, const char *id, lieu *l)
{
    static const char *const CLES[] = {"ecef", "llh", "antenna", "antenna_height_m", "antenna_pco_l1_neu_mm"};
    enum { DEHORS, CHAINE, STATION, AUTRE_TABLE } table = DEHORS;
    bool ici = false;
    const char *a = t->s ? t->s : "", *fin = a + t->len;
    while (a < fin) {
        if (*a == ' ' || *a == '\t') {
            a++;
            continue;
        }
        const char *f = memchr(a, '\n', (size_t)(fin - a)), *e = f ? f : fin, *k = a;
        if (a < e && *a == '[') {
            const bool vrai = toml_ok(a, (size_t)(e - a));
            if (vrai && debute(a, e, "[[pipeline]]"))
                table = CHAINE, ici = false;
            else if (vrai && table != DEHORS && debute(a, e, "[pipeline.station]"))
                table = STATION;
            else if (vrai && table != DEHORS && (debute(a, e, "[pipeline.") || debute(a, e, "[[pipeline.")))
                table = AUTRE_TABLE;
            else
                table = DEHORS, ici = false;
        }
        while (k < e && ((*k >= 'a' && *k <= 'z') || (*k >= '0' && *k <= '9') || *k == '_')) k++;
        const size_t n = (size_t)(k - a);
        if (table == CHAINE && n == 2 && !strncmp(a, "id", 2)) {
            st_tv *v = st_toml_parse(a, (size_t)(e - a));
            const st_tv *x = v ? st_tv_get(v, "id") : nullptr;
            ici = x && x->kind == ST_TV_STR && x->sn == strlen(id) && !memcmp(x->s, id, x->sn);
            l->vue |= ici;
            st_tv_free(v);
        }
        for (size_t i = 0; table == STATION && ici && i < sizeof CLES / sizeof *CLES; i++) {
            if (strlen(CLES[i]) != n || strncmp(CLES[i], a, n) != 0) continue;
            /* un tableau peut tenir sur plusieurs lignes, jusqu'au titre suivant */
            while (e < fin && !toml_ok(a, (size_t)(e - a))) {
                const char *s = e + 1;
                while (s < fin && (*s == ' ' || *s == '\t')) s++;
                const char *g = memchr(e + 1, '\n', (size_t)(fin - e - 1));
                if ((s < fin && *s == '[') || memchr(e + 1, '=', (size_t)((g ? g : fin) - e - 1))) break;
                e = g ? g : fin;
            }
            lieu_cle(l, a, (size_t)(e - a));
        }
        a = e < fin ? e + 1 : fin;
    }
}

static void lieu_chaine(const ge_ds *t, bool lu, const char *id, lieu *l)
{
    st_config c;
    if (!lu) return;
    if (!st_config_parse(t->s ? t->s : "", t->len, &c)) {
        lieu_texte(t, id, l);
        return;
    }
    for (size_t k = 0; k < c.n_pipelines && !l->vue; k++) {
        if (strcmp(c.pipelines[k].id, id) != 0) continue;
        l->vue = true;
        if (c.pipelines[k].has_station) lieu_lire(l, &c.pipelines[k].station);
    }
    st_config_free(&c);
}

static sj *lieu_json(const lieu *l)
{
    sj *o = sj_obj(), *e = l->pos ? sj_arr() : sj_null(), *g = l->pos ? sj_arr() : sj_null();
    bool ok = o && e && g;
    if (ok && l->pos) {
        const gc_llh p = gc_ecef_to_llh((gc_ecef){l->ecef[0], l->ecef[1], l->ecef[2]});
        const double v[3] = {p.lat, p.lon, p.h};
        for (int k = 0; ok && k < 3; k++) ok = sj_push(e, sj_f64(l->ecef[k])) && sj_push(g, sj_f64(v[k]));
    }
    ok = ok && sj_set(o, "ecef", e);
    if (ok) e = nullptr;
    ok = ok && sj_set(o, "llh", g);
    if (ok) g = nullptr;
    ok = ok && sj_set(o, "antenna_height_m", l->haut ? sj_f64(l->h) : sj_null()) && sj_set(o, "antenna", l->ant[0] ? sj_str(l->ant) : sj_null());
    if (ok) return o;
    sj_free(o);
    sj_free(e);
    sj_free(g);
    return nullptr;
}

static void lieu_relire(const sj *o, lieu *l)
{
    const char *s;
    size_t n;
    const sj *e = sj_get(o, "ecef");
    l->pos = sj_len(e) == 3;
    for (size_t k = 0; l->pos && k < 3; k++) l->pos = sj_as_f64(sj_at(e, k), &l->ecef[k]);
    l->haut = sj_as_f64(sj_get(o, "antenna_height_m"), &l->h);
    if (sj_as_str(sj_get(o, "antenna"), &s, &n) && n < sizeof l->ant) {
        memcpy(l->ant, s, n);
        l->ant[n] = 0;
    }
}

/* Marque gardée à côté de station.toml : une quarantaine tient après un redémarrage, même si le fichier change encore. */
static sj *marque_lire(const char *path)
{
    ge_ds p = {0}, t = {0};
    chemin_de(&p, path, QUARANTAINE);
    sj *o = !p.oom && lisible(p.s, &t) ? sj_parse(t.s, t.len) : nullptr;
    ge_ds_free(&p);
    ge_ds_free(&t);
    if (o && o->kind != SJ_ARR) {
        sj_free(o);
        o = nullptr;
    }
    return o ? o : sj_arr();
}

static bool marque_ecrire(const char *path, const sj *m)
{
    ge_ds p = {0}, t = {0}, deja = {0};
    chemin_de(&p, path, QUARANTAINE);
    int r = 0;
    if (!sj_len(m)) {
        if (p.oom || (unlink(p.s) != 0 && errno != ENOENT)) r = p.oom ? -ENOMEM : -errno;
    } else {
        sj_write(&t, m);
        if (p.oom || t.oom)
            r = -ENOMEM;
        else if (!(st_cf_read_external(p.s, &deja) == 0 && deja.len == t.len && !memcmp(deja.s, t.s, t.len)))
            r = st_cf_publish(p.s, t.s, t.len, true);
    }
    if (r) fprintf(stderr, "WARN état de quarantaine non gardé : %s\n", strerror(-r));
    ge_ds_free(&p);
    ge_ds_free(&t);
    ge_ds_free(&deja);
    return !r;
}

static const sj *trouver(const sj *l, const char *id)
{
    const char *s;
    size_t n;
    for (size_t k = 0; k < sj_len(l); k++)
        if (sj_as_str(sj_get(sj_at(l, k), "pipeline"), &s, &n) && n == strlen(id) && !memcmp(s, id, n)) return sj_at(l, k);
    return nullptr;
}

static bool confirmee(const sj *m)
{
    bool oui;
    return sj_as_bool(sj_get(m, "confirmed"), &oui) && oui;
}

/* Chaînes de `c` à taire d'après le fichier refusé et la marque. *liste : celles-là, pour la page ; *neuve : la marque à
 * garder ; *doute : une position ne se lit pas dans le fichier refusé. Mémoire épuisée : faux. */
static bool evaluer(const char *path, const ge_ds *t, bool lu, const st_config *c, sj **liste, sj **neuve, bool *doute)
{
    sj *m = marque_lire(path);
    *liste = sj_arr();
    *neuve = sj_arr();
    *doute = false;
    bool ok = m && *liste && *neuve;
    for (size_t k = 0; ok && k < c->n_pipelines; k++) {
        const st_pipeline *p = &c->pipelines[k];
        if (!p->enabled) continue;
        lieu ancien = {0}, nouveau = {0}, garde = {0};
        if (p->has_station) lieu_lire(&ancien, &p->station);
        lieu_chaine(t, lu, p->id, &nouveau);
        const sj *x = trouver(m, p->id);
        if (x) lieu_relire(sj_get(x, "new"), &garde);
        const ecart r = comparer(&ancien, &nouveau);
        bool taire = r == AUTRE && !(x && confirmee(x) && comparer(&garde, &nouveau) != AUTRE);
        const lieu *autre = &nouveau;
        if (!taire && x) {
            taire = !confirmee(x); /* reste en quarantaine quoi que dise maintenant un fichier toujours refusé */
            autre = &garde;
        }
        if (!taire && r == DOUTE) *doute = true;
        if (!taire && !x) continue;
        for (int page = 0; ok && page < 2; page++) {
            if (page && !taire) break;
            sj *o = sj_obj();
            ok = o && sj_set(o, "pipeline", sj_str(p->id)) && sj_set(o, "new", lieu_json(autre));
            if (ok && !page) ok = sj_set(o, "confirmed", sj_bool(!taire)) && sj_push(*neuve, o);
            if (ok && page)
                ok = sj_set(o, "old", lieu_json(&ancien)) &&
                     sj_set(o, "distance_m", ancien.pos && autre->pos ? sj_f64(distance(&ancien, autre)) : sj_null()) && sj_push(*liste, o);
            if (!ok) sj_free(o);
        }
    }
    sj_free(m);
    if (ok) return true;
    sj_free(*liste);
    sj_free(*neuve);
    *liste = *neuve = nullptr;
    return false;
}

/* Rien ne sort de la chaîne, vers un caster, une sortie locale ou une autre chaîne. Ses enregistrements continuent. */
static void taire(st_config *c, const sj *liste)
{
    for (size_t k = 0; k < c->n_pipelines; k++) {
        st_pipeline *p = &c->pipelines[k];
        if (!trouver(liste, p->id)) continue;
        p->quarantaine = true;
        for (size_t j = 0; j < p->n_outputs; j++)
            if (p->outputs[j].kind != ST_OUT_FILE && p->outputs[j].kind != ST_OUT_RINEX) p->outputs[j].enabled = false;
    }
}

/* ---- démarrage ---------------------------------------------------------------------------- */
bool st_secours_charger(const char *path, const char *base, st_mode m, st_config *out, st_secours_mode *mode, ge_ds *err)
{
    st_secours_clear();
    /* Une carte dont l'heure repart en arrière ne fait pas refuser une configuration déjà acceptée. */
    ge_ds b = {0};
    struct stat st;
    chemin(&b, path, BONNE);
    if (!b.oom && stat(b.s, &st) == 0) st_config_valid_since((int64_t)st.st_mtim.tv_sec);
    ge_ds_free(&b);
    *mode = ST_SECOURS_NON;
    if (st_mode_load(path, base, m, out, err) == ST_VALID_OK) {
        sj *vide = sj_arr();
        if (vide) (void)marque_ecrire(path, vide); /* fichier corrigé : plus de quarantaine */
        sj_free(vide);
        return true;
    }
    ge_ds t = {0};
    bool lu = lisible(path, &t);
    expliquer(path, &t, lu, err->s ? err->s : "");
    inventaire(path, base, m);
    bool ok = true;
    if (charger_copie(path, base, m, BONNE, out)) {
        *mode = ST_SECOURS_BONNE;
        S.date = date_de(path, BONNE);
        if (lu) acces_strict(&t, out);
        sj *marque = nullptr;
        ok = evaluer(path, &t, lu, out, &S.quarantaine, &marque, &S.doute);
        if (ok) {
            (void)marque_ecrire(path, marque);
            taire(out, S.quarantaine);
        } else {
            st_config_free(out);
        }
        sj_free(marque);
    } else {
        *mode = ST_SECOURS_REPARATION;
        ok = page_seule(path, &t, lu, out);
        if (ok && lu) table_notify(&t, out);
    }
    S.mode = *mode;
    ge_ds_free(&t);
    err->len = 0;
    phrase(err);
    return ok && !err->oom;
}

bool st_secours_locale(void) { return S.locale; }

void st_secours_retenir(const char *path)
{
    ge_ds t = {0}, p = {0}, deja = {0};
    chemin(&p, path, BONNE);
    int r = p.oom ? -ENOMEM : st_cf_read_external(path, &t);
    /* Le fichier peut avoir changé depuis le démarrage : seule une configuration acceptée est gardée. */
    st_config c;
    ge_ds e = {0};
    if (!r && !st_config_parse(t.s ? t.s : "", t.len, &c)) goto fin;
    if (!r) {
        st_valid v = st_config_validate_mode(&c, ST_MODE_PRO, &e);
        st_config_free(&c);
        if (v != ST_VALID_OK) goto fin;
    }
    if (!r && !(st_cf_read_external(p.s, &deja) == 0 && deja.len == t.len && (!t.len || !memcmp(deja.s, t.s, t.len))))
        r = st_cf_publish(p.s, t.s ? t.s : "", t.len, true);
    if (r)
        fprintf(stderr, "WARN dernière configuration bonne non gardée : %s\n", strerror(-r));
fin:
    ge_ds_free(&e);
    ge_ds_free(&t);
    ge_ds_free(&p);
    ge_ds_free(&deja);
}

bool st_secours_existe(const char *path)
{
    ge_ds p = {0};
    struct stat st;
    chemin(&p, path, BONNE);
    bool oui = !p.oom && lstat(p.s, &st) == 0 && S_ISREG(st.st_mode);
    ge_ds_free(&p);
    if (oui) return true;
    sj *l = st_settings_copies(path);
    oui = sj_len(l) > 0;
    sj_free(l);
    return oui;
}

bool st_secours_repare(const char *path, const char *base, st_mode m)
{
    st_config c;
    ge_ds e = {0};
    bool ok = S.mode != ST_SECOURS_NON && st_mode_load(path, base, m, &c, &e) == ST_VALID_OK;
    if (ok) st_config_free(&c);
    ge_ds_free(&e);
    return ok;
}

bool st_secours_position_change(const char *path)
{
    if (S.mode != ST_SECOURS_BONNE) return false;
    ge_ds t = {0}, p = {0}, b = {0};
    sj *l = nullptr, *marque = nullptr;
    st_config c;
    bool doute, change = false;
    chemin(&p, path, BONNE);
    const bool lu = lisible(path, &t);
    if (!p.oom && lisible(p.s, &b) && st_config_parse(b.s, b.len, &c)) {
        if (evaluer(path, &t, lu, &c, &l, &marque, &doute))
            for (size_t k = 0; k < c.n_pipelines; k++) change |= trouver(l, c.pipelines[k].id) && !trouver(S.quarantaine, c.pipelines[k].id);
        st_config_free(&c);
    }
    sj_free(l);
    sj_free(marque);
    ge_ds_free(&t);
    ge_ds_free(&p);
    ge_ds_free(&b);
    return change;
}

bool st_secours_confirmer(const char *path, const char *id, ge_ds *err)
{
    if (!trouver(S.quarantaine, id)) {
        ge_ds_cat(err, "cette chaîne n'est pas en quarantaine");
        return false;
    }
    sj *m = marque_lire(path), *n = sj_arr();
    bool ok = m && n, vue = false;
    for (size_t k = 0; ok && k < sj_len(m); k++) {
        sj *o = sj_clone(sj_at(m, k));
        const bool elle = sj_at(m, k) == trouver(m, id);
        ok = o && (!elle || sj_set(o, "confirmed", sj_bool(true))) && sj_push(n, o);
        if (!ok) sj_free(o);
        vue |= elle;
    }
    ok = ok && vue && marque_ecrire(path, n);
    if (!ok) ge_ds_cat(err, "la confirmation n'a pas pu être gardée");
    sj_free(m);
    sj_free(n);
    return ok;
}

bool st_secours_remettre(const char *path, const char *base, st_mode m, const char *copie, ge_ds *err)
{
    ge_ds p = {0}, t = {0}, vieux = {0};
    st_config c;
    bool ok = false;
    if (S.mode == ST_SECOURS_NON) {
        ge_ds_cat(err, "la configuration en place est acceptée : rien à remettre");
        return false;
    }
    if (strcmp(copie, BONNE) != 0 && !st_copy_name_ok(nom_de(path), copie)) {
        ge_ds_cat(err, "nom de copie invalide");
        return false;
    }
    chemin(&p, path, copie);
    if (p.oom || !lisible(p.s, &t) || !charger_copie(path, base, m, copie, &c)) {
        ge_ds_cat(err, "cette copie n'est pas lisible ou n'est plus acceptée");
        goto fin;
    }
    st_config_free(&c);
    /* Le fichier refusé garde un second nom avant d'être remplacé d'un coup. */
    char quand[32];
    time_t now = time(nullptr);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(quand, sizeof quand, "%Y%m%dT%H%M%SZ", &tm);
    st_ds_printf(&vieux, "%s.refusee-%s-%u", path, quand, (unsigned)getpid());
    int r = vieux.oom ? -ENOMEM : linkat(AT_FDCWD, path, AT_FDCWD, vieux.s, 0) == 0 || errno == ENOENT ? 0 : -errno;
    /* Fichier d'un autre compte, ou carte sans liens : il change de nom. Un arrêt avant la suite laisse un
     * fichier absent, cas prévu au démarrage. */
    bool deplace = r && r != -ENOMEM && r != -EEXIST && renameat(AT_FDCWD, path, AT_FDCWD, vieux.s) == 0;
    if (deplace) r = 0;
    if (!r) r = st_cf_publish(path, t.s ? t.s : "", t.len, true);
    if (r && deplace) (void)renameat(AT_FDCWD, vieux.s, AT_FDCWD, path);
    if (r) st_ds_printf(err, "écriture impossible : %s", strerror(-r));
    ok = r == 0;
fin:
    ge_ds_free(&p);
    ge_ds_free(&t);
    ge_ds_free(&vieux);
    return ok;
}

void st_secours_page(const char *demandee, const char *ouverte, const char *cause)
{
    free(S.demandee);
    free(S.ouverte);
    free(S.cause);
    S.demandee = demandee ? st_strdup(demandee) : nullptr;
    S.ouverte = ouverte ? st_strdup(ouverte) : nullptr;
    S.cause = cause ? st_strdup(cause) : nullptr;
}

/* ---- ce que la Station en dit ------------------------------------------------------------- */
static sj *texte(const char *s) { return s ? sj_str(s) : sj_null(); }

/* Chaînes en quarantaine ; les positions sont pour un visiteur autorisé. */
static sj *quarantaine_json(bool detail)
{
    if (detail && S.quarantaine) return sj_clone(S.quarantaine);
    sj *l = sj_arr();
    for (size_t k = 0; l && k < sj_len(S.quarantaine); k++) {
        sj *o = sj_obj();
        if (o && sj_set(o, "pipeline", sj_clone(sj_get(sj_at(S.quarantaine, k), "pipeline"))) && sj_push(l, o)) continue;
        sj_free(o);
        sj_free(l);
        return nullptr;
    }
    return l;
}

sj *st_secours_json(bool detail)
{
    if (S.mode == ST_SECOURS_NON && !S.demandee) return nullptr;
    sj *o = sj_obj();
    bool ok = o != nullptr;
    if (S.mode != ST_SECOURS_NON) {
        sj *c = sj_obj();
        ok = c && sj_set(c, "mode", sj_str(S.mode == ST_SECOURS_BONNE ? "derniere_bonne" : "reparation")) &&
             sj_set(c, "reason", sj_str(S.code)) && sj_set(c, "file", texte(S.fichier)) &&
             sj_set(c, "position_unread", sj_bool(S.doute)) &&
             sj_set(c, "quarantine", quarantaine_json(detail)) &&
             sj_set(c, "line", S.ligne ? sj_u64(S.ligne) : sj_null()) && sj_set(c, "date_utc", texte(S.date)) &&
             sj_set(c, "key", texte(detail ? S.cle : nullptr)) && sj_set(c, "detail", texte(detail ? S.detail : nullptr)) &&
             sj_set(c, "copies", detail && S.copies ? sj_clone(S.copies) : sj_arr());
        if (!ok || !sj_set(o, "config", c)) {
            if (!ok) sj_free(c);
            ok = false;
        }
    }
    if (ok && S.demandee) {
        sj *p = sj_obj();
        ok = p && sj_set(p, "asked", sj_str(S.demandee)) && sj_set(p, "open", texte(S.ouverte)) &&
             sj_set(p, "cause", texte(S.cause));
        if (!ok || !sj_set(o, "page", p)) {
            if (!ok) sj_free(p);
            ok = false;
        }
    }
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

size_t st_secours_conditions(st_secours_cond out[2])
{
    size_t n = 0;
    ge_ds_free(&S.texte[0]);
    ge_ds_free(&S.texte[1]);
    if (S.mode != ST_SECOURS_NON) {
        ge_ds *d = &S.texte[0];
        phrase(d);
        ge_ds_cat(d, S.mode == ST_SECOURS_BONNE ? " ; la Station tourne avec sa dernière configuration bonne"
                                                : " ; rien n'est diffusé, la page permet de remettre une copie");
        for (size_t k = 0; k < sj_len(S.quarantaine); k++) {
            const sj *o = sj_at(S.quarantaine, k);
            const char *id;
            size_t ni;
            double m;
            if (!sj_as_str(sj_get(o, "pipeline"), &id, &ni)) continue;
            st_ds_printf(d, ". Chaîne %.*s en quarantaine, aucune correction ne sort : le fichier refusé donne une autre ", (int)ni, id);
            if (sj_as_f64(sj_get(o, "distance_m"), &m) && m > ECART_M)
                st_ds_printf(d, "position, à %.2f m", m);
            else
                ge_ds_cat(d, "antenne ou une autre hauteur");
        }
        if (S.doute)
            ge_ds_cat(d, ". Attention : la position de l'antenne ne se lit pas dans le fichier refusé ; celle de cette ancienne "
                         "configuration est diffusée");
        const bool grave = S.mode != ST_SECOURS_BONNE || S.doute || sj_len(S.quarantaine);
        if (!d->oom) out[n++] = (st_secours_cond){"config", grave ? "critical" : "warning", d->s};
    }
    if (S.demandee) {
        ge_ds *d = &S.texte[1];
        const char *c = S.cause ? S.cause : "";
        st_ds_printf(d, "la page ne peut pas s'ouvrir sur %s (%s)", S.demandee,
                     !strcmp(c, "port_pris")        ? "un autre programme utilise déjà ce port"
                     : !strcmp(c, "adresse_absente") ? "cette adresse n'existe pas sur la machine"
                                                     : "raison dans le journal de la Station");
        if (S.ouverte) st_ds_printf(d, " ; elle est ouverte sur %s", S.ouverte);
        ge_ds_cat(d, " ; la diffusion continue");
        if (!d->oom) out[n++] = (st_secours_cond){"page", "warning", d->s};
    }
    return n;
}
