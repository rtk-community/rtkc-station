/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_rapport.rs
 * (Unicode, rapports de position collés), m_state.rs (état des chaînes, bascules, contrôle
 * autonome). Les états des chaînes sont écrits par l'écriture JSON du C (st_pipeline_json),
 * dont la parité est celle de l'oracle (st_state). */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include <errno.h>

#include "station/st_state.h"
#include "station/st_unicode.h"

/* ---- Données d'essai (fichiers du dépôt) ------------------------------------------------- */
/* Dossier des données figées du générateur (rapports, chaînes brutes) et racine du dépôt (fichiers
 * lus en place) ; leurs SHA-256 sont vérifiées par station/gel_oracles.sh avant chaque rejeu. */
static const char *dossier_socle(void)
{
    const char *d = getenv("ST_GEL_SOCLE");
    return d && *d ? d : "station/tests/gel-socle";
}
static const char *racine_depot(void)
{
    const char *d = getenv("ST_GEL_RACINE");
    return d && *d ? d : "..";
}

static void lire_fichier(const char *dir, const char *nom, sg_txt *t)
{
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", dir, nom);
    FILE *f = fopen(p, "rb");
    if (!f) {
        fprintf(stderr, "générateur du socle : %s illisible (%s)\n", p, strerror(errno));
        sg_panne("donnée d'essai absente");
    }
    char b[8192];
    size_t r;
    sg_cat_n(t, "", 0);
    while ((r = fread(b, 1, sizeof b, f)) > 0) sg_cat_n(t, b, r);
    fclose(f);
}

void gs_lire_racine(const char *nom, sg_txt *t) { lire_fichier(racine_depot(), nom, t); }

static gs_liste FIX;
static bool fix_lus;

const gs_liste *gs_fixtures(void)
{
    if (fix_lus) return &FIX;
    fix_lus = true;
    sg_txt t = {0};
    lire_fichier(racine_depot(), "deploy/station/station.example.toml", &t);
    gs_lpushs(&FIX, sg_str(&t), t.n);
    sg_free(&t);
    lire_fichier(dossier_socle(), "station-master-quatre-recepteurs.toml", &t);
    gs_lpushs(&FIX, sg_str(&t), t.n);
    sg_free(&t);
    lire_fichier(dossier_socle(), "chaines-brutes.txt", &t);
    size_t k = 0;
    while (k < t.n) {
        char *e;
        unsigned long long n = strtoull(t.s + k, &e, 10);
        if (*e != '\n' || (size_t)(e + 1 - t.s) + n + 1 > t.n) sg_panne("chaines-brutes.txt mal formé");
        k = (size_t)(e + 1 - t.s);
        gs_lpushs(&FIX, t.s + k, (size_t)n);
        k += (size_t)n + 1;
    }
    sg_free(&t);
    return &FIX;
}

[[gnu::destructor]] static void fixtures_libres(void) { gs_lfree(&FIX); }

/* ---- m_rapport::unicode ------------------------------------------------------------------ */
void gs_unicode(void)
{
    for (uint32_t cp = 0; cp <= 0x10FFFF; cp += 256) {
        sb_t i = {0};
        sb_u(&i, cp);
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        uint32_t fin = cp + 256 < 0x110000 ? cp + 256 : 0x110000;
        for (uint32_t k = cp; k < fin; k++) {
            if (k >= 0xD800 && k <= 0xDFFF) continue;
            unsigned char b[4];
            size_t n;
            if (k < 0x80) {
                b[0] = (unsigned char)k;
                n = 1;
            } else if (k < 0x800) {
                b[0] = (unsigned char)(0xC0 | (k >> 6));
                b[1] = (unsigned char)(0x80 | (k & 0x3F));
                n = 2;
            } else if (k < 0x10000) {
                b[0] = (unsigned char)(0xE0 | (k >> 12));
                b[1] = (unsigned char)(0x80 | ((k >> 6) & 0x3F));
                b[2] = (unsigned char)(0x80 | (k & 0x3F));
                n = 3;
            } else {
                b[0] = (unsigned char)(0xF0 | (k >> 18));
                b[1] = (unsigned char)(0x80 | ((k >> 12) & 0x3F));
                b[2] = (unsigned char)(0x80 | ((k >> 6) & 0x3F));
                b[3] = (unsigned char)(0x80 | (k & 0x3F));
                n = 4;
            }
            sg_cat_n(&s, b, n);
        }
        gs_xt(&i, &s);
        gs_cas("st_unicode", &i);
        sg_sb_free(&i);
        sg_free(&s);
    }
}

