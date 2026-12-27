/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C : pendant un secours, jamais les mesures de deux antennes sous un même
 * identifiant de station (écart voulu avec la Station Rust, voir st_route.h). La chaîne A lit le
 * récepteur du toit, B un second récepteur de la même antenne (il complète BeiDou), V une base
 * voisine à 5 km (GPS seul), en secours de A : chaîne à part, ou seconde entrée directe de A. */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gc_test/harness.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_time.h"
#include "gnss_codec/gc_station.h"
#include "station/st_config.h"
#include "station/st_route.h"

#define CHECK(what, cond) ((cond) ? c_ok() : c_fail(what, #cond))

enum { ID_A = 100, ID_B = 7, ID_V = 9, GPS = 1074, BDS = 1124 };
#define X_TOIT 4200000.0
#define X_VOISINE 4205000.0
#define T0 1790000000000ll

/* Ce qui est sorti depuis le dernier `vider`. */
typedef struct {
    int gps_a, gps_v, bds_a, bds_v; /* MSM par identifiant : 100 (A), 101 (secours) */
    int pos_a, pos_v;               /* 1005, position conforme à l'identifiant */
    int faux;                       /* position d'une antenne sous l'identifiant de l'autre, ou autre identifiant */
} vu_t;

static void note(void *arg, const uint8_t *f, size_t n)
{
    vu_t *v = arg;
    size_t off, pn;
    gc_frame_payload(f, n, &off, &pn);
    const uint8_t *p = f + off;
    uint16_t t = gc_frame_msg_type(f, n);
    int id = pn >= 3 ? (p[1] & 0x0f) << 8 | p[2] : -1;
    bool a = id == ID_A, s = id == ID_A + 1;
    gc_station_position sp;
    if (!a && !s) v->faux++;
    else if (t == GPS) *(a ? &v->gps_a : &v->gps_v) += 1;
    else if (t == BDS) *(a ? &v->bds_a : &v->bds_v) += 1;
    else if (t == 1005 && gc_decode_1005(p, pn, &sp) == GC_OK) {
        if (fabs(sp.x - (a ? X_TOIT : X_VOISINE)) > 0.001) v->faux++;
        else *(a ? &v->pos_a : &v->pos_v) += 1;
    }
}

static void rien(void *arg, const uint8_t *f, size_t n)
{
    (void)arg;
    (void)f;
    (void)n;
}

/* MSM4 sans satellite : type, station, époque, bit « message suivant ». */
static size_t msm(uint16_t type, uint16_t id, uint32_t tow, bool suite, uint8_t *out, size_t cap)
{
    uint8_t p[22] = {(uint8_t)(type >> 4), (uint8_t)((type & 0x0f) << 4 | id >> 8), (uint8_t)id,
                     (uint8_t)(tow >> 22), (uint8_t)(tow >> 14), (uint8_t)(tow >> 6),
                     (uint8_t)((tow & 0x3f) << 2 | (suite ? 2 : 0))};
    size_t n = 0;
    return gc_encode_frame(p, sizeof p, out, cap, &n) == GC_OK ? n : 0;
}

typedef struct {
    st_config cfg;
    st_pipeline_status ps;
    int64_t sw[256];
    st_router *r;
    vu_t v;
} banc_t;

static const char SECOURS_CHAINE[] = "kind = \"chain\"\nid = \"V\"\n";
static const char SECOURS_DIRECT[] = "kind = \"ntrip\"\nhost = \"127.0.0.1\"\nport = 9\nmountpoint = \"V\"\n";

/* `secours` : seconde entrée de A ; `groupe_v` : groupe d'antenne déclaré par la chaîne V (vide : aucun). */
static bool ouvrir(banc_t *b, const char *secours, const char *groupe_v)
{
    char toml[2048];
    int n = snprintf(toml, sizeof toml,
                     "[[pipeline]]\nid = \"A\"\nfailover_after_s = 5\n"
                     "[pipeline.station]\nstation_id = %d\necef = [%.1f, 170000.0, 4780000.0]\n"
                     "antenna_group = \"toit\"\ninject_every_s = 2\n[pipeline.complete]\nfrom = [\"B\"]\n"
                     "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9\"\n"
                     "[[pipeline.input]]\n%s"
                     "[[pipeline]]\nid = \"B\"\n[pipeline.station]\nstation_id = 200\nantenna_group = \"toit\"\n"
                     "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:10\"\n"
                     "[[pipeline]]\nid = \"V\"\n[pipeline.station]\nstation_id = 300\n"
                     "ecef = [%.1f, 170000.0, 4775500.0]\n%s%s%s"
                     "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:11\"\n",
                     ID_A, X_TOIT, secours, groupe_v[0] ? X_TOIT : X_VOISINE, groupe_v[0] ? "antenna_group = \"" : "",
                     groupe_v, groupe_v[0] ? "\"\n" : "");
    *b = (banc_t){.ps = {.id = "A"}};
    if (n < 0 || (size_t)n >= sizeof toml || !st_config_parse(toml, (size_t)n, &b->cfg)) return false;
    b->ps.switch_times_ms = b->sw;
    b->r = st_router_new(&b->cfg, &b->cfg.pipelines[0], &b->ps, note, rien, &b->v);
    if (!b->r) st_config_free(&b->cfg);
    return b->r;
}

