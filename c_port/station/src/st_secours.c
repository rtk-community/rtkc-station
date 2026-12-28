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
/* Table [api] du texte : adresse de la page et mot de passe. */
typedef enum { API_ABSENTE, API_LUE, API_ILLISIBLE } api_lue;

static bool contient(const char *a, const char *e, const char *mot)
{
    size_t k = strlen(mot);
    for (; (size_t)(e - a) >= k; a++)
        if (!memcmp(a, mot, k)) return true;
    return false;
}

static api_lue table_api(const ge_ds *t, st_config *out)
{
    ge_ds d = {0};
    const char *l = t->s ? t->s : "", *fin = l + t->len;
    bool dedans = false, vue = false;
    while (l < fin) {
        const char *f = memchr(l, '\n', (size_t)(fin - l));
        const char *e = f ? f + 1 : fin, *a = l;
        while (a < e && (*a == ' ' || *a == '\t')) a++;
        if (a < e && *a == '[') {
            dedans = e - a >= 5 && !strncmp(a, "[api]", 5);
            vue |= dedans || contient(a, e, "api");
        } else if (!dedans && e - a > 3 && !strncmp(a, "api", 3) && strchr(" \t.=", a[3])) {
            vue = true; /* « api.listen = … » ou « api = { … } » */
        }
        if (dedans) ge_ds_catn(&d, l, (size_t)(e - l));
        l = e;
    }
    api_lue r = vue ? API_ILLISIBLE : API_ABSENTE;
    if (d.len && !d.oom && st_config_parse(d.s, d.len, out)) {
        if (st_rust_socket_addr_ok(out->listen, strlen(out->listen)))
            r = API_LUE;
        else
            st_config_free(out);
    }
    ge_ds_free(&d);
    return r;
}

/* Une adresse reprise d'une copie ne doit rien ouvrir de plus que la configuration perdue : elle reste sur la
 * machine, ou la page demande un mot de passe pour lire comme pour changer. */
static bool adresse_sure(const char *path, const st_config *c)
{
    ge_ds p = {0};
    struct stat st;
    if (!strncmp(c->listen, "127.", 4) || !strncmp(c->listen, "[::1]:", 6)) return true;
    if (!c->api_user) return false;
    const char *f = c->api_password_file ? c->api_password_file : ST_UI_SECRET_FILE;
    if (f[0] != '/') ge_ds_catn(&p, path, (size_t)(nom_de(path) - path));
    ge_ds_cat(&p, f);
    bool sure = !p.oom && lstat(p.s, &st) == 0;
    ge_ds_free(&p);
    return sure;
}

static bool page_seule(const char *path, const ge_ds *t, bool lu, st_config *out)
{
    static const char LOCAL[] = "[api]\nlisten = \"127.0.0.1:8080\"\n";
    api_lue r = lu ? table_api(t, out) : API_ILLISIBLE;
    if (r == API_LUE) return true;
    /* Un fichier entier sans table [api] : l'adresse d'origine est bien son réglage. */
    if (r == API_ABSENTE && ge_sv_trim(ge_sv_of(t->s ? t->s : "", t->len)).n && toml_ok(t->s, t->len))
        return st_config_parse("", 0, out);
    /* Fichier perdu, vide, coupé ou illisible : l'adresse de la copie valable la plus récente, si elle est sûre. */
    for (size_t i = 0; i < sj_len(S.copies); i++) {
        const char *n;
        size_t k;
        ge_ds p = {0}, ct = {0};
        r = API_ILLISIBLE;
        if (sj_as_str(sj_get(sj_at(S.copies, i), "name"), &n, &k)) chemin(&p, path, n);
        if (p.s && !p.oom && lisible(p.s, &ct)) r = table_api(&ct, out);
        ge_ds_free(&p);
        ge_ds_free(&ct);
        if (r != API_LUE) continue;
        if (adresse_sure(path, out)) return true;
        st_config_free(out);
        break;
    }
    /* Sinon la page ne s'ouvre que sur la machine : ses réglages ont pu être plus stricts. */
    return st_config_parse(LOCAL, sizeof LOCAL - 1, out);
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
    } else {
        *mode = ST_SECOURS_REPARATION;
        ok = page_seule(path, &t, lu, out);
    }
    S.mode = *mode;
    ge_ds_free(&t);
    err->len = 0;
    phrase(err);
    return ok && !err->oom;
}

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
        if (!d->oom)
            out[n++] = (st_secours_cond){"config", S.mode == ST_SECOURS_BONNE ? "warning" : "critical", d->s};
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