/* ---- m_rapport::rapport ------------------------------------------------------------------ */
static const char OPUS[] =
    "OPUS SOLUTION REPORT\nSOFTWARE: page5 2008.25\nSOLUTION RUN: 2025-11-02\nANTENNA NAME: TRM59800.00 SCIS\nARP "
    "HEIGHT: 1.500\nREF FRAME: NAD_83(2011)(EPOCH:2010.0000) ITRF2014 (EPOCH:2025.8370)\n X: -1288390.000(m) "
    "0.010(m) -1288391.000(m) 0.010(m)\n Y: -4720786.000(m) 0.020(m) -4720785.000(m) 0.020(m)\n Z: "
    "4079778.000(m) 0.015(m) 4079778.500(m) 0.015(m)\n LAT: 40 0 1.23 0.010(m) 40 0 1.25 0.01(m)\n W LON: 105 "
    "15 39.33 0.01(m)\n EL HGT: 1650.123(m) 0.02(m)\n";

static const char *const LIGNES[40] = {
    "X = 4100000.123", "Y = 310000.456", "Z = 4800000.789", "X: 4218241.0011 Y: 218780.6086 Z: 4763242.5719",
    "x(m) 4218241.0", "Latitude : 48 37 30.87344 N", "Longitude : 2 58 08.42229 E", "Longitude : 2 58 08.42229 W",
    "Hauteur ellipso\xc3\257dale : 170.512 m", "HELL = 170.5", "lat=45.5", "lon: -3.25", "height: 99.9", "RGF93",
    "ETRS89", "ITRF2014", "IGb14", "WGS 84", "NAD83", "Coordonn\xc3\251es ITRF2020 \xc3\xa9poque 2025.8",
    "EPOQUE DES COORDONNEES : 2025.836", "E_N = 0.0041  E_E = 0.0038  E_H = 0.0176", "RESULTATS",
    "POSITION RGF93 (m)", "COORDONNEES GEOGRAPHIQUES ETRS89", "EN-TETE ANTENNE : TRM59800.00 SCIS",
    "EN-TETE ANT H/E/N : 1.5230 0.0 0.0", "L1 N/E/H : 0.0 0.0 0.0", "L2 N/E/H : 0.001 0 0",
    "Date du calcul : 02/11/2025 10:00", "Logiciel : GNSS Software Bernese 5.2", "% program   : RTKPOST ver.2.4.3",
    "% x-ecef(m) y-ecef(m)", "2025/11/02 10:00:00.000 45.1234567 3.1 312.4 1 8",
    "2025/11/02 10:00:01.000 45.1234569 3.1 312.5 2 8", "REF FRAME: ITRF2020(EPOCH:2026.1)",
    "ANTENNA NAME: ADVNULLANTENNA NONE", "ARP HEIGHT: 0.0", "OPUS", "CALCUL EN LIGNE",
};

static const char *const BRUITS[20] = {
    "\xc3\x9f", "\xc5\x89", "\xef\xac\x81", "\xc3\xa9", "\xc4\xb0", "\xc4\xb1", "\xe3\x80\x80", "\xc2\xa0",
    "\xf0\x9f\x98\x80", "\xc7\x85", "\xce\x90", "X", ":", "=", "(M)", ",", "-", "\t",
    "\xc4\xb1\xc4\xb1\xc3\xa9", "\xc5\x89\xc5\x89\xc5\x89",
};

