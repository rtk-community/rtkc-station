/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôle des fichiers RINEX enregistrés (voir st_rinex_controle.h). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_rinex_controle.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_engine/ge_time.h"
#include "st_util.h"

/* Constat ajouté (texte pris à `m`) ; au plus GE_MAX_FINDINGS sont gardés, tous sont comptés. */
static bool constat(ge_obs_report *r, ge_level level, size_t line, ge_ds *m)
{
    if (level == GE_LEVEL_ERROR) {
        r->errors++;
        r->conform = false;
    } else {
        r->warnings++;
    }
    if (m->oom) return false;
    if (r->n_findings >= GE_MAX_FINDINGS) {
        ge_ds_free(m);
        return true;
    }
    ge_finding *f = realloc(r->findings, (r->n_findings + 1) * sizeof *f);
    if (!f) return false;
    r->findings = f;
    f[r->n_findings++] = (ge_finding){level, line, {m->s, m->len}};
    *m = (ge_ds){0};
    return true;
}

typedef struct {
    const char *p;
    size_t n;
} ligne;

static bool ligne_suivante(const char *t, size_t n, size_t *off, ligne *l)
{
    if (*off >= n) return false;
    const char *p = t + *off, *nl = memchr(p, '\n', n - *off);
    l->p = p;
    l->n = nl ? (size_t)(nl - p) : n - *off;
    *off += l->n + (nl != nullptr);
    if (l->n && p[l->n - 1] == '\r') l->n--;
    return true;
}

static bool est_chiffre(char c) { return c >= '0' && c <= '9'; }

/* Entier sans signe des colonnes [a, b), espaces en tête admis. */
static bool colonnes(ligne l, size_t a, size_t b, unsigned *v)
{
    bool vu = false;
    *v = 0;
    for (size_t i = a; i < b && i < l.n; i++) {
        if (l.p[i] == ' ' && !vu) continue;
        if (!est_chiffre(l.p[i])) return false;
        vu = true;
        *v = *v * 10 + (unsigned)(l.p[i] - '0');
    }
    return vu;
}

/* Champ de 14 colonnes : vide, ou « nnn.ddd » cadré à droite. Un texte qui n'est pas un nombre est
 * déjà signalé par ge_check_obs : seuls les nombres sont jugés ici. */
static bool champ_entier(const char *p, size_t n)
{
    bool vide = true;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == ' ') continue;
        if (!est_chiffre(p[i]) && !strchr("+-.", p[i])) return true;
        vide = false;
    }
    if (vide) return true;
    return n == 14 && p[10] == '.' && est_chiffre(p[11]) && est_chiffre(p[12]) && est_chiffre(p[13]);
}

/* Première et dernière époques du fichier. Lues ici : ge_check_obs n'en rend qu'une décimale. */
typedef struct {
    bool vu;
    ge_epoch un, der;
} bornes;

/* « > AAAA MM JJ hh mm ss.sssssss… », en temps GPS. */
static bool date_epoque(ligne l, ge_epoch *t)
{
    unsigned v[6];
    static const size_t A[6] = {2, 7, 10, 13, 16, 19};
    for (int k = 0; k < 6; k++)
        if (!colonnes(l, A[k], A[k] + (k ? 2 : 4), &v[k])) return false;
    if (v[1] < 1 || v[1] > 12 || v[2] < 1 || v[2] > 31) return false;
    double s = (double)v[5], poids = 0.1;
    if (l.n > 21 && l.p[21] == '.')
        for (size_t i = 22; i < 29 && i < l.n && est_chiffre(l.p[i]); i++, poids /= 10.0) s += poids * (l.p[i] - '0');
    *t = ge_epoch_from_gps_civil((int64_t)v[0], v[1], v[2], v[3], v[4], s);
    return true;
}

/* Lignes de satellites : largeur de chaque valeur. Rend aussi les bornes du fichier. */
static bool valeurs(const char *t, size_t n, ge_obs_report *r, bornes *b)
{
    size_t off = 0, num = 0, no = 0;
    unsigned reste = 0;
    bool corps = false, sats = false;
    ligne l;
    while (ligne_suivante(t, n, &off, &l)) {
        num++;
        if (!corps) {
            corps = l.n >= 73 && !memcmp(l.p + 60, "END OF HEADER", 13);
            continue;
        }
        if (l.n && l.p[0] == '>') {
            unsigned drapeau;
            sats = colonnes(l, 31, 32, &drapeau) && drapeau <= 1 && colonnes(l, 32, 35, &reste);
            no = 0;
            ge_epoch e;
            if (sats && date_epoque(l, &e)) {
                if (!b->vu) b->un = e;
                b->der = e;
                b->vu = true;
            }
            continue;
        }
        if (!sats || no >= reste || l.n < 3) continue;
        no++;
        const ge_sys_types *s = nullptr;
        for (size_t k = 0; k < r->n_systems && !s; k++)
            if (r->obs_types[k].sys == (uint32_t)(unsigned char)l.p[0]) s = &r->obs_types[k];
        for (size_t k = 0; s && k < s->n_types; k++) {
            size_t a = 3 + 16 * k;
            if (a >= l.n) break;
            size_t m = l.n - a < 14 ? l.n - a : 14;
            if (champ_entier(l.p + a, m)) continue;
            ge_ds d = {0};
            ge_ds_cat(&d, "valeur ");
            ge_ds_catn(&d, s->types[k].s ? s->types[k].s : "", s->types[k].len);
            ge_ds_cat(&d, " de ");
            ge_ds_catn(&d, l.p, 3);
            ge_ds_cat(&d, " incomplète : 14 colonnes et 3 décimales attendues (F14.3)");
            if (!constat(r, GE_LEVEL_ERROR, num, &d)) {
                ge_ds_free(&d);
                return false;
            }
        }
    }
    if (t[n - 1] == '\n') return true;
    ge_ds d = {0};
    ge_ds_cat(&d, "dernière ligne sans fin de ligne : fichier coupé");
    if (constat(r, GE_LEVEL_ERROR, num, &d)) return true;
    ge_ds_free(&d);
    return false;
}

