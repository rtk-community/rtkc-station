/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_settings.rs. Les
 * changements tirés sont bâtis en JSON (objets à clés triées, comme serde_json::Map) ; les
 * cas gardés dépendent de la lecture du changement, de la configuration et du document,
 * décidées par st_change_from_json, st_config_parse et st_te_parse (parité : oracle). */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include "station/st_config.h"
#include "station/st_settings.h"
#include "station/st_tedit.h"

#define N_(T, ...) (sizeof((T[]){__VA_ARGS__}) / sizeof(T))
#define S(g, ...) s_((g), (const char *const[]){__VA_ARGS__}, N_(const char *, __VA_ARGS__))
#define OSTR(g, ...) ostr_((g), (const char *const[]){__VA_ARGS__}, N_(const char *, __VA_ARGS__))
#define NUM(g, ...) num_((g), (const int64_t[]){__VA_ARGS__}, N_(int64_t, __VA_ARGS__))
#define FV(g, ...) f_((g), (const double[]){__VA_ARGS__}, N_(double, __VA_ARGS__))

static sj *s_(sg_rng *g, const char *const *v, size_t n) { return sg_j(sj_str(v[sg_below(g, n)])); }
static sj *ostr_(sg_rng *g, const char *const *v, size_t n)
{
    switch (sg_below(g, 4)) {
    case 0:
        return nullptr;
    case 1:
        return sg_j(sj_null());
    default:
        return s_(g, v, n);
    }
}
static sj *jint(int64_t v) { return sg_j(v < 0 ? sj_i64(v) : sj_u64((uint64_t)v)); }
static sj *num_(sg_rng *g, const int64_t *v, size_t n)
{
    switch (sg_below(g, 12)) {
    case 0:
        return jint(-1);
    case 1:
        return sg_j(sj_f64(1.5));
    case 2:
        return sg_j(sj_str("1"));
    default:
        return jint(v[sg_below(g, n)]);
    }
}
/* json!(f64) : un nombre non fini devient null. */
static sj *jf(double v) { return sg_j(isfinite(v) ? sj_f64(v) : sj_null()); }
static sj *f_(sg_rng *g, const double *v, size_t n)
{
    switch (sg_below(g, 10)) {
    case 0:
        return jf(sg_f64_any(g));
    case 1:
        return jint(7);
    default: {
        double a = v[sg_below(g, n)];
        return jf(a + round(sg_f64_in(g, 1.0) * 1e3) / 1e5);
    }
    }
}
static sj *jb(bool b) { return sg_j(sj_bool(b)); }
static sj *opt_b(sg_rng *g)
{
    if (sg_chance(g, 1, 2)) return nullptr;
    return jb(sg_chance(g, 1, 2));
}
static void put(sj *m, const char *k, sj *v)
{
    if (v) sg_jset(m, k, v);
}
static const char *const IDS[7] = {"base", "base", "a", "b", "zz", "", " base "};
static sj *pipe_(sg_rng *g) { return s_(g, IDS, 7); }
static sj *types(sg_rng *g)
{
    if (sg_chance(g, 1, 2)) return nullptr;
    uint64_t n = sg_below(g, 4);
    static const int64_t T[] = {1004, 1012, 1230, 1077, 0, 4096, 4095};
    sj *a = sg_j(sj_arr());
    for (uint64_t k = 0; k < n; k++) sg_jpush(a, jint(SG_PICK(g, T)));
    return a;
}
static sj *jstrs(sg_rng *g, const char *const *v, size_t nv)
{
    uint64_t n = sg_below(g, 3);
    sj *a = sg_j(sj_arr());
    for (uint64_t k = 0; k < n; k++) sg_jpush(a, sj_str(v[sg_below(g, nv)]));
    return a;
}

static const char *const OPS[31] = {
    "caster_set",      "caster_remove",   "receiver_add",      "receiver_remove", "station_name",       "position_set",
    "local_set",       "output_enable",   "pipeline_enable",   "input_baud",      "recording_set",      "notify_remove",
    "ui_password_set", "ui_read_protect", "antenna_set",       "output_move",     "secours_set",        "complete_set",
    "experimental_add", "monitor_set",    "neighbor_add",      "antenna_group_set", "model",            "hub_remove",
    "hub_station_updates", "config_restore", "hub_paired",     "hub_rotate",      "rm_rf",              "hub_set",
    "notify_set",
};