static void alterer(sg_rng *g, const char *src, size_t n, sg_txt *out)
{
    gs_liste l = {0};
    gs_lines(&l, src, n);
    uint64_t m = sg_below(g, 5);
    for (uint64_t q = 0; q < m; q++) {
        if (l.n == 0) gs_lpush(&l);
        size_t k = (size_t)sg_below(g, l.n);
        switch (sg_below(g, 9)) {
        case 0:
            gs_lremove(&l, k);
            break;
        case 1: {
            sg_txt c = {0};
            sg_cat_n(&c, sg_str(&l.v[k]), l.v[k].n);
            gs_linsert(&l, k, sg_str(&c), c.n);
            sg_free(&c);
            break;
        }
        case 2: {
            const char *x = SG_PICK(g, LIGNES);
            gs_linsert(&l, k, x, strlen(x));
            break;
        }
        case 3: {
            ge_ds d = {0};
            st_str_lower_simple(&d, sg_str(&l.v[k]), l.v[k].n);
            sg_vide(&l.v[k]);
            sg_cat_n(&l.v[k], d.s ? d.s : "", d.len);
            ge_ds_free(&d);
            break;
        }
        case 4:
        case 5: {
            const char *s = sg_str(&l.v[k]);
            size_t nc = gs_nchars(s, l.v[k].n);
            size_t at = (size_t)sg_below(g, nc + 1);
            size_t off = gs_charoff(s, l.v[k].n, at);
            sg_txt r = {0};
            sg_cat_n(&r, s, off);
            sg_cat(&r, SG_PICK(g, BRUITS));
            sg_cat_n(&r, s + off, l.v[k].n - off);
            sg_free(&l.v[k]);
            l.v[k] = r;
            break;
        }
        case 6: {
            const char *s = sg_str(&l.v[k]);
            size_t ln = l.v[k].n;
            size_t p = 0;
            while (p < ln && !(s[p] >= '0' && s[p] <= '9')) p++;
            if (p < ln) {
                sg_txt rep = {0};
                switch (sg_below(g, 4)) {
                case 0:
                    gs_f64_display(&rep, sg_f64_in(g, 7e6));
                    break;
                case 1:
                    sg_catf(&rep, "%lld", (long long)sg_range(g, -200, 200));
                    break;
                case 2: {
                    int64_t c = sg_range(g, 1, 400);
                    for (int64_t z = 0; z < c; z++) sg_cat(&rep, "1");
                    break;
                }
                default:
                    gs_f64_fixed(&rep, sg_f64_in(g, 90.0), 3);
                    break;
                }
                sg_txt r = {0};
                sg_cat_n(&r, s, p);
                sg_cat_n(&r, sg_str(&rep), rep.n);
                sg_cat_n(&r, s + p + 1, ln - p - 1);
                sg_free(&rep);
                sg_free(&l.v[k]);
                l.v[k] = r;
            }
            break;
        }
        case 7:
            for (size_t z = 0; z < l.v[k].n; z++)
                if (l.v[k].s[z] == '.') l.v[k].s[z] = ',';
            break;
        default: {
            sg_txt r = {0};
            sg_cat(&r, "  ");
            sg_cat_n(&r, sg_str(&l.v[k]), l.v[k].n);
            sg_free(&l.v[k]);
            l.v[k] = r;
            break;
        }
        }
    }
    const char *sep = sg_chance(g, 1, 8) ? "\r\n" : "\n";
    sg_cat_n(out, "", 0);
    gs_join(&l, sep, out);
    gs_lfree(&l);
}

static void synthese(sg_rng *g, sg_txt *t)
{
    int64_t n = sg_range(g, 1, 12);
    sg_cat_n(t, "", 0);
    for (int64_t k = 0; k < n; k++) {
        if (k) sg_cat(t, "\n");
        sg_cat(t, SG_PICK(g, LIGNES));
    }
}

