/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C : exactitude du contenu des fichiers RINEX. Passage de minuit UTC avec
 * GLONASS (vraie tâche de sortie, puis tampons fabriqués), pertes de verrouillage (LLI), phase
 * GLONASS des MSM4, contrôle d'un fichier coupé ou incomplet.
 * Rien n'est repris du code éprouvé pour les valeurs attendues : messages MSM écrits bit à bit ici,
 * dates attendues par gmtime_r (temps GPS = UTC + 18 s), phase recalculée depuis la distance. */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <math.h>
#include <sys/stat.h>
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
    bool sans_jour; /* jour de la semaine GLONASS inconnu (7) */
    unsigned ms;    /* millisecondes ajoutées à la seconde */
    unsigned num;   /* numéro de station ; 0 : 7 */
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
    met(&w, m->num ? m->num : 7, 12);
    if (m->sys == 'R') {
        int64_t moscou = u + 10800;
        met(&w, m->sans_jour ? 7 : (uint64_t)((moscou / 86400 + 4) % 7), 3);
        met(&w, (uint64_t)(moscou % 86400) * 1000 + m->ms, 27);
    } else {
        met(&w, (uint64_t)((u - 315964800 + GPS_UTC) % 604800) * 1000 + m->ms, 30);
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
static size_t octets_1020(int64_t toe, uint8_t p[64])
{
    ge_glo_eph g = {.sat = gc_sat_new(GC_GLONASS, 3), .channel = 5, .healthy = true,
                    .toe = ge_epoch_from_unix_utc((double)toe, nullptr)};
    size_t n = 0;
    return ge_eph_to_rtcm_glonass(&g, p, 64, &n) == GC_OK ? n : 0;
}

static void glo_1020(FILE *f, int64_t toe)
{
    uint8_t p[64];
    size_t n = octets_1020(toe, p);
    C_CHECK(n && ecrit_trame(f, p, n), "contenu : 1020 écrit");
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

/* Vraie tâche, sortie journalière, flux GPS, Galileo et GLONASS (ou GLONASS seul, `seul`) au passage de
 * minuit UTC. */
static void minuit_tache(int pas, bool seul)
{
    const size_t debut = seul ? 2 : 0;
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
    uint8_t e[64], ft[128];
    size_t ne = octets_1020(JOUR - 900, e), nt = 0;
    C_CHECK(t && gc_encode_frame(e, ne, ft, sizeof ft, &nt) == GC_OK && st_rinex_task_frame(t, ft, nt) == 0,
            "minuit : 1020 reçu");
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
        for (size_t k = debut; k < 3; k++) {
            mesure x = M[k];
            x.encore = k < 2;
            x.sans_jour = seul;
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
        C_CHECK(x && epoques_sont(x, k ? jour : veille, k ? nj : nv, seul ? 1 : 3),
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

/* ---- Minuit avec une période coupée, une attente de l'heure ou un arrêt ------------------------- */
typedef struct {
    bool seul, sans_jour; /* GLONASS seul ; jour de la semaine inconnu */
    int pas, debut, fin;  /* secondes, depuis minuit pour les deux dernières */
    int change;           /* numéro de station changé à cette seconde (HORS : jamais) */
    int sure;             /* heure sûre à partir de cette seconde (HORS : dès le début) */
    int tours;            /* passages de la boucle avant l'arrêt du programme, puis relance (0 : pas d'arrêt) */
} croisement;
#define HORS 100000

static st_horloge_etat mc_etat;
static st_horloge_etat mc_sonde(void *arg)
{
    (void)arg;
    return mc_etat;
}

/* Époques de `u` lues dans les fichiers d'un dossier et de ses jours ; `tout` : toutes les époques, `part` :
 * fichiers des parties 2 et suivantes, `reste` : tampons et attentes. */
typedef struct {
    int tout, part, reste;
    int vues[600];
} mc_bilan;

static void mc_lire(const char *dir, const croisement *x, mc_bilan *q)
{
    DIR *d = opendir(dir);
    for (const struct dirent *f; d && (f = readdir(d));) {
        char p[1200], a[64], b[96];
        if (!strcmp(f->d_name, ".") || !strcmp(f->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", dir, f->d_name);
        struct stat sb;
        if (stat(p, &sb) == 0 && S_ISDIR(sb.st_mode)) mc_lire(p, x, q);
        q->reste += f->d_name[0] == '.';
        if (!strstr(f->d_name, "_MO.rnx")) continue;
        q->part += strstr(f->d_name, "_01D-") != nullptr;
        size_t n;
        char *t = srx_slurp(p, &n);
        for (const char *e = t; e && (e = strstr(e, "\n> ")); e++) q->tout++;
        for (int u = x->debut; t && u <= x->fin; u++) {
            /* Le nom du jour doit être celui de l'époque. */
            if (!strstr(f->d_name, u < 0 ? "_20263040000_" : "_20263050000_")) continue;
            debut_epoque(a, JOUR + u);
            snprintf(b, sizeof b, "\n%s  0%3d\n", a, x->seul ? 1 : 3);
            q->vues[u - x->debut] += strstr(t, b) != nullptr;
        }
        free(t);
    }
    if (d) closedir(d);
}

static int mc_tours;
static struct event *mc_ev;
static void mc_compte(evutil_socket_t fd, short what, void *b)
{
    (void)fd;
    (void)what;
    if (--mc_tours)
        event_active(mc_ev, EV_TIMEOUT, 0);
    else
        event_base_loopbreak(b);
}

static void mc_calme(struct event_base *b, st_rinex_task *t)
{
    event_base_loop(b, EVLOOP_NONBLOCK);
    while (!st_rinex_task_idle(t)) {
        struct timeval tv = {0, 1000};
        event_base_loopexit(b, &tv);
        event_base_dispatch(b);
    }
}

/* Vraie tâche journalière : chaque époque entière, une seule fois, dans le fichier de son jour, sans erreur ni
 * tampon laissé. Rend le nombre de fichiers des parties 2 et suivantes. */
static int minuit_croise(const croisement *x, const char *quoi)
{
    char racine[512];
    srx_base(racine, sizeof racine, "croise");
    srx_rm_rf(racine);
    srx_mkdir_p(racine);
    struct event_base *b = event_base_new();
    st_rinex_settings c = {.dir = racine, .version = 3.04, .period = ST_RINEX_DAILY, .interval_s = x->pas,
                           .keep_days = 3650, .marker = "TEST00FRA"};
    st_rinex_status st = {.state = "waiting_data"};
    heure_ms = (JOUR + x->debut) * 1000;
    mc_etat = x->sure == HORS ? ST_HORLOGE_SYNCHRO : ST_HORLOGE_NON_SYNCHRO;
    st_rinex_task_opts o = {.base = b, .cfg = &c, .status = &st, .clock = horloge, .label = "essai", .heure = mc_sonde};
    st_rinex_task *t = st_rinex_task_start(&o);
    C_CHECK(t != nullptr, quoi);
    if (t) mc_calme(b, t);
    static const char SYS[] = {'G', 'E', 'R'};
    for (int u = x->debut; t && u <= x->fin; u++) {
        heure_ms = (JOUR + u) * 1000;
        if (x->sure != HORS && u >= x->sure) mc_etat = ST_HORLOGE_SYNCHRO;
        for (size_t k = x->seul ? 2 : 0; k < 3; k++) {
            mesure y = {.sys = SYS[k], .prn = 3, .encore = k < 2, .sans_jour = x->sans_jour,
                        .num = u >= x->change ? 8 : 7};
            uint8_t m[128], f[256];
            size_t n = msm(&y, JOUR + u, m), fn = 0;
            C_CHECK(gc_encode_frame(m, n, f, sizeof f, &fn) == GC_OK && st_rinex_task_frame(t, f, fn) == 0, quoi);
        }
        if (x->tours && u == x->sure) {
            mc_tours = x->tours;
            mc_ev = event_new(b, -1, 0, mc_compte, b);
            event_active(mc_ev, EV_TIMEOUT, 0);
            event_base_dispatch(b);
            event_free(mc_ev);
            st_rinex_task_abandon(t);
            t = st_rinex_task_start(&o);
            C_CHECK(t != nullptr, quoi);
        }
        if (t) mc_calme(b, t);
    }
    if (t) {
        st_rinex_task_close(t);
        while (!st_rinex_task_finished(t)) event_base_loop(b, EVLOOP_ONCE);
        st_rinex_task_free(t);
    }
    mc_bilan q = {0};
    mc_lire(racine, x, &q);
    int veut = 0, fausses = 0;
    for (int u = x->debut; u <= x->fin; u++) {
        int v = (JOUR + u + GPS_UTC) % x->pas == 0;
        veut += v;
        if (q.vues[u - x->debut] == v) continue;
        if (!fausses++) fprintf(stderr, "%s : époque %+d s lue %d fois au lieu de %d\n", quoi, u,
                                q.vues[u - x->debut], v);
    }
    bool bon = !fausses && q.tout == veut && !q.reste && !st.last_error;
    if (!bon)
        fprintf(stderr, "%s : seul %d, sans jour %d, pas %d, de %d à %d, numéro à %d, sûre à %d, %d tour(s) : "
                        "%d époque(s) au lieu de %d, %d tampon(s) laissé(s), erreur « %s »\n",
                quoi, x->seul, x->sans_jour, x->pas, x->debut, x->fin, x->change, x->sure, x->tours, q.tout, veut,
                q.reste, st.last_error ? st.last_error : "");
    C_CHECK(bon, quoi);
    st_rinex_status_free(&st);
    event_base_free(b);
    srx_rm_rf(racine);
    return q.part;
}

static void minuit_croisements(void)
{
    /* Numéro de station changé près de minuit : partie 2 de la veille, ou du jour. */
    static const int CH[] = {-31, -10, -2, -1, 0, 1, 2};
    for (int m = 0; m < 6; m++)
        for (size_t k = 0; k < sizeof CH / sizeof *CH; k++) {
            croisement x = {.seul = m % 3, .sans_jour = m % 3 == 2, .pas = m < 3 ? 1 : 5, .debut = -45, .fin = 45,
                            .change = CH[k], .sure = HORS};
            int n = minuit_croise(&x, "minuit : numéro de station changé");
            if (m < 3) C_CHECK(n == (CH[k] != 0), "minuit : une partie 2, sauf au changement à minuit même");
        }
    /* Heure sûre après minuit, puis arrêt du programme entre deux trames de la même époque : la relecture lit
     * 256 trames à la fois, le début varie pour que la coupure tombe de part et d'autre de minuit. */
    for (int seul = 0; seul < 3; seul++) {
        croisement x = {.seul = seul, .sans_jour = seul == 2, .pas = 1, .debut = -45, .fin = 45, .change = HORS,
                        .sure = 30};
        C_CHECK(minuit_croise(&x, "minuit : attente de l'heure") == 0, "minuit : attente, une seule partie");
        x.change = -7;
        C_CHECK(minuit_croise(&x, "minuit : attente et numéro changé") == 1, "minuit : attente, deux parties");
        x.change = HORS;
        x.tours = 1;
        x.fin = 100;
        x.sure = 90;
        for (int d = 82; d <= 88; d++) {
            x.debut = seul ? 85 - d - 254 : -d;
            (void)minuit_croise(&x, "minuit : arrêt pendant la relecture");
        }
        x.debut = seul ? -300 : -100;
        C_CHECK(minuit_croise(&x, "minuit : arrêt avant minuit") == 1, "minuit : suite de la veille en partie 2");
    }
}

/* GLONASS seul, une époque gardée toutes les 30 s, numéro changé à 3 s : la partie 2 de la veille n'a que des
 * époques du lendemain. Fin du flux, ou arrêt du programme puis relance, entre deux messages de la première
 * époque à garder : cette partie est effacée, jamais publiée à la date de la veille. */
static void minuit_fin(bool arret)
{
    const char *quoi = arret ? "minuit : arrêt avant la première époque gardée" : "minuit : fin du flux avant la première époque gardée";
    const croisement x = {.seul = true, .pas = 30, .debut = -50, .fin = 12, .change = 3, .sure = HORS};
    char racine[512];
    srx_base(racine, sizeof racine, "minuit-fin");
    srx_rm_rf(racine);
    srx_mkdir_p(racine);
    struct event_base *b = event_base_new();
    st_rinex_settings c = {.dir = racine, .version = 3.04, .period = ST_RINEX_DAILY, .interval_s = x.pas,
                           .keep_days = 3650, .marker = "TEST00FRA"};
    st_rinex_status st = {.state = "waiting_data"};
    heure_ms = (JOUR + x.debut) * 1000;
    st_rinex_task_opts o = {.base = b, .cfg = &c, .status = &st, .clock = horloge, .label = "essai"};
    st_rinex_task *t = st_rinex_task_start(&o);
    C_CHECK(t != nullptr, quoi);
    if (t) mc_calme(b, t);
    for (int u = x.debut; t && u <= x.fin; u++) {
        heure_ms = (JOUR + u) * 1000;
        mesure y = {.sys = 'R', .prn = 3, .encore = u == x.fin, .num = u >= x.change ? 8 : 7};
        uint8_t m[128], f[256];
        size_t n = msm(&y, JOUR + u, m), fn = 0;
        C_CHECK(gc_encode_frame(m, n, f, sizeof f, &fn) == GC_OK && st_rinex_task_frame(t, f, fn) == 0, quoi);
        mc_calme(b, t);
    }
    if (t && arret) {
        st_rinex_task_abandon(t);
        t = st_rinex_task_start(&o);
        C_CHECK(t != nullptr, quoi);
        if (t) mc_calme(b, t);
    }
    if (t) {
        st_rinex_task_close(t);
        while (!st_rinex_task_finished(t)) event_base_loop(b, EVLOOP_ONCE);
        st_rinex_task_free(t);
    }
    mc_bilan q = {0};
    mc_lire(racine, &x, &q);
    if (q.tout != 2 || q.part || q.reste)
        fprintf(stderr, "%s : %d époque(s) au lieu de 2, %d partie(s), %d tampon(s)\n", quoi, q.tout, q.part, q.reste);
    C_CHECK(q.tout == 2 && !q.part && !q.reste && !st.last_error, quoi);
    st_rinex_status_free(&st);
    event_base_free(b);
    srx_rm_rf(racine);
}

/* Tampons journaliers fabriqués : GLONASS en tête de chaque époque, dernière seconde de la veille,
 * trou de 14 h, première époque du lendemain ; puis GLONASS seul, avec et sans la veille ; puis reprise
 * à 18 h ; puis GLONASS seul et deux époques seulement, de part et d'autre d'un minuit. */
static void minuit_tampon(void)
{
    static const mesure M[] = {{.sys = 'R', .prn = 3}, {.sys = 'G', .prn = 5}};
    static const int64_t U[] = {0, 1, 2, 51000, 51001, 86397, 86398, 86399};
    int64_t u[8];
    for (size_t k = 0; k < 8; k++) u[k] = JOUR + U[k];
    for (int seul = 0; seul < 3; seul++) {
        char ch[600];
        FILE *f = tampon(ch, sizeof ch);
        size_t n = seul ? 1 : 2;
        if (seul != 1) epoque(f, JOUR - 1, M, n);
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
    for (int fin = 0; fin < 2; fin++) {
        int64_t minuit = JOUR + (fin ? 86400 : 0);
        f = tampon(ch, sizeof ch);
        epoque(f, minuit - 1, M, 1);
        epoque(f, minuit, M, 1);
        fclose(f);
        u[0] = fin ? minuit - 1 : minuit;
        t = publie(ch, JOUR, ST_RINEX_DAILY, 1, nullptr, nullptr, nullptr, 0);
        C_CHECK(epoques_sont(t, u, 1, 1),
                fin ? "minuit : deux époques, fin de jour" : "minuit : deux époques, début de jour");
        free(t);
        /* Jour de la semaine inconnu : seule la durée dit si la première époque est de la veille. */
        const mesure s = {.sys = 'R', .prn = 3, .sans_jour = true};
        f = tampon(ch, sizeof ch);
        for (int k = -1; k < (fin ? 2 : 6); k++) epoque(f, minuit + k, &s, 1);
        fclose(f);
        for (int k = 0; k < 6; k++) u[k] = fin ? minuit - 1 : minuit + k;
        t = publie(ch, JOUR, ST_RINEX_DAILY, 1, nullptr, nullptr, nullptr, 0);
        C_CHECK(epoques_sont(t, u, fin ? 1 : 6, 1),
                fin ? "minuit : jour inconnu, dernière époque du jour" : "minuit : jour inconnu, dernière époque de la veille");
        free(t);
    }
}

static bool pgm_deux(const char *texte)
{
    const char *pgm = texte ? strchr(texte, '\n') : nullptr;
    return pgm && strchr(pgm + 1, '\n') && strcspn(pgm + 1, "\n") >= 79 &&
           strncmp(pgm + 61, "PGM / RUN BY / DATE", 19) == 0;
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
    C_CHECK(pgm_deux(nav), "navigation RINEX 4.02 : PGM en ligne 2");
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

/* Date d'une seule 1020 (toe) après l'époque `apres` (0 : avant toute époque, GLONASS seul). */
static void date_1020(int64_t toe, int64_t apres, int64_t premiere)
{
    static const mesure M[] = {{.sys = 'G', .prn = 5}, {.sys = 'R', .prn = 3}};
    char ch[600], veut[64], *nav = nullptr;
    FILE *f = tampon(ch, sizeof ch);
    if (apres) {
        epoque(f, premiere, M, 2);
        if (apres != premiere) epoque(f, apres, M, 2);
    }
    glo_1020(f, toe);
    if (!apres) epoque(f, premiere, M + 1, 1);
    fclose(f);
    free(publie(ch, JOUR, ST_RINEX_DAILY, 1, nullptr, &nav, nullptr, 0));
    time_t x = (time_t)toe;
    struct tm g;
    gmtime_r(&x, &g);
    strftime(veut, sizeof veut, "\nR03 %Y %m %d %H %M %S", &g);
    const char *l = nav ? strstr(nav, "\nR03 ") : nullptr;
    bool bon = l && !strncmp(l, veut, strlen(veut));
    if (!bon) fprintf(stderr, "1020 : lu « %.23s », attendu « %s »\n", l ? l + 1 : "", veut + 1);
    C_CHECK(bon, "minuit : date d'une éphéméride GLONASS");
    free(nav);
}

/* Éphéméride à toute heure du jour, reçue de 15 min avant son instant à 5 h après ; puis en tête d'un
 * flux GLONASS seul ; puis après un trou de 14 h. */
static void dates_1020(void)
{
    static const int64_t AGE[] = {-900, 900, 2700, 4500, 7200, 18000};
    for (int64_t s = 900; s <= 86400; s += 5400)
        for (size_t k = 0; k < 6; k++)
            if (s - AGE[k] >= 0 && s < 86400) date_1020(JOUR + s - AGE[k], JOUR + s, JOUR);
    for (size_t k = 0; k < 6; k++) date_1020(JOUR - AGE[k], JOUR + 5, JOUR + 5);
    date_1020(JOUR + 86400 + 900, JOUR + 86390, JOUR);
    date_1020(JOUR - 900, 0, JOUR + 5);
    date_1020(JOUR + 900, 0, JOUR + 5);
    date_1020(JOUR + 57600, JOUR + 7200, JOUR);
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
    /* Absence de 80 s, récepteur plafonné à 64,5 s. G05 : 10 s de verrou avant, la durée ne prouve pas que le
     * signal a tenu, perte possible marquée. G06 : plafond avant et après, rien à en dire. */
    f = tampon(ch, sizeof ch);
    for (unsigned k = 0; k < 4; k++) {
        mesure m[] = {{.sys = 'G', .prn = 5, .lock = df407(k < 2 ? 9000 + 1000 * k : 64500)},
                      {.sys = 'G', .prn = 6, .lock = df407(64500)}};
        epoque(f, JOUR + 7200 + k + (k < 2 ? 0 : 80), m, 2);
    }
    fclose(f);
    t = publie(ch, JOUR + 7200, ST_RINEX_HOURLY, 1, nullptr, nullptr, nullptr, 0);
    c_lli(t, "G05", 2, "0010", "absence plus longue que la durée annoncée");
    c_lli(t, "G06", 2, "0000", "absence, durée plafonnée avant et après");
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
    /* 0 : canal reçu plus loin ; 1 : canal connu de la tâche ; 2 : canal reçu après la dernière époque. */
    for (int cas = 0; cas < 3; cas++) {
        bool vivant = cas == 1;
        char ch[600];
        FILE *f = tampon(ch, sizeof ch);
        for (int k = 0; k < 8; k++) {
            if (!cas && k == 5) glo_1020(f, JOUR + 7200 + 900);
            epoque(f, JOUR + 7200 + k, M, 2);
        }
        if (cas == 2) glo_1020(f, JOUR + 7200 + 900);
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
              vivant ? "MSM4 GLONASS : canal connu de la tâche"
              : cas  ? "MSM4 GLONASS : canal reçu après la dernière époque"
                     : "MSM4 GLONASS : canal reçu plus loin");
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

/* Heure à 5, 10 et 20 Hz : entière, puis sans sa dernière époque, puis une seule époque. Tous les pas de la
 * configuration : celui du fichier (0,2 et 0,1 s) et 0 (toutes les époques, pas écrit nulle part). */
static void haut_debit(void)
{
    static const struct {
        unsigned ms;
        double pas;
    } H[] = {{200, 0.2}, {200, 0.0}, {100, 0.1}, {100, 0.0}, {50, 0.0}};
    for (size_t h = 0; h < 5; h++) {
        char ch[600], nom[128];
        FILE *f = tampon(ch, sizeof ch);
        /* Début et fin de l'heure seulement : le trou du milieu est l'affaire de ge_check_obs. */
        for (unsigned x = 0; x < 3600000; x += x == 10000 ? 3580000 : H[h].ms) {
            mesure m = {.sys = 'G', .prn = 5, .ms = x % 1000};
            epoque(f, JOUR + 7200 + x / 1000, &m, 1);
        }
        fclose(f);
        char *t = publie(ch, JOUR + 7200, ST_RINEX_HOURLY, H[h].pas, nullptr, nullptr, nom, sizeof nom);
        size_t n = t ? strlen(t) : 0, l = n;
        /* Avertissements de ge_check_obs, sans la période : 0 pour l'intervalle dit, 1 pour INTERVAL absent. */
        size_t autres = H[h].pas > 0.0 ? 0 : 1;
        constats(nom, t, n, 0, autres, nullptr, "contrôle : haut débit, heure entière");
        while (l > 1 && strncmp(t + l - 1, "\n> ", 3)) l--;
        constats(nom, t, l, 0, autres + 1, "0 époque(s) absente(s) au début, 1 à la fin",
                 "contrôle : haut débit, dernière époque absente");
        const char *p = t ? strstr(t, "\n> ") : nullptr;
        p = p ? strstr(p + 1, "\n> ") : nullptr;
        char veut[96];
        snprintf(veut, sizeof veut, "0 époque(s) absente(s) au début, %u à la fin", 3600000 / H[h].ms - 1);
        if (p) constats(nom, t, (size_t)(p + 1 - t), 0, 1,
                        H[h].pas > 0.0 ? veut : "une seule époque, intervalle inconnu",
                        "contrôle : haut débit, une seule époque");
        free(t);
    }
}

/* Exercices de conformité à partir d'un fichier d'observations réellement publié. */
static void ordre_pgm(const char *t)
{
    bool correcte = pgm_deux(t);
    C_CHECK(correcte, "observations RINEX 4.02 : PGM en ligne 2");
    if (!correcte) return;
    const char *pgm = strchr(t, '\n') + 1;
    const char *suite = strchr(pgm, '\n') + 1;
    const char *fin = strchr(suite, '\n');
    C_CHECK(fin, "observations RINEX 4.02 : en-tête terminé");
    if (!fin) return;
    const char *apres = fin + 1;
    size_t debut = (size_t)(pgm - t), longueur = (size_t)(suite - pgm), autre = (size_t)(apres - suite);

    ge_ds texte = {0};
    ge_ds_catn(&texte, t, debut);
    ge_ds_catn(&texte, suite, autre);
    ge_ds_catn(&texte, pgm, longueur);
    ge_ds_cat(&texte, apres);
    constats(nullptr, texte.s, texte.len, 1, 0, "la deuxième ligne doit être PGM", "contrôle : PGM déplacé");
    ge_obs_report q = {0};
    C_CHECK(ge_check_obs(texte.s, texte.len, &q) == GC_OK && q.n_findings == 1 && q.findings[0].line == 2,
            "contrôle : diagnostic sur la ligne 2");
    ge_obs_report_free(&q);
    /* En 3.05, garder la tolérance d'ordre tout en demandant l'enregistrement de phase. */
    memcpy(texte.s + 5, "3.05", 4);
    constats(nullptr, texte.s, texte.len, 1, 0, "obligatoire absent : SYS / PHASE SHIFT",
             "contrôle 3.05 : PGM déplacé, seul SYS / PHASE SHIFT manque");
    ge_ds_free(&texte);

    ge_ds_catn(&texte, t, (size_t)(suite - t));
    ge_ds_catn(&texte, pgm, longueur);
    ge_ds_cat(&texte, suite);
    constats(nullptr, texte.s, texte.len, 0, 0, nullptr, "contrôle : historique PGM contigu");
    ge_ds_free(&texte);

    ge_ds_catn(&texte, t, (size_t)(apres - t));
    ge_ds_catn(&texte, pgm, longueur);
    ge_ds_cat(&texte, apres);
    constats(nullptr, texte.s, texte.len, 1, 0, "PGM / RUN BY / DATE supplémentaires", "contrôle : historique PGM séparé");
    ge_ds_free(&texte);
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
    ordre_pgm(t);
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
    p = strstr(t, "\n> ");
    p = p ? strstr(p + 1, "\n> ") : nullptr;
    C_CHECK(p != nullptr, "contrôle : deux époques");
    if (p) constats(nom, t, (size_t)(p + 1 - t), 0, 1, "0 époque(s) absente(s) au début, 119 à la fin",
                    "contrôle : une seule époque de 30 s");
    constats("TEST00FRA_R_20263050300_01H_30S_MO.rnx", t, n, 0, 1, "en dehors de la période",
             "contrôle : époques d'une autre heure");
    constats("TEST00FRA_R_20263050000_01D_30S_MO.rnx.gz", t, n, 0, 1,
             "240 époque(s) absente(s) au début, 2520 à la fin", "contrôle : une heure dans un nom d'un jour");
    constats("TEST00FRA_R_20263050000_01D-2_30S_MO.rnx", t, n, 0, 0, nullptr, "contrôle : partie 2, reste ailleurs");
    constats("TEST00FRA_R_20263050300_01H-2_30S_MO.rnx.gz", t, n, 0, 1, "en dehors de la période",
             "contrôle : partie 2, époques d'une autre heure");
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
    haut_debit();
    ge_obs_report q = {0};
    C_CHECK(st_rinex_controle(nullptr, "", 0, &q) == GC_OK && !q.conform, "contrôle : fichier vide");
    ge_obs_report_free(&q);
}

void c_contenu(void)
{
    minuit_tache(30, false);
    minuit_tache(1, false);
    minuit_tache(1, true);
    minuit_tampon();
    minuit_croisements();
    minuit_fin(false);
    minuit_fin(true);
    minuit_navigation();
    dates_1020();
    verrouillage();
    canaux();
    controle();
    char racine[512];
    srx_base(racine, sizeof racine, "contenu");
    srx_rm_rf(racine);
}
