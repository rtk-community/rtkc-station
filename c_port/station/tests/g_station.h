/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (oracle-station), sans Rust (sortie du Rust,
 * étape 8 : c_port/station/gel-oracles/README.md). Outils communs aux fichiers g_station*.c :
 * sortie des cas, écritures de Rust (`{}`, `{:e}`, `{:?}` d'un f64), listes de chaînes. */
#ifndef ST_G_STATION_H
#define ST_G_STATION_H

#include "st_test/sgel_json.h"

extern sg_sortie GS_O;

/* Écrit le cas « nom<TAB>entrée<TAB> » et vide l'entrée. */
static inline void gs_cas(const char *nom, sb_t *i) { sg_cas(&GS_O, nom, i); }

/* Chaîne du texte t en jeton `x…`. */
static inline void gs_xt(sb_t *b, const sg_txt *t) { sb_x(b, sg_str(t), t->n); }

static inline void gs_f64_display_fini(sg_txt *t, double v);

/* `format!("{}", v)` de tout f64 (NaN, inf, -inf compris). */
static inline void gs_f64_display(sg_txt *t, double v)
{
    if (isnan(v))
        sg_cat(t, "NaN");
    else if (isinf(v))
        sg_cat(t, v > 0 ? "inf" : "-inf");
    else
        gs_f64_display_fini(t, v);
}

/* Chiffres les plus courts de |v| fini non nul, comme flt2dec de Rust (format_shortest de
 * Dragon) : premier nombre de chiffres p où l'un des deux voisins à p chiffres (par défaut, par
 * excès) se relit en v ; si les deux, le plus proche, et l'excès à égalité. dig (sans point), nd
 * chiffres, exposant décimal du premier chiffre. */
static inline void gs_f64_digits(double v, char dig[32], int *nd, int *e)
{
    static char ex[800];
    double a = fabs(v);
    snprintf(ex, sizeof ex, "%.770e", a);
    char *ep = strchr(ex, 'e');
    int e0 = atoi(ep + 1);
    char all[780];
    int na = 0;
    for (char *q = ex; q < ep; q++)
        if (*q != '.') all[na++] = *q;
    for (int p = 1; p <= 17; p++) {
        char lo[32], hi[32];
        memcpy(lo, all, (size_t)p);
        memcpy(hi, all, (size_t)p);
        int ehi = e0;
        int k = p - 1;
        while (k >= 0 && hi[k] == '9') hi[k--] = '0';
        if (k >= 0)
            hi[k]++;
        else {
            memmove(hi + 1, hi, (size_t)p - 1);
            hi[0] = '1';
            ehi++;
        }
        bool exact = true;
        for (int q = p; q < na; q++)
            if (all[q] != '0') exact = false;
        char bl[64];
        snprintf(bl, sizeof bl, "0.%.*se%d", p, lo, e0 + 1);
        bool okl = strtod(bl, nullptr) == a;
        snprintf(bl, sizeof bl, "0.%.*se%d", p, hi, ehi + 1);
        bool okh = !exact && strtod(bl, nullptr) == a;
        if (!okl && !okh) continue;
        bool up;
        if (okl && okh) {
            /* reste comparé à 5000… */
            int c = 0;
            if (p < na) {
                if (all[p] > '5')
                    c = 1;
                else if (all[p] < '5')
                    c = -1;
                else {
                    for (int q = p + 1; q < na; q++)
                        if (all[q] != '0') {
                            c = 1;
                            break;
                        }
                }
            } else
                c = -1;
            up = c >= 0;
        } else
            up = okh;
        const char *src = up ? hi : lo;
        int n = p;
        memcpy(dig, src, (size_t)n);
        while (n > 1 && dig[n - 1] == '0') n--;
        dig[n] = 0;
        *nd = n;
        *e = up ? ehi : e0;
        return;
    }
    sg_panne("chiffres d'un f64");
}

/* `format!("{}", v)` d'un f64 fini (Display de Rust, chiffres de gs_f64_digits). */
static inline void gs_f64_display_fini(sg_txt *t, double v)
{
    if (v == 0.0) {
        sg_cat(t, signbit(v) ? "-0" : "0");
        return;
    }
    char dig[32];
    int nd, e;
    gs_f64_digits(v, dig, &nd, &e);
    if (signbit(v)) sg_cat(t, "-");
    if (e >= nd - 1) {
        sg_cat_n(t, dig, (size_t)nd);
        for (int z = 0; z < e - (nd - 1); z++) sg_cat(t, "0");
    } else if (e >= 0) {
        sg_cat_n(t, dig, (size_t)e + 1);
        sg_cat(t, ".");
        sg_cat_n(t, dig + e + 1, (size_t)(nd - e - 1));
    } else {
        sg_cat(t, "0.");
        for (int z = 0; z < -e - 1; z++) sg_cat(t, "0");
        sg_cat_n(t, dig, (size_t)nd);
    }
}

/* `format!("{:e}", v)` (LowerExp de Rust : « 1.5e-7 », « 1e0 », « -0e0 »). */
static inline void gs_f64_lexp(sg_txt *t, double v)
{
    if (isnan(v)) {
        sg_cat(t, "NaN");
        return;
    }
    if (isinf(v)) {
        sg_cat(t, v > 0 ? "inf" : "-inf");
        return;
    }
    if (signbit(v)) sg_cat(t, "-");
    if (v == 0.0) {
        sg_cat(t, "0e0");
        return;
    }
    char dig[32];
    int nd, e;
    gs_f64_digits(v, dig, &nd, &e);
    sg_cat_n(t, dig, 1);
    if (nd > 1) {
        sg_cat(t, ".");
        sg_cat_n(t, dig + 1, (size_t)nd - 1);
    }
    sg_catf(t, "e%d", e);
}

/* `format!("{:?}", v)` (Debug de Rust : « 1.0 », exposant hors de [1e-4, 1e16)). */
static inline void gs_f64_debug(sg_txt *t, double v)
{
    if (isnan(v) || isinf(v)) {
        gs_f64_display(t, v);
        return;
    }
    double a = fabs(v);
    if (a != 0.0 && (a < 1e-4 || a >= 1e16)) {
        gs_f64_lexp(t, v);
        return;
    }
    size_t avant = t->n;
    gs_f64_display_fini(t, v);
    if (!memchr(t->s + avant, '.', t->n - avant)) sg_cat(t, ".0");
}

/* `format!("{:.N}", v)` (arrondi au plus près, pair : comme printf sur un f64 exact). */
static inline void gs_f64_fixed(sg_txt *t, double v, int n)
{
    if (isnan(v) || isinf(v)) {
        gs_f64_display(t, v);
        return;
    }
    sg_catf(t, "%.*f", n, v);
}

/* Texte : remplacer toutes les occurrences de a par b. */
static inline void gs_replace(sg_txt *t, const char *a, const char *b)
{
    size_t la = strlen(a);
    if (!la || !t->n) return;
    sg_txt r = {0};
    sg_cat_n(&r, "", 0);
    size_t k = 0;
    while (k < t->n) {
        if (k + la <= t->n && memcmp(t->s + k, a, la) == 0) {
            sg_cat(&r, b);
            k += la;
        } else {
            sg_cat_n(&r, t->s + k, 1);
            k++;
        }
    }
    sg_free(t);
    *t = r;
}

/* Retire chaque caractère (UTF-8) de la liste `cs` (« replace([..], "") »). */
static inline void gs_retire(sg_txt *t, const char *const *cs, size_t ncs)
{
    if (!t->n) return;
    sg_txt r = {0};
    sg_cat_n(&r, "", 0);
    size_t k = 0;
    while (k < t->n) {
        bool hit = false;
        for (size_t c = 0; c < ncs; c++) {
            size_t l = strlen(cs[c]);
            if (k + l <= t->n && memcmp(t->s + k, cs[c], l) == 0) {
                k += l;
                hit = true;
                break;
            }
        }
        if (!hit) {
            sg_cat_n(&r, t->s + k, 1);
            k++;
        }
    }
    sg_free(t);
    *t = r;
}

/* Longueur en octets du caractère UTF-8 qui commence en p (texte valide). */
static inline size_t gs_u8len(unsigned char c) { return c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4; }

/* Nombre de caractères (points de code) d'un texte UTF-8 valide. */
static inline size_t gs_nchars(const char *s, size_t n)
{
    size_t c = 0;
    for (size_t k = 0; k < n; k += gs_u8len((unsigned char)s[k])) c++;
    return c;
}
/* Décalage en octets du caractère d'indice ci. */
static inline size_t gs_charoff(const char *s, size_t n, size_t ci)
{
    size_t k = 0;
    while (ci-- && k < n) k += gs_u8len((unsigned char)s[k]);
    return k;
}

/* Liste de textes (lignes, morceaux). */
typedef struct {
    sg_txt *v;
    size_t n, cap;
} gs_liste;

static inline sg_txt *gs_lpush(gs_liste *l)
{
    if (l->n == l->cap) {
        size_t c = l->cap ? l->cap * 2 : 16;
        sg_txt *v = realloc(l->v, c * sizeof *v);
        if (!v) sg_panne("mémoire");
        l->v = v;
        l->cap = c;
    }
    l->v[l->n] = (sg_txt){0};
    sg_cat_n(&l->v[l->n], "", 0);
    return &l->v[l->n++];
}
static inline void gs_lpushs(gs_liste *l, const char *s, size_t n) { sg_cat_n(gs_lpush(l), s, n); }
static inline void gs_linsert(gs_liste *l, size_t at, const char *s, size_t n)
{
    gs_lpush(l);
    sg_txt x = l->v[l->n - 1];
    memmove(l->v + at + 1, l->v + at, (l->n - 1 - at) * sizeof *l->v);
    l->v[at] = x;
    sg_cat_n(&l->v[at], s, n);
}
static inline void gs_lremove(gs_liste *l, size_t at)
{
    sg_free(&l->v[at]);
    memmove(l->v + at, l->v + at + 1, (l->n - at - 1) * sizeof *l->v);
    l->n--;
}
static inline void gs_lfree(gs_liste *l)
{
    for (size_t k = 0; k < l->n; k++) sg_free(&l->v[k]);
    free(l->v);
    *l = (gs_liste){0};
}
/* `str::lines()` : coupe sur \n ; retire le \r d'une ligne finie par \r\n (pas celui d'une
 * dernière ligne sans \n) ; pas de ligne vide finale. */
static inline void gs_lines(gs_liste *l, const char *s, size_t n)
{
    size_t k = 0;
    while (k < n) {
        const char *e = memchr(s + k, '\n', n - k);
        size_t m = e ? (size_t)(e - (s + k)) : n - k;
        size_t mm = m;
        if (e && mm && s[k + mm - 1] == '\r') mm--;
        gs_lpushs(l, s + k, mm);
        k += m + (e ? 1 : 0);
    }
}
/* `join(sep)`. */
static inline void gs_join(const gs_liste *l, const char *sep, sg_txt *t)
{
    for (size_t k = 0; k < l->n; k++) {
        if (k) sg_cat(t, sep);
        sg_cat_n(t, sg_str(&l->v[k]), l->v[k].n);
    }
}

/* Allocations d'un cas, libérées ensemble. */
typedef struct {
    void **p;
    size_t n, cap;
} gs_arena;
static inline void *gs_alloc(gs_arena *a, size_t n)
{
    if (a->n == a->cap) {
        size_t c = a->cap ? a->cap * 2 : 64;
        void **q = realloc(a->p, c * sizeof *q);
        if (!q) sg_panne("mémoire");
        a->p = q;
        a->cap = c;
    }
    void *r = calloc(1, n ? n : 1);
    if (!r) sg_panne("mémoire");
    a->p[a->n++] = r;
    return r;
}
static inline char *gs_strdup(gs_arena *a, const char *s, size_t n)
{
    char *r = gs_alloc(a, n + 1);
    memcpy(r, s, n);
    return r;
}
static inline char *gs_adup(gs_arena *a, const sg_txt *t) { return gs_strdup(a, sg_str(t), t->n); }
static inline void gs_afree(gs_arena *a)
{
    for (size_t k = 0; k < a->n; k++) free(a->p[k]);
    free(a->p);
    *a = (gs_arena){0};
}
/* Agrandit un tableau de l'arène (copie) : rend le nouveau. */
static inline void *gs_agrow(gs_arena *a, void *old, size_t n_old, size_t elt)
{
    void *r = gs_alloc(a, (n_old + 1) * elt);
    if (n_old) memcpy(r, old, n_old * elt);
    return r;
}

/* Parties des fichiers g_station*.c, dans l'ordre de oracle-station/src/main.rs. */
void gs_json(void);
void gs_backoff(void);
void gs_capacity(void);
void gs_redact(void);
void gs_reports(void);
void gs_unicode(void);
void gs_rapport(void);
void gs_state(void);
void gs_autonomous(void);
void gs_sky(void);
void gs_flux(void);
void gs_sigqual(void);
void gs_etats(void);
void gs_lifecycle(void);
void gs_toml(void);
void gs_config(void);
void gs_valid(void);
void gs_garde(void);
void gs_position(void);
void gs_files(void);
void gs_ubx(void);
void gs_mode(void);
void gs_secret(void);
void gs_records(void);
void gs_correction(void);
void gs_tedit(void);
void gs_reecriture(void);
void gs_settings(void);
void gs_url(void);
void gs_intent(void);
void gs_keyrot(void);
void gs_rinex(void);

/* Partagés entre parties. */
void gs_phrase(sg_rng *g, sg_txt *t);                 /* m_texte::phrase */
void gs_toml_document(sg_rng *g, sg_txt *t);          /* m_toml::document */
void gs_toml_alterer(sg_rng *g, const char *s, size_t n, sg_txt *t); /* m_toml::alterer */
/* m_toml::fixtures (fichiers du dépôt et chaînes brutes des essais du crate). */
const gs_liste *gs_fixtures(void);
void gs_toml_tables(sg_rng *g, sg_txt *t);            /* m_toml::tables */
void gs_tedit_doc_station(sg_rng *g, bool propre, sg_txt *t); /* m_tedit::doc_station_opt */
void gs_valid_document(sg_rng *g, sg_txt *t);         /* m_valid::document */
void gs_lire_racine(const char *nom, sg_txt *t);      /* fichier du dépôt, lu en place */
void gs_correction_date(sg_rng *g, sg_txt *s);        /* m_correction::date */

#endif