void gs_rapport(void)
{
    sg_rng g = {0x4A99047ull};
    gs_liste fixes = {0};
    sg_txt t = {0};
    lire_fichier(dossier_socle(), "ign-calcul-gnss-en-ligne.txt", &t);
    gs_lpushs(&fixes, sg_str(&t), t.n);
    sg_free(&t);
    lire_fichier(dossier_socle(), "rtklib.pos", &t);
    gs_lpushs(&fixes, sg_str(&t), t.n);
    sg_free(&t);
    lire_fichier(dossier_socle(), "generique.txt", &t);
    gs_lpushs(&fixes, sg_str(&t), t.n);
    sg_free(&t);
    gs_lpushs(&fixes, OPUS, strlen(OPUS));
    {
        sg_txt r = {0};
        sg_cat_n(&r, sg_str(&fixes.v[0]), fixes.v[0].n);
        gs_replace(&r, "ADVNULLANTENNA   NONE", "TRM59800.00     SCIS");
        gs_replace(&r, "    0.0000     0.0000     0.0000", "    1.5230     0.0000     0.0000");
        gs_lpushs(&fixes, sg_str(&r), r.n);
        sg_free(&r);
    }
    static const char *const AUTRES[] = {
        "Coordonn\xc3\251es ITRF2020 \xc3\xa9poque 2025.8\nX = 4100000.123\nY = 310000.456\nZ = 4800000.789\n",
        "Latitude : 48 37 30.87344 N\nLongitude : 2 58 08.42229 E\nHauteur ellipso\xc3\257dale : 170.512 m\nRGF93",
        "rien d'utile ici",
        "",
    };
    for (size_t k = 0; k < SG_N(AUTRES); k++) gs_lpushs(&fixes, AUTRES[k], strlen(AUTRES[k]));
    {
        sg_txt *x = gs_lpush(&fixes);
        for (int k = 0; k < 512 * 1024 + 1; k++) sg_cat_n(x, "x", 1);
    }
    static const char *const FIN[] = {
        "\xc3\x9fX: 4100000\nY: 310000\nZ: 4800000",
        "\xef\xac\x81X: 4100000\nY= 310000\nZ= 4800000",
        "\xc4\xb1\xc4\xb1\xc3\xa9X: 4100000\nY: 310000\nZ: 4800000",
        "\xc5\x89\xc5\x89\xc5\x89X:\xc3\xa9 4100000\nY: 310000\nZ: 4800000",
        "\xc5\x89\xc5\x89\xc5\x89\xc5\x89X:",
        "Rapport\n\xc4\xb1\xc4\xb1\xc3\xa9Y = 310000.456",
    };
    for (size_t k = 0; k < SG_N(FIN); k++) gs_lpushs(&fixes, FIN[k], strlen(FIN[k]));
    for (size_t k = 0; k < fixes.n; k++) {
        sb_t i = {0};
        gs_xt(&i, &fixes.v[k]);
        gs_cas("st_position_report", &i);
        sg_sb_free(&i);
    }
    size_t lim = fixes.n < 8 ? fixes.n : 8;
    for (size_t k = 0; k < 24000; k++) {
        sg_txt r = {0};
        switch (k % 6) {
        case 0:
        case 1:
        case 2:
            alterer(&g, sg_str(&fixes.v[k % 4]), fixes.v[k % 4].n, &r);
            break;
        case 3:
            alterer(&g, sg_str(&fixes.v[k % lim]), fixes.v[k % lim].n, &r);
            break;
        case 4:
            synthese(&g, &r);
            break;
        default: {
            sg_txt s = {0};
            synthese(&g, &s);
            alterer(&g, sg_str(&s), s.n, &r);
            sg_free(&s);
            break;
        }
        }
        sb_t i = {0};
        gs_xt(&i, &r);
        gs_cas("st_position_report", &i);
        sg_sb_free(&i);
        sg_free(&r);
    }
    gs_lfree(&fixes);
}

/* ---- m_state.rs -------------------------------------------------------------------------- */
static double dec(sg_rng *g, int64_t m, int d)
{
    double p = 1.0;
    for (int k = 0; k < d; k++) p *= 10.0;
    return (double)sg_range(g, -m, m) / p;
}

static const char *const SIGS[8] = {"1C", "2W", "2L", "5Q", "1X", "7Q", "2I", "6I"};

/* BTreeMap<String, f64> : insertion triée, remplacement de la valeur d'une clé présente. */
static void cnr_insert(gs_arena *a, st_cnr **v, size_t *n, const char *k, double x)
{
    size_t p = 0;
    while (p < *n && strcmp((*v)[p].sig, k) < 0) p++;
    if (p < *n && strcmp((*v)[p].sig, k) == 0) {
        (*v)[p].cnr = x;
        return;
    }
    st_cnr *w = gs_agrow(a, *v, *n, sizeof *w);
    memmove(w + p + 1, w + p, (*n - p) * sizeof *w);
    w[p] = (st_cnr){.sig = k, .cnr = x};
    *v = w;
    (*n)++;
}

typedef struct {
    st_sat_view *v;
    size_t n;
} ciel_t;

static void ciel(sg_rng *g, gs_arena *a, size_t n, ciel_t *c)
{
    c->v = gs_alloc(a, (n ? n : 1) * sizeof *c->v);
    c->n = n;
    for (size_t q = 0; q < n; q++) {
        static const char *const SYS[] = {"G", "R", "E", "C"};
        const char *sys = SG_PICK(g, SYS);
        char sat[16];
        snprintf(sat, sizeof sat, "%s%02lld", sys, (long long)sg_range(g, 1, 36));
        st_cnr *cv = nullptr;
        size_t nc = 0;
        uint64_t m = sg_below(g, 4);
        for (uint64_t k = 0; k < m; k++) {
            const char *sig = SG_PICK(g, SIGS);
            double x = (double)sg_range(g, 200, 520) / 10.0;
            cnr_insert(a, &cv, &nc, sig, x);
        }
        st_sat_view *s = &c->v[q];
        s->sat = gs_strdup(a, sat, strlen(sat));
        s->sys = sys;
        s->has_az = !sg_chance(g, 1, 6);
        if (s->has_az) s->az = (double)sg_range(g, 0, 3599) / 10.0;
        s->has_el = !sg_chance(g, 1, 6);
        if (s->has_el) s->el = (double)sg_range(g, -50, 900) / 10.0;
        s->cnr = cv;
        s->n_cnr = nc;
    }
}

