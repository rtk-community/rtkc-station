/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C : pendant un secours, jamais les mesures de deux antennes sous un même
 * identifiant de station (écart voulu avec la Station Rust, voir st_route.h). La chaîne A lit le
 * récepteur du toit, B un second récepteur de la même antenne (il complète BeiDou), V une base
 * voisine à 5 km (GPS seul), en secours de A : chaîne à part, ou seconde entrée directe de A. */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "gc_test/harness.h"
#include "gnss_codec/gc_frame.h"
#include "gnss_codec/gc_time.h"
#include "gnss_codec/gc_station.h"
#include "station/st_config.h"
#include "station/st_route.h"
#include "../src/st_releve.h"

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

/* Vérifier la 1005 réellement émise par le routeur, une fois passée
 * par la sortie à antenne nulle, et la déclaration restée en configuration. */
typedef struct {
    st_router *r;
    st_shaper sh;
    double x;
    unsigned sent;
} pco_test;

static void point(void *arg, const uint8_t *f, size_t n)
{
    pco_test *b = arg;
    if (gc_frame_msg_type(f, n) != 1005) return;
    uint8_t *out = nullptr;
    size_t len;
    gc_station_position got;
    const st_station_rewrite *source = st_router_voisine(b->r);
    if (source && st_shaper_from(&b->sh, source, f, n, &out, &len) == 1 && len >= 6 &&
        !gc_crc24q(out, len) && gc_decode_1005(out + 3, len - 6, &got) == GC_OK) {
        b->x = got.x;
        b->sent++;
    }
    free(out);
}

static bool secours_pco(const char *declaration, double expected, bool explicit_pco)
{
    char toml[1024];
    int len = snprintf(toml, sizeof toml,
        "[[pipeline]]\nid=\"A\"\n[pipeline.station]\nstation_id=100\nantenna=\"TYPE-A\"\n"
        "antenna_pco_l1_neu_mm=[0.0,0.0,120.0]\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"chain\"\nid=\"V\"\n"
        "[[pipeline]]\nid=\"V\"\n[pipeline.station]\nstation_id=300\n%s\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n", declaration);
    st_config cfg;
    if (len < 0 || (size_t)len >= sizeof toml || !st_config_parse(toml, (size_t)len, &cfg)) return false;
    int64_t sw[256];
    st_pipeline_status ps = {.id = "A", .switch_times_ms = sw};
    pco_test b = {0};
    b.r = st_router_new(&cfg, cfg.pipelines, &ps, point, rien, &b);
    uint8_t f[64], pl[32];
    size_t n = msm(GPS, ID_V, 100000000, false, f, sizeof f), pn;
    gc_station_position pos = {.msg_type = 1005, .station_id = ID_V, .x = 6378137};
    bool ok = b.r && st_shaper_init(&b.sh, nullptr, 0, nullptr, 0, true, &cfg.pipelines[0].station) &&
              n && st_router_input(b.r, 1, 1, f, n, T0) && ps.has_active_input && ps.active_input == 1 &&
              gc_encode_1005(&pos, pl, sizeof pl, &pn) == GC_OK &&
              gc_encode_frame(pl, pn, f, sizeof f, &n) == GC_OK &&
              st_router_input(b.r, 1, 1, f, n, T0 + 1) && b.sent == 1 &&
              fabs(b.x - pos.x - expected / 1000.) < 0.0001 &&
              cfg.pipelines[1].station.has_pco == explicit_pco;
    st_shaper_free(&b.sh);
    st_router_free(b.r);
    st_config_free(&cfg);
    return ok;
}