static void fermer(banc_t *b)
{
    st_router_free(b->r);
    st_config_free(&b->cfg);
}

/* Une seconde de flux : A (si présent), le complément B, la base voisine V (si présente), le tic. */
static bool seconde(banc_t *b, int s, bool a, bool v)
{
    uint8_t f[64];
    int64_t now = T0 + s * 1000;
    uint32_t tow = 100000000u + (uint32_t)s * 1000u;
    size_t n = msm(GPS, ID_A, tow, false, f, sizeof f);
    bool ok = n && (!a || st_router_input(b->r, 0, 1, f, n, now));
    n = msm(BDS, ID_B, tow - 14000u, false, f, sizeof f);
    ok = ok && n && st_router_other(b->r, f, n, now + 50);
    n = msm(GPS, ID_V, tow, false, f, sizeof f);
    ok = ok && n && (!v || st_router_input(b->r, 1, 1, f, n, now + 100));
    return ok && st_router_timeout(b->r, now + 500) && st_router_tick(b->r, now + 600);
}

static bool secondes(banc_t *b, int de, int a_, bool a, bool v)
{
    bool ok = true;
    b->v = (vu_t){0};
    for (int s = de; ok && s < a_; s++) ok = seconde(b, s, a, v);
    return ok;
}

/* Un secours par une autre antenne arrête le complément ; il reprend au retour de A. */
static void c_autre_antenne(void)
{
    static banc_t b;
    bool ouvert = ouvrir(&b, SECOURS_CHAINE, "");
    CHECK("secours : routeur", ouvert);
    if (!ouvert) return;
    CHECK("A en marche : trames", secondes(&b, 0, 10, true, true));
    CHECK("A en marche : A complété par B, sous l'identifiant de A",
          b.v.gps_a >= 9 && b.v.bds_a >= 8 && !b.v.gps_v && !b.v.bds_v && b.v.pos_a && !b.v.pos_v && !b.v.faux);
    CHECK("A en marche : BeiDou manque à A", b.ps.has_complete && b.ps.complete.n_missing == 1);
    CHECK("A débranché : bascule", secondes(&b, 10, 17, false, true));
    uint64_t ajoutees = b.ps.complete.added;
    CHECK("secours en marche : trames", secondes(&b, 17, 30, false, true));
    CHECK("secours en marche : V seule, avec sa position",
          b.ps.has_active_input && b.ps.active_input == 1 && b.v.gps_v == 13 && b.v.pos_v && !b.v.gps_a &&
              !b.v.pos_a && !b.v.faux);
    CHECK("secours en marche : aucune mesure de B avec celles de V", !b.v.bds_v && !b.v.bds_a);
    CHECK("secours en marche : complément à l'arrêt dans l'état",
          b.ps.complete.added == ajoutees && !b.ps.complete.n_missing);
    CHECK("A rebranché : reprise", secondes(&b, 30, 40, true, true));
    CHECK("A rebranché : trames", secondes(&b, 40, 50, true, true));
    CHECK("A rebranché : A complété par B de nouveau",
          b.ps.active_input == 0 && b.v.gps_a >= 9 && b.v.bds_a >= 8 && !b.v.gps_v && !b.v.bds_v && !b.v.faux);
    fermer(&b);
}

/* Un secours lu directement n'a pas d'antenne déclarée : complément à l'arrêt, reprise au retour de A.
 * La position reste celle de la chaîne A, sous l'identifiant du secours. */