static void variante(sg_rng *g, gs_arena *a, const ciel_t *s, ciel_t *out)
{
    uint64_t mode = sg_below(g, 4);
    static const char *const BAND[] = {"1", "2", "5"};
    const char *band = SG_PICK(g, BAND);
    bool *garde = gs_alloc(a, (s->n ? s->n : 1) * sizeof *garde);
    for (size_t k = 0; k < s->n; k++) garde[k] = mode != 2 || sg_chance(g, 1, 2);
    out->v = gs_alloc(a, (s->n ? s->n : 1) * sizeof *out->v);
    out->n = 0;
    for (size_t k = 0; k < s->n; k++) {
        if (!garde[k]) continue;
        st_sat_view y = s->v[k];
        st_cnr *cv = gs_alloc(a, (y.n_cnr ? y.n_cnr : 1) * sizeof *cv);
        if (y.n_cnr) memcpy(cv, y.cnr, y.n_cnr * sizeof *cv);
        for (size_t j = 0; j < y.n_cnr; j++) {
            if (mode == 0) continue;
            if (mode == 1 && cv[j].sig[0] == band[0]) {
                cv[j].cnr = round((cv[j].cnr - 6.5) * 10.0) / 10.0;
            } else {
                double d = (double)sg_range(g, -10, 10) / 10.0;
                cv[j].cnr = round((cv[j].cnr + d) * 10.0) / 10.0;
            }
        }
        y.cnr = cv;
        out->v[out->n++] = y;
    }
}

static const char *const ETATS_IN[8] = {"connecting", "receiving", "silent", "error", "absent", "disabled", "maintenance", ""};
static const char *const ETATS_OUT[12] = {"waiting_data", "connecting", "connected", "retry", "auth_refused", "not_found",
                                          "conflict", "listening", "writing", "error", "disabled", "x"};

static bool opt_i(sg_rng *g, int64_t now, int64_t *v)
{
    switch (sg_below(g, 5)) {
    case 0:
        return false;
    case 1: {
        const int64_t P[] = {INT64_MIN, INT64_MAX, 0, now, now - 5000, now - 4999, now + 1};
        *v = SG_PICK(g, P);
        return true;
    }
    default:
        *v = now - sg_range(g, -100, 9000);
        return true;
    }
}

static char *chaine_a(sg_rng *g, gs_arena *a, uint64_t max)
{
    sg_txt t = {0};
    sg_chaine(g, max, &t);
    char *r = gs_adup(a, &t);
    sg_free(&t);
    return r;
}

static void entree(sg_rng *g, gs_arena *a, int64_t now, st_input_status *i)
{
    *i = (st_input_status){0};
    i->label = chaine_a(g, a, 6);
    i->state = SG_PICK(g, ETATS_IN);
    uint64_t x = sg_next(g);
    i->bytes = x >> sg_below(g, 64);
    i->frames = sg_below(g, 100000);
    i->crc_errors = sg_below(g, 10);
    i->discarded_bytes = sg_below(g, 1000);
    i->has_last_frame_ms = opt_i(g, now, &i->last_frame_ms);
    i->has_state_since_ms = opt_i(g, now, &i->state_since_ms);
    i->connections = sg_below(g, 50);
    i->last_error = sg_chance(g, 1, 3) ? chaine_a(g, a, 8) : nullptr;
    i->ubx = sg_chance(g, 1, 2);
    i->sbf = sg_chance(g, 1, 2);
    if (sg_chance(g, 1, 3)) {
        i->has_rx_health = true;
        ge_rx_health *h = &i->rx_health;
        static const ge_antenna_state AN[] = {GE_ANT_OK, GE_ANT_SHORT, GE_ANT_OPEN, GE_ANT_NO_CURRENT, GE_ANT_UNKNOWN};
        h->antenna = SG_PICK(g, AN);
        h->has_temperature = sg_chance(g, 1, 2);
        if (h->has_temperature) h->temperature_c = dec(g, 1500, 1);
        h->has_cpu_load = sg_chance(g, 1, 2);
        if (h->has_cpu_load) h->cpu_load_pct = (uint8_t)sg_below(g, 256);
        h->cpu_overload = sg_chance(g, 1, 2);
        h->has_jamming = sg_chance(g, 1, 2);
        if (h->has_jamming) h->jamming = (uint8_t)sg_below(g, 4);
        h->has_uptime = sg_chance(g, 1, 2);
        if (h->has_uptime) h->uptime_s = (uint32_t)sg_next(g);
        i->has_rx_health_ms = opt_i(g, now, &i->rx_health_ms);
    }
    i->antenna_seen_ok = sg_chance(g, 1, 2);
}