static void c_decalage(void)
{
    st_station_rewrite a = {.has_pco = true, .antenna_pco_l1_neu_mm = {0, 0, 20}};
    st_station_rewrite v = {.has_pco = true, .antenna_pco_l1_neu_mm = {0, 0, 120}};
    st_station_rewrite inconnue = {0};
    st_shaper sh;
    bool ok = st_shaper_init(&sh, nullptr, 0, nullptr, 0, true, &a);
    CHECK("centre de phase : préparation", ok);
    if (!ok) return;
    const st_station_rewrite *source[] = {nullptr, &v, &inconnue, nullptr};
    const double mm[] = {20, 120, 0, 20};
    for (int k = 0; k < 4; k++) {
        uint8_t pl[32], f[64], *out = nullptr;
        size_t pn, n, len;
        gc_station_position pos = {.msg_type = 1005, .x = 6378137, .station_id = 41}, got;
        CHECK("centre de phase de la trame",
              gc_encode_1005(&pos, pl, sizeof pl, &pn) == GC_OK &&
              gc_encode_frame(pl, pn, f, sizeof f, &n) == GC_OK &&
              st_shaper_from(&sh, source[k], f, n, &out, &len) == 1 && len >= 6 &&
              gc_decode_1005(out + 3, len - 6, &got) == GC_OK && got.station_id == 41 &&
              fabs(got.x - pos.x - mm[k] / 1000.) < 0.0001);
        free(out);
    }
    st_shaper_free(&sh);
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

/* À la seconde 5 le principal a expiré. Sur le secours, la trame
 * précédente fermait son époque ou en était seulement un fragment. */
enum handoff { ONE, MULTIPLE, PARTIAL, RECONNECTED, TICK };
static bool premiere_epoque(enum handoff mode)
{
    static banc_t b;
    if (!ouvrir(&b, SECOURS_CHAINE, "")) return false;
    uint8_t f[64];
    size_t n = msm(GPS, ID_A, 100000000, false, f, sizeof f);
    bool ok = n && st_router_input(b.r, 0, 1, f, n, T0);
    n = msm(GPS, ID_V, mode == PARTIAL ? 100005000 : 100004000, mode == PARTIAL, f, sizeof f);
    ok = ok && n && st_router_input(b.r, 1, 1, f, n, T0 + 4000);
    if (mode == TICK) ok = ok && st_router_tick(b.r, T0 + 5000);
    b.v = (vu_t){0};
    uint64_t session = mode == RECONNECTED ? 2 : 1;
    n = msm(GPS, ID_V, 100005000, mode == MULTIPLE, f, sizeof f);
    ok = ok && n && st_router_input(b.r, 1, session, f, n, T0 + 5001);
    if (mode == MULTIPLE) {
        n = msm(GPS, ID_V, 100005000, false, f, sizeof f);
        ok = ok && n && st_router_input(b.r, 1, session, f, n, T0 + 5002);
    }
    int expected = mode == PARTIAL || mode == RECONNECTED ? 0 : mode == MULTIPLE ? 2 : 1;
    ok = ok && b.ps.has_active_input && b.ps.active_input == 1 && b.v.gps_v == expected &&
         !b.v.gps_a && !b.v.faux;
    n = msm(GPS, ID_V, 100006000, false, f, sizeof f);
    ok = ok && n && st_router_input(b.r, 1, session, f, n, T0 + 6000) &&
         b.v.gps_v == expected + 1 && !b.v.faux;
    fermer(&b);
    return ok;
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

/* Principal figé à la 60e seconde, délai de 10 s. `age` : retard du secours en
 * millisecondes ; `date` : époque du principal, en secondes. */
typedef struct { int64_t (*age)(int s); int (*date)(int s); int duree, pas, coupure, bascules; } fige;

static int64_t age_alterne(int s) { return s / 30 % 2 ? 2500 : 1500; }
static int64_t age_constant(int s) { (void)s; return 2500; }
static int64_t age_nul(int s) { (void)s; return 0; }
static int date_figee(int s) { return s < 60 ? s : 60; }
static int date_a_coups(int s) { return s < 60 ? s : s - s % 20; }

static bool principal_fige(fige c)
{
    static const char toml[] = "[[pipeline]]\nid=\"A\"\nfailover_after_s=10\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n";
    static banc_t b;
    b = (banc_t){.ps.id = "A"};
    if (!st_config_parse(toml, sizeof toml - 1, &b.cfg)) return false;
    b.ps.switch_times_ms = b.sw;
    b.r = st_router_new(&b.cfg, &b.cfg.pipelines[0], &b.ps, note, rien, &b.v);
    bool ok = b.r != nullptr;
    int bascules = 0;
    size_t avant = 0;
    for (int s = 0; ok && s < c.duree; s += s < 120 ? 1 : c.pas) {
        int64_t now = T0 + s * 1000LL;
        for (size_t k = 0; k < 2; k++) {
            size_t i = s / 10 % 2 ? 1 - k : k; /* ordre d'arrivée changeant */
            uint8_t f[64];
            int64_t t = i ? now - c.age(s) : T0 + c.date(s) * 1000LL;
            size_t n = msm(GPS, i ? ID_V : ID_A, (uint32_t)gc_gps_tow_ms(t), false, f, sizeof f);
            uint64_t session = !i && c.coupure ? 1 + (uint64_t)(s / c.coupure) : 1;
            ok = ok && n && st_router_input(b.r, i, session, f, n, now + (int64_t)k * 80);
        }
        ok = ok && st_router_tick(b.r, now + 100) && b.ps.has_active_input;
        bascules += b.ps.active_input != avant;
        avant = b.ps.active_input;
    }
    ok = ok && avant == 1 && bascules == c.bascules;
    if (!ok) fprintf(stderr, "principal figé : %d bascule(s), entrée %zu\n", bascules, avant);
    fermer(&b);
    return ok;
}

/* Position corrigée pendant l'attente du retour : l'ancienne ne repart pas après elle. */
static double derniere_x;
static void retenir_x(void *arg, const uint8_t *f, size_t n)
{
    (void)arg;
    gc_station_position p;
    if (gc_frame_msg_type(f, n) == 1005 && gc_decode_1005(f + 3, n - 6, &p) == GC_OK) derniere_x = p.x;
}

static bool position_recente(void)
{
    static const char toml[] = "[[pipeline]]\nid=\"A\"\nfailover_after_s=5\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n"
        "[[pipeline.output]]\nkind=\"ntrip\"\nhost=\"127.0.0.1\"\nport=9\nmountpoint=\"A\"\n";
    st_config cfg;
    if (!st_config_parse(toml, sizeof toml - 1, &cfg)) return false;
    int64_t sw[256];
    st_pipeline_status ps = {.id = "A", .switch_times_ms = sw};
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, retenir_x, rien, nullptr);
    bool ok = r != nullptr;
    derniere_x = 0;
    for (int s = 0; ok && s < 30; s++) {
        int64_t now = T0 + s * 1000;
        uint8_t f[64], pl[32];
        size_t n, pn;
        /* Avant chaque mesure du principal : une position, puis sa correction. */
        gc_station_position p = {.msg_type = 1005, .station_id = ID_A,
                                 .x = s && ps.has_active_input && ps.active_input == 0 ? 4000100 : 4000000};
        if (s >= 5) {
            ok = gc_encode_1005(&p, pl, sizeof pl, &pn) == GC_OK &&
                 gc_encode_frame(pl, pn, f, sizeof f, &n) == GC_OK && st_router_input(r, 0, 1, f, n, now);
            n = msm(GPS, ID_A, (uint32_t)gc_gps_tow_ms(now), false, f, sizeof f);
            ok = ok && n && st_router_input(r, 0, 1, f, n, now);
            if (p.x > 4000050) ok = ok && derniere_x > 4000050;
        }
        n = msm(GPS, ID_V, (uint32_t)gc_gps_tow_ms(now), false, f, sizeof f);
        ok = ok && n && st_router_input(r, 1, 1, f, n, now + 100) && st_router_tick(r, now + 200);
    }
    ok = ok && derniere_x > 4000050;
    st_router_free(r);
    st_config_free(&cfg);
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

enum situation { MINUTE, RATTRAPAGE, TROIS, SANS_FRAIS, DEPART, RETOUR_TROIS };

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
        if (cas == DEPART) a = 0;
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
            if (cas == DEPART && s >= 95) ok = ok && ps.active_input == 1;
            if (cas == RETOUR_TROIS && s >= 20 && s < 131) ok = ok && ps.active_input == 2;
        }
        ok = ok && st_router_tick(r, b.now + 10) && ps.has_active_input && !b.bad;
        if ((retour || trois) && s >= 20) ok = ok && b.age <= 20;
    }
    if (cas == TROIS) ok = ok && !b.sent[1] && b.sent[2] >= 160;
    else if (cas == RETOUR_TROIS) ok = ok && !b.sent[1] && b.sent[2] >= 100 && !ps.active_input;
    else if (cas == RATTRAPAGE) ok = ok && b.sent[1] >= 90 && b.sent[0] >= 50 && !ps.active_input;
    else if (cas == DEPART) ok = ok && b.sent[1] >= 85;
    else ok = ok && b.sent[0] == 186 && !b.sent[1];
    st_router_free(r);
    st_config_free(&cfg);
    return ok;
}