static void c_secours_direct(void)
{
    static banc_t b;
    bool ouvert = ouvrir(&b, SECOURS_DIRECT, "");
    CHECK("secours direct : routeur", ouvert);
    if (!ouvert) return;
    CHECK("secours direct, A en marche : trames", secondes(&b, 0, 10, true, true));
    CHECK("secours direct, A en marche : A complété par B",
          b.v.gps_a >= 9 && b.v.bds_a >= 8 && !b.v.gps_v && !b.v.bds_v && !b.v.faux);
    CHECK("secours direct : bascule", secondes(&b, 10, 17, false, true));
    uint64_t ajoutees = b.ps.complete.added;
    CHECK("secours direct en marche : trames", secondes(&b, 17, 30, false, true));
    CHECK("secours direct en marche : V diffusée",
          b.ps.has_active_input && b.ps.active_input == 1 && b.v.gps_v == 13 && !b.v.gps_a);
    CHECK("secours direct en marche : aucune mesure de B avec celles de V", !b.v.bds_v && !b.v.bds_a);
    CHECK("secours direct en marche : complément à l'arrêt dans l'état",
          b.ps.complete.added == ajoutees && !b.ps.complete.n_missing);
    CHECK("secours direct, A rebranché : reprise", secondes(&b, 30, 40, true, true));
    CHECK("secours direct, A rebranché : trames", secondes(&b, 40, 50, true, true));
    CHECK("secours direct, A rebranché : A complété par B de nouveau",
          b.ps.active_input == 0 && b.v.gps_a >= 9 && b.v.bds_a >= 8 && !b.v.gps_v && !b.v.bds_v && !b.v.faux);
    fermer(&b);
}

/* Un secours par la même antenne garde le complément. */
static void c_meme_antenne(void)
{
    static banc_t b;
    bool ouvert = ouvrir(&b, SECOURS_CHAINE, "toit");
    CHECK("même antenne : routeur", ouvert);
    if (!ouvert) return;
    CHECK("même antenne : bascule", secondes(&b, 0, 5, true, true) && secondes(&b, 5, 15, false, true));
    CHECK("même antenne : trames", secondes(&b, 15, 25, false, true));
    CHECK("même antenne : le secours reste complété par B",
          b.ps.active_input == 1 && b.v.gps_v >= 9 && b.v.bds_v >= 8 && b.ps.complete.n_missing == 1);
    fermer(&b);
}

/* Station démarrée sans A : la première trame de V part déjà sous l'identifiant du secours. */
static void c_depart_sur_secours(void)
{
    static banc_t b;
    bool ouvert = ouvrir(&b, SECOURS_CHAINE, "");
    CHECK("départ sur le secours : routeur", ouvert);
    if (!ouvert) return;
    CHECK("départ sur le secours : trames", secondes(&b, 0, 1, false, true));
    CHECK("départ sur le secours : première trame sous l'identifiant du secours",
          b.v.gps_v == 1 && !b.v.gps_a && !b.v.bds_a && !b.v.faux);
    /* Tout se tait, puis V revient seule. */
    CHECK("tout se tait", secondes(&b, 1, 10, false, false) && !b.ps.has_active_input);
    CHECK("retour de V : trames", secondes(&b, 10, 12, false, true));
    CHECK("retour de V : toujours sous l'identifiant du secours", b.v.gps_v == 2 && !b.v.gps_a && !b.v.faux);
    fermer(&b);
}

/* Les deux prises restent ouvertes. Le principal peut aussi être lent ou repartir. */
static bool scenario(int pas, bool frais, bool reprise)
{
    static banc_t b;
    if (!ouvrir(&b, SECOURS_CHAINE, "")) return false;
    bool ok = true;
    for (int s = 0; s <= (reprise ? 36 : 24); s++) {
        int64_t now = T0 + s * 1000;
        int a = s < 5 || (reprise && s > 24) ? s : (pas ? s - s % pas : 4);
        for (size_t i = 0; i < 2; i++) {
            uint8_t f[64];
            int epoch = i ? (frais ? s : 0) : a;
            uint32_t tow = (uint32_t)gc_gps_tow_ms(T0 + epoch * 1000);
            size_t n = msm(GPS, i ? ID_V : ID_A, tow, false, f, sizeof f);
            ok = ok && n && st_router_input(b.r, i, 1, f, n, now);
        }
        ok = ok && st_router_tick(b.r, now);
        if (s == 24 || s == 36)
            ok = ok && b.ps.has_active_input && b.ps.active_input == (size_t)(!pas && frais && s == 24);
    }
    fermer(&b);
    return ok;
}

/* Une vraie minute de silence entre deux mesures du primaire, le secours
 * progressant chaque seconde. Le délai de silence autorisé vaut 90 s. */