static void sortie(sg_rng *g, gs_arena *a, st_output_status *o)
{
    *o = (st_output_status){0};
    o->label = chaine_a(g, a, 6);
    static const char *const K[] = {"ntrip", "ntrip_caster", "serial", "tcp_server", "file", "rinex"};
    o->kind = SG_PICK(g, K);
    o->name = sg_chance(g, 1, 2) ? chaine_a(g, a, 5) : nullptr;
    static const char *const A[] = {"declared", "null"};
    o->antenna = SG_PICK(g, A);
    o->state = SG_PICK(g, ETATS_OUT);
    o->has_connected_since_ms = sg_chance(g, 1, 2);
    if (o->has_connected_since_ms) o->connected_since_ms = (int64_t)sg_next(g);
    o->bytes_sent = sg_next(g);
    o->frames_sent = sg_below(g, 1u << 20);
    o->sessions = sg_below(g, 100);
    o->has_next_retry_ms = sg_chance(g, 1, 2);
    if (o->has_next_retry_ms) o->next_retry_ms = (int64_t)sg_next(g) >> 4;
    o->last_error = sg_chance(g, 1, 3) ? chaine_a(g, a, 8) : nullptr;
    o->conflict_hint = sg_chance(g, 1, 2);
    o->lagged_frames = sg_below(g, 10);
    o->clients = (size_t)sg_below(g, 9);
}

