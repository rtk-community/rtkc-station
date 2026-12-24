/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C : exactitude du contenu des fichiers RINEX. Passage de minuit UTC avec
 * GLONASS (vraie tâche de sortie, puis tampons fabriqués), pertes de verrouillage (LLI), phase
 * GLONASS des MSM4, contrôle d'un fichier coupé ou incomplet.
 * Rien n'est repris du code éprouvé pour les valeurs attendues : messages MSM écrits bit à bit ici,
 * dates attendues par gmtime_r (temps GPS = UTC + 18 s), phase recalculée depuis la distance. */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <time.h>

#include <event2/event.h>

#include "gnss_codec/gc_frame.h"
#include "srx_th.h"
#include "station/st_rinex_controle.h"
#include "station/st_rinex_run.h"

#define JOUR 1793491200LL /* 2026-11-01T00:00:00Z */
#define GPS_UTC 18
#define DISTANCE_M 21e6

typedef struct {
    uint8_t b[128];
    size_t bit;
} bits;

static void met(bits *w, uint64_t v, unsigned n)
{
    while (n--) {
        if ((v >> n) & 1) w->b[w->bit / 8] |= (uint8_t)(0x80u >> (w->bit % 8));
        w->bit++;
    }
}

/* Un satellite, un signal (1C). `lock` : indicateur DF402 (MSM4) ou DF407 (MSM7). */
typedef struct {
    char sys; /* 'G', 'R', 'E' */
    unsigned prn, lock;
    bool msm4, demi, encore;
} mesure;

static bool ecrit_trame(FILE *f, const uint8_t *p, size_t n)
{
    uint8_t t[1100];
    size_t k = 0;
    return gc_encode_frame(p, n, t, sizeof t, &k) == GC_OK && k && fwrite(t, 1, k, f) == k;
}

/* Octets du message MSM de `m` à la seconde UTC `u`. */
static size_t msm(const mesure *m, int64_t u, uint8_t out[128])
{
    bits w = {0};
    unsigned type = m->sys == 'G' ? 1070 : m->sys == 'R' ? 1080 : 1090;
    met(&w, type + (m->msm4 ? 4 : 7), 12);
    met(&w, 7, 12); /* station */
    if (m->sys == 'R') {
        int64_t moscou = u + 10800;
        met(&w, (uint64_t)((moscou / 86400 + 4) % 7), 3);
        met(&w, (uint64_t)(moscou % 86400) * 1000, 27);
    } else {
        met(&w, (uint64_t)((u - 315964800 + GPS_UTC) % 604800) * 1000, 30);
    }
    met(&w, m->encore, 1);
    met(&w, 0, 18);
    met(&w, 1ull << (64 - m->prn), 64);
    met(&w, 1u << 30, 32); /* signal 2 : 1C */
    met(&w, 1, 1);
    double ms = DISTANCE_M / 299792.458;
    uint64_t q = (uint64_t)round(ms * 1024.0);
    double fin = ms - (double)q / 1024.0;
    met(&w, q / 1024, 8);
    if (!m->msm4) met(&w, m->sys == 'R' ? 15 : 0, 4); /* canal GLONASS inconnu */
    met(&w, q % 1024, 10);
    if (!m->msm4) met(&w, 0, 14);
    met(&w, (uint64_t)(int64_t)round(fin * (m->msm4 ? 0x1p24 : 0x1p29)), m->msm4 ? 15 : 20);
    met(&w, (uint64_t)(int64_t)round(fin * (m->msm4 ? 0x1p29 : 0x1p31)), m->msm4 ? 22 : 24);
    met(&w, m->lock, m->msm4 ? 4 : 10);
    met(&w, m->demi, 1);
    met(&w, m->msm4 ? 45 : 45 * 16, m->msm4 ? 6 : 10);
    if (!m->msm4) met(&w, 0, 15);
    memcpy(out, w.b, sizeof w.b);
    return (w.bit + 7) / 8;
}