static sj *change(sg_rng *g)
{
    const char *op = SG_PICK(g, OPS);
    sj *m = sg_j(sj_obj());
#define IS(x) (strcmp(op, x) == 0)
    if (IS("caster_set")) {
        put(m, "pipeline", pipe_(g));
        {
            uint64_t r = sg_below(g, 3);
            put(m, "index", r == 0 ? nullptr : r == 1 ? sg_j(sj_null()) : NUM(g, 0, 1, 2, 5));
        }
        put(m, "host", S(g, "caster.example.org", " caster2.example.org ", "a b", "h:2101", "", "x/y", "caster.example.org",
                         "caster3.example.org", "caster3.example.org", "caster2.example.org"));
        put(m, "port", sg_chance(g, 1, 3) ? nullptr : NUM(g, 2101, 2102, 0, 65535));
        put(m, "mountpoint", S(g, "MABASE", "AUTRE", "NEUF", "a b", "", " M2 "));
        put(m, "version", sg_chance(g, 1, 2) ? nullptr : NUM(g, 1, 2, 3));
        put(m, "user", OSTR(g, "u", " ", "MABASE"));
        put(m, "password", OSTR(g, "pw", "", "mot de passe \xc3\xa9"));
        put(m, "name", OSTR(g, "Centip\xc3\250de", " ", "hub"));
        put(m, "tls", opt_b(g));
        put(m, "drop_types", types(g));
        put(m, "keep_types", types(g));
        put(m, "antenna", OSTR(g, "declared", "null", " null ", "", "autre"));
    } else if (IS("caster_remove") || IS("output_enable") || IS("output_move")) {
        put(m, "pipeline", pipe_(g));
        put(m, "index", sg_chance(g, 1, 8) ? nullptr : NUM(g, 0, 1, 2, 7));
        if (IS("output_enable")) put(m, "enabled", jb(sg_chance(g, 1, 2)));
        if (IS("output_move")) put(m, "to", pipe_(g));
    } else if (IS("receiver_add")) {
        put(m, "id", OSTR(g, "base9", "", "a", "base", "x y", "abcdefghijabcdefghijabcdefghijabc"));
        sj *in;
        switch (sg_below(g, 6)) {
        case 0: {
            in = sg_j(sj_obj());
            sg_jset(in, "kind", sj_str("serial"));
            sg_jset(in, "device", S(g, "/dev/ttyACM0", "/dev/ttyUSB1", " "));
            uint64_t b = sg_below(g, 3);
            sg_jset(in, "baud", b == 0 ? sj_null() : b == 1 ? sj_u64(9600) : sj_i64(-1));
            break;
        }
        case 1:
            in = sg_j(sj_obj());
            sg_jset(in, "kind", sj_str("serial"));
            sg_jset(in, "device", sj_str("/dev/ttyS3"));
            sg_jset(in, "extra", sj_u64(1));
            break;
        case 2:
            in = sg_j(sj_arr());
            sg_jpush(in, sj_str("tcp"));
            sg_jpush(in, S(g, "127.0.0.1:5015", "h:+80", "h:99999", "h", "[::1]:1"));
            break;
        case 3:
            in = sg_j(sj_obj());
            sg_jset(in, "kind", sj_str("udp"));
            sg_jset(in, "address", sj_str("x"));
            break;
        default:
            in = sg_j(sj_obj());
            sg_jset(in, "kind", sj_str("tcp"));
            sg_jset(in, "address", S(g, "127.0.0.1:5016", "h:", "h:80", " h:81 "));
            break;
        }
        put(m, "input", in);
        put(m, "station_id", sg_chance(g, 1, 2) ? nullptr : NUM(g, 7, 4095, 4096));
        put(m, "antenna", OSTR(g, "TRM59800.00 NONE", " "));
    } else if (IS("receiver_remove") || IS("pipeline_enable")) {
        put(m, "id", pipe_(g));
        if (IS("pipeline_enable")) put(m, "enabled", jb(sg_chance(g, 1, 2)));
    } else if (IS("station_name")) {
        put(m, "name", S(g, "Ma station", "  \xc3\xa9  ", "",
                         "abcdefghijabcdefghijabcdefghijabcdefghijabcdefghijabcdefghijabcd\xc3\251fgh"));
        put(m, "tagline", OSTR(g, "Sous-titre", " ", "x"));
    } else if (IS("position_set")) {
        put(m, "pipeline", pipe_(g));
        if (sg_chance(g, 1, 2)) {
            sj *a = sg_j(sj_arr());
            switch (sg_below(g, 5)) {
            case 0:
                sg_jpush(a, sj_u64(1));
                sg_jpush(a, sj_u64(2));
                sg_jpush(a, sj_u64(3));
                break;
            case 1:
                sg_jpush(a, sj_f64(4200000.123456));
                sg_jpush(a, sj_f64(170000.98765));
                sg_jpush(a, sj_f64(4780000.5));
                break;
            default:
                sg_jpush(a, FV(g, 4.2e6));
                sg_jpush(a, FV(g, 1.7e5));
                sg_jpush(a, FV(g, 4.78e6));
                break;
            }
            put(m, "ecef", a);
        } else {
            put(m, "lat", sg_chance(g, 1, 6) ? nullptr : FV(g, 48.8, 91.0, -90.0));
            put(m, "lon", sg_chance(g, 1, 6) ? nullptr : FV(g, 2.35, 180.0, -181.0));
            put(m, "h", sg_chance(g, 1, 6) ? nullptr : FV(g, 100.0, -600.0, 9000.0));
        }
        put(m, "antenna_height_m", sg_chance(g, 1, 2) ? nullptr : FV(g, 1.5));
        put(m, "frame", OSTR(g, "RGF93", "", "abcdefghijabcdefghijabcdefghijabc"));
        put(m, "origin", OSTR(g, "IGN", " ", "\xc3\xa9"));
    } else if (IS("local_set")) {
        put(m, "pipeline", pipe_(g));
        put(m, "index", sg_below(g, 3) == 0 ? nullptr : NUM(g, 0, 1, 3));
        put(m, "kind", S(g, "ntrip_caster", "tcp_server", "serial", "autre", "tcp_server", "ntrip_caster"));
        put(m, "listen", sg_chance(g, 3, 4) ? S(g, "0.0.0.0:2101", "0.0.0.0:5016") : OSTR(g, "0.0.0.0:2101", " "));
        put(m, "mountpoint", OSTR(g, "LOCAL", ""));
        put(m, "user", OSTR(g, "u", ""));
        put(m, "password", OSTR(g, "p", ""));
        put(m, "max_clients", sg_chance(g, 1, 2) ? nullptr : NUM(g, 4, 0));
        put(m, "device", OSTR(g, "/dev/ttyAMA0", ""));
        put(m, "baud", sg_chance(g, 1, 2) ? nullptr : NUM(g, 115200, 9600));
    } else if (IS("input_baud")) {
        put(m, "pipeline", pipe_(g));
        put(m, "index", sg_chance(g, 1, 2) ? nullptr : NUM(g, 0, 1));
        put(m, "baud", NUM(g, 115200, 9600, 1234, 921600, 38400));
    } else if (IS("recording_set")) {
        put(m, "pipeline", pipe_(g));
        put(m, "index", sg_below(g, 3) == 0 ? nullptr : NUM(g, 0, 1, 3));
        put(m, "kind", sg_chance(g, 1, 3) ? nullptr : S(g, "rinex", "rtcm", "x"));
        put(m, "version", sg_chance(g, 1, 3) ? nullptr : S(g, "3.04", "4.02", "2.11"));
        put(m, "period", sg_chance(g, 1, 3) ? nullptr : S(g, "hourly", "daily", "x"));
        put(m, "interval_s", sg_chance(g, 1, 2) ? nullptr : FV(g, 1.0, 30.0));
        put(m, "keep_days", sg_chance(g, 1, 2) ? nullptr : NUM(g, 30, 7));
        put(m, "gzip", opt_b(g));
        put(m, "hatanaka", opt_b(g));
        put(m, "marker", OSTR(g, "MARK", ""));
        put(m, "dir", OSTR(g, "rec/a", "../x", " "));
        put(m, "push", OSTR(g, "depot:chemin", "x", ""));
    } else if (IS("ui_password_set")) {
        put(m, "password", S(g, "secret"));
        sj *c = OSTR(g, "x");
        if (c && sj_is_null(c)) {
            sj_free(c);
            c = nullptr;
        }
        put(m, "current", c);
    } else if (IS("ui_read_protect") || IS("hub_station_updates")) {
        put(m, "enabled", jb(sg_chance(g, 1, 2)));
    } else if (IS("antenna_set")) {
        put(m, "pipeline", pipe_(g));
        put(m, "antenna", OSTR(g, "trm59800.00 none", "", "\xc3\xa9", "abcdefghijabcdefghijabcdefghijabc"));
        put(m, "antenna_serial", OSTR(g, "1234", " "));
        put(m, "antenna_height_m", sg_chance(g, 1, 2) ? nullptr : FV(g, 1.5, 101.0, -1.0));
        put(m, "antenna_group", OSTR(g, "g1", "a b", ""));
        if (sg_chance(g, 1, 2)) {
            put(m, "pco_l1_neu_mm", nullptr);
        } else {
            sj *a = sg_j(sj_arr());
            sg_jpush(a, FV(g, 1.0));
            sg_jpush(a, FV(g, 301.0));
            sg_jpush(a, FV(g, 0.5));
            put(m, "pco_l1_neu_mm", a);
        }
    } else if (IS("secours_set") || IS("complete_set")) {
        put(m, "pipeline", pipe_(g));
        static const char *const F[] = {"a", " b ", "base"};
        put(m, "from", jstrs(g, F, 3));
    } else if (IS("experimental_add")) {
        put(m, "id", S(g, "exp", "base", " e2 ", "x y"));
        put(m, "source", pipe_(g));
    } else if (IS("monitor_set")) {
        put(m, "pipeline", pipe_(g));
        put(m, "reference", OSTR(g, "a", " "));
    } else if (IS("neighbor_add")) {
        put(m, "id", S(g, "voisine", "base", " v2 "));
        put(m, "host", S(g, "caster.example.org", "a:b"));
        put(m, "port", sg_chance(g, 1, 2) ? nullptr : NUM(g, 2101));
        put(m, "mountpoint", S(g, "VOIS", ""));
        put(m, "user", OSTR(g, "u"));
        put(m, "password", OSTR(g, "p", ""));
        put(m, "tls", opt_b(g));
    } else if (IS("antenna_group_set")) {
        static const char *const P[] = {"base", "a", "zz"};
        put(m, "pipelines", jstrs(g, P, 3));
        put(m, "group", OSTR(g, "g", " ", "x y"));
    } else if (IS("model")) {
        put(m, "model", S(g, "secours", "complement", "temps_reel", "rinex", "ssr", "autre"));
        put(m, "a", pipe_(g));
        put(m, "b", S(g, "a", "b", "base"));
        put(m, "group", OSTR(g, "g", " "));
        put(m, "id", OSTR(g, "e", " "));
        put(m, "priority", OSTR(g, "centipede", "ssr", "x", " "));
    } else if (IS("hub_remove")) {
        put(m, "pipeline", pipe_(g));
    } else if (IS("hub_set")) {
        put(m, "pipeline", pipe_(g));
        put(m, "url", S(g, "https://hub.example.org", "https://hub.example.org/", " https://Hub.Example.org// ",
                        "http://127.0.0.1:8080", "http://hub.example.org", "https://hub", "ftp://x.y",
                        "https://u@h.example.org", "https://m\xc3\xbcnchen.de"));
        put(m, "token", OSTR(g, "st1.abc", " st1.def ", "xyz", "st1.a b", ""));
        put(m, "ca_pem", OSTR(g, "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----", "pas un certificat", " "));
        put(m, "telemetry", opt_b(g));
        put(m, "receiver_updates", opt_b(g));
    } else if (IS("notify_set")) {
        put(m, "ntfy", OSTR(g, "https://ntfy.sh/ma-station", "https://ntfy.sh", "ftp://x", "https://u@ntfy.sh/a", ""));
        put(m, "ntfy_token", OSTR(g, "tk", " "));
        put(m, "webhook", OSTR(g, "https://example.org/hook", "http://10.0.0.2/x", "x"));
        put(m, "webhook_token", OSTR(g, "wt"));
        put(m, "telegram_chat_id", OSTR(g, "-12345", "12a", "-", ""));
        put(m, "telegram_token", OSTR(g, "tt"));
        put(m, "email_to", OSTR(g, "a@b.fr", "a@b.fr, c@d.org", "pas-une-adresse", "a@.fr", "a@b.fr,c@d.fr,e@f.fr,g@h.fr"));
        put(m, "email_smtp", OSTR(g, "smtps://smtp.example.org:465", "smtp://127.0.0.1:25", "smtp://localhost", "http://x",
                                  "smtp://u@h", "smtp://h:0", "smtp://h:+25"));
        put(m, "email_user", OSTR(g, "moi@example.org", "moi"));
        put(m, "email_password", OSTR(g, "pw"));
        put(m, "email_from", OSTR(g, "station@example.org", "x"));
        put(m, "min_level", sg_chance(g, 1, 2) ? nullptr : S(g, "info", "critical", "debug", " warning "));
        put(m, "quiet_s", sg_chance(g, 1, 2) ? nullptr : NUM(g, 0, 86400, 86401));
        put(m, "resolved", opt_b(g));
    } else if (IS("config_restore")) {
        put(m, "name", S(g, "station.toml.avant-reglage-x", "station.toml.tmp", "../x", "station.toml.copie"));
    }
#undef IS
    if (sg_chance(g, 1, 20)) sg_jset(m, "inconnu", sj_u64(1));
    sg_jset(m, "op", sj_str(op));
    if (sg_chance(g, 1, 15)) {
        /* Forme en séquence : [op, champs dans l'ordre des clés]. */
        sj *v = sg_j(sj_arr());
        sg_jpush(v, sj_str(op));
        for (size_t k = 0; k < m->o.n; k++)
            if (strcmp(m->o.m[k].k, "op") != 0) sg_jpush(v, sj_clone(m->o.m[k].v));
        sj_free(m);
        return v;
    }
    return m;
}

