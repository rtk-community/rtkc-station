/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* include/station/st_envoi.h. Étapes d'une position appliquée : lire le contrôle de position (point de
 * montage, génération), déclarer le changement (document 9, reason=new_survey), envoyer, puis relire le
 * contrôle du hub. Une journée de la surveillance saute la déclaration et la relecture. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "station/st_appairage.h"
#include "station/st_envoi.h"
#include "station/st_files.h"
#include "../../station/src/st_util.h"

#define CADENCE_S 30
#define FICHIER_MAX ((size_t)32 << 10)
#define MIN_MS 60000LL
#define H_MS (60 * MIN_MS)
#define ABANDON_MS (30 * 24 * H_MS)
#define CONTROLE_MS (10 * MIN_MS) /* reference_mismatch se juge 10 minutes après l'envoi */

static const char ROUTE[] = "/api/v1/station/computed-position";
static const char *const PLACES[] = {"applique", "suivi"};
enum { APPLIQUE, SUIVI, N_PLACES };

struct st_envoi {
    struct event_base *base;
    char *dossier;
    st_envoi_env env;
    struct event *tic;
    sj *f; /* {"format","ancien","applique","suivi","controle"} */
    st_hub_client *client;
    bool en_vol;
    int place;         /* celle de l'échange en cours */
    unsigned depot;    /* change à chaque dépôt : une réponse tardive ne touche pas le suivant */
    unsigned en_cours; /* dépôt de l'échange en cours */
};