static void chaine(sg_rng *g, gs_arena *a, int64_t now, size_t k, const ciel_t *sky, const char *group,
                   st_pipeline_status *p)
{
    *p = (st_pipeline_status){0};
    uint64_t n_in = sg_below(g, 4);
    st_type_stat *ty = nullptr;
    size_t nty = 0;
    uint64_t m = sg_below(g, 5);
    for (uint64_t q = 0; q < m; q++) {
        static const uint16_t T[] = {1005, 1077, 1087, 1097, 1127, 1230, 4094, 0, 65535};
        uint16_t t = SG_PICK(g, T);
        st_type_stat v = {.type = t};
        v.count = sg_below(g, 1000);
        v.last_ms = (int64_t)sg_next(g);
        size_t pos = 0;
        while (pos < nty && ty[pos].type < t) pos++;
        if (pos < nty && ty[pos].type == t) {
            ty[pos] = v;
        } else {
            st_type_stat *w = gs_agrow(a, ty, nty, sizeof *w);
            memmove(w + pos + 1, w + pos, (nty - pos) * sizeof *w);
            w[pos] = v;
            ty = w;
            nty++;
        }
    }
    st_obs_summary *o = &p->obs;
    st_count_entry *sats = nullptr;
    size_t nsats = 0;
    m = sg_below(g, 4);
    for (uint64_t q = 0; q < m; q++) {
        static const char *const S[] = {"G", "R", "E", "C", "J", "\xc3\xa9"};
        const char *key = SG_PICK(g, S);
        size_t v = (size_t)sg_below(g, 40);
        size_t pos = 0;
        while (pos < nsats && strcmp(sats[pos].key, key) < 0) pos++;
        if (pos < nsats && strcmp(sats[pos].key, key) == 0) {
            sats[pos].n = v;
        } else {
            st_count_entry *w = gs_agrow(a, sats, nsats, sizeof *w);
            memmove(w + pos + 1, w + pos, (nsats - pos) * sizeof *w);
            w[pos] = (st_count_entry){.key = key, .n = v};
            sats = w;
            nsats++;
        }
    }
    st_bands_entry *bands = nullptr;
    size_t nb = 0;
    m = sg_below(g, 3);
    for (uint64_t q = 0; q < m; q++) {
        static const char *const S[] = {"G", "R", "E"};
        static const char *const L[] = {"L1", "L2", "L5"};
        const char *key = SG_PICK(g, S);
        uint64_t c = sg_below(g, 3);
        const char **v = gs_alloc(a, (c ? c : 1) * sizeof *v);
        for (uint64_t z = 0; z < c; z++) v[z] = SG_PICK(g, L);
        size_t pos = 0;
        while (pos < nb && strcmp(bands[pos].key, key) < 0) pos++;
        if (pos < nb && strcmp(bands[pos].key, key) == 0) {
            bands[pos].bands = v;
            bands[pos].n = c;
        } else {
            st_bands_entry *w = gs_agrow(a, bands, nb, sizeof *w);
            memmove(w + pos + 1, w + pos, (nb - pos) * sizeof *w);
            w[pos] = (st_bands_entry){.key = key, .bands = v, .n = c};
            bands = w;
            nb++;
        }
    }
    o->satellites = sats;
    o->n_satellites = nsats;
    o->bands = bands;
    o->n_bands = nb;
    o->has_latency_ms = opt_i(g, 0, &o->latency_ms);
    o->has_station_id = sg_chance(g, 1, 2);
    if (o->has_station_id) o->station_id = (uint16_t)sg_below(g, 4096);
    if (sg_chance(g, 1, 2)) {
        static const char *const P[] = {"receiver", "declared", "injected"};
        o->position_source = SG_PICK(g, P);
    }
    o->has_receiver_offset_m = sg_chance(g, 1, 2);
    if (o->has_receiver_offset_m) o->receiver_offset_m = fabs(dec(g, 100000, 3));
    o->hardware_declared = sg_chance(g, 1, 2);

    sg_txt id = {0};
    sg_catf(&id, "p%zu", k);
    sg_chaine(g, 2, &id);
    p->id = gs_adup(a, &id);
    sg_free(&id);
    p->position_declared = sg_chance(g, 1, 2);
    switch (sg_below(g, 5)) {
    case 0:
        break;
    case 1:
        p->has_active_input = true;
        p->active_input = (size_t)sg_below(g, 5);
        break;
    default:
        p->has_active_input = true;
        p->active_input = 0;
        break;
    }
    st_input_status *ins = gs_alloc(a, (n_in ? n_in : 1) * sizeof *ins);
    for (uint64_t q = 0; q < n_in; q++) entree(g, a, now, &ins[q]);
    p->inputs = ins;
    p->n_inputs = (size_t)n_in;
    uint64_t n_out = sg_below(g, 4);
    st_output_status *outs = gs_alloc(a, (n_out ? n_out : 1) * sizeof *outs);
    for (uint64_t q = 0; q < n_out; q++) sortie(g, a, &outs[q]);
    p->outputs = outs;
    p->n_outputs = (size_t)n_out;
    p->frames_out = sg_next(g);
    p->filtered = sg_below(g, 100);
    p->rewritten = sg_below(g, 100);
    p->injected = sg_below(g, 100);
    p->standby_frames = sg_below(g, 100);
    p->switches = sg_below(g, 100);
    p->switch_times_ms = gs_alloc(a, 256 * sizeof(int64_t));
    p->types = ty;
    p->n_types = nty;
    p->sky = sky->v;
    p->n_sky = sky->n;
    if (sg_chance(g, 1, 2)) {
        static const char *const P[] = {"declared", "receiver"};
        p->sky_position = SG_PICK(g, P);
    }
    if (sg_chance(g, 1, 2)) {
        p->has_autonomous = true;
        p->autonomous_position.median_enu_m[0] = dec(g, 100000, 3);
        p->autonomous_position.median_enu_m[1] = dec(g, 100000, 3);
        p->autonomous_position.median_enu_m[2] = dec(g, 100000, 3);
        p->autonomous_position.n_solutions = (size_t)sg_below(g, 121);
        p->autonomous_position.last_solution_ms = (int64_t)sg_next(g);
    }
    p->antenna_group = group;
    if (sg_chance(g, 1, 4)) {
        p->has_complete = true;
        uint64_t nf = sg_below(g, 3);
        const char **from = gs_alloc(a, (nf ? nf : 1) * sizeof *from);
        for (uint64_t q = 0; q < nf; q++) from[q] = chaine_a(g, a, 3);
        uint64_t nm = sg_below(g, 3);
        uint32_t *miss = gs_alloc(a, (nm ? nm : 1) * sizeof *miss);
        static const uint32_t C[] = {'G', 'R', 'E', 0xE9};
        for (uint64_t q = 0; q < nm; q++) miss[q] = SG_PICK(g, C);
        p->complete.from = from;
        p->complete.n_from = (size_t)nf;
        p->complete.missing = miss;
        p->complete.n_missing = (size_t)nm;
        p->complete.added = sg_below(g, 1000);
    }
}

