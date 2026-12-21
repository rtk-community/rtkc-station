/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_garde.rs,
 * m_position.rs, m_secret.rs.
 */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include "station/st_config.h"
#include "station/st_garde.h"

/* ---- m_garde.rs -------------------------------------------------------------------------- */
/* Liste HOTES de m_garde.rs, recopiée (valeurs fictives : adresses en 127.0.0.x, noms neutres). */
static const char *const HOTES_V[22] = {
    "127.0.0.54:8080", "station", "base-gnss.local", "[fe80::1]:8080", "127.0.0.2:8080", "attaquant.example",
    "station.maison.lan", "STATION.MAISON.LAN.", " Station:80 ", "::1", "fe80::1", "[::1]", "1.2.3.4.", "01.2.3.4", "a.local:1",
    "", ":", "[", "[]:80", "1.2.3", "é.local", "x.LOCAL.",
};
static gs_liste HOTES;

static void hotes_lus(void)
{
    if (HOTES.n) return;
    for (size_t k = 0; k < sizeof HOTES_V / sizeof HOTES_V[0]; k++) gs_lpushs(&HOTES, HOTES_V[k], strlen(HOTES_V[k]));
}
[[gnu::destructor]] static void hotes_libres(void) { gs_lfree(&HOTES); }

static const char *hote(sg_rng *g) { return sg_str(&HOTES.v[sg_below(g, HOTES.n)]); }

/* Jeton d'`Oubli::issue` : 24 octets au hasard en hexadécimal. Le Rust les tire du système ; ils
 * ne font pas partie de l'épreuve (st_garde_oubli est jugée sur ses sorties seules), d'où un tirage
 * à part qui ne touche pas au générateur de l'oracle. */
static void jeton(sg_rng *h, char out[49])
{
    for (int k = 0; k < 24; k++) snprintf(out + 2 * k, 3, "%02x", (unsigned)(sg_next(h) & 0xff));
}

void gs_garde(void)
{
    hotes_lus();
    sg_rng g = {0x6A4DEull};
    for (int k = 0; k < 8000; k++) {
        sg_txt h = {0};
        sg_cat_n(&h, "", 0);
        switch (sg_below(&g, 3)) {
        case 0:
            sg_cat(&h, hote(&g));
            break;
        case 1: {
            sg_cat(&h, hote(&g));
            static const char *const S[] = {"", ":8080", ".", ".local"};
            sg_cat(&h, SG_PICK(&g, S));
            break;
        }
        default:
            sg_chaine(&g, 8, &h);
            break;
        }
        static const char *const ENV[] = {"", "station.maison.lan", " A.b. ,x.example,,", "attaquant.example"};
        const char *env = SG_PICK(&g, ENV);
        sb_t i = {0};
        gs_xt(&i, &h);
        sb_xs(&i, env);
        gs_cas("st_garde_host", &i);
        sg_sb_free(&i);
        sg_free(&h);
    }
    /* Origine et hôte : la première valeur de HOTES (adresse et port) sert aux deux listes. */
    sg_txt o54 = {0};
    sg_cat(&o54, "http://");
    sg_cat(&o54, sg_str(&HOTES.v[0]));
    for (int k = 0; k < 8000; k++) {
        const char *const ORIG[] = {nullptr,       sg_str(&o54),          "https://site.example", "null",
                                    "HTTP://Station:80", "https://station:443/x", "http://station", " http://a:1 ",
                                    "ftp://a",     "http://"};
        const char *const HOST[] = {nullptr, sg_str(&HOTES.v[0]), "station", "Station:80", "station:443", " a:1", ""};
        static const char *const SFS[] = {nullptr, "same-origin", "none", "cross-site", "same-site"};
        const char *origin = SG_PICK(&g, ORIG);
        const char *host = SG_PICK(&g, HOST);
        const char *sfs = SG_PICK(&g, SFS);
        sb_t i = {0};
        const char *v3[3] = {origin, host, sfs};
        for (int q = 0; q < 3; q++) {
            if (v3[q])
                sb_xs(&i, v3[q]);
            else
                sb_none(&i);
        }
        static const char *const METH[] = {"GET", "HEAD", "OPTIONS", "POST", "PUT", "DELETE"};
        static const char *const UP[] = {nullptr, "websocket", "WebSocket", "h2c"};
        const char *meth = SG_PICK(&g, METH);
        const char *up = SG_PICK(&g, UP);
        sb_xs(&i, meth);
        if (up)
            sb_xs(&i, up);
        else
            sb_none(&i);
        gs_cas("st_garde_origin", &i);
        sg_sb_free(&i);
    }
    sg_free(&o54);
    for (int k = 0; k < 3000; k++) {
        int64_t n = sg_range(&g, 1, 40);
        sb_t i = {0};
        sb_i(&i, n);
        uint64_t t = 0;
        for (int64_t q = 0; q < n; q++) {
            static const uint64_t D[] = {0, 1, 500, 1000, 29999, 30000, 3600000, 3600001};
            t += SG_PICK(&g, D);
            static const char *const KEY[] = {"ip:a", "ip:b", "ip:c"};
            const char *key = SG_PICK(&g, KEY);
            uint64_t op = sg_below(&g, 4);
            sb_u(&i, op);
            sb_xs(&i, key);
            sb_u(&i, t);
        }
        gs_cas("st_garde_per_address", &i);
        sg_sb_free(&i);
    }
    sg_rng hj = {0x0B11ull};
    for (int k = 0; k < 3000; k++) {
        int64_t n = sg_range(&g, 1, 12);
        sb_t i = {0};
        sb_i(&i, n);
        char last[49] = "";
        uint64_t t = 0;
        for (int64_t q = 0; q < n; q++) {
            const uint64_t D[] = {0, 1000, ST_RESET_TTL_NS / 1000000ull, 1799999};
            t += SG_PICK(&g, D);
            switch (sg_below(&g, 4)) {
            case 0:
                jeton(&hj, last);
                sb_u(&i, 0);
                sb_u(&i, t);
                sb_xs(&i, last);
                break;
            case 1:
                sb_u(&i, 1);
                sb_u(&i, t);
                break;
            default: {
                sg_txt tok = {0};
                sg_cat_n(&tok, "", 0);
                switch (sg_below(&g, 3)) {
                case 0:
                    sg_cat(&tok, last);
                    break;
                case 1:
                    sg_catf(&tok, " %s\n", last);
                    break;
                default:
                    sg_chaine(&g, 5, &tok);
                    break;
                }
                sb_u(&i, 2);
                sb_u(&i, t);
                gs_xt(&i, &tok);
                sg_free(&tok);
                break;
            }
            }
        }
        gs_cas("st_garde_oubli", &i);
        sg_sb_free(&i);
    }
    for (int k = 0; k < 2000; k++) {
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        sg_chaine(&g, 12, &s);
        sb_t i = {0};
        gs_xt(&i, &s);
        gs_cas("st_token_hash", &i);
        sg_sb_free(&i);
        sg_free(&s);
    }
}