/* Principal figé à partir de 60 s. REPRISE : à 120 s, six époques nouvelles, puis plus rien (câble
 * débranché). ISOLEE : de même, avec une seule époque nouvelle à 300 s. DEBRANCHE : plus rien dès 120 s.
 * REPETE : la même époque est répétée jusqu'au bout. Le premier secours donne une époque toutes les
 * `pas` secondes, le second chaque seconde ; le délai de secours est de `delai` secondes. Rend le nombre de
 * bascules de l'heure, et dans `tard` celles d'après la dixième minute ; la Station doit finir sur le
 * premier secours, lent mais sain. */
enum arret { REPRISE, ISOLEE, DEBRANCHE, REPETE };
static int retour_muet(enum arret cas, int pas, int delai, int *tard)
{
    static const char modele[] = "[[pipeline]]\nid=\"A\"\nfailover_after_s=%d\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10243\"\n";
    char toml[sizeof modele + 16];
    int lu = snprintf(toml, sizeof toml, modele, delai);
    st_config cfg;
    if (lu < 0 || (size_t)lu >= sizeof toml || !st_config_parse(toml, (size_t)lu, &cfg)) return -1;
    int64_t sw[256];
    st_pipeline_status ps = {.id = "A", .switch_times_ms = sw};
    progression b = {0};
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, emitted, rien, &b);
    bool ok = r != nullptr;
    int bascules = 0;
    *tard = 0;
    size_t avant = 0;
    for (int s = 0; ok && s < 3600; s++) {
        for (size_t i = 0; ok && i < 3; i++) {
            bool parle = cas == REPETE || s < (cas == DEBRANCHE ? 120 : 126) || (cas == ISOLEE && s == 300);
            if ((!i && !parle) || (i == 1 && s % pas)) continue;
            uint8_t f[64];
            int epoque = !i && s >= 60 && (s < 120 || cas == REPETE) ? 60 : s;
            size_t n = msm(GPS, ID_A, (uint32_t)gc_gps_tow_ms(T0 + epoque * 1000LL), false, f, sizeof f);
            b.now = T0 + s * 1000LL + (int64_t)i * 10;
            ok = n && st_router_input(r, i, 1, f, n, b.now) && ps.has_active_input;
            if (ps.active_input != avant) {
                bascules++;
                if (s >= 600) ++*tard;
            }
            avant = ps.active_input;
        }
        ok = ok && st_router_tick(r, T0 + s * 1000LL + 100) && !b.bad;
    }
    ok = ok && ps.active_input == 1;
    if (!ok || *tard) fprintf(stderr, "secours toutes les %d s, cas %d : %d bascule(s), %d tardive(s)\n", pas, (int)cas, bascules, *tard);
    st_router_free(r);
    st_config_free(&cfg);
    return ok ? bascules : -1;
}