/* Époque : mesures dans l'ordre donné, dernière sans « d'autres messages suivent ». */
static void epoque(FILE *f, int64_t u, const mesure *m, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        mesure x = m[k];
        x.encore = k + 1 < n;
        uint8_t p[128];
        size_t len = msm(&x, u, p);
        C_CHECK(ecrit_trame(f, p, len), "contenu : trame MSM écrite");
    }
}

/* 1020 : satellite R03, canal 5, instant de référence `toe` (UTC). */
static void glo_1020(FILE *f, int64_t toe)
{
    ge_glo_eph g = {.sat = gc_sat_new(GC_GLONASS, 3), .channel = 5, .healthy = true,
                    .toe = ge_epoch_from_unix_utc((double)toe, nullptr)};
    uint8_t p[64];
    size_t n = 0;
    C_CHECK(ge_eph_to_rtcm_glonass(&g, p, sizeof p, &n) == GC_OK && ecrit_trame(f, p, n), "contenu : 1020 écrit");
}

static FILE *tampon(char *chemin, size_t cap)
{
    char racine[512];
    srx_base(racine, sizeof racine, "contenu");
    srx_rm_rf(racine);
    srx_mkdir_p(racine);
    snprintf(chemin, cap, "%s/t.rtcm", racine);
    return fopen(chemin, "wb");
}

/* Fichiers publiés depuis le tampon : observations (et navigation si `nav`), textes alloués. */
static char *publie(const char *spool, int64_t debut, st_rinex_period periode, double pas, const ge_nav_store *vivant,
                    char **nav, char *nom, size_t cap)
{
    char racine[512];
    srx_base(racine, sizeof racine, "contenu");
    ge_nav_store vide;
    ge_nav_store_new(&vide);
    st_rinex_settings c = {.dir = racine, .version = 4.02, .period = periode, .interval_s = pas,
                           .marker = "TEST00FRA"};
    ge_ds err = {0}, jour = {0}, f[2] = {0};
    uint64_t octets = 0;
    int r = st_rinex_write_period_spool(&c, spool, debut, vivant ? vivant : &vide, &octets, &err);
    C_CHECK(r == 0 && octets > 0, "contenu : période publiée");
    if (r) fprintf(stderr, "publication : %s\n", err.s ? err.s : "");
    size_t n;
    st_rinex_published_files(&c, debut, true, &jour, f, &n);
    char *t = srx_slurp(f[0].s, &n);
    if (nav) *nav = srx_slurp(f[1].s, &n);
    if (nom) snprintf(nom, cap, "%s", strrchr(f[0].s, '/') + 1);
    ge_ds_free(&jour);
    ge_ds_free(&f[0]);
    ge_ds_free(&f[1]);
    ge_ds_free(&err);
    ge_nav_store_free(&vide);
    return t;
}

static void debut_epoque(char out[64], int64_t u)
{
    time_t t = (time_t)(u + GPS_UTC);
    struct tm g;
    gmtime_r(&t, &g);
    strftime(out, 64, "> %Y %m %d %H %M %S.0000000", &g);
    if (out[19] == '0') out[19] = ' '; /* secondes cadrées à droite */
}

/* Le corps de `t` porte exactement les époques `u[0..n)`, chacune avec `sats` satellites. */
static bool epoques_sont(const char *t, const int64_t *u, size_t n, unsigned sats)
{
    size_t k = 0;
    for (const char *p = t; p && (p = strstr(p, "\n> ")); k++) {
        p++;
        char a[64], b[96];
        if (k < n) {
            debut_epoque(a, u[k]);
            snprintf(b, sizeof b, "%s  0%3u\n", a, sats);
        }
        if (k >= n || strncmp(p, b, strlen(b))) {
            fprintf(stderr, "époque %zu : lu « %.*s », attendu « %.*s »\n", k, (int)strcspn(p, "\n"), p,
                    k < n ? (int)strcspn(b, "\n") : 0, k < n ? b : "");
            return false;
        }
    }
    if (k != n) fprintf(stderr, "%zu époques lues, %zu attendues\n", k, n);
    return k == n;
}

