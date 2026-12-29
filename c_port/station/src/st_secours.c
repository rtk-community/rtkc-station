/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Démarrage quand station.toml est refusé (voir st_secours.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_secours.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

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
    bool locale, position; /* position : le fichier refusé en donne une autre, ou elle ne s'y lit pas */
} S;

void st_secours_clear(void)
{
    free(S.cle);
    free(S.detail);
    free(S.fichier);
    free(S.date);
    sj_free(S.copies);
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

/* ---- position ----------------------------------------------------------------------------- */
/* Position et antenne écrites dans le texte, dans l'ordre, sans espaces ni commentaires ; les nombres sous une seule
 * forme. Lues sans l'aide du TOML : le fichier est refusé. */
static bool mot(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == '+';
}

static void positions(const ge_ds *t, ge_ds *d)
{
    static const char *const CLES[] = {"ecef", "llh", "antenna", "antenna_height_m", "antenna_pco_l1_neu_mm"};
    const char *l = t->s ? t->s : "", *fin = l + t->len;
    while (l < fin) {
        while (l < fin && (*l == ' ' || *l == '\t')) l++;
        const char *a = l;
        while (l < fin && mot(*l)) l++;
        bool voulue = false;
        for (size_t i = 0; i < sizeof CLES / sizeof *CLES; i++)
            voulue |= strlen(CLES[i]) == (size_t)(l - a) && !strncmp(CLES[i], a, (size_t)(l - a));
        if (voulue) ge_ds_catn(d, a, (size_t)(l - a));
        /* valeur : jusqu'au bout de la ligne, ou du crochet ouvert */
        for (int ouverts = 0; l < fin && (*l != '\n' || (voulue && ouverts > 0));) {
            if (*l == '#') {
                while (l < fin && *l != '\n') l++;
                continue;
            }
            if (voulue && mot(*l)) {
                char b[64], *q;
                const char *m = l;
                while (l < fin && mot(*l)) l++;
                const size_t n = (size_t)(l - m);
                if (n < sizeof b) {
                    memcpy(b, m, n);
                    b[n] = 0;
                    const double x = strtod(b, &q);
                    if (!*q)
                        st_ds_printf(d, " %.6f", x);
                    else
                        st_ds_printf(d, " %s", b);
                    continue;
                }
                ge_ds_catn(d, m, n);
                continue;
            }
            ouverts += (*l == '[') - (*l == ']');
            l++;
        }
        if (voulue) ge_ds_cat(d, "\n");
        if (l < fin) l++;
    }
}

/* La Station diffuse avec la copie `bonne` : le fichier refusé donne-t-il une autre position ? Vrai aussi quand il décrit
 * un récepteur sans position lisible alors que la copie en a une. */
static bool position_autre(const ge_ds *refuse, const char *bonne)
{
    ge_ds t = {0}, a = {0}, b = {0};
    bool autre = false;
    if (lisible(bonne, &t)) {
        positions(refuse, &a);
        positions(&t, &b);
        const bool pareil = a.len == b.len && (!a.len || !memcmp(a.s, b.s, a.len));
        const char *p = refuse->s;
        autre = a.oom || b.oom || (!pareil && (a.len || (p && strstr(p, "[pipeline"))));
    }
    ge_ds_free(&t);
    ge_ds_free(&a);
    ge_ds_free(&b);
    return autre;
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
    if (st_mode_load(path, base, m, out, err) == ST_VALID_OK) return true;
    ge_ds t = {0};
    bool lu = lisible(path, &t);
    expliquer(path, &t, lu, err->s ? err->s : "");
    inventaire(path, base, m);
    bool ok = true;
    if (charger_copie(path, base, m, BONNE, out)) {
        *mode = ST_SECOURS_BONNE;
        S.date = date_de(path, BONNE);
        if (lu) {
            acces_strict(&t, out);
            ge_ds p = {0};
            chemin(&p, path, BONNE);
            S.position = p.oom || position_autre(&t, p.s);
            ge_ds_free(&p);
        }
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

sj *st_secours_json(bool detail)
{
    if (S.mode == ST_SECOURS_NON && !S.demandee) return nullptr;
    sj *o = sj_obj();
    bool ok = o != nullptr;
    if (S.mode != ST_SECOURS_NON) {
        sj *c = sj_obj();
        ok = c && sj_set(c, "mode", sj_str(S.mode == ST_SECOURS_BONNE ? "derniere_bonne" : "reparation")) &&
             sj_set(c, "reason", sj_str(S.code)) && sj_set(c, "file", texte(S.fichier)) &&
             sj_set(c, "position_differs", sj_bool(S.position)) &&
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
        if (S.position)
            ge_ds_cat(d, ". Attention : la position diffusée est celle de cette ancienne configuration ; le fichier refusé en donne "
                         "une autre, ou elle ne s'y lit pas");
        if (!d->oom)
            out[n++] = (st_secours_cond){"config", S.mode == ST_SECOURS_BONNE && !S.position ? "warning" : "critical", d->s};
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