/* Principal figé à partir de 60 s (débranché à 120 s si `debranche`). Le premier secours, relevé d'abord,
 * envoie à partir de 300 s des mesures vieilles de 8 s : le second, à jour, prend la relève et la garde. */
static bool secours_en_retard(bool debranche)
{
    static const char toml[] = "[[pipeline]]\nid=\"A\"\nfailover_after_s=30\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10243\"\n";
    st_config cfg;
    if (!st_config_parse(toml, sizeof toml - 1, &cfg)) return false;
    int64_t sw[256];
    st_pipeline_status ps = {.id = "A", .switch_times_ms = sw};
    progression b = {0};
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, emitted, rien, &b);
    bool ok = r != nullptr;
    for (int s = 0; ok && s < 900; s++) {
        for (size_t i = 0; ok && i < 3; i++) {
            if (!i && debranche && s >= 120) continue;
            int epoque = !i && s >= 60 ? 60 : i == 1 && s >= 300 ? s - 8 : s;
            uint8_t f[64];
            size_t n = msm(GPS, ID_A, (uint32_t)gc_gps_tow_ms(T0 + epoque * 1000LL), false, f, sizeof f);
            b.now = T0 + s * 1000LL + (int64_t)i * 10;
            ok = n && st_router_input(r, i, 1, f, n, b.now) && ps.has_active_input;
        }
        ok = ok && st_router_tick(r, T0 + s * 1000LL + 100) && !b.bad;
        if (s >= 120 && s < 300) ok = ok && ps.active_input == 1;
        if (s >= 340) ok = ok && ps.active_input == 2;
    }
    if (!ok) fprintf(stderr, "secours en retard, principal débranché %d : entrée %zu\n", debranche, ps.active_input);
    st_router_free(r);
    st_config_free(&cfg);
    return ok;
}