/* ---- Minuit ------------------------------------------------------------------------------- */
static int64_t heure_ms;
static int64_t horloge(void *arg)
{
    (void)arg;
    return heure_ms;
}

/* Vraie tâche, sortie journalière, flux GPS, Galileo et GLONASS au passage de minuit UTC. */
static void minuit_tache(int pas)
{
    char racine[512], p[700];
    srx_base(racine, sizeof racine, "minuit");
    srx_rm_rf(racine);
    srx_mkdir_p(racine);
    struct event_base *b = event_base_new();
    st_rinex_settings c = {.dir = racine, .version = 3.04, .period = ST_RINEX_DAILY, .interval_s = pas,
                           .keep_days = 3650, .marker = "TEST00FRA"};
    st_rinex_status st = {.state = "waiting_data"};
    heure_ms = (JOUR - 70) * 1000;
    st_rinex_task_opts o = {.base = b, .cfg = &c, .status = &st, .clock = horloge, .label = "essai"};
    st_rinex_task *t = st_rinex_task_start(&o);
    C_CHECK(t != nullptr, "minuit : tâche démarrée");
    static const mesure M[] = {{.sys = 'G', .prn = 5}, {.sys = 'E', .prn = 7}, {.sys = 'R', .prn = 3}};
    int64_t veille[80], jour[80];
    size_t nv = 0, nj = 0;
    for (int64_t u = JOUR - 65; t && u <= JOUR + 75; u++) {
        heure_ms = u * 1000;
        if ((u + GPS_UTC) % pas == 0) {
            if (u < JOUR)
                veille[nv++] = u;
            else
                jour[nj++] = u;
        }
        for (size_t k = 0; k < 3; k++) {
            mesure x = M[k];
            x.encore = k < 2;
            uint8_t m[128], f[256];
            size_t n = msm(&x, u, m), fn = 0;
            C_CHECK(gc_encode_frame(m, n, f, sizeof f, &fn) == GC_OK && st_rinex_task_frame(t, f, fn) == 0,
                    "minuit : trame reçue");
        }
        do {
            struct timeval tv = {0, 1000};
            event_base_loopexit(b, &tv);
            event_base_dispatch(b);
        } while (!st_rinex_task_idle(t));
    }
    if (t) {
        st_rinex_task_close(t);
        while (!st_rinex_task_finished(t)) event_base_loop(b, EVLOOP_ONCE);
        st_rinex_task_free(t);
    }
    for (int k = 0; k < 2; k++) {
        size_t n;
        snprintf(p, sizeof p, "%s/2026%s/TEST00FRA_R_2026%s0000_01D_%02dS_MO.rnx", racine, k ? "1101" : "1031",
                 k ? "305" : "304", pas);
        char *x = srx_slurp(p, &n);
        C_CHECK(x && epoques_sont(x, k ? jour : veille, k ? nj : nv, 3),
                k ? "minuit : jour ouvert, GLONASS à la bonne date" : "minuit : jour fermé, GLONASS à la bonne date");
        ge_obs_report q = {0};
        C_CHECK(x && ge_check_obs(x, n, &q) == GC_OK && q.conform, "minuit : fichier conforme");
        ge_obs_report_free(&q);
        free(x);
    }
    st_rinex_status_free(&st);
    event_base_free(b);
    srx_rm_rf(racine);
}

/* Tampons journaliers fabriqués : GLONASS en tête de chaque époque, dernière seconde de la veille,
 * trou de 14 h, première époque du lendemain ; puis GLONASS seul ; puis reprise à 18 h. */