static bool slow_primary(bool replay)
{
    static const char toml[] = "[[pipeline]]\nid=\"A\"\nfailover_after_s=90\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n";
    static banc_t b;
    b = (banc_t){.ps.id = "A"};
    if (!st_config_parse(toml, sizeof toml - 1, &b.cfg)) return false;
    b.ps.switch_times_ms = b.sw;
    b.r = st_router_new(&b.cfg, &b.cfg.pipelines[0], &b.ps, note, rien, &b.v);
    bool ok = b.r != nullptr;
    for (int s = 0; ok && s < 600; s++) {
        int64_t now = T0 + s * 1000;
        for (size_t i = 0; i < 2; i++) {
            if (!i && !replay && s % 60) continue;
            uint8_t f[64];
            int64_t epoch = i ? now : now - (s % 60) * 1000;
            size_t n = msm(GPS, i ? ID_V : ID_A, (uint32_t)gc_gps_tow_ms(epoch), false, f, sizeof f);
            ok = ok && n && st_router_input(b.r, i, 1, f, n, now);
        }
        ok = ok && st_router_tick(b.r, now) && b.ps.has_active_input && b.ps.active_input == 0;
    }
    fermer(&b);
    return ok;
}

/* Une seule fin par époque. Après la bascule, reconnecter le primaire
 * figé ou espacer ses répétitions au-delà du délai de secours. */
static bool sans_retour(bool irregular)
{
    static banc_t b;
    if (!ouvrir(&b, SECOURS_CHAINE, "")) return false;
    bool ok = true;
    for (int s = 0; ok && s <= 57; s++) {
        int64_t now = T0 + s * 1000;
        for (size_t i = 0; i < 2; i++) {
            if (!i && irregular && s >= 16 && s < 40 && s != 23 && s != 29 && s != 30 && s != 38) continue;
            uint8_t f[64];
            int epoch = i || s < 5 || s >= 40 ? s : 4;
            uint32_t tow = (uint32_t)gc_gps_tow_ms(T0 + epoch * 1000);
            size_t n = msm(GPS, i ? ID_V : ID_A, tow, false, f, sizeof f);
            uint64_t session = !i && !irregular && s >= 16 ? 2 : 1;
            ok = ok && n && st_router_input(b.r, i, session, f, n, now);
            if (s >= 15 && s < 40) ok = ok && b.ps.has_active_input && b.ps.active_input == 1;
        }
        ok = ok && st_router_tick(b.r, now);
        if (s >= 15 && s < 40) ok = ok && b.ps.has_active_input && b.ps.active_input == 1;
    }
    ok = ok && b.ps.has_active_input && b.ps.active_input == 0;
    fermer(&b);
    return ok;
}

/* L'entrée choisie et les observations effectivement sorties doivent concorder.
 * Les identifiants reçus sont identiques, le routeur ajoute le rang de l'entrée. */
typedef struct {
    unsigned sent[3], closed[3];
    int64_t now, age;
    bool bad;
} progression;

static void emitted(void *arg, const uint8_t *f, size_t n)
{
    progression *b = arg;
    gc_msm_header h;
    if (n < 6 || gc_crc24q(f, n) || gc_decode_msm_header(f + 3, n - 6, &h) != GC_OK ||
        h.station_id < ID_A || h.station_id > ID_A + 2 ||
        gc_latency_ms(&h.epoch, b->now, &b->age) != GC_OK) {
        b->bad = true;
        return;
    }
    b->sent[h.station_id - ID_A]++;
    if (!h.multiple_message) b->closed[h.station_id - ID_A]++;
}

/* La fin qui établit le gel ne doit pas abandonner les fragments déjà
 * partis sous l'identifiant du principal. Une trame seule n'est pas engagée. */
static bool cloture_gel(bool multiple)
{
    static const char toml[] = "[[pipeline]]\nid=\"A\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n";
    st_config cfg;
    if (!st_config_parse(toml, sizeof toml - 1, &cfg)) return false;
    int64_t sw[256];
    st_pipeline_status ps = {.id = "A", .switch_times_ms = sw};
    progression b = {0};
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, emitted, rien, &b);
    bool ok = r != nullptr;
    for (int s = 0; ok && s <= 16; s++) {
        int64_t now = T0 + s * 1000;
        uint32_t tow = (uint32_t)gc_gps_tow_ms(s < 5 ? now : T0 + 4000);
        const uint16_t types[] = {1077, 1097, 1127};
        uint8_t f[64];
        for (size_t j = multiple ? 0 : 2; j < 3; j++) {
            uint32_t stamp = j == 2 ? (tow + 604800000u - 14000u) % 604800000u : tow;
            size_t n = msm(types[j], ID_A, stamp, j != 2, f, sizeof f);
            b.now = now + (int64_t)j;
            ok = ok && n && st_router_input(r, 0, 1, f, n, b.now);
        }
        b.now = now + 10;
        size_t n = msm(1077, ID_A, (uint32_t)gc_gps_tow_ms(now), false, f, sizeof f);
        ok = ok && n && st_router_input(r, 1, 1, f, n, b.now) && !b.bad &&
             b.sent[0] == b.closed[0] * (multiple ? 3u : 1u);
    }
    ok = ok && ps.has_active_input && ps.active_input == 1 && b.closed[1] > 0 &&
         b.closed[0] == (multiple ? 15u : 14u);
    st_router_free(r);
    st_config_free(&cfg);
    return ok;
}