void gs_state(void)
{
    sg_rng g = {0x57A7Eull};
    for (int c = 0; c < 6000; c++) {
        gs_arena a = {0};
        int64_t now = 1700000000000ll + sg_range(&g, 0, 1000000);
        size_t n = (size_t)sg_below(&g, 6);
        size_t nb = (size_t)sg_range(&g, 0, 40);
        ciel_t base;
        ciel(&g, &a, nb, &base);
        st_pipeline_status *pipes = gs_alloc(&a, (n ? n : 1) * sizeof *pipes);
        for (size_t k = 0; k < n; k++) {
            const char *grp = nullptr;
            switch (sg_below(&g, 4)) {
            case 0:
                break;
            case 1:
                grp = chaine_a(&g, &a, 2);
                break;
            default: {
                static const char *const G[] = {"ant", "toit"};
                grp = SG_PICK(&g, G);
                break;
            }
            }
            ciel_t sky = {0};
            switch (sg_below(&g, 4)) {
            case 0:
                break;
            case 1: {
                size_t m = (size_t)sg_range(&g, 0, 30);
                ciel(&g, &a, m, &sky);
                break;
            }
            default:
                variante(&g, &a, &base, &sky);
                break;
            }
            chaine(&g, &a, now, k, &sky, grp, &pipes[k]);
        }
        ge_ds d = {0};
        ge_ds_catn(&d, "[", 1);
        for (size_t k = 0; k < n; k++) {
            if (k) ge_ds_catn(&d, ",", 1);
            st_pipeline_json(&d, &pipes[k]);
        }
        ge_ds_catn(&d, "]", 1);
        sb_t i = {0};
        sb_x(&i, d.s, d.len);
        sb_i(&i, now);
        gs_cas("st_state", &i);
        sg_sb_free(&i);
        ge_ds_free(&d);
        gs_afree(&a);
    }
    for (int c = 0; c < 2000; c++) {
        gs_arena a = {0};
        ciel_t vide = {0};
        st_pipeline_status p;
        chaine(&g, &a, 0, 0, &vide, nullptr, &p);
        int64_t n = sg_range(&g, 1, 260);
        int64_t t = sg_range(&g, -1000, 1000000);
        sb_t i = {0};
        sb_u(&i, p.switches);
        sb_i(&i, n);
        for (int64_t q = 0; q < n; q++) {
            static const int64_t D[] = {0, 1, 1000, 60000, 1800000, 3600000, -5};
            int64_t d = SG_PICK(&g, D);
            int64_t r;
            t = __builtin_add_overflow(t, d, &r) ? (d > 0 ? INT64_MAX : INT64_MIN) : r;
            int64_t qq = t + sg_range(&g, -10, 4000000);
            sb_i(&i, t);
            sb_i(&i, qq);
        }
        gs_cas("st_note_switch", &i);
        sg_sb_free(&i);
        gs_afree(&a);
    }
}

void gs_autonomous(void)
{
    sg_rng g = {0xA070ull};
    for (int k = 0; k < 3000; k++) {
        int64_t n = sg_range(&g, 1, 300);
        static const int64_t T0[] = {0, -100000, 1700000000000ll, INT64_MAX - 100000000};
        int64_t t = SG_PICK(&g, T0);
        sb_t i = {0};
        sb_i(&i, n);
        for (int64_t q = 0; q < n; q++) {
            static const int64_t D[] = {0, 1, 29999, 30000, 31000, 60001, 3600000, -1, -40000};
            int64_t d = SG_PICK(&g, D);
            int64_t r;
            t = __builtin_add_overflow(t, d, &r) ? (d > 0 ? INT64_MAX : INT64_MIN) : r;
            switch (sg_below(&g, 3)) {
            case 0:
                sb_u(&i, 0);
                sb_i(&i, t);
                break;
            case 1: {
                int64_t tt = sg_chance(&g, 1, 5) ? t - 1 : t;
                double e[3];
                switch (sg_below(&g, 6)) {
                case 0:
                    e[0] = sg_bits(0x7ff8000000000000ull);
                    e[1] = 0.0;
                    e[2] = 0.0;
                    break;
                case 1:
                    e[0] = sg_bits(0x7ff0000000000000ull);
                    e[1] = 1.0;
                    e[2] = 1.0;
                    break;
                default:
                    if (k % 2 == 0) {
                        e[0] = dec(&g, 300, 1);
                        e[1] = dec(&g, 300, 1);
                        e[2] = dec(&g, 300, 1);
                    } else {
                        e[0] = sg_f64_any(&g);
                        e[1] = sg_f64_in(&g, 10.0);
                        e[2] = -0.0;
                    }
                    break;
                }
                sb_u(&i, 1);
                sb_i(&i, tt);
                sb_f(&i, e[0]);
                sb_f(&i, e[1]);
                sb_f(&i, e[2]);
                break;
            }
            default:
                sb_u(&i, 2);
                sb_i(&i, t);
                break;
            }
        }
        gs_cas("st_autonomous", &i);
        sg_sb_free(&i);
    }
}