/* Changements bien formés. */
static sj *change_valide(sg_rng *g)
{
    static const char *const P[] = {"base", "a"};
    const char *p = SG_PICK(g, P);
    sj *m = sg_j(sj_obj());
    switch (sg_below(g, 6)) {
    case 0: {
        sg_jset(m, "op", sj_str("caster_set"));
        sg_jset(m, "pipeline", sj_str(p));
        sg_jset(m, "host", S(g, "caster9.example.org", "caster.example.org"));
        sg_jset(m, "mountpoint", S(g, "NEUF", "MABASE"));
        sg_jset(m, "password", sj_str("pw"));
        sg_jset(m, "user", sj_str("u"));
        sg_jset(m, "index", sg_chance(g, 1, 2) ? sj_null() : sj_u64(sg_below(g, 2)));
        sj *d = sg_j(sj_arr());
        sg_jpush(d, sj_u64(1230));
        sg_jset(m, "drop_types", d);
        sg_jset(m, "antenna", S(g, "null", "declared"));
        break;
    }
    case 1:
        sg_jset(m, "op", sj_str("recording_set"));
        sg_jset(m, "pipeline", sj_str(p));
        sg_jset(m, "period", S(g, "daily", "hourly"));
        sg_jset(m, "kind", S(g, "rinex", "rtcm"));
        sg_jset(m, "marker", sj_str("MARK"));
        sg_jset(m, "hatanaka", sj_bool(sg_chance(g, 1, 2)));
        sg_jset(m, "gzip", sj_bool(sg_chance(g, 1, 2)));
        sg_jset(m, "index", sg_chance(g, 2, 3) ? sj_null() : sj_u64(sg_below(g, 3)));
        break;
    case 2:
        sg_jset(m, "op", sj_str("output_move"));
        sg_jset(m, "pipeline", sj_str(p));
        sg_jset(m, "index", sj_u64(sg_below(g, 2)));
        sg_jset(m, "to", sj_str(strcmp(p, "base") == 0 ? "a" : "base"));
        break;
    case 3:
        sg_jset(m, "op", sj_str("local_set"));
        sg_jset(m, "pipeline", sj_str(p));
        sg_jset(m, "kind", S(g, "tcp_server", "ntrip_caster", "serial"));
        sg_jset(m, "listen", sj_str("0.0.0.0:2102"));
        sg_jset(m, "mountpoint", sj_str("LOC"));
        sg_jset(m, "device", sj_str("/dev/ttyAMA0"));
        sg_jset(m, "user", sg_chance(g, 1, 2) ? sj_str("u") : sj_null());
        sg_jset(m, "password", sj_str("p"));
        sg_jset(m, "max_clients", sj_u64(3));
        sg_jset(m, "index", sg_chance(g, 2, 3) ? sj_null() : sj_u64(sg_below(g, 3)));
        break;
    case 4:
        sg_jset(m, "op", sj_str("input_baud"));
        sg_jset(m, "pipeline", sj_str(p));
        sg_jset(m, "index", sj_u64(sg_below(g, 2)));
        sg_jset(m, "baud", sj_u64(230400));
        break;
    default:
        sg_jset(m, "op", sj_str("output_enable"));
        sg_jset(m, "pipeline", sj_str(p));
        sg_jset(m, "index", sj_u64(sg_below(g, 2)));
        sg_jset(m, "enabled", sj_bool(sg_chance(g, 1, 2)));
        break;
    }
    return m;
}