static void minuit_tampon(void)
{
    static const mesure M[] = {{.sys = 'R', .prn = 3}, {.sys = 'G', .prn = 5}};
    static const int64_t U[] = {0, 1, 2, 51000, 51001, 86397, 86398, 86399};
    int64_t u[8];
    for (size_t k = 0; k < 8; k++) u[k] = JOUR + U[k];
    for (int seul = 0; seul < 2; seul++) {
        char ch[600];
        FILE *f = tampon(ch, sizeof ch);
        size_t n = seul ? 1 : 2;
        if (!seul) epoque(f, JOUR - 1, M, n);
        for (size_t k = 0; k < 8; k++) epoque(f, u[k], M, n);
        epoque(f, JOUR + 86400, M, n);
        epoque(f, JOUR + 86401, M, n);
        fclose(f);
        char *t = publie(ch, JOUR, ST_RINEX_DAILY, 1, nullptr, nullptr, nullptr, 0);
        C_CHECK(epoques_sont(t, u, 8, (unsigned)n),
                seul ? "minuit : GLONASS seul" : "minuit : GLONASS en tête, trou, veille et lendemain écartés");
        free(t);
    }
    char ch[600];
    FILE *f = tampon(ch, sizeof ch);
    epoque(f, JOUR + 64800, M, 2);
    epoque(f, JOUR + 86399, M, 2);
    epoque(f, JOUR + 86400, M, 2);
    fclose(f);
    u[0] = JOUR + 64800;
    u[1] = JOUR + 86399;
    char *t = publie(ch, JOUR, ST_RINEX_DAILY, 1, nullptr, nullptr, nullptr, 0);
    C_CHECK(epoques_sont(t, u, 2, 2), "minuit : premier enregistrement à 18 h");
    free(t);
}

/* Éphémérides GLONASS (1020) de part et d'autre de minuit dans un tampon journalier. */
static void minuit_navigation(void)
{
    static const mesure M[] = {{.sys = 'G', .prn = 5}, {.sys = 'R', .prn = 3}};
    char ch[600];
    FILE *f = tampon(ch, sizeof ch);
    glo_1020(f, JOUR - 900);
    epoque(f, JOUR + 10, M, 2);
    glo_1020(f, JOUR + 900);
    epoque(f, JOUR + 86000, M, 2);
    glo_1020(f, JOUR + 86400 - 900);
    glo_1020(f, JOUR + 86400 + 900);
    fclose(f);
    char *nav = nullptr;
    free(publie(ch, JOUR, ST_RINEX_DAILY, 1, nullptr, &nav, nullptr, 0));
    static const char *const D[] = {"\nR03 2026 10 31 23 45 00", "\nR03 2026 11 01 00 15 00",
                                    "\nR03 2026 11 01 23 45 00", "\nR03 2026 11 02 00 15 00"};
    size_t n = 0;
    for (const char *p = nav; p && (p = strstr(p, "\nR03 ")); p++) n++;
    bool tous = nav && n == 4;
    for (size_t k = 0; k < 4; k++) tous = tous && strstr(nav, D[k]);
    if (!tous) fprintf(stderr, "navigation :\n%s\n", nav ? nav : "");
    C_CHECK(tous, "minuit : éphémérides GLONASS à la bonne date");
    free(nav);
}

/* ---- Pertes de verrouillage ----------------------------------------------------------------- */
/* DF407 : plus grand indicateur dont la durée minimale ne dépasse pas `ms` (table de la norme). */
static unsigned df407(unsigned ms)
{
    unsigned n = 0, bas = 0, pas = 1;
    while (n < 704 && bas + pas <= ms) {
        bas += pas;
        n++;
        if (n >= 64 && n % 32 == 0) pas *= 2;
    }
    return n;
}

/* DF402 : 0, puis 32 ms doublés à chaque pas. */
static unsigned df402(unsigned ms)
{
    unsigned n = 0;
    while (n < 15 && ms >= 32u << n) n++;
    return n;
}

/* Indicateurs LLI de la phase L1C de `sat`, un caractère par époque (« - » : satellite absent,
 * « . » : pas de phase, « 0 » : aucun). `rang` : place de L1C dans les types du système. */
