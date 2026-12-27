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

void c_secours(void)
{
    st_mode_herite_set(false);
    c_autre_antenne();
    c_secours_direct();
    c_meme_antenne();
    c_depart_sur_secours();
    CHECK("bascule sur une époque complète", premiere_epoque(ONE));
    CHECK("bascule sur le début d'une époque à deux trames", premiere_epoque(MULTIPLE));
    CHECK("bascule en cours d'époque, aucun fragment isolé", premiere_epoque(PARTIAL));
    CHECK("bascule après changement de connexion", premiere_epoque(RECONNECTED));
    CHECK("bascule par la minuterie", premiere_epoque(TICK));
    st_mode_herite_set(true);
}