static void doc_de_base(sg_rng *g, size_t k, sg_txt *t)
{
    const gs_liste *fx = gs_fixtures();
    sg_cat_n(t, "", 0);
    if (k % 10 == 0 && fx->n) {
        const sg_txt *f = &fx->v[k / 10 % fx->n];
        sg_cat_n(t, sg_str(f), f->n);
    } else if (k % 10 == 1) {
        sg_txt d = {0};
        gs_tedit_doc_station(g, false, &d);
        gs_toml_alterer(g, sg_str(&d), d.n, t);
        sg_free(&d);
    } else {
        gs_tedit_doc_station(g, true, t);
    }
}

static sj *un_changement(sg_rng *g) { return sg_chance(g, 1, 3) ? change_valide(g) : change(g); }

static bool config_ok(const sg_txt *t, st_config *out)
{
    st_config c;
    if (!st_config_parse(sg_str(t), t->n, &c)) return false;
    if (out)
        *out = c;
    else
        st_config_free(&c);
    return true;
}

void gs_settings(void)
{
    sg_rng g = {0x5E77ull};
    size_t k = 0;
    for (int n = 0; n < 12000; n++) {
        k++;
        sg_txt text = {0};
        doc_de_base(&g, k, &text);
        sj *cj = un_changement(&g);
        bool master = sg_chance(&g, 1, 2);
        sg_txt copie = {0};
        bool has_copie = sg_chance(&g, 1, 4);
        if (has_copie) doc_de_base(&g, k + 1, &copie);
        sb_t i = {0};
        gs_xt(&i, &text);
        sb_b(&i, master);
        sg_sb_json(&i, cj);
        if (has_copie)
            gs_xt(&i, &copie);
        else
            sb_none(&i);
        gs_cas("st_settings_rewrite", &i);
        sg_sb_free(&i);
        sj_free(cj);
        sg_free(&text);
        sg_free(&copie);
    }
    static const char *const AJOUT[] = {
        "[hub]\nurl = \"https://hub.example.org\"\ntoken_file = \"secrets/hub\"\n",
        ("[[hub]]\nurl = \"https://hub.example.org\"\npipeline = \"base\"\ntoken_file = \"t1\"\n[[hub]]\nurl = "
         "\"https://h2.example.org\"\npipeline = \"a\"\n"),
        "[notify]\nntfy = \"https://ntfy.sh/x\"\nntfy_token_file = \"secrets/notify-ntfy\"\n",
        "hub = { url = \"https://x.example.org\" }\n",
    };
    for (size_t q = 0; q < 6000; q++) {
        sg_txt text = {0};
        doc_de_base(&g, q, &text);
        if (sg_chance(&g, 1, 3)) sg_cat(&text, SG_PICK(&g, AJOUT));
        sj *cj = un_changement(&g);
        st_change ch;
        bool garde = st_change_from_json(cj, &ch);
        if (garde) {
            st_change_free(&ch);
            garde = config_ok(&text, nullptr);
        }
        if (garde) {
            st_te_doc d;
            int r = st_te_parse(sg_str(&text), text.n, &d);
            if (r < 0) sg_panne("mémoire (st_te_parse)");
            if (r == 0) st_te_doc_free(&d);
            garde = r == 0;
        }
        if (garde) {
            sb_t i = {0};
            gs_xt(&i, &text);
            sg_sb_json(&i, cj);
            gs_cas("st_settings_apply", &i);
            sg_sb_free(&i);
        }
        sj_free(cj);
        sg_free(&text);
    }
    for (size_t q = 0; q < 3000; q++) {
        sg_txt text = {0};
        doc_de_base(&g, q, &text);
        if (config_ok(&text, nullptr)) {
            static const char *const B[] = {"base", "a", "b", "zz"};
            const char *b = SG_PICK(&g, B);
            sb_t i = {0};
            gs_xt(&i, &text);
            sb_xs(&i, b);
            gs_cas("st_settings_ssr", &i);
            sg_sb_free(&i);
        }
        sg_free(&text);
    }
    for (size_t q = 0; q < 2000; q++) {
        sg_txt text = {0};
        doc_de_base(&g, q, &text);
        sb_t i = {0};
        gs_xt(&i, &text);
        uint64_t nc = sg_below(&g, 4);
        sb_u(&i, nc);
        for (uint64_t j = 0; j < nc; j++) {
            static const char *const N[] = {"station.toml.avant-reglage-1", "station.toml.copie", "station.toml.tmp", "autre",
                                            "station.toml.a b"};
            const char *name = SG_PICK(&g, N);
            sg_txt t = {0};
            sg_cat_n(&t, "", 0);
            if (sg_chance(&g, 1, 2))
                gs_toml_alterer(&g, sg_str(&text), text.n, &t);
            else
                doc_de_base(&g, q + (size_t)j, &t);
            int64_t secs = 1700000000 + (int64_t)sg_below(&g, 1000);
            sb_xs(&i, name);
            gs_xt(&i, &t);
            sb_i(&i, secs);
            sg_free(&t);
        }
        uint64_t nj = sg_below(&g, 3);
        sb_u(&i, nj);
        for (uint64_t j = 0; j < nj; j++) {
            static const char *const W[] = {"cha\xc3\xaene a ajout\xc3\251e", "x\"y"};
            static const char *const B[] = {"/d/station.toml.avant-reglage-1", "..", "b"};
            const char *what = SG_PICK(&g, W);
            const char *backup = SG_PICK(&g, B);
            sb_xs(&i, what);
            sb_xs(&i, backup);
        }
        static const char *const N2[] = {"station.toml.avant-reglage-1", "station.toml.copie", "station.toml.tmp", "autre",
                                         "station.toml.absente"};
        sb_xs(&i, SG_PICK(&g, N2));
        if (config_ok(&text, nullptr)) {
            bool master = sg_chance(&g, 1, 2);
            sb_b(&i, true);
            sb_b(&i, master);
            sb_xs(&i, "[{\"device\":\"/dev/ttyACM0\",\"path\":\"/dev/ttyACM0\"},{\"device\":\"/dev/ttyUSB9\",\"path\":"
                      "\"/dev/serial/by-id/x\"},{\"device\":5}]");
            sb_xs(&i, "{\"a\":1}");
            sb_xs(&i, "[1,\"x\"]");
            sb_xs(&i, "{\"configured\":false}");
        } else {
            sb_b(&i, false);
        }
        gs_cas("st_settings_files", &i);
        sg_sb_free(&i);
        sg_free(&text);
    }
}