static void lli(const char *t, const char *sat, size_t rang, char *out, size_t cap)
{
    size_t k = 0;
    for (const char *p = t; p && (p = strstr(p, "\n> ")) && k + 1 < cap; k++) {
        p++;
        const char *fin = strstr(p, "\n> "), *l = p;
        out[k] = '-';
        while ((l = strchr(l, '\n')) && l[1] && (!fin || l < fin)) {
            l++;
            size_t n = strcspn(l, "\n"), a = 3 + 16 * rang;
            if (strncmp(l, sat, 3)) continue;
            out[k] = n < a + 14 || l[a + 13] == ' ' ? '.' : n > a + 14 && l[a + 14] != ' ' ? l[a + 14] : '0';
        }
    }
    out[k] = 0;
}

static void c_lli(const char *t, const char *sat, size_t rang, const char *attendu, const char *quoi)
{
    char v[128];
    lli(t, sat, rang, v, sizeof v);
    if (strcmp(v, attendu)) fprintf(stderr, "%s, %s : lu %s, attendu %s\n", quoi, sat, v, attendu);
    C_CHECK(!strcmp(v, attendu), quoi);
}

static void verrouillage(void)
{
    char ch[600];
    /* 1 s. G05 : verrou remis à 0 à la 6e époque. G06 : demi-cycle non levé au moment du saut.
     * G07 : absent de 3 à 8, repris avec un verrou plus long que l'ancien mais plus court que
     * l'absence. G08 : absent aussi, verrou jamais perdu. E07 : indicateur plafonné. E08 : toujours
     * nul (non fourni). G09 : première apparition en cours de fichier. */
    FILE *f = tampon(ch, sizeof ch);
    for (unsigned k = 0; k < 12; k++) {
        bool la = k < 3 || k > 8;
        mesure m[8];
        size_t n = 0;
        unsigned saut = k < 5 ? 100000 + 1000 * k : 1000 * (k - 5);
        m[n++] = (mesure){.sys = 'G', .prn = 5, .lock = df407(saut)};
        m[n++] = (mesure){.sys = 'G', .prn = 6, .lock = df407(saut), .demi = k == 5 || k == 6};
        if (la) m[n++] = (mesure){.sys = 'G', .prn = 7, .lock = df407(k < 3 ? 1000 * k : 1000 * (k - 5))};
        if (la) m[n++] = (mesure){.sys = 'G', .prn = 8, .lock = df407(50000 + 1000 * k)};
        if (k > 3) m[n++] = (mesure){.sys = 'G', .prn = 9, .lock = df407(1000 * (k - 4))};
        m[n++] = (mesure){.sys = 'E', .prn = 7, .lock = df407(64500)};
        m[n++] = (mesure){.sys = 'E', .prn = 8};
        epoque(f, JOUR + 7200 + k, m, n);
    }
    fclose(f);
    char *t = publie(ch, JOUR + 7200, ST_RINEX_HOURLY, 1, nullptr, nullptr, nullptr, 0);
    c_lli(t, "G05", 2, "000001000000", "verrou remis à zéro");
    c_lli(t, "G06", 2, "000003200000", "verrou remis à zéro, demi-cycle non levé");
    c_lli(t, "G07", 2, "000------100", "satellite repris, verrou plus court que l'absence");
    c_lli(t, "G08", 2, "000------000", "satellite repris, verrou gardé");
    c_lli(t, "G09", 2, "----00000000", "première apparition");
    c_lli(t, "E07", 2, "000000000000", "indicateur plafonné");
    c_lli(t, "E08", 2, "000000000000", "indicateur toujours nul");
    ge_obs_report q = {0};
    C_CHECK(t && ge_check_obs(t, strlen(t), &q) == GC_OK && q.conform && q.n_sats == 7, "verrou : fichier conforme");
    size_t sauts = 0;
    for (size_t k = 0; k < q.n_sats; k++) sauts += q.sats[k].slips;
    C_CHECK(sauts == 3, "verrou : le contrôle compte les sauts écrits");
    ge_obs_report_free(&q);
    free(t);
    /* 30 s : perte entre deux époques gardées, vue seulement par les époques écartées (MSM4). */
    f = tampon(ch, sizeof ch);
    for (unsigned k = 0; k <= 120; k++) {
        unsigned v = k < 41 ? 1000 * k : 1000 * (k - 41);
        mesure m[] = {{.sys = 'G', .prn = 5, .msm4 = true, .lock = df402(v)},
                      {.sys = 'G', .prn = 6, .msm4 = true, .lock = df402(300000 + 1000 * k)}};
        epoque(f, JOUR + 7200 + 12 + k, m, 2);
    }
    fclose(f);
    t = publie(ch, JOUR + 7200, ST_RINEX_HOURLY, 30, nullptr, nullptr, nullptr, 0);
    c_lli(t, "G05", 1, "00100", "perte entre deux époques de 30 s");
    c_lli(t, "G06", 1, "00000", "MSM4 sans perte");
    free(t);
}