/* ---- m_position.rs ----------------------------------------------------------------------- */
static void p_milli(sg_txt *t, int64_t v) { gs_f64_display(t, (double)v / 1000.0); }

static void p_enu(sg_rng *g, sg_txt *t)
{
    switch (sg_below(g, 6)) {
    case 0:
        sg_cat(t, "[0.004, 0.003, -0.011]");
        break;
    case 1:
        sg_cat(t, "[1, 2]");
        break;
    case 2:
        sg_cat(t, "[\"a\", 0, 0]");
        break;
    default: {
        int64_t a = sg_range(g, -500, 500);
        int64_t b = sg_range(g, -500, 500);
        int64_t c = sg_range(g, -900, 900);
        sg_cat(t, "[");
        p_milli(t, a);
        sg_cat(t, ", ");
        p_milli(t, b);
        sg_cat(t, ", ");
        p_milli(t, c);
        sg_cat(t, "]");
        break;
    }
    }
}

static void p_methode(sg_rng *g, sg_txt *t)
{
    sg_cat(t, "{\"offset_enu_m\": ");
    p_enu(g, t);
    if (sg_chance(g, 1, 2)) {
        static const char *const S[] = {"\"fixed\"", "\"float\"", "3"};
        sg_catf(t, ", \"status\": %s", SG_PICK(g, S));
    }
    if (sg_chance(g, 1, 2)) {
        static const char *const V[] = {"ok", "moved"};
        sg_catf(t, ", \"verdict\": \"%s\"", SG_PICK(g, V));
    }
    if (sg_chance(g, 1, 2)) {
        sg_cat(t, ", \"sigma_u_m\": ");
        p_milli(t, sg_range(g, 0, 100));
    }
    if (sg_chance(g, 1, 4)) {
        static const char *const R[] = {"MLVL", "\xc3\xa9"};
        sg_catf(t, ", \"reference\": \"%s\"", SG_PICK(g, R));
    }
    sg_cat(t, "}");
}