/* Une époque commencée sous un identifiant doit être fermée avant de passer à un autre. */
typedef struct {
    int id, trames[2], coupees;
    bool ouverte;
} suivi_epoque;

static void suivre(void *arg, const uint8_t *f, size_t n)
{
    suivi_epoque *v = arg;
    gc_msm_header h;
    if (gc_decode_msm_header(f + 3, n - 6, &h) != GC_OK) return;
    if (v->id != h.station_id && v->ouverte) v->coupees++;
    v->id = h.station_id;
    v->ouverte = h.multiple_message;
    v->trames[h.station_id != ID_A]++;
}

/* GEL : l'entrée 0 se fige et la fin de son époque déclenche la relève. AUTRE : déjà figée sans
 * secours, elle est relevée par une trame du secours arrivée au milieu de son époque. SANS_FIN :
 * comme AUTRE, mais l'époque ne se ferme jamais. RETOUR : secours de même antenne, puis retour de A. */
enum coupure { GEL, AUTRE, SANS_FIN, RETOUR };
static bool epoque_fermee(enum coupure cas, bool complement)
{
    static const char modele[] = "[[pipeline]]\nid=\"A\"\n[pipeline.station]\nstation_id=100\nantenna_group=\"toit\"\n%s"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10241\"\n"
        "[[pipeline.input]]\nkind=\"chain\"\nid=\"V\"\n"
        "[[pipeline]]\nid=\"B\"\n[pipeline.station]\nstation_id=200\nantenna_group=\"toit\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10242\"\n"
        "[[pipeline]]\nid=\"V\"\n[pipeline.station]\nstation_id=300\nantenna_group=\"toit\"\n"
        "[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:10243\"\n";
    char toml[1024];
    int len = snprintf(toml, sizeof toml, modele, complement ? "[pipeline.complete]\nfrom=[\"B\"]\n" : "");
    st_config cfg;
    if (len < 0 || (size_t)len >= sizeof toml || !st_config_parse(toml, (size_t)len, &cfg)) return false;
    int64_t sw[256];
    st_pipeline_status ps = {.id = "A", .switch_times_ms = sw};
    suivi_epoque v = {.id = ID_A};
    st_router *r = st_router_new(&cfg, cfg.pipelines, &ps, suivre, rien, &v);
    bool ok = r != nullptr;
    int releve = -1;
    for (int s = 0; ok && s < 60; s++) {
        int64_t now = T0 + s * 1000LL;
        bool a_parle = cas != RETOUR || s < 10 || s >= 30;
        bool fige = cas != RETOUR && s >= 5;
        bool v_parle = (cas != AUTRE && cas != SANS_FIN) || s >= 40;
        uint32_t tow = (uint32_t)gc_gps_tow_ms(now), tow_a = fige ? (uint32_t)gc_gps_tow_ms(T0 + 4000) : tow;
        uint8_t f[64];
        size_t n;
        for (int j = 0; ok && j < 2; j++) {
            /* Entre les deux trames de A arrive celle du secours. */
            if (j && v_parle && (cas == AUTRE || cas == SANS_FIN)) {
                n = msm(1077, ID_V, tow, false, f, sizeof f);
                ok = n && st_router_input(r, 1, 1, f, n, now + 5);
            }
            if (ok && a_parle) {
                n = msm(j ? 1097 : 1077, ID_A, tow_a, !j || (cas == SANS_FIN && s >= 40), f, sizeof f);
                ok = n && st_router_input(r, 0, 1, f, n, now + 10 * j);
            }
        }
        if (ok && v_parle && cas != AUTRE && cas != SANS_FIN) {
            for (int j = 0; ok && j < 2; j++) {
                n = msm(j ? 1097 : 1077, ID_V, tow, !j, f, sizeof f);
                ok = n && st_router_input(r, 1, 1, f, n, now + 20 + j);
            }
        }
        if (ok && complement) {
            n = msm(1127, ID_B, tow - 14000u, false, f, sizeof f);
            ok = n && st_router_other(r, f, n, now + 60);
        }
        ok = ok && st_router_timeout(r, now + 500) && st_router_tick(r, now + 600) && ps.has_active_input;
        if (releve < 0 && ps.active_input) releve = s;
    }
    bool fin = cas == RETOUR ? !ps.active_input : ps.active_input == 1;
    /* La limite de trois secondes tient même quand l'époque du principal ne se ferme pas. */
    if (cas == AUTRE) ok = ok && releve == 41;
    if (cas == SANS_FIN) ok = ok && releve >= 40 && releve <= 45;
    ok = ok && fin && v.trames[0] && v.trames[1] && v.coupees == (cas == SANS_FIN ? 1 : 0);
    if (!ok) fprintf(stderr, "époque fermée : cas %d, relève à %d s, %d époque(s) coupée(s)\n", (int)cas, releve, v.coupees);
    st_router_free(r);
    st_config_free(&cfg);
    return ok;
}