/* ---- Canaux GLONASS des MSM4 ---------------------------------------------------------------- */
static void canaux(void)
{
    static const mesure M[] = {{.sys = 'G', .prn = 5, .msm4 = true}, {.sys = 'R', .prn = 3, .msm4 = true}};
    for (int vivant = 0; vivant < 2; vivant++) {
        char ch[600];
        FILE *f = tampon(ch, sizeof ch);
        for (int k = 0; k < 8; k++) {
            if (!vivant && k == 5) glo_1020(f, JOUR + 7200 + 900);
            epoque(f, JOUR + 7200 + k, M, 2);
        }
        fclose(f);
        ge_nav_store nav;
        ge_nav_store_new(&nav);
        ge_ephemeris e = {.glonass = true};
        e.g = (ge_glo_eph){.sat = gc_sat_new(GC_GLONASS, 3), .channel = 5, .healthy = true,
                           .toe = ge_epoch_from_unix_utc((double)(JOUR + 7200 + 900), nullptr)};
        bool neuf;
        if (vivant) C_CHECK(ge_nav_store_insert(&nav, &e, &neuf) == GC_OK, "canaux : magasin");
        char *t = publie(ch, JOUR + 7200, ST_RINEX_HOURLY, 1, &nav, nullptr, nullptr, 0);
        c_lli(t, "R03", 1, "00000000",
              vivant ? "MSM4 GLONASS : canal connu de la tâche" : "MSM4 GLONASS : canal reçu plus loin");
        /* Phase attendue : distance / longueur d'onde du canal 5 (1602 + 5 × 0,5625 MHz). */
        const char *l = t ? strstr(t, "\nR03") : nullptr;
        double phase = 0.0;
        if (l && strcspn(l + 1, "\n") >= 33) {
            char v[15] = "";
            memcpy(v, l + 1 + 19, 14);
            phase = strtod(v, nullptr);
        }
        double attendue = DISTANCE_M * (1602e6 + 5 * 562.5e3) / 299792458.0;
        C_CHECK(fabs(phase - attendue) < 0.01, "MSM4 GLONASS : phase de la première époque");
        ge_nav_store_free(&nav);
        free(t);
    }
}

/* ---- Contrôle d'un fichier -------------------------------------------------------------------- */
/* Constats du contrôle : nombre d'erreurs et d'avertissements, et un texte présent. */
static void constats(const char *nom, const char *t, size_t n, size_t erreurs, size_t avert, const char *texte,
                     const char *quoi)
{
    ge_obs_report q = {0};
    C_CHECK(st_rinex_controle(nom, t, n, &q) == GC_OK, "contrôle : fait");
    bool vu = !texte;
    for (size_t k = 0; k < q.n_findings; k++) vu = vu || strstr(q.findings[k].message.s, texte);
    bool bon = q.errors == erreurs && q.warnings == avert && vu && q.conform == !erreurs;
    if (!bon) {
        fprintf(stderr, "%s : %zu erreur(s), %zu avertissement(s)\n", quoi, q.errors, q.warnings);
        for (size_t k = 0; k < q.n_findings; k++)
            fprintf(stderr, "  ligne %zu : %s\n", q.findings[k].line, q.findings[k].message.s);
    }
    C_CHECK(bon, quoi);
    ge_obs_report_free(&q);
}

