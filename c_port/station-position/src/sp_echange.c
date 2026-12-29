/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Demande reçue et résultat rendu par le processus de calcul (include/station/st_calcul.h). */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gnss_codec/gc_station.h"
#include "station/st_calcul.h"
#include "station/st_files.h"
#include "station/st_version.h"
#include "../../station/src/st_util.h"

st_calc_sortie st_calc_sortie_prep(st_prep_err e, st_prep_quoi q)
{
    switch (e) {
    case ST_PREP_OK:
    case ST_PREP_ANTENNE: return ST_SORTIE_VERDICT;
    case ST_PREP_MEMOIRE: return ST_SORTIE_LIMITE;
    case ST_PREP_LECTURE: return ST_SORTIE_DEMANDE;
    case ST_PREP_TROP_GROS:
    case ST_PREP_INCOMPLET:
    case ST_PREP_FORMAT:
        /* Les mesures viennent de la Station : les reprendre au même endroit ne changerait rien. */
        return q == ST_PREP_F_RINEX ? ST_SORTIE_DEMANDE : ST_SORTIE_PRODUITS;
    case ST_PREP_JOUR:
    case ST_PREP_CENTRE:
    case ST_PREP_SATELLITES:
    case ST_PREP_TABLE: return ST_SORTIE_PRODUITS;
    case ST_PREP_ECRITURE:
    case ST_PREP_PLACE:
    case ST_PREP_N: break;
    }
    return ST_SORTIE_PANNE;
}

/* ==== Demande ================================================================================= */
/* L'objet a exactement ces clés, une fois chacune. */
static bool cles_exactes(const sj *o, const char *const *cles, size_t n)
{
    if (!o || o->kind != SJ_OBJ || sj_len(o) != n) return false;
    for (size_t k = 0; k < n; k++)
        if (sj_count_key(o, cles[k]) != 1) return false;
    return true;
}

/* Texte ASCII visible, de `min` à `cap - 1` caractères ; sans espace si `mot`. */
static bool texte(const sj *o, const char *cle, size_t min, char *out, size_t cap, bool mot)
{
    const char *p;
    size_t n;
    if (!sj_as_str(sj_get(o, cle), &p, &n) || n < min || n >= cap) return false;
    for (size_t k = 0; k < n; k++)
        if (p[k] < (mot ? '!' : ' ') || p[k] > '~') return false;
    memcpy(out, p, n);
    out[n] = '\0';
    return true;
}

