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

/* Lignes de satellites : largeur de chaque valeur. */
static bool valeurs(const char *t, size_t n, ge_obs_report *r)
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

/* Période annoncée par le nom long : « …_R_AAAAJJJHHMM_01H_… » (ou 01D). */
static bool periode_du_nom(const char *name, ge_epoch *debut, double *duree)
{
    for (const char *p = name; (p = strstr(p, "_R_")); p++) {
        ligne c = {p + 3, strnlen(p + 3, 16)};
        unsigned an, jour, h, mi;
        if (c.n < 16 || c.p[11] != '_' || c.p[15] != '_') continue;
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

/* « AAAA-MM-JJ hh:mm:ss… » de ge_check_obs, en temps GPS. */
static bool date_du_rapport(const ge_string *s, ge_epoch *t)
{
    ligne l = {s->s, s->len};
    unsigned v[6];
    static const size_t A[6] = {0, 5, 8, 11, 14, 17};
    if (l.n < 19) return false;
    for (int k = 0; k < 6; k++)
        if (!colonnes(l, A[k], A[k] + (k ? 2 : 4), &v[k])) return false;
    *t = ge_epoch_from_gps_civil((int64_t)v[0], v[1], v[2], v[3], v[4], (double)v[5]);
    return true;
}

static bool periode(const char *name, ge_obs_report *r)
{
    ge_epoch debut, un, der;
    double duree;
    if (!periode_du_nom(name, &debut, &duree) || !date_du_rapport(&r->first, &un) || !date_du_rapport(&r->last, &der))
        return true;
    double tete = ge_epoch_diff(un, debut), queue = duree - ge_epoch_diff(der, debut);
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
    } else {
        /* Époques possibles avant la première et après la dernière, au pas du fichier. */
        double pas = r->has_interval && r->interval_s > 0.0 ? r->interval_s : 1.0;
        double avant = floor(tete / pas), apres = ceil(queue / pas) - 1.0;
        if (avant + apres < 1.0) return true;
        st_ds_printf(&d,
                     "période annoncée par le nom incomplète : %.0f époque(s) absente(s) au début, %.0f à la fin",
                     avant, apres);
    }
    if (constat(r, GE_LEVEL_WARNING, 0, &d)) return true;
    ge_ds_free(&d);
    return false;
}

int st_rinex_controle(const char *name, const char *text, size_t n, ge_obs_report *out)
{
    int rc = ge_check_obs(text, n, out);
    if (rc != GC_OK || !out->epochs || !n) return rc;
    if (valeurs(text, n, out) && periode(name ? name : "", out)) return GC_OK;
    ge_obs_report_free(out);
    return GC_ERR_NOMEM;
}