static int64_t nombre(const sj *o, const char *cle)
{
    int64_t v;
    return sj_as_i64(sj_get(o, cle), &v) ? v : -1;
}

static bool texte(const sj *o, const char *cle, const char *s)
{
    const char *p;
    size_t n;
    return sj_as_str(sj_get(o, cle), &p, &n) && n == strlen(s) && !memcmp(p, s, n);
}

/* Deux chaînes indépendantes. Pendant les deux relèves du toit, seule la première
 * sortie continue d'écrire. L'heure civile recule au milieu de la première. */
static void journal_releve(void)
{
    banc_t b[2];
    if (!ouvrir(&b[0], SECOURS_DIRECT, "")) { CHECK("ouvrir le toit", false); return; }
    if (!ouvrir(&b[1], SECOURS_DIRECT, "")) {
        fermer(&b[0]);
        CHECK("ouvrir la prairie", false);
        return;
    }
    st_output sorties[] = {{.kind = ST_OUT_NTRIP, .enabled = true},
                           {.kind = ST_OUT_TCP_SERVER, .enabled = true},
                           {.kind = ST_OUT_RINEX, .enabled = true}};
    st_pipeline p[] = {b[0].cfg.pipelines[0], b[1].cfg.pipelines[0]};
    p[0].id = "toit";
    p[1].id = "prairie";
    p[0].n_outputs = 3;
    p[0].outputs = sorties;
    st_releve *j[] = {st_releve_new(&p[0]), st_releve_new(&p[1])};
    bool ok = j[0] && j[1];
    int64_t mono = 0;
    for (int s = 0; ok && s <= 42; ++s) {
        mono = 100000 + s * 1000;
        int64_t mur = T0 + s * 1000 - (s >= 10 ? 3600000 : 0);
        bool coupe = (s >= 3 && s < 14) || (s >= 22 && s < 33);
        for (size_t c = 0; c < 2; ++c) {
            for (size_t i = 0; i < 2; ++i) {
                if (!c && !i && coupe) continue;
                uint8_t f[64];
                size_t n = msm(GPS, i ? ID_V : ID_A, 100000000u + (uint32_t)s * 1000u, false, f, sizeof f);
                ok = ok && n && st_router_input_mono(b[c].r, i, 1, f, n, mur, mono);
                st_releve_pas(j[c], b[c].r, &b[c].ps, mur, mono);
            }
            ok = ok && st_router_tick_mono(b[c].r, mur, mono);
            st_releve_pas(j[c], b[c].r, &b[c].ps, mur, mono);
        }
        st_releve_ecrit(j[0], 0, mono);
        if (!coupe) st_releve_ecrit(j[0], 1, mono);
    }
    sj *liste = sj_arr(), *copie = sj_arr();
    for (size_t i = 0; i < 2; ++i)
        ok = ok && st_releve_ajouter(j[i], liste, mono) && st_releve_ajouter(j[i], copie, mono);
    CHECK("journal en lecture seule, quatre changements du toit", ok && sj_eq(liste, copie) &&
          b[0].ps.switches == 4 && b[1].ps.switches == 0);
    int bascules = 0, retours = 0, prairie = 0;
    int64_t seq = INT64_MAX, age = -1, dernier_mur = -1;
    for (size_t i = 0; i < sj_len(liste); ++i) {
        const sj *e = sj_at(liste, i);
        if (texte(e, "chain", "prairie")) {
            ++prairie;
            CHECK("prairie sur le principal", nombre(e, "to") == 0);
            continue;
        }
        CHECK("ordre monotone du toit", texte(e, "chain", "toit") && nombre(e, "sequence") < seq &&
              nombre(e, "age_ms") >= age);
        seq = nombre(e, "sequence");
        age = nombre(e, "age_ms");
        if (nombre(e, "from") == 1 && nombre(e, "to") == 0) {
            ++retours;
            CHECK("retour du principal", texte(e, "reason", "priority") && nombre(e, "available") == 2);
            dernier_mur = nombre(e, "at_ms");
        }
        if (nombre(e, "from") != 0 || nombre(e, "to") != 1) continue;
        ++bascules;
        const sj *ins = sj_get(e, "inputs"), *outs = sj_get(e, "outputs");
        CHECK("silence du principal et durée sans secours", texte(e, "reason", "silence") &&
              nombre(e, "available") == 1 && nombre(e, "duration_ms") == 7000 &&
              nombre(sj_at(ins, 0), "age_ms") == 5000 && nombre(sj_at(ins, 1), "age_ms") == 0);
        bool trou;
        CHECK("continuité locale, coupure et exclusion du RINEX", sj_len(outs) == 2 &&
              nombre(sj_at(outs, 0), "writes") == 7 && sj_as_bool(sj_get(sj_at(outs, 0), "gap"), &trou) && !trou &&
              nombre(sj_at(outs, 1), "writes") == 0 && sj_as_bool(sj_get(sj_at(outs, 1), "gap"), &trou) && trou);
        if (bascules == 2) CHECK("heure civile reculée", nombre(e, "at_ms") > dernier_mur);
    }
    CHECK("deux cycles et une autre chaîne", bascules == 2 && retours == 2 && prairie > 0);
    int64_t debut = nombre(sj_at(liste, 0), "sequence");
    sj_free(liste);
    sj_free(copie);
    /* Remplir puis dépasser le tampon par des pertes complètes suivies de reprises. */
    for (int i = 0; ok && i < 18; ++i) {
        mono += 6000;
        ok = st_router_tick_mono(b[0].r, T0 + mono, mono);
        st_releve_pas(j[0], b[0].r, &b[0].ps, T0 + mono, mono);
        uint8_t f[64];
        size_t n = msm(GPS, ID_A, gc_gps_tow_ms(T0 + mono), false, f, sizeof f);
        mono += 200;
        ok = ok && n && st_router_input_mono(b[0].r, 0, 1, f, n, T0 + mono, mono);
        st_releve_pas(j[0], b[0].r, &b[0].ps, T0 + mono, mono);
    }
    liste = sj_arr();
    CHECK("32 périodes, séquence et compteurs après réutilisation", ok && st_releve_ajouter(j[0], liste, mono) &&
          sj_len(liste) == 32 && nombre(sj_at(liste, 0), "sequence") == debut + 36 &&
          nombre(sj_at(liste, 31), "sequence") == debut + 5 && sj_is_null(sj_get(sj_at(liste, 1), "to")) &&
          nombre(sj_at(sj_get(sj_at(liste, 0), "outputs"), 0), "writes") == 0);
    sj_free(liste);
    for (size_t i = 0; i < 2; ++i) {
        st_releve_free(j[i]);
        fermer(&b[i]);
    }
}