/* Nom sans danger dans un chemin : lettres, chiffres, « . », « _ », « - », sans point au début. */
static bool nom_simple(const char *s)
{
    if (!*s || *s == '.') return false;
    return s[strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")] == '\0';
}

static bool jour_lire(const char *s, int64_t *j)
{
    unsigned v[3] = {0};
    static const char FORME[] = "aaaa-mm-jj";
    if (strlen(s) != sizeof FORME - 1) return false;
    for (size_t k = 0, c = 0; k < sizeof FORME - 1; k++) {
        if (FORME[k] == '-') {
            if (s[k] != '-') return false;
            c++;
        } else {
            if (s[k] < '0' || s[k] > '9') return false;
            v[c] = v[c] * 10 + (unsigned)(s[k] - '0');
        }
    }
    return st_prep_jour((int)v[0], v[1], v[2], j);
}

static bool fichiers_lire(const sj *o, st_calc_demande *d)
{
    static const char *const CLES[] = {[ST_PREP_F_ANTENNES] = "antennes", [ST_PREP_F_ORBITES] = "orbites",
                                       [ST_PREP_F_HORLOGES] = "horloges", [ST_PREP_F_BIAIS] = "biais",
                                       [ST_PREP_F_RINEX] = "mesures"};
    if (!cles_exactes(o, CLES, ST_PREP_F_N)) return false;
    for (size_t k = 0; k < ST_PREP_F_N; k++) {
        char *f = d->fichiers[k];
        if (!texte(o, CLES[k], 1, f, sizeof d->fichiers[k], true) || !nom_simple(f) || !strcmp(f, ST_CALC_DEMANDE) ||
            !strcmp(f, ST_CALC_RESULTAT))
            return false;
        for (size_t i = 0; i < k; i++)
            if (!strcmp(f, d->fichiers[i])) return false;
    }
    return true;
}

static bool autonome_lire(const sj *v, st_calc_demande *d)
{
    if (!v) return false;
    if (sj_is_null(v)) return true;
    if (v->kind != SJ_ARR || sj_len(v) != 3) return false;
    for (size_t k = 0; k < 3; k++)
        if (!sj_as_f64(sj_at(v, k), &d->autonome_ecef_m[k]) || !(fabs(d->autonome_ecef_m[k]) < 1e7)) return false;
    d->autonome = true;
    return true;
}

/* Premier défaut, ou nul. */
static const char *demande_verifier(const sj *o, st_calc_demande *d)
{
    static const char *const CLES[] = {"format",  "id",        "jour",              "produits", "antenne",         "radome",
                                       "serie",   "hauteur_m", "antenne_confirmee", "voisine",  "table_reprise",   "autonome_ecef_m",
                                       "fichiers"};
    uint64_t format;
    char produits[8];
    /* Le format d'abord : une autre version a sans doute d'autres clés. */
    if (o->kind != SJ_OBJ) return "un objet est attendu";
    if (!sj_as_u64(sj_get(o, "format"), &format) || format != 1) return "format inconnu";
    if (!cles_exactes(o, CLES, sizeof CLES / sizeof *CLES)) return "clé inconnue, absente ou en double";
    if (!texte(o, "id", 1, d->id, sizeof d->id, true) || !nom_simple(d->id)) return "id invalide";
    if (!texte(o, "jour", 10, d->jour_texte, sizeof d->jour_texte, true) || !jour_lire(d->jour_texte, &d->jour))
        return "jour invalide";
    if (!texte(o, "produits", 1, produits, sizeof produits, true)) return "produits invalides";
    d->final = strcmp(produits, "final") == 0;
    if (!d->final && strcmp(produits, "rapide") != 0) return "produits invalides";
    if (!texte(o, "antenne", 0, d->antenne, sizeof d->antenne, true) || !texte(o, "radome", 0, d->radome, sizeof d->radome, true) ||
        !texte(o, "serie", 0, d->serie, sizeof d->serie, false))
        return "antenne, radôme ou série invalide";
    if (!sj_as_f64(sj_get(o, "hauteur_m"), &d->hauteur_m) || !(d->hauteur_m >= 0.0 && d->hauteur_m <= GC_MAX_ANTENNA_HEIGHT_M))
        return "hauteur invalide";
    if (!sj_as_bool(sj_get(o, "antenne_confirmee"), &d->antenne_confirmee) || !sj_as_bool(sj_get(o, "voisine"), &d->voisine))
        return "antenne_confirmee ou voisine invalide";
    if (!sj_as_bool(sj_get(o, "table_reprise"), &d->table_reprise)) return "table_reprise invalide";
    if (!autonome_lire(sj_get(o, "autonome_ecef_m"), d)) return "position autonome invalide";
    if (!fichiers_lire(sj_get(o, "fichiers"), d)) return "noms de fichiers invalides";
    return nullptr;
}

void st_calc_ligne_erreur(ge_ds *out, const char *mot, const char *t)
{
    ge_ds_cat(out, mot);
    ge_ds_cat(out, " : ");
    ge_ds_cat(out, t);
}

bool st_calc_mot_connu(const char *mot)
{
    static const char *const AUTRES[] = {ST_MOT_DEMANDE, ST_MOT_LIMITE, ST_MOT_CALCUL, ST_MOT_RESULTAT, ST_MOT_FAMILLE};
    for (size_t k = 0; k < sizeof AUTRES / sizeof *AUTRES; k++)
        if (!strcmp(mot, AUTRES[k])) return true;
    for (int e = ST_PREP_OK + 1; e < ST_PREP_N; e++)
        if (!strcmp(mot, st_prep_code((st_prep_err)e))) return true;
    return false;
}

void st_calc_ligne_prep(ge_ds *out, st_prep_err e) { st_calc_ligne_erreur(out, st_prep_code(e), st_prep_texte(e, false)); }

static st_calc_sortie refuser(ge_ds *err, const char *quoi)
{
    st_calc_ligne_erreur(err, ST_MOT_DEMANDE, quoi);
    return ST_SORTIE_DEMANDE;
}

st_calc_sortie st_calc_demande_texte(const char *t, size_t n, st_calc_demande *d, ge_ds *err)
{
    *d = (st_calc_demande){0};
    if (n > ST_CALC_DEMANDE_MAX) return refuser(err, "trop longue");
    /* Clés en double gardées : elles sont refusées, comme les inconnues. */
    sj *o = t ? sj_parse_multi(t, n) : nullptr;
    if (!o) return refuser(err, "illisible");
    const char *e = demande_verifier(o, d);
    sj_free(o);
    if (!e) return ST_SORTIE_VERDICT;
    *d = (st_calc_demande){0};
    return refuser(err, e);
}

/* Fichier ordinaire de `dossier`, au plus max + 1 octets lus : ST_SORTIE_VERDICT et le texte à rendre par
 * free, ST_SORTIE_DEMANDE s'il ne se lit pas, ST_SORTIE_LIMITE si la mémoire manque. */
static st_calc_sortie lire_borne(const char *dossier, const char *nom, size_t max, char **texte, size_t *n)
{
    ge_ds c = {0};
    st_ds_printf(&c, "%s/%s", dossier, nom);
    char *chemin = st_ds_take(&c), *t = malloc(max + 1);
    *texte = nullptr;
    *n = 0;
    if (!chemin || !t) {
        free(chemin);
        free(t);
        return ST_SORTIE_LIMITE;
    }
    /* O_NONBLOCK : un tube ne bloque pas l'ouverture ; il est refusé ensuite. */
    int fd = open(chemin, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    free(chemin);
    struct stat s;
    ssize_t k = fd >= 0 && fstat(fd, &s) == 0 && S_ISREG(s.st_mode) ? 1 : -1;
    while (k > 0 && *n <= max) {
        do k = read(fd, t + *n, max + 1 - *n);
        while (k < 0 && errno == EINTR);
        if (k > 0) *n += (size_t)k;
    }
    if (fd >= 0) close(fd);
    if (k < 0) {
        free(t);
        return ST_SORTIE_DEMANDE;
    }
    *texte = t;
    return ST_SORTIE_VERDICT;
}

st_calc_sortie st_calc_demande_lire(const char *dossier, st_calc_demande *d, ge_ds *err)
{
    *d = (st_calc_demande){0};
    char *t;
    size_t n;
    st_calc_sortie r = lire_borne(dossier, ST_CALC_DEMANDE, ST_CALC_DEMANDE_MAX, &t, &n);
    if (r == ST_SORTIE_VERDICT)
        r = st_calc_demande_texte(t, n, d, err);
    else if (r == ST_SORTIE_LIMITE)
        st_calc_ligne_prep(err, ST_PREP_MEMOIRE);
    else
        r = refuser(err, "illisible sur le disque");
    free(t);
    return r;
}

void st_calc_antenne_nom(const st_calc_demande *d, char out[48])
{
    /* Colonnes de la table : type sur quinze, un espace, radôme. Le moteur ne regarde la série que si
     * le nom entier est le même. */
    ge_ds n = {0};
    if (d->antenne[0]) st_ds_printf(&n, "%-15s %s", d->antenne, d->radome[0] ? d->radome : "NONE");
    size_t k = n.oom || n.len > 47 ? 0 : n.len;
    if (k) memcpy(out, n.s, k);
    out[k] = '\0';
    ge_ds_free(&n);
}

void st_calc_demande_prep(const st_calc_demande *d, const char *const source[ST_PREP_F_N], const char *dossier, char nom[48],
                          st_prep_demande *p)
{
    st_calc_antenne_nom(d, nom);
    *p = (st_prep_demande){.dossier = dossier, .antenne = nom, .serie = d->serie, .jour = d->jour, .table_reprise = d->table_reprise};
    for (size_t k = 0; k < ST_PREP_F_N; k++) p->source[k] = source[k];
}

/* ==== Résultat ================================================================================ */
static const char *const VERDICTS[] = {"ok", "confirm", "refuse"};
/* Membres écrits ici, sans coordonnées : les seuls d'un résultat refusé. */
static const char *const COMMUNS[] = {"id",      "jour",    "antenne",   "radome",       "hauteur_m",          "version",
                                      "verdict", "raisons", "mesures_n", "sans_antenne", "galileo_non_utilise"};

static bool code_simple(const char *c)
{
    return *c && strlen(c) <= 64 && c[strspn(c, "abcdefghijklmnopqrstuvwxyz0123456789_")] == '\0';
}

static bool raisons_poser(sj *o, const st_calc_avis *a)
{
    sj *t = sj_arr();
    bool ok = t != nullptr;
    for (size_t k = 0; ok && k < a->n_raisons; k++) ok = sj_push(t, sj_str(a->raisons[k]));
    if (!ok) sj_free(t);
    return ok && sj_set(o, "raisons", t);
}

/* Avis qui se tient : raisons présentes quand il en faut, codes simples, calcul là s'il est accepté. */
static bool avis_valide(const st_calc_avis *a)
{
    if ((unsigned)a->verdict > ST_VERDICT_REFUSE || (a->verdict == ST_VERDICT_OK) != (a->n_raisons == 0) || a->n_raisons > 64)
        return false;
    for (size_t k = 0; k < a->n_raisons; k++)
        if (!a->raisons[k] || !code_simple(a->raisons[k])) return false;
    return a->verdict == ST_VERDICT_REFUSE || a->calcul;
}

/* Déplace les membres de `de` dans `vers` ; faux si une clé y est déjà. */
static bool reunir(sj *vers, const sj *de)
{
    for (size_t k = 0; k < de->o.n; k++) {
        const sj_member *m = &de->o.m[k];
        if (sj_count_key(vers, m->k) || !sj_setn(vers, m->k, m->kn, sj_clone(m->v))) return false;
    }
    return true;
}

static bool resultat_remplir(sj *o, const st_calc_demande *d, const st_calc_avis *a)
{
    sj *m = sj_obj();
    const st_prep_bilan *b = a->entete;
    if (!m || (a->mesures && !a->mesures(a->ctx, m)) ||
        (b && (!sj_set(m, "hauteur_fichier_m", b->hauteur_lue ? sj_f64(b->hauteur_m) : sj_null()) ||
               !sj_set(m, "serie_fichier", b->serie[0] ? sj_str(b->serie) : sj_null()) ||
               !sj_set(m, "hauteur_differe", sj_bool(a->hauteur_differe)) ||
               !sj_set(m, "serie_differe", sj_bool(a->serie_differe))))) {
        sj_free(m);
        return false;
    }
    if (!sj_set(o, "mesures_n", m) || !sj_set(o, "id", sj_str(d->id)) || !sj_set(o, "jour", sj_str(d->jour_texte)) ||
        !sj_set(o, "antenne", sj_str(d->antenne)) || !sj_set(o, "radome", sj_str(d->radome)) ||
        !sj_set(o, "hauteur_m", sj_f64(d->hauteur_m)) || !sj_set(o, "sans_antenne", sj_u64(a->sans_antenne)) ||
        !sj_set(o, "galileo_non_utilise", sj_bool(a->galileo_non_utilise)) ||
        !sj_set(o, "version", sj_str(ST_VERSION)) || !sj_set(o, "verdict", sj_str(VERDICTS[a->verdict])) || !raisons_poser(o, a))
        return false;
    if (a->verdict == ST_VERDICT_REFUSE) return true; /* aucune coordonnée */
    sj *c = sj_obj();
    bool ok = c && sj_set(o, "point", sj_str("arp")) && a->calcul(a->ctx, c) && reunir(o, c);
    sj_free(c);
    return ok;
}

st_calc_sortie st_calc_resultat_ecrire(const char *dossier, const st_calc_demande *d, const st_calc_avis *a)
{
    if (!avis_valide(a)) return ST_SORTIE_PANNE;
    sj *o = sj_obj();
    if (!o) return ST_SORTIE_LIMITE;
    ge_ds t = {0}, c = {0};
    st_calc_sortie r = ST_SORTIE_PANNE;
    if (resultat_remplir(o, d, a)) {
        sj_write(&t, o);
        ge_ds_ch(&t, '\n');
        st_ds_printf(&c, "%s/" ST_CALC_RESULTAT, dossier);
        if (t.oom || c.oom)
            r = ST_SORTIE_LIMITE;
        else if (t.len <= ST_CALC_RESULTAT_MAX && st_cf_publish(c.s, t.s, t.len, true) == 0)
            r = ST_SORTIE_VERDICT;
    }
    sj_free(o);
    ge_ds_free(&t);
    ge_ds_free(&c);
    return r;
}

/* Verdict et raisons d'un résultat de la demande `id` ; faux s'il ne se tient pas. */
static bool resultat_verifier(const sj *o, const char *id, st_calc_raison_connue connue, st_calc_resultat *r)
{
    const char *p;
    size_t n, k;
    if (!o || o->kind != SJ_OBJ) return false;
    for (k = 0; k < sizeof COMMUNS / sizeof *COMMUNS; k++)
        if (sj_count_key(o, COMMUNS[k]) != 1) return false;
    if (!sj_as_str(sj_get(o, "id"), &p, &n) || n != strlen(id) || memcmp(p, id, n) != 0) return false;
    if (!sj_as_str(sj_get(o, "verdict"), &p, &n)) return false;
    for (k = 0; k < 3 && !(n == strlen(VERDICTS[k]) && memcmp(p, VERDICTS[k], n) == 0); k++) {
    }
    if (k == 3) return false;
    r->verdict = (st_calc_verdict)k;
    const sj *t = sj_get(o, "raisons"), *m = sj_get(o, "mesures_n");
    if (!t || t->kind != SJ_ARR || !m || m->kind != SJ_OBJ || sj_len(t) > 64 || (r->verdict == ST_VERDICT_OK) != (sj_len(t) == 0))
        return false;
    for (k = 0; k < sj_len(t); k++) {
        if (!sj_as_str(sj_at(t, k), &p, &n) || strlen(p) != n || !code_simple(p)) return false;
        if (!connue || !connue(p)) r->raison_inconnue = true;
    }
    if (r->raison_inconnue) r->verdict = ST_VERDICT_REFUSE;
    return true;
}

/* Copie des seuls membres communs, avec le verdict « refuse ». */
static sj *resultat_refuse(const sj *o)
{
    sj *c = sj_obj();
    bool ok = c != nullptr;
    for (size_t k = 0; ok && k < sizeof COMMUNS / sizeof *COMMUNS; k++) ok = sj_set(c, COMMUNS[k], sj_clone(sj_get(o, COMMUNS[k])));
    if (ok && sj_set(c, "verdict", sj_str(VERDICTS[ST_VERDICT_REFUSE]))) return c;
    sj_free(c);
    return nullptr;
}

bool st_calc_resultat_texte(const char *t, size_t n, const char *id, st_calc_raison_connue connue, st_calc_resultat *r)
{
    *r = (st_calc_resultat){.verdict = ST_VERDICT_REFUSE};
    if (!t || n > ST_CALC_RESULTAT_MAX) return false;
    /* Clés en double gardées par la lecture, pour les refuser. */
    sj *o = sj_parse_multi(t, n);
    bool ok = resultat_verifier(o, id, connue, r);
    for (size_t k = 0; ok && k + 1 < o->o.n; k++) /* triées : un double suit son premier */
        ok = o->o.m[k].kn != o->o.m[k + 1].kn || memcmp(o->o.m[k].k, o->o.m[k + 1].k, o->o.m[k].kn) != 0;
    if (ok && r->verdict == ST_VERDICT_REFUSE) {
        r->o = resultat_refuse(o);
    } else if (ok) {
        r->o = o;
        o = nullptr;
    }
    sj_free(o);
    if (r->o) return true;
    *r = (st_calc_resultat){.verdict = ST_VERDICT_REFUSE};
    return false;
}

bool st_calc_resultat_lire(const char *dossier, const char *id, st_calc_raison_connue connue, st_calc_resultat *r)
{
    *r = (st_calc_resultat){.verdict = ST_VERDICT_REFUSE};
    char *t;
    size_t n;
    bool ok = lire_borne(dossier, ST_CALC_RESULTAT, ST_CALC_RESULTAT_MAX, &t, &n) == ST_SORTIE_VERDICT &&
              st_calc_resultat_texte(t, n, id, connue, r);
    free(t);
    if (ok) {
        ge_ds erreur = {0};
        st_calc_demande d;
        const char *jour;
        ok = st_calc_demande_lire(dossier, &d, &erreur) == ST_SORTIE_VERDICT && !strcmp(id, d.id) &&
             sj_as_str(sj_get(r->o, "jour"), &jour, &n) && n == 10 && !memcmp(jour, d.jour_texte, n);
        ge_ds_free(&erreur);
        if (!ok) {
            sj_free(r->o);
            *r = (st_calc_resultat){.verdict = ST_VERDICT_REFUSE};
        }
    }
    return ok;
}