enum situation { MINUTE, RATTRAPAGE, TROIS, SANS_FRAIS, RETOUR_TROIS };

static bool verifier_progression(enum situation cas)
{
    static const char toml[] = "[[pipeline]]\nid=\"A\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10243\"\n";
    st_config cfg;
    if (!st_config_parse(toml, sizeof toml - 1, &cfg)) return false;
    int64_t sw[256];
    st_pipeline_status ps = {.id = "A", .switch_times_ms = sw};
    progression b = {0};
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, emitted, rien, &b);
    bool ok = r && cfg.pipelines->failover_after_s == 10;
    for (int s = 0; ok && s <= 185; s++) {
        int a = cas == MINUTE ? s - s % 60 : (s < 5 ? s : 4);
        bool retour = cas == RATTRAPAGE || cas == RETOUR_TROIS;
        bool trois = cas == TROIS || cas == RETOUR_TROIS;
        if (retour && s >= 65) a = s < 120 ? s - 60 : s;
        const int times[] = {a, trois || cas == SANS_FRAIS ? s - 60 : s, s};
        for (size_t i = 0; i < (trois ? 3u : 2u); i++) {
            uint8_t f[64];
            uint32_t tow = (uint32_t)gc_gps_tow_ms(T0 + times[i] * 1000);
            size_t n = msm(GPS, ID_A, tow, false, f, sizeof f);
            b.now = T0 + s * 1000 + (int64_t)i * 10;
            uint64_t session = retour && !i && s >= 65 ? 2 : 1;
            ok = ok && n && st_router_input(r, i, session, f, n, b.now);
            if (cas == MINUTE || cas == SANS_FRAIS) ok = ok && ps.has_active_input && !ps.active_input;
            if (cas == RATTRAPAGE && s >= 20 && s < 120) ok = ok && ps.active_input == 1;
            if (cas == TROIS && s >= 20) ok = ok && ps.active_input == 2;
            if (cas == RETOUR_TROIS && s >= 20 && s < 131) ok = ok && ps.active_input == 2;
        }
        ok = ok && st_router_tick(r, b.now + 10) && ps.has_active_input && !b.bad;
        if ((retour || trois) && s >= 20) ok = ok && b.age <= 20;
    }
    if (cas == TROIS) ok = ok && !b.sent[1] && b.sent[2] >= 160;
    else if (cas == RETOUR_TROIS) ok = ok && !b.sent[1] && b.sent[2] >= 100 && !ps.active_input;
    else if (cas == RATTRAPAGE) ok = ok && b.sent[1] >= 90 && b.sent[0] >= 50 && !ps.active_input;
    else ok = ok && b.sent[0] == 186 && !b.sent[1];
    st_router_free(r);
    st_config_free(&cfg);
    return ok;
}

void c_secours(void)
{
    st_mode_herite_set(false);
    c_autre_antenne();
    c_secours_direct();
    c_meme_antenne();
    CHECK("cadence inconnue puis minute, délai par défaut", verifier_progression(MINUTE));
    CHECK("reconnexion en retard puis mesures courantes", verifier_progression(RATTRAPAGE));
    CHECK("seule la troisième entrée est fraîche", verifier_progression(TROIS));
    CHECK("pas de détour par le secours en retard au retour", verifier_progression(RETOUR_TROIS));
    CHECK("aucun secours frais, conserver le principal", verifier_progression(SANS_FRAIS));
    CHECK("fermer le MSM commencé avant le gel", cloture_gel(true));
    CHECK("ne pas commencer un MSM figé à la bascule", cloture_gel(false));
    CHECK("primaire figé reconnecté", sans_retour(false));
    CHECK("primaire figé aux arrivées irrégulières", sans_retour(true));
    CHECK("secours frais malgré un flux figé", scenario(0, true, true));
    CHECK("deux flux figés, garder le principal", scenario(0, false, false));
    CHECK("époques espacées", scenario(4, true, false));
    CHECK("primaire à la minute, secours à la seconde", slow_primary(false));
    CHECK("mesure à la minute répétée entre deux époques", slow_primary(true));
    c_depart_sur_secours();
    st_mode_herite_set(true);
}