/* Période annoncée par le nom long : « …_R_AAAAJJJHHMM_01H_… » (ou 01D) ; `suite` : partie 2 ou suivante
 * d'une période coupée (« _01H-2_ », st_rinex.h). */
static bool periode_du_nom(const char *name, ge_epoch *debut, double *duree, bool *suite)
{
    for (const char *p = name; (p = strstr(p, "_R_")); p++) {
        ligne c = {p + 3, strnlen(p + 3, 16)};
        unsigned an, jour, h, mi;
        if (c.n < 16 || c.p[11] != '_' || (c.p[15] != '_' && c.p[15] != '-')) continue;
        *suite = c.p[15] == '-';
        if (!colonnes(c, 0, 4, &an) || !colonnes(c, 4, 7, &jour) || !colonnes(c, 7, 9, &h) || !colonnes(c, 9, 11, &mi))
            continue;
        if (!jour || jour > 366 || h > 23 || mi > 59) continue;
        if (!memcmp(c.p + 12, "01H", 3))
            *duree = 3600.0;
        else if (!memcmp(c.p + 12, "01D", 3))
            *duree = 86400.0;
        else
            continue;
        *debut = ge_epoch_add_secs(ge_epoch_from_utc((int64_t)an, 1, 1, h, mi, 0.0), (jour - 1) * 86400.0);
        return true;
    }
    return false;
}

/* Pas du fichier, 0 si rien ne le dit : ge_check_obs ne rend l'INTERVAL de l'en-tête qu'à partir de deux
 * époques. */
static double pas_du_fichier(const char *t, size_t n, const ge_obs_report *r)
{
    if (r->has_interval && r->interval_s > 0.0) return r->interval_s;
    size_t off = 0;
    ligne l;
    while (ligne_suivante(t, n, &off, &l) && !(l.n >= 73 && !memcmp(l.p + 60, "END OF HEADER", 13))) {
        if (l.n < 68 || memcmp(l.p + 60, "INTERVAL", 8)) continue;
        char v[11] = "";
        memcpy(v, l.p, 10);
        double x = strtod(v, nullptr);
        if (isfinite(x) && x > 0.0) return x;
    }
    return 0.0;
}

static bool periode(const char *name, const char *text, size_t n, const bornes *b, ge_obs_report *r)
{
    ge_epoch debut;
    double duree;
    bool suite;
    if (!b->vu || !periode_du_nom(name, &debut, &duree, &suite)) return true;
    double tete = ge_epoch_diff(b->un, debut), queue = duree - ge_epoch_diff(b->der, debut);
    /* Fichier nommé en temps GPS : sa période commence avant la même heure UTC, des secondes
     * intercalaires. */
    double ecart = (double)ge_leap_seconds(debut.sec);
    if (tete < 0.0 && tete >= -ecart) {
        tete += ecart;
        queue -= ecart;
    }
    ge_ds d = {0};
    if (tete < 0.0 || queue <= 0.0) {
        ge_ds_cat(&d, "époques en dehors de la période annoncée par le nom du fichier");
    } else if (suite) {
        return true; /* le reste de la période est dans les autres parties */
    } else {
        /* Époques possibles avant la première et après la dernière, au pas du fichier. */
        double pas = pas_du_fichier(text, n, r);
        ge_ds_cat(&d, "période annoncée par le nom incomplète : ");
        if (pas > 0.0) {
            /* Dates à 1e-7 s près : un quotient presque entier l'est. */
            double avant = floor(tete / pas + 1e-4), apres = ceil(queue / pas - 1e-4) - 1.0;
            if (avant + apres < 1.0) {
                ge_ds_free(&d);
                return true;
            }
            st_ds_printf(&d, "%.0f époque(s) absente(s) au début, %.0f à la fin", avant, apres);
        } else {
            ge_ds_cat(&d, "une seule époque, intervalle inconnu");
        }
    }
    if (constat(r, GE_LEVEL_WARNING, 0, &d)) return true;
    ge_ds_free(&d);
    return false;
}

int st_rinex_controle(const char *name, const char *text, size_t n, ge_obs_report *out)
{
    int rc = ge_check_obs(text, n, out);
    if (rc != GC_OK || !out->epochs || !n) return rc;
    bornes b = {0};
    if (valeurs(text, n, out, &b) && periode(name ? name : "", text, n, &b, out)) return GC_OK;
    ge_obs_report_free(out);
    return GC_ERR_NOMEM;
}