static void controle(void)
{
    static const mesure M[] = {{.sys = 'G', .prn = 5}, {.sys = 'E', .prn = 7}};
    char ch[600], nom[128];
    FILE *f = tampon(ch, sizeof ch);
    for (int64_t u = JOUR + 7200; u < JOUR + 10800; u++)
        if ((u + GPS_UTC) % 30 == 0) epoque(f, u, M, 2);
    fclose(f);
    char *t = publie(ch, JOUR + 7200, ST_RINEX_HOURLY, 30, nullptr, nullptr, nom, sizeof nom);
    size_t n = t ? strlen(t) : 0;
    C_CHECK(!strcmp(nom, "TEST00FRA_R_20263050200_01H_30S_MO.rnx"), "contrôle : nom du fichier");
    constats(nom, t, n, 0, 0, nullptr, "contrôle : heure entière, rien à dire");
    /* Coupé dans la première valeur de la dernière ligne (« E07  24… »), puis juste après elle, puis au
     * milieu de ses décimales. */
    size_t l = n - 1;
    while (l && t[l - 1] != '\n') l--;
    constats(nom, t, l + 3 + 9, 2, 0, "valeur C1C de E07 incomplète", "contrôle : coupé au milieu d'une valeur");
    constats(nom, t, l + 3 + 13, 2, 0, "valeur C1C de E07 incomplète", "contrôle : coupé dans les décimales");
    constats(nom, t, l + 3 + 14, 1, 0, "fichier coupé", "contrôle : coupé entre deux valeurs");
    constats(nom, t, n - 1, 1, 0, "fichier coupé", "contrôle : dernière fin de ligne absente");
    /* Coupé entre deux époques : dix gardées sur 120. */
    const char *p = t;
    for (int k = 0; k < 11 && p; k++) p = strstr(p + 1, "\n> ");
    C_CHECK(p != nullptr, "contrôle : onze époques");
    if (p) constats(nom, t, (size_t)(p + 1 - t), 0, 1, "0 époque(s) absente(s) au début, 110 à la fin",
                    "contrôle : heure presque vide");
    constats("TEST00FRA_R_20263050300_01H_30S_MO.rnx", t, n, 0, 1, "en dehors de la période",
             "contrôle : époques d'une autre heure");
    constats("TEST00FRA_R_20263050000_01D_30S_MO.rnx.gz", t, n, 0, 1,
             "240 époque(s) absente(s) au début, 2520 à la fin", "contrôle : une heure dans un nom d'un jour");
    constats("quelconque_MO.rnx", t, n, 0, 0, nullptr, "contrôle : nom sans période");
    /* Heure comptée en temps GPS : toutes les époques 30 s plus tôt, la première 18 s avant 2 h UTC. */
    for (char *e = strstr(t, "\n> "); e; e = strstr(e + 1, "\n> ")) {
        int hms = ((e[14] - '0') * 10 + e[15] - '0') * 3600 + ((e[17] - '0') * 10 + e[18] - '0') * 60 +
                  (e[20] == '3' ? 30 : 0) - 30;
        const int v[3] = {hms / 3600, hms / 60 % 60, hms % 60};
        for (int k = 0; k < 3; k++) {
            e[14 + 3 * k] = (char)('0' + v[k] / 10);
            e[15 + 3 * k] = (char)('0' + v[k] % 10);
        }
    }
    char *un = strstr(t, "TIME OF FIRST OBS");
    if (un) un[-60 + 33] = ' ';
    constats(nom, t, n, 0, 0, nullptr, "contrôle : heure entière en temps GPS, rien à dire");
    free(t);
    ge_obs_report q = {0};
    C_CHECK(st_rinex_controle(nullptr, "", 0, &q) == GC_OK && !q.conform, "contrôle : fichier vide");
    ge_obs_report_free(&q);
}

void c_contenu(void)
{
    minuit_tache(30);
    minuit_tache(1);
    minuit_tampon();
    minuit_navigation();
    verrouillage();
    canaux();
    controle();
    char racine[512];
    srx_base(racine, sizeof racine, "contenu");
    srx_rm_rf(racine);
}