void c_secours(void)
{
    st_mode_herite_set(false);
    journal_releve();
    c_autre_antenne();
    c_secours_direct();
    c_decalage();
    CHECK("secours déclaré de même antenne, 120 mm",
          secours_pco("antenna=\"TYPE-A\"\necef=[6378137.0,0.0,0.0]", 120, false));
    CHECK("secours sans position, aucune seconde correction", secours_pco("antenna=\"TYPE-A\"", 0, false));
    CHECK("secours de type différent", secours_pco("antenna=\"TYPE-B\"\necef=[6378137.0,0.0,0.0]", 0, false));
    CHECK("antenne du secours inconnue", secours_pco("ecef=[6378137.0,0.0,0.0]", 0, false));
    CHECK("décalage explicite conservé", secours_pco("antenna=\"TYPE-A\"\necef=[6378137.0,0.0,0.0]\n"
          "antenna_pco_l1_neu_mm=[0.0,0.0,35.0]", 35, true));
    c_meme_antenne();
    CHECK("cadence inconnue puis minute, délai par défaut", verifier_progression(MINUTE));
    CHECK("reconnexion en retard puis mesures courantes", verifier_progression(RATTRAPAGE));
    CHECK("seule la troisième entrée est fraîche", verifier_progression(TROIS));
    CHECK("principal figé depuis la connexion", verifier_progression(DEPART));
    CHECK("pas de détour par le secours en retard au retour", verifier_progression(RETOUR_TROIS));
    int tard = -1, bascules = retour_muet(REPRISE, 10, 30, &tard);
    CHECK("principal muet pendant le retour, secours à 10 s : pas d'aller-retour",
          bascules > 0 && bascules <= 14 && !tard);
    bascules = retour_muet(REPRISE, 15, 30, &tard);
    CHECK("principal muet pendant le retour, secours à 15 s : pas d'aller-retour",
          bascules > 0 && bascules <= 10 && !tard);
    static const int cadences[] = {7, 10, 15, 20};
    for (size_t k = 0; k < sizeof cadences / sizeof *cadences; k++) {
        int pas = cadences[k];
        bascules = retour_muet(ISOLEE, pas, 30, &tard);
        CHECK("une époque isolée après le silence : pas d'aller-retour", bascules > 0 && !tard);
        bascules = retour_muet(DEBRANCHE, pas, 30, &tard);
        CHECK("principal figé puis débranché : pas d'aller-retour", bascules > 0 && !tard);
        bascules = retour_muet(REPETE, pas, 30, &tard);
        CHECK("principal figé jusqu'au bout : pas d'aller-retour", bascules > 0 && !tard);
    }
    static const enum arret cas[] = {ISOLEE, DEBRANCHE, REPETE};
    for (size_t k = 0; k < sizeof cas / sizeof *cas; k++) {
        bascules = retour_muet(cas[k], 7, 10, &tard);
        CHECK("secours toutes les 7 s, délai d'origine : pas d'aller-retour", bascules > 0 && !tard);
    }
    CHECK("principal figé, premier secours en retard : le second prend la relève", secours_en_retard(false));
    CHECK("principal débranché, premier secours en retard : le second prend la relève", secours_en_retard(true));
    for (int k = 0; k < 2; k++) {
        CHECK("époque fermée avant la relève par gel", epoque_fermee(GEL, k));
        CHECK("époque fermée quand le secours arrive au milieu", epoque_fermee(AUTRE, k));
        CHECK("époque jamais fermée : relève au bout de trois secondes", epoque_fermee(SANS_FIN, k));
        CHECK("époque du secours fermée avant le retour", epoque_fermee(RETOUR, k));
    }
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
    CHECK("secours au retard variable, sans va-et-vient",
          principal_fige((fige){age_alterne, date_figee, 900, 1, 0, 1}));
    CHECK("secours en retard constant de 2,5 s", principal_fige((fige){age_constant, date_figee, 600, 1, 0, 1}));
    CHECK("principal figé pendant huit jours", principal_fige((fige){age_nul, date_figee, 691200, 3, 0, 1}));
    CHECK("principal qui avance par à-coups", principal_fige((fige){age_nul, date_a_coups, 900, 1, 0, 1}));
    CHECK("principal figé reconnecté toutes les 8 s", principal_fige((fige){age_nul, date_figee, 900, 1, 8, 1}));
    CHECK("position corrigée pendant le retour", position_recente());
    c_depart_sur_secours();
    CHECK("bascule sur une époque complète", premiere_epoque(ONE));
    CHECK("bascule sur le début d'une époque à deux trames", premiere_epoque(MULTIPLE));
    CHECK("bascule en cours d'époque, aucun fragment isolé", premiere_epoque(PARTIAL));
    CHECK("bascule après changement de connexion", premiere_epoque(RECONNECTED));
    CHECK("bascule par la minuterie", premiere_epoque(TICK));
    st_mode_herite_set(true);
}