static int64_t maintenant(const st_envoi *e)
{
    if (e->env.maintenant) return e->env.maintenant(e->env.ctx);
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static const char *texte(const sj *o, const char *cle)
{
    const char *p;
    size_t n;
    /* Les chaînes d'un st_json finissent par un zéro ; un zéro au milieu n'est pas accepté. */
    return sj_as_str(sj_get(o, cle), &p, &n) && !memchr(p, 0, n) ? p : "";
}

static int64_t entier(const sj *o, const char *cle)
{
    double v;
    return sj_as_f64(sj_get(o, cle), &v) && v >= 0 && v < 9e15 ? (int64_t)v : 0;
}

static bool vrai(const sj *o, const char *cle)
{
    bool b;
    return sj_as_bool(sj_get(o, cle), &b) && b;
}

static bool poser(sj *o, const char *cle, sj *v) { return sj_set(o, cle, v); } /* v pris */

static bool ecrire(const st_envoi *e)
{
    ge_ds t = {0}, c = {0};
    sj_write(&t, e->f);
    st_ds_printf(&c, "%s/%s", e->dossier, ST_ENVOI_FICHIER);
    bool ok = !t.oom && !c.oom && t.len <= FICHIER_MAX && st_cf_publish(c.s, t.s, t.len, true) == 0;
    ge_ds_free(&t);
    ge_ds_free(&c);
    return ok;
}

static sj *lire(const char *dossier)
{
    ge_ds c = {0};
    st_ds_printf(&c, "%s/%s", dossier, ST_ENVOI_FICHIER);
    int fd = c.oom ? -1 : open(c.s, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    ge_ds_free(&c);
    if (fd < 0) return nullptr;
    char *t = malloc(FICHIER_MAX + 1);
    ssize_t n = t ? read(fd, t, FICHIER_MAX + 1) : -1;
    close(fd);
    sj *o = n > 0 && (size_t)n <= FICHIER_MAX ? sj_parse(t, (size_t)n) : nullptr;
    free(t);
    if (o && (o->kind != SJ_OBJ || entier(o, "format") != 1)) {
        sj_free(o);
        o = nullptr;
    }
    return o;
}

static sj *neuf(void)
{
    sj *o = sj_obj();
    if (poser(o, "format", sj_u64(1)) && poser(o, "ancien", sj_bool(false)) && poser(o, "applique", sj_null()) &&
        poser(o, "suivi", sj_null()) && poser(o, "controle", sj_null()))
        return o;
    sj_free(o);
    return nullptr;
}

static sj *fente(const st_envoi *e, int k)
{
    sj *f = sj_get_mut(e->f, PLACES[k]);
    return f && f->kind == SJ_OBJ ? f : nullptr;
}

static bool finie(const sj *f)
{
    const char *et = texte(f, "etape");
    return strcmp(et, "position") != 0 && strcmp(et, "declarer") != 0 && strcmp(et, "envoyer") != 0 && strcmp(et, "controler") != 0;
}

/* ==== Réponses ================================================================================ */
static void etape(sj *f, const char *nom, int64_t prochain)
{
    (void)poser(f, "etape", sj_str(nom));
    (void)poser(f, "essais", sj_u64(0));
    (void)poser(f, "prochain_ms", sj_i64(prochain));
    (void)poser(f, "code", sj_str(""));
}

static void attendre(sj *f, int64_t t, int64_t delai, const char *code)
{
    (void)poser(f, "essais", sj_i64(entier(f, "essais") + 1));
    (void)poser(f, "prochain_ms", sj_i64(t + delai));
    (void)poser(f, "code", sj_str(code));
}

static void terminer(sj *f, const char *nom, const char *code)
{
    (void)poser(f, "etape", sj_str(nom));
    (void)poser(f, "code", sj_str(code));
}

static void nouvelle_cle(sj *f, const char *cle)
{
    char u[37];
    st_uuid_v4(u);
    (void)poser(f, cle, sj_str(u));
}

static void echec(st_envoi *e, sj *f, const st_call_error *er)
{
    int64_t t = maintenant(e), essais = entier(f, "essais");
    int http = er && er->has_http ? er->http : 0;
    const char *code = er && er->code ? er->code : "network";
    static const int64_t DELAIS[] = {MIN_MS, 5 * MIN_MS, 15 * MIN_MS, H_MS, 6 * H_MS};
    int64_t delai = DELAIS[essais < 4 ? essais : 4];
    int64_t demande = er && er->has_retry_after && er->retry_after_s < 7 * 86400 ? (int64_t)er->retry_after_s * 1000 : 0;
    if ((http == 404 && strcmp(code, "base_unknown") != 0) || http == 405) {
        /* Hub d'avant : un essai par jour, sans alerte. */
        (void)poser(e->f, "ancien", sj_bool(true));
        attendre(f, t, 24 * H_MS, "hub_ancien");
    } else if (http == 429) {
        attendre(f, t, demande ? demande : H_MS, code);
    } else if (http == 401 || http == 403) {
        attendre(f, t, 24 * H_MS, code);
    } else if (http == 412) {
        /* La génération a changé : relire, avec une autre clé (le contenu change). */
        nouvelle_cle(f, "cle_decl");
        etape(f, "position", t + MIN_MS);
    } else if (http >= 400 && http < 500 && http != 408) {
        terminer(f, "refuse", code);
    } else {
        attendre(f, t, demande > delai ? demande : delai, code);
    }
}

static void fini(void *arg, int status, sj *v, st_call_error *er)
{
    st_envoi *e = arg;
    e->en_vol = false;
    sj *f = e->en_cours == e->depot ? fente(e, e->place) : nullptr;
    int64_t t = maintenant(e);
    if (status != -2 || er) {
        if (!f) {
            /* La place a reçu autre chose pendant l'échange. */
        } else if (er || status < 200 || status >= 300) {
            echec(e, f, er);
        } else {
            (void)poser(e->f, "ancien", sj_bool(false));
            const char *et = texte(f, "etape");
            if (!strcmp(et, "position")) {
                const char *mp = texte(v, "mountpoint");
                const sj *ref = sj_get(v, "reference");
                double src = -1;
                bool a_src = sj_as_f64(sj_get(ref, "source_generation"), &src) && src >= 0 && src < 9e15;
                if (!*mp || strlen(mp) > 100 || (e->place == APPLIQUE && !a_src)) {
                    attendre(f, t, H_MS, "controle_illisible");
                } else {
                    (void)poser(f, "mountpoint", sj_str(mp));
                    if (a_src) (void)poser(f, "source", sj_i64((int64_t)src));
                    etape(f, e->place == APPLIQUE ? "declarer" : "envoyer", t);
                }
            } else if (!strcmp(et, "declarer")) {
                etape(f, "envoyer", t);
            } else if (!strcmp(et, "envoyer")) {
                if (e->place == APPLIQUE) {
                    etape(f, "controler", t + CONTROLE_MS);
                    (void)poser(f, "envoye_ms", sj_i64(t));
                } else {
                    terminer(f, "envoye", "");
                }
            } else if (!strcmp(et, "controler")) {
                const char *check = texte(v, "check");
                bool le_notre = !strcmp(texte(v, "computation_id"), texte(sj_get(f, "corps"), "computation_id"));
                if (le_notre && *check) (void)poser(e->f, "controle", sj_clone(v));
                if ((le_notre && *check && strcmp(check, "pending") != 0) || t - entier(f, "envoye_ms") > 24 * H_MS)
                    terminer(f, "envoye", "");
                else
                    attendre(f, t, H_MS, "");
            }
        }
        (void)ecrire(e);
    }
    sj_free(v);
    if (er) {
        st_call_error_free(er);
        free(er);
    }
    if (status != -2) st_envoi_tic(e); /* l'étape suivante, sans attendre la minuterie */
}

/* ==== Tour ==================================================================================== */
static int appeler(st_envoi *e, sj *f)
{
    const sj *corps = sj_get(f, "corps");
    const char *et = texte(f, "etape"), *mp = texte(f, "mountpoint");
    if (!strcmp(et, "position"))
        return st_hub_call(e->client, "GET", "/api/v1/station/position-check", nullptr, nullptr, 0, 15, fini, e);
    if (!strcmp(et, "controler")) return st_hub_call(e->client, "GET", ROUTE, nullptr, nullptr, 0, 15, fini, e);
    if (!strcmp(et, "declarer")) {
        char im[32];
        snprintf(im, sizeof im, "\"%" PRId64 "\"", entier(f, "source"));
        const st_kv h[] = {{"idempotency-key", texte(f, "cle_decl")}, {"if-match", im}};
        sj *b = sj_obj();
        int r = poser(b, "mountpoint", sj_str(mp)) && poser(b, "effective_at_utc", sj_str(texte(corps, "applied_at_utc"))) &&
                        poser(b, "reason", sj_str("new_survey")) &&
                        poser(b, "comment", sj_str("position calculée par la Station et appliquée"))
                    ? st_hub_call(e->client, "POST", "/api/v1/station/reference-change", b, h, 2, 20, fini, e)
                    : -2;
        sj_free(b);
        return r;
    }
    const st_kv h[] = {{"idempotency-key", texte(f, "cle")}};
    sj *b = sj_clone(corps);
    int r = poser(b, "mountpoint", sj_str(mp)) ? st_hub_call(e->client, "POST", ROUTE, b, h, 1, 20, fini, e) : -2;
    sj_free(b);
    return r;
}

void st_envoi_tic(st_envoi *e)
{
    if (e->en_vol) return;
    int64_t t = maintenant(e);
    for (int k = 0; k < N_PLACES; k++) {
        sj *f = fente(e, k);
        if (!f || finie(f) || entier(f, "prochain_ms") > t) continue;
        if (t - entier(f, "depuis_ms") > ABANDON_MS) {
            terminer(f, "abandonne", "trop_ancien");
            (void)ecrire(e);
            continue;
        }
        /* Neuf à chaque échange : le jeton a pu changer. Rien n'est en vol. */
        st_hub_client_free(e->client);
        e->client = e->env.client(e->env.ctx, texte(f, "chaine"));
        if (!e->client) continue; /* pas appairée : rien n'est envoyé */
        e->place = k;
        e->en_cours = e->depot;
        e->en_vol = true;
        if (appeler(e, f) != 0) e->en_vol = false;
        return;
    }
}

static void tic(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_envoi_tic(arg);
}

/* ==== Appels ================================================================================== */
st_envoi *st_envoi_new(struct event_base *base, const char *dossier, const st_envoi_env *env)
{
    st_envoi *e = calloc(1, sizeof *e);
    if (!e) return nullptr;
    e->base = base;
    e->env = *env;
    e->dossier = st_strdup(dossier);
    if (e->dossier) e->f = lire(dossier);
    if (!e->f) e->f = neuf();
    if (e->dossier && e->f) e->tic = event_new(base, -1, EV_PERSIST, tic, e);
    const struct timeval tv = {env->tic_ms ? (time_t)(env->tic_ms / 1000) : CADENCE_S,
                               env->tic_ms ? (suseconds_t)(env->tic_ms % 1000) * 1000 : 0};
    if (!e->tic || event_add(e->tic, &tv) != 0) {
        st_envoi_free(e);
        return nullptr;
    }
    return e;
}

/* Après st_netc_abort_all : aucune réponse n'arrivera plus. */
void st_envoi_free(st_envoi *e)
{
    if (!e) return;
    if (e->tic) event_free(e->tic);
    st_hub_client_free(e->client);
    sj_free(e->f);
    free(e->dossier);
    free(e);
}

bool st_envoi_deposer(st_envoi *e, const char *chaine, sj *corps)
{
    const char *kind = texte(corps, "kind"), *id = texte(corps, "computation_id");
    int k = !strcmp(kind, "applied") ? APPLIQUE : !strcmp(kind, "monitoring") ? SUIVI : -1;
    if (k < 0 || !*id || (k == APPLIQUE && (!vrai(corps, "retained") || !strcmp(texte(sj_get(corps, "pride"), "status"), "disagreed")))) {
        sj_free(corps);
        return false;
    }
    int64_t t = maintenant(e);
    sj *f = sj_obj();
    bool ok = poser(f, "chaine", sj_str(chaine)) && poser(f, "etape", sj_str("position")) && poser(f, "mountpoint", sj_str("")) &&
              poser(f, "source", sj_i64(0)) && poser(f, "essais", sj_u64(0)) && poser(f, "prochain_ms", sj_i64(t)) &&
              poser(f, "depuis_ms", sj_i64(t)) && poser(f, "code", sj_str(""));
    if (ok) {
        nouvelle_cle(f, "cle");
        nouvelle_cle(f, "cle_decl");
        ok = sj_set(f, "corps", corps);
        corps = nullptr;
    }
    sj_free(corps);
    if (!ok) {
        sj_free(f);
        return false;
    }
    if (!sj_set(e->f, PLACES[k], f)) return false;
    e->depot++;
    if (k == APPLIQUE) (void)poser(e->f, "controle", sj_null());
    return ecrire(e);
}

void st_envoi_retirer(st_envoi *e)
{
    (void)poser(e->f, PLACES[APPLIQUE], sj_null());
    (void)poser(e->f, "controle", sj_null());
    e->depot++;
    (void)ecrire(e);
}

sj *st_envoi_vue(const st_envoi *e)
{
    sj *o = sj_obj();
    bool ok = poser(o, "hub_ancien", sj_bool(vrai(e->f, "ancien"))) && poser(o, "controle", sj_clone(sj_get(e->f, "controle")));
    for (int k = 0; ok && k < N_PLACES; k++) {
        const sj *f = fente(e, k);
        if (!f) {
            ok = poser(o, PLACES[k], sj_null());
            continue;
        }
        const char *et = texte(f, "etape");
        sj *p = sj_obj();
        ok = poser(p, "etat", sj_str(!finie(f) ? strcmp(et, "controler") ? "attente" : "envoye" : et)) &&
             poser(p, "code", sj_str(texte(f, "code"))) && poser(p, "id", sj_str(texte(sj_get(f, "corps"), "computation_id")));
        if (ok)
            ok = sj_set(o, PLACES[k], p);
        else
            sj_free(p);
    }
    if (ok) return o;
    sj_free(o);
    return nullptr;
}