static void p_status(sg_rng *g, const st_config *c, sg_txt *t)
{
    gs_liste hubs = {0};
    uint64_t nh = sg_below(g, 3);
    for (uint64_t k = 0; k < nh; k++) {
        const char *id;
        if (c->n_pipelines == 0 || sg_chance(g, 1, 5))
            id = "autre";
        else
            id = c->pipelines[sg_below(g, c->n_pipelines)].id;
        gs_liste m = {0};
        if (sg_chance(g, 2, 3)) {
            sg_txt *x = gs_lpush(&m);
            sg_cat(x, "\"ppp\": ");
            p_methode(g, x);
        }
        if (sg_chance(g, 1, 2)) {
            sg_txt *x = gs_lpush(&m);
            sg_cat(x, "\"network\": ");
            if (sg_chance(g, 1, 5))
                sg_cat(x, "1");
            else
                p_methode(g, x);
        }
        if (sg_chance(g, 1, 2)) {
            uint64_t n = sg_below(g, 3);
            gs_liste r = {0};
            for (uint64_t q = 0; q < n; q++) p_methode(g, gs_lpush(&r));
            sg_txt *x = gs_lpush(&m);
            sg_cat(x, "\"rtk_links\": [");
            gs_join(&r, ", ", x);
            sg_cat(x, "]");
            gs_lfree(&r);
        }
        sg_txt body = {0};
        sg_cat_n(&body, "", 0);
        if (sg_chance(g, 1, 6)) {
            sg_cat(&body, "\"x\"");
        } else {
            sg_cat(&body, "{\"verdict\": \"stable\", \"observed_at_utc\": \"2026-11-21T00:00:00Z\", \"methods\": {");
            gs_join(&m, ", ", &body);
            sg_cat(&body, "}");
            if (sg_chance(g, 1, 2)) {
                sg_cat(&body, ", \"suggested_delta_enu_m\": ");
                p_enu(g, &body);
            }
            sg_cat(&body, "}");
        }
        sg_txt *h = gs_lpush(&hubs);
        sg_catf(h, "{\"pipeline\": \"%s\", \"resources\": {\"position_check\": {\"body\": %s}}}", id, sg_str(&body));
        sg_free(&body);
        gs_lfree(&m);
    }
    gs_liste pipes = {0};
    for (size_t k = 0; k < c->n_pipelines; k++) {
        const char *ap = sg_chance(g, 1, 2) ? "{\"median_enu_m\": [0.3, -0.4, 1.1]}" : "null";
        sg_catf(gs_lpush(&pipes), "{\"id\": \"%s\", \"autonomous_position\": %s}", c->pipelines[k].id, ap);
    }
    sg_cat(t, "{\"hubs\": [");
    gs_join(&hubs, ", ", t);
    sg_cat(t, "], \"pipelines\": [");
    gs_join(&pipes, ", ", t);
    sg_cat(t, "]}");
    gs_lfree(&hubs);
    gs_lfree(&pipes);
}

void gs_position(void)
{
    sg_rng g = {0x9051ull};
    int n = 0;
    while (n < 6000) {
        sg_txt t = {0};
        sg_cat_n(&t, "", 0);
        gs_valid_document(&g, &t);
        st_config c;
        if (!st_config_parse(sg_str(&t), t.n, &c)) {
            sg_free(&t);
            continue;
        }
        sg_txt st = {0};
        sg_cat_n(&st, "", 0);
        p_status(&g, &c, &st);
        bool precise = sg_chance(&g, 1, 2);
        sb_t i = {0};
        gs_xt(&i, &t);
        gs_xt(&i, &st);
        sb_b(&i, precise);
        gs_cas("st_position_view", &i);
        sg_sb_free(&i);
        sg_free(&st);
        sg_free(&t);
        st_config_free(&c);
        n++;
    }
}

/* ---- m_secret.rs ------------------------------------------------------------------------- */
/* Dossier de l'oracle : /tmp/essai-0/station-oracle-secret-<pid> ; l'oracle du socle tourne
 * dans son propre espace de processus (pid 1 : gel_oracles.sh), le banc C (h_secret.c) fait
 * correspondre ce chemin à son propre dossier. */
#define GS_SECRET_BASE "/tmp/essai-0/station-oracle-secret-1"

void gs_secret(void)
{
    sg_rng g = {0x5EC7ull};
    static const char *const NOMS[] = {"secrets/pw", "secrets/vide",  "secrets/bin", "secrets/dossier",
                                       "absent",     "station.toml", "mauvais.toml"};
    for (int k = 0; k < 600; k++) {
        sg_txt f = {0};
        bool has_f = !sg_chance(&g, 1, 3);
        if (has_f) {
            const char *x = SG_PICK(&g, NOMS);
            if (sg_chance(&g, 1, 3))
                sg_catf(&f, "%s/%s", GS_SECRET_BASE, x);
            else
                sg_cat(&f, x);
        }
        const char *e = nullptr;
        if (!sg_chance(&g, 1, 2)) {
            static const char *const E[] = {"HOME", "ST_ABSENT_VAR_42"};
            e = SG_PICK(&g, E);
        }
        sb_t i = {0};
        if (has_f)
            gs_xt(&i, &f);
        else
            sb_none(&i);
        if (e)
            sb_xs(&i, e);
        else
            sb_none(&i);
        gs_cas("st_secret", &i);
        sg_sb_free(&i);
        sg_free(&f);
    }
}
