/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle de l'exécutable (oracle-station-cli), sans Rust (sortie du
 * Rust, étape 6 : c_port/station/gel-oracles/README.md). Refait, octet pour octet, la colonne des
 * entrées de l'oracle, dans le même ordre, avec les mêmes tirages (splitmix64 de tok.rs) :
 * gen_config.rs (`document`), m_cli.rs, m_setup.rs, m_rx.rs. Les décisions de l'oracle qui
 * dépendent d'une fonction de la Station (configuration lisible et valable, liste des commandes
 * d'un profil) sont prises par la même fonction du C, dont la parité est celle de l'oracle.
 *
 *   GC_GEL_GENERER=<entrées> test_station_cli /dev/null
 *   ST_GEL_SEULS=toml,build,add,sniff,survey,apply : seulement ces parties (comme ST_ORACLE_SEULS) */
#define _POSIX_C_SOURCE 200809L
#include "st_test/sgel_json.h"

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_sbf.h"
#include "gnss_engine/ge_ubx.h"
#include "station/st_config.h"
#include "station/st_valid.h"
#include "../src/cli_int.h"

static sg_sortie O;

/* ---- gen_config.rs (`document`, chaînes et flottants variés ; valide() toujours vrai) ------- */
typedef void (*gc_fn)(sg_rng *, sg_txt *);
typedef struct {
    const char *k;
    gc_fn f;
} gc_champ;

static void c_s(sg_rng *g, sg_txt *t)
{
    static const char *const V[] = {
        "base", "/dev/ttyACM0", "127.0.0.1:5015", "caster.example", "MP1", "é", "secrets/pw", "0.0.0.0:2101", "3.04",
        "4.02", "MABA00FRA", "dépôt:chemin", "", "a'b", "a\"b", "a\\b", "deux\nlignes", "tab\tici", "x'''y", "q\"\"\"r",
        "mêlé 'et' \"tout\"", "fin\r", "\x7f", "\x01", "日本", " espaces ", "a.b-c_d", "''", "\\\n", "l1\nl2 \"q\"",
        "a'\nb", "x\"\"y\n",
    };
    const char *v = SG_PICK(g, V);
    sg_cat(t, "\"");
    for (const unsigned char *p = (const unsigned char *)v; *p; p++) {
        switch (*p) {
        case '"':
            sg_cat(t, "\\\"");
            break;
        case '\\':
            sg_cat(t, "\\\\");
            break;
        case '\n':
            sg_cat(t, "\\n");
            break;
        case '\r':
            sg_cat(t, "\\r");
            break;
        case '\t':
            sg_cat(t, "\\t");
            break;
        default:
            if (*p < 0x20 || *p == 0x7f)
                sg_catf(t, "\\u%04X", *p);
            else
                sg_cat_n(t, p, 1);
        }
    }
    sg_cat(t, "\"");
}
static void c_u(sg_rng *g, sg_txt *t)
{
    static const uint64_t V[] = {0, 1, 2, 10, 255, 2101, 4095};
    sg_catf(t, "%llu", (unsigned long long)SG_PICK(g, V));
}
static void c_b(sg_rng *g, sg_txt *t)
{
    static const char *const V[] = {"true", "false"};
    sg_cat(t, SG_PICK(g, V));
}
static void c_f(sg_rng *g, sg_txt *t)
{
    if (5 + sg_below(g, 3) == 6) {
        static const char *const V[] = {"0.0",  "-0.0", "1e300", "1e-300", "123456789012345680000.0", "0.1", "-2.5",
                                        "5e-324", "1.7976931348623157e308", "inf", "-inf", "nan", "-nan"};
        sg_cat(t, SG_PICK(g, V));
    } else {
        sg_f64_display(t, sg_f64_in(g, 1000.0));
    }
}
static void c_f3(sg_rng *g, sg_txt *t)
{
    if (2 + sg_below(g, 4) == 2) {
        sg_cat(t, "[4201575.0, 189856.0, 4779066.0]");
        return;
    }
    sg_cat(t, "[");
    c_f(g, t);
    sg_cat(t, ", ");
    c_f(g, t);
    sg_cat(t, ", ");
    c_f(g, t);
    sg_cat(t, "]");
}
static void c_u16v(sg_rng *g, sg_txt *t)
{
    uint64_t n = sg_below(g, 5);
    sg_cat(t, "[");
    for (uint64_t k = 0; k < n; k++) {
        if (k) sg_cat(t, ", ");
        c_u(g, t);
    }
    sg_cat(t, "]");
}
static void c_role(sg_rng *g, sg_txt *t)
{
    static const char *const V[] = {"\"receiver\"", "\"ephemeris\""};
    sg_cat(t, SG_PICK(g, V));
}
static void c_antp(sg_rng *g, sg_txt *t)
{
    static const char *const V[] = {"\"declared\"", "\"null\""};
    sg_cat(t, SG_PICK(g, V));
}
static void c_period(sg_rng *g, sg_txt *t)
{
    static const char *const V[] = {"\"hourly\"", "\"daily\""};
    sg_cat(t, SG_PICK(g, V));
}
static void c_glo(sg_rng *g, sg_txt *t)
{
    static const char *const V[] = {"\"aligned\"", "\"x\""};
    sg_cat(t, SG_PICK(g, V));
}
static void c_recip(sg_rng *g, sg_txt *t)
{
    sg_cat(t, "[");
    c_s(g, t);
    sg_cat(t, "]");
}

static bool dans(const char *const *ob, size_t n, const char *k)
{
    for (size_t i = 0; i < n; i++)
        if (!strcmp(ob[i], k)) return true;
    return false;
}
static void champs(sg_rng *g, sg_txt *t, const gc_champ *kn, size_t n, const char *const *ob, size_t nob)
{
    for (size_t i = 0; i < n; i++) {
        if (dans(ob, nob, kn[i].k) || sg_chance(g, 1, 2)) {
            sg_catf(t, "%s = ", kn[i].k);
            kn[i].f(g, t);
            sg_cat(t, "\n");
        }
    }
}
#define CHAMPS(g, t, K, ...)                                                                                           \
    do {                                                                                                               \
        static const char *const OB_[] = {"", __VA_ARGS__};                                                            \
        champs((g), (t), (K), SG_N(K), OB_ + 1, SG_N(OB_) - 1);                                                        \
    } while (0)

static void entree(sg_rng *g, sg_txt *t)
{
    static const char *const K[] = {"serial", "tcp", "file", "ntrip", "chain"};
    const char *k = SG_PICK(g, K);
    sg_catf(t, "[[pipeline.input]]\nkind = \"%s\"\n", k);
    if (!strcmp(k, "serial")) {
        static const gc_champ C[] = {{"device", c_s}, {"baud", c_u}, {"role", c_role}};
        CHAMPS(g, t, C, "device");
    } else if (!strcmp(k, "tcp")) {
        static const gc_champ C[] = {{"address", c_s}, {"role", c_role}};
        CHAMPS(g, t, C, "address");
    } else if (!strcmp(k, "file")) {
        static const gc_champ C[] = {{"path", c_s}, {"realtime", c_b}, {"repeat", c_b}, {"role", c_role}};
        CHAMPS(g, t, C, "path");
    } else if (!strcmp(k, "ntrip")) {
        static const gc_champ C[] = {{"host", c_s},          {"port", c_u},         {"mountpoint", c_s},
                                     {"user", c_s},          {"password_file", c_s}, {"password_env", c_s},
                                     {"tls", c_b},           {"ca_file", c_s},       {"role", c_role}};
        CHAMPS(g, t, C, "host", "mountpoint");
    } else {
        static const gc_champ C[] = {{"id", c_s}};
        CHAMPS(g, t, C, "id");
    }
}

static void sortie(sg_rng *g, sg_txt *t)
{
    static const char *const K[] = {"ntrip", "ntrip_caster", "serial", "tcp_server", "file", "rinex"};
    const char *k = SG_PICK(g, K);
    sg_catf(t, "[[pipeline.output]]\nkind = \"%s\"\n", k);
    if (!strcmp(k, "ntrip")) {
        static const gc_champ C[] = {{"enabled", c_b},       {"host", c_s},         {"port", c_u},
                                     {"mountpoint", c_s},    {"version", c_u},      {"user", c_s},
                                     {"password_file", c_s}, {"password_env", c_s}, {"name", c_s},
                                     {"drop_types", c_u16v}, {"keep_types", c_u16v}, {"antenna", c_antp},
                                     {"tls", c_b},           {"ca_file", c_s}};
        CHAMPS(g, t, C, "host", "mountpoint");
    } else if (!strcmp(k, "ntrip_caster")) {
        static const gc_champ C[] = {{"enabled", c_b},       {"listen", c_s},       {"mountpoint", c_s}, {"user", c_s},
                                     {"password_file", c_s}, {"password_env", c_s}, {"max_clients", c_u}};
        CHAMPS(g, t, C, "listen", "mountpoint");
    } else if (!strcmp(k, "serial")) {
        static const gc_champ C[] = {{"enabled", c_b}, {"device", c_s}, {"baud", c_u}};
        CHAMPS(g, t, C, "device");
    } else if (!strcmp(k, "tcp_server")) {
        static const gc_champ C[] = {{"enabled", c_b}, {"listen", c_s}, {"max_clients", c_u}};
        CHAMPS(g, t, C, "listen");
    } else if (!strcmp(k, "file")) {
        static const gc_champ C[] = {{"enabled", c_b}, {"dir", c_s}, {"keep_days", c_u}};
        CHAMPS(g, t, C, "dir");
    } else {
        static const gc_champ C[] = {{"enabled", c_b},   {"dir", c_s},       {"version", c_s}, {"period", c_period},
                                     {"interval_s", c_f}, {"keep_days", c_u}, {"gzip", c_b},    {"hatanaka", c_b},
                                     {"marker", c_s},    {"push", c_s}};
        CHAMPS(g, t, C, "dir");
    }
}

static void chaine(sg_rng *g, sg_txt *t)
{
    sg_cat(t, "[[pipeline]]\n");
    static const gc_champ C[] = {{"id", c_s}, {"enabled", c_b}, {"failover_after_s", c_u}};
    CHAMPS(g, t, C, "id");
    uint64_t ne = sg_below(g, 3);
    for (uint64_t k = 0; k < ne; k++) entree(g, t);
    if (sg_chance(g, 1, 2)) {
        sg_cat(t, "[pipeline.station]\n");
        static const gc_champ S[] = {
            {"station_id", c_u},        {"ecef", c_f3},          {"llh", c_f3},           {"frame", c_s},
            {"origin", c_s},            {"antenna_height_m", c_f}, {"antenna", c_s},       {"antenna_serial", c_s},
            {"receiver", c_s},          {"firmware", c_s},       {"receiver_serial", c_s}, {"inject_every_s", c_u},
            {"glonass_biases", c_glo},  {"antenna_pco_l1_neu_mm", c_f3}, {"antenna_group", c_s}};
        champs(g, t, S, SG_N(S), nullptr, 0);
    }
    if (sg_chance(g, 1, 3)) {
        sg_cat(t, "[pipeline.filter]\n");
        static const gc_champ F[] = {{"drop_types", c_u16v}, {"keep_types", c_u16v}};
        champs(g, t, F, SG_N(F), nullptr, 0);
    }
    uint64_t ns = sg_below(g, 3);
    for (uint64_t k = 0; k < ns; k++) sortie(g, t);
    if (sg_chance(g, 1, 5)) {
        sg_cat(t, "[pipeline.complete]\nfrom = [");
        c_s(g, t);
        sg_cat(t, "]\n");
    }
    if (sg_chance(g, 1, 5)) {
        sg_cat(t, "[pipeline.monitor]\nreference = ");
        c_s(g, t);
        sg_cat(t, "\n");
    }
}

static void hub_f(sg_rng *g, sg_txt *t)
{
    static const gc_champ C[] = {
        {"url", c_s},          {"ca_file", c_s},           {"token_file", c_s},         {"pipeline", c_s},
        {"telemetry", c_b},    {"events", c_b},            {"reports", c_b},            {"metadata", c_b},
        {"update", c_b},       {"update_min_uptime_s", c_u}, {"update_signing_key", c_s}, {"update_key_history", c_s},
        {"receiver_updates", c_b}, {"receiver_target", c_s}, {"receiver_baud", c_u}};
    CHAMPS(g, t, C, "url", "token_file");
}
static void hub(sg_rng *g, sg_txt *t)
{
    switch (sg_below(g, 4)) {
    case 0:
        sg_cat(t, "[hub]\n");
        hub_f(g, t);
        break;
    case 1:
        sg_cat(t, "[[hub]]\n");
        hub_f(g, t);
        sg_cat(t, "[[hub]]\n");
        hub_f(g, t);
        break;
    case 2:
        sg_cat(t, "hub = [");
        c_s(g, t);
        sg_cat(t, ", ");
        c_s(g, t);
        sg_cat(t, ", ");
        c_s(g, t);
        sg_cat(t, "]\n");
        break;
    default:
        sg_cat(t, "[[hub]]\n");
        hub_f(g, t);
    }
}

static void document(sg_rng *g, sg_txt *t)
{
    if (sg_chance(g, 1, 3)) {
        static const char *const M[] = {"\"simple\"", "\"pro\"", "\"Pro\""};
        sg_catf(t, "mode = %s\n", SG_PICK(g, M));
    }
    if (sg_chance(g, 1, 4)) {
        sg_cat(t, "version = ");
        c_u(g, t);
        sg_cat(t, "\n");
    }
    if (sg_chance(g, 1, 20)) {
        sg_cat(t, "station = [");
        c_s(g, t);
        sg_cat(t, ", ");
        c_s(g, t);
        sg_cat(t, "]\n");
    }
    if (sg_chance(g, 1, 12)) {
        sg_cat(t, "hub = [[");
        c_s(g, t);
        sg_cat(t, ", ");
        c_s(g, t);
        sg_cat(t, ", ");
        c_s(g, t);
        sg_cat(t, "]]\n");
    }
    if (sg_chance(g, 1, 2)) {
        sg_cat(t, "[station]\n");
        static const gc_champ C[] = {{"name", c_s}, {"tagline", c_s}, {"auto_receivers", c_b}, {"update_signing_key", c_s}};
        champs(g, t, C, SG_N(C), nullptr, 0);
    }
    if (sg_chance(g, 1, 3)) {
        sg_cat(t, "[api]\n");
        static const gc_champ C[] = {{"listen", c_s},
                                     {"user", c_s},
                                     {"password_file", c_s},
                                     {"admin_without_code", c_b},
                                     {"local_without_code", c_b}};
        champs(g, t, C, SG_N(C), nullptr, 0);
    }
    uint64_t nc = sg_below(g, 4);
    for (uint64_t k = 0; k < nc; k++) chaine(g, t);
    if (sg_chance(g, 1, 3)) hub(g, t);
    if (sg_chance(g, 1, 5)) {
        sg_cat(t, "[backup]\n");
        static const gc_champ C[] = {
            {"dir", c_s}, {"remote", c_s}, {"recipients", c_recip}, {"every_h", c_u}, {"keep", c_u}};
        CHAMPS(g, t, C, "recipients");
    }
    if (sg_chance(g, 1, 5)) {
        sg_cat(t, "[notify]\n");
        static const gc_champ C[] = {
            {"ntfy", c_s},           {"ntfy_token_file", c_s},  {"webhook", c_s},          {"webhook_token_file", c_s},
            {"telegram_chat_id", c_s}, {"telegram_token_file", c_s}, {"email_to", c_s},      {"email_smtp", c_s},
            {"email_user", c_s},     {"email_password_file", c_s}, {"email_from", c_s},     {"min_level", c_s},
            {"quiet_s", c_u},        {"resolved", c_b}};
        champs(g, t, C, SG_N(C), nullptr, 0);
    }
    if (sg_chance(g, 1, 5)) {
        sg_cat(t, "[snmp]\n");
        static const gc_champ C[] = {
            {"listen", c_s}, {"community_file", c_s}, {"community_env", c_s}, {"root_oid", c_s}, {"max_rate", c_u}};
        champs(g, t, C, SG_N(C), nullptr, 0);
    }
}

/* ---- m_cli.rs ----------------------------------------------------------------------------- */
static void p_toml(void)
{
    sg_rng g = {0x5c17041ull};
    sb_t i = {0};
    sg_txt t = {0};
    for (int k = 0; k < 20000; k++) {
        sg_vide(&t);
        document(&g, &t);
        sb_x(&i, t.s, t.n);
        sg_cas(&O, "scl_toml", &i);
    }
    sg_free(&t);
    sg_sb_free(&i);
}

static const char *const TEXTES[] = {
    "", " ", "Base", "  Ma base  ", "é",
    "日本語のステーション名はとても長いですがそれでも六十四文字を超えるまで続けてみましょうかねえ、まだまだ足りません、もう少しです",
    "a\"b", "x'y", "l1\nl2", "/dev/ttyACM0", "/dev/serial/by-id/usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00",
    "192.168.1.10:5015", "caster.centipede.fr", "  MP1 ", "MP1", "RTCM3 base", "\t", "ETRS89", "ITRF2014 époque 2026.8",
};

static void opt(sg_rng *g, sb_t *i)
{
    if (sg_chance(g, 1, 2)) {
        sb_b(i, false);
    } else {
        const char *s = SG_PICK(g, TEXTES);
        sb_b(i, true);
        sb_xs(i, s);
    }
}

static void save_req(sg_rng *g, sb_t *i)
{
    sb_xs(i, SG_PICK(g, TEXTES));
    if (sg_chance(g, 1, 3)) {
        static const char *const K[] = {
            "", "  ", "ed25519:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=",
            " ed25519:11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo= ",
            "ed25519:11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=", "ed25519:xyz", "rsa:abc",
        };
        const char *k = SG_PICK(g, K);
        sb_b(i, true);
        sb_xs(i, k);
    } else {
        sb_b(i, false);
    }
    bool tcp = sg_chance(g, 1, 3);
    sb_b(i, tcp);
    if (tcp) {
        sb_xs(i, SG_PICK(g, TEXTES));
    } else {
        sb_xs(i, SG_PICK(g, TEXTES));
        if (sg_chance(g, 1, 2)) {
            static const uint64_t B[] = {9600, 115200, 460800, 0, UINT32_MAX};
            uint64_t b = SG_PICK(g, B);
            sb_b(i, true);
            sb_u(i, b);
        } else {
            sb_b(i, false);
        }
    }
    if (sg_chance(g, 2, 3)) {
        double a = sg_f64_in(g, 95.0);
        double b = sg_f64_in(g, 190.0);
        double h = sg_f64_in(g, 10000.0);
        const double LA[] = {45.123456789123, -90.0, 90.0, 90.0000001, 0.0, -0.0, a};
        const double LO[] = {2.98765432155, 180.0, -180.0, -180.5, b};
        const double HH[] = {123.45678, -500.0, 9000.0, 9000.1, -500.01, h, 1e-5};
        double lat = SG_PICK(g, LA);
        double lon = SG_PICK(g, LO);
        double hh = SG_PICK(g, HH);
        sb_b(i, true);
        sb_f(i, lat);
        sb_f(i, lon);
        sb_f(i, hh);
    } else {
        sb_b(i, false);
    }
    if (sg_chance(g, 1, 2)) {
        static const uint64_t V[] = {0, 1, 4095, 4096, 65535};
        uint64_t v = SG_PICK(g, V);
        sb_b(i, true);
        sb_u(i, v);
    } else {
        sb_b(i, false);
    }
    opt(g, i); /* antenna */
    opt(g, i); /* frame */
    opt(g, i); /* origin */
    const char *host = SG_PICK(g, TEXTES);
    static const uint64_t P[] = {2101, 0, 443, 65535};
    uint64_t port = SG_PICK(g, P);
    const char *mp = SG_PICK(g, TEXTES);
    sb_xs(i, host);
    sb_u(i, port);
    sb_xs(i, mp);
    opt(g, i); /* user */
    static const char *const PW[] = {"pw", "", "mot de passe", "p\"w"};
    const char *pw = SG_PICK(g, PW);
    static const uint64_t VE[] = {1, 2, 0, 3, 255};
    uint64_t ver = SG_PICK(g, VE);
    bool tls = sg_chance(g, 1, 3);
    sb_xs(i, pw);
    sb_u(i, ver);
    sb_b(i, tls);
}

static void p_build(void)
{
    sg_rng g = {0x5c1b11dull};
    sb_t i = {0};
    for (int k = 0; k < 8000; k++) {
        save_req(&g, &i);
        sg_cas(&O, "scl_build", &i);
    }
    sg_sb_free(&i);
}

static void p_add(void)
{
    sg_rng g = {0x5c1add0ull};
    sb_t i = {0};
    sg_txt t = {0};
    int n = 0;
    while (n < 3000) {
        sg_vide(&t);
        document(&g, &t);
        bool master = sg_chance(&g, 1, 2);
        st_config base;
        if (!st_config_parse(sg_str(&t), t.n, &base)) continue;
        ge_ds e = {0};
        st_valid v = st_config_validate(&base, master ? ST_MODE_PRO : ST_MODE_SIMPLE, &e);
        ge_ds_free(&e);
        st_config_free(&base);
        if (v == ST_VALID_TRANCHE2) sg_panne("validation de la tranche 2 rencontrée (scl_add)");
        if (v != ST_VALID_OK && !sg_chance(&g, 1, 10)) continue;
        n++;
        sb_x(&i, t.s, t.n);
        sb_b(&i, master);
        save_req(&g, &i);
        sg_cas(&O, "scl_add", &i);
    }
    sg_free(&t);
    sg_sb_free(&i);
}

/* ---- m_setup.rs --------------------------------------------------------------------------- */
typedef struct {
    uint8_t *b;
    size_t n, cap;
} vb;
static void vb_add(vb *v, const void *p, size_t n)
{
    if (v->n + n + 1 > v->cap) {
        size_t c = v->cap ? v->cap : 256;
        while (c < v->n + n + 1) c *= 2;
        uint8_t *q = realloc(v->b, c);
        if (!q) sg_panne("mémoire");
        v->b = q;
        v->cap = c;
    }
    if (n) memcpy(v->b + v->n, p, n);
    v->n += n;
}
static void vb_rnd(vb *v, sg_rng *g, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        uint8_t c = (uint8_t)sg_next(g);
        vb_add(v, &c, 1);
    }
}
static void vb_frame(vb *v, const uint8_t *p, size_t n)
{
    uint8_t f[GC_MAX_FRAME];
    size_t fl = 0;
    if (gc_encode_frame(p, n, f, sizeof f, &fl) != GC_OK) sg_panne("encode_frame");
    vb_add(v, f, fl);
}
static void vb_ubx_engine(vb *v, uint8_t c, uint8_t id, const uint8_t *p, size_t n)
{
    uint8_t *f = nullptr;
    size_t fl = 0;
    if (ge_ubx_frame(c, id, p, n, &f, &fl) != GC_OK) sg_panne("ubx::frame");
    vb_add(v, f, fl);
    free(f);
}
static void vb_sbf(vb *v, uint16_t id, uint8_t rev, const uint8_t *p, size_t n)
{
    ge_bytes b = {0};
    if (ge_sbf_block(id, rev, p, n, &b) != GC_OK) sg_panne("sbf::block");
    vb_add(v, b.b, b.n);
    ge_bytes_free(&b);
}

static void rtcm_1005(sg_rng *g, vb *v)
{
    bool six = sg_chance(g, 1, 3);
    uint16_t t = six ? 1006 : 1005;
    uint8_t p[21];
    size_t n = six ? 21 : 19;
    sg_bytes(g, p, n);
    p[0] = (uint8_t)(t >> 4);
    p[1] = (uint8_t)(((t & 0xF) << 4) | (p[1] & 0x0F));
    if (sg_chance(g, 1, 8)) {
        size_t m = (size_t)sg_below(g, n);
        n = m > 2 ? m : 2;
    }
    vb_frame(v, p, n);
}
static void rtcm_other(sg_rng *g, vb *v)
{
    static const uint16_t T[] = {1077, 1087, 1097, 1127, 1074, 1004, 1012, 1019, 1230, 1033, 4094, 1002};
    uint16_t t;
    if (sg_chance(g, 1, 6))
        t = (uint16_t)sg_below(g, 4096);
    else
        t = SG_PICK(g, T);
    size_t n = (size_t)sg_below(g, 40);
    uint8_t p[64];
    p[0] = (uint8_t)(t >> 4);
    p[1] = (uint8_t)((t & 0xF) << 4);
    sg_bytes(g, p + 2, n);
    vb_frame(v, p, n + 2);
}
static void put32(uint8_t *p, int32_t x)
{
    uint32_t u = (uint32_t)x;
    for (int k = 0; k < 4; k++) p[k] = (uint8_t)(u >> (8 * k));
}
static void put64f(uint8_t *p, double d)
{
    uint64_t u;
    memcpy(&u, &d, 8);
    for (int k = 0; k < 8; k++) p[k] = (uint8_t)(u >> (8 * k));
}
static void nav_pvt(sg_rng *g, vb *v)
{
    size_t n = sg_chance(g, 1, 10) ? 80 : 92;
    uint8_t p[92];
    sg_bytes(g, p, n);
    if (n >= 92) {
        static const uint8_t F[] = {3, 4, 5, 3, 2, 0};
        p[20] = SG_PICK(g, F);
        if (sg_chance(g, 4, 5)) p[21] |= 1;
        int32_t lon = (int32_t)sg_range(g, -1900000000, 1900000000);
        int32_t lat = (int32_t)sg_range(g, -950000000, 950000000);
        int32_t h = (int32_t)sg_range(g, -500000, 5000000);
        put32(p + 24, lon);
        put32(p + 28, lat);
        put32(p + 32, h);
    }
    vb_ubx_engine(v, GE_UBX_NAV, GE_UBX_PVT, p, n);
}
static void ubx_other(sg_rng *g, vb *v)
{
    static const uint8_t CI[][2] = {{0x02, 0x15}, {0x02, 0x13}, {0x01, 0x03}, {0x0A, 0x38}, {0x05, 0x01}, {0x77, 0x01}};
    size_t k = (size_t)sg_below(g, SG_N(CI));
    size_t n = (size_t)sg_below(g, 60);
    uint8_t p[64];
    sg_bytes(g, p, n);
    vb_ubx_engine(v, CI[k][0], CI[k][1], p, n);
}
static void pvt_geodetic(sg_rng *g, vb *v)
{
    size_t n = sg_chance(g, 1, 10) ? 20 : 80;
    uint8_t b[80];
    sg_bytes(g, b, n);
    if (n >= 32) {
        b[6] = sg_chance(g, 4, 5) ? 4 : 0;
        double lat = sg_f64_in(g, 1.6);
        double lon = sg_f64_in(g, 3.2);
        double h = sg_chance(g, 1, 10) ? sg_f64_any(g) : sg_f64_in(g, 3000.0);
        put64f(b + 8, lat);
        put64f(b + 16, lon);
        put64f(b + 24, h);
        if (sg_chance(g, 1, 20)) put64f(b + 8, -2e10);
    }
    vb_sbf(v, GE_SBF_PVT_GEODETIC, 2, b, n);
}
static void sbf_other(sg_rng *g, vb *v)
{
    static const uint16_t I[] = {GE_SBF_MEAS_EPOCH, GE_SBF_GPS_RAW_CA, 4012, 5914};
    uint16_t id = SG_PICK(g, I);
    size_t n = 8 + (size_t)sg_below(g, 40);
    uint8_t b[48];
    sg_bytes(g, b, n);
    vb_sbf(v, id, 0, b, n);
}
static void gga(sg_rng *g, vb *v)
{
    sg_txt t = {0};
    uint64_t a1 = sg_below(g, 91);
    double a2 = (double)sg_below(g, 600000) / 10000.0;
    uint64_t o1 = sg_below(g, 181);
    double o2 = (double)sg_below(g, 600000) / 10000.0;
    static const char *const Q[] = {"1", "4", "5", "0", "2", ""};
    static const char *const AL[] = {"312.45", "-12.5", "0", "", "1e3", "abc"};
    static const char *const SE[] = {"46.9", "-48.123", "", "inf", "+5", "NaN", "1e2", " 4"};
    static const char *const TA[] = {"GP", "GN", "GL", "G"};
    static const char *const NS[] = {"N", "S"};
    static const char *const EW[] = {"E", "W"};
    const char *q = SG_PICK(g, Q);
    const char *alt = SG_PICK(g, AL);
    const char *sep = SG_PICK(g, SE);
    const char *talker = SG_PICK(g, TA);
    const char *ns = SG_PICK(g, NS);
    const char *ew = SG_PICK(g, EW);
    sg_txt body = {0};
    sg_catf(&body, "%sGGA,123519.00,%02llu%07.4f,%s,%03llu%07.4f,%s,%s,12,0.9,%s,M,%s,M,,", talker,
            (unsigned long long)a1, a2, ns, (unsigned long long)o1, o2, ew, q, alt, sep);
    char cs[8] = "";
    switch (sg_below(g, 8)) {
    case 0:
        break;
    case 1:
        strcpy(cs, "*00");
        break;
    default: {
        uint8_t c = 0;
        for (size_t k = 0; k < body.n; k++) c ^= (uint8_t)body.s[k];
        snprintf(cs, sizeof cs, "*%02X", c);
    }
    }
    static const char *const LE[] = {"", " ", "\t", "\xc2\xa0"};
    static const char *const EN[] = {"\r\n", "\n", "\r", "  \r\n"};
    const char *lead = SG_PICK(g, LE);
    const char *end = SG_PICK(g, EN);
    sg_catf(&t, "%s$%s%s%s", lead, body.s, cs, end);
    vb_add(v, t.s, t.n);
    sg_free(&t);
    sg_free(&body);
}
static void nmea_other(sg_rng *g, vb *v)
{
    static const char *const S[] = {
        "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n",
        "$GNGSA,A,3,,,*2E\r\n",
        "$X*\r\n",
        "$GPGGA*\n",
        "$GPGGA,,,,,,0,*00\r\n",
        "$Σ GGA,é*1\r\n",
    };
    const char *s = SG_PICK(g, S);
    vb_add(v, s, strlen(s));
}
static void piece(sg_rng *g, vb *v)
{
    switch (sg_below(g, 12)) {
    case 0:
        rtcm_1005(g, v);
        break;
    case 1:
        rtcm_other(g, v);
        break;
    case 2:
        nav_pvt(g, v);
        break;
    case 3:
        ubx_other(g, v);
        break;
    case 4:
        pvt_geodetic(g, v);
        break;
    case 5:
        sbf_other(g, v);
        break;
    case 6:
    case 7:
        gga(g, v);
        break;
    case 8:
        nmea_other(g, v);
        break;
    case 9:
        vb_rnd(v, g, (size_t)sg_below(g, 30));
        break;
    case 10:
        vb_add(v, "\xd3\x00\x13\x3e\xd0\xb5\x62\x24\x40", 9);
        break;
    default: {
        vb w = {0};
        switch (sg_below(g, 3)) {
        case 0:
            rtcm_1005(g, &w);
            break;
        case 1:
            nav_pvt(g, &w);
            break;
        default:
            gga(g, &w);
        }
        size_t n = (size_t)sg_below(g, w.n);
        vb_add(v, w.b, n);
        free(w.b);
    }
    }
}
static void stream(sg_rng *g, vb *v)
{
    uint64_t kind = sg_below(g, 6);
    uint64_t n = sg_below(g, 14);
    for (uint64_t k = 0; k < n; k++) {
        switch (kind) {
        case 0:
            rtcm_1005(g, v);
            break;
        case 1:
            nav_pvt(g, v);
            break;
        case 2:
            pvt_geodetic(g, v);
            break;
        case 3:
            gga(g, v);
            break;
        default:
            piece(g, v);
        }
        if (sg_chance(g, 1, 3)) piece(g, v);
    }
}

static void p_sniff(void)
{
    sg_rng g = {0x5c15e7full};
    sb_t i = {0};
    for (int k = 0; k < 8000; k++) {
        vb b = {0};
        stream(&g, &b);
        sb_x(&i, b.b ? b.b : (const uint8_t *)"", b.n);
        free(b.b);
        sg_cas(&O, "scl_sniff", &i);
    }
    sg_sb_free(&i);
}

static void p_survey(void)
{
    sg_rng g = {0x5c15a7eull};
    sb_t i = {0};
    size_t *cuts = nullptr, ccap = 0;
    for (int k = 0; k < 4000; k++) {
        vb b = {0};
        stream(&g, &b);
        if (sg_chance(&g, 1, 4)) stream(&g, &b);
        if (sg_chance(&g, 1, 10)) {
            for (int x = 0; x < 9000; x++) vb_add(&b, "x", 1);
            gga(&g, &b);
        }
        size_t nc = 0, at = 0;
        while (at < b.n) {
            uint64_t m = sg_chance(&g, 1, 2) ? 4096 : 37;
            size_t c = 1 + (size_t)sg_below(&g, m);
            if (c > b.n - at) c = b.n - at;
            if (nc == ccap) {
                ccap = ccap ? ccap * 2 : 256;
                size_t *q = realloc(cuts, ccap * sizeof *q);
                if (!q) sg_panne("mémoire");
                cuts = q;
            }
            cuts[nc++] = c;
            at += c;
        }
        sb_x(&i, b.b ? b.b : (const uint8_t *)"", b.n);
        sb_u(&i, nc);
        for (size_t c = 0; c < nc; c++) sb_u(&i, cuts[c]);
        free(b.b);
        sg_cas(&O, "scl_survey", &i);
    }
    free(cuts);
    sg_sb_free(&i);
}

/* ---- m_rx.rs ------------------------------------------------------------------------------ */
static void ubx_simple(vb *v, uint8_t cls, uint8_t id, const uint8_t *p, size_t n)
{
    uint8_t h[6] = {0xB5, 0x62, cls, id, (uint8_t)n, (uint8_t)(n >> 8)};
    uint8_t a = 0, b = 0;
    for (int k = 2; k < 6; k++) {
        a = (uint8_t)(a + h[k]);
        b = (uint8_t)(b + a);
    }
    for (size_t k = 0; k < n; k++) {
        a = (uint8_t)(a + p[k]);
        b = (uint8_t)(b + a);
    }
    vb_add(v, h, 6);
    vb_add(v, p, n);
    vb_add(v, &a, 1);
    vb_add(v, &b, 1);
}
static void rtcm_t(sg_rng *g, vb *v, uint16_t t)
{
    uint8_t p[40];
    p[0] = (uint8_t)(t >> 4);
    p[1] = (uint8_t)((t & 0xF) << 4);
    size_t n = (size_t)sg_below(g, 30);
    sg_bytes(g, p + 2, n);
    vb_frame(v, p, n + 2);
}
static void noise(sg_rng *g, vb *v)
{
    static const struct {
        const char *s;
        size_t n;
    } N[] = {
#define NZ(x) {x, sizeof(x) - 1}
        NZ(""),
        NZ("$GNGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n"),
        NZ("\xd3\x00\x13\x3e\xd0"),
        NZ("\xb5\x62\x05\x01\x02\x00\x06"),
        NZ("\xff\xfe\xc3"),
        NZ("USB1> "),
        NZ("\r\n\r\n"),
        NZ("$command,LOG,response: OK*7C\r\n"),
        NZ("$R: getReceiverCapabilities\r\n"),
#undef NZ
    };
    uint64_t n = sg_below(g, 3);
    for (uint64_t k = 0; k < n; k++) {
        if (sg_chance(g, 1, 4)) {
            vb_rnd(v, g, (size_t)sg_below(g, 40));
        } else {
            size_t j = (size_t)sg_below(g, SG_N(N));
            vb_add(v, N[j].s, N[j].n);
        }
    }
}
static void ascii_low(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32);
}
static void ascii_up(char *s)
{
    for (; *s; s++)
        if (*s >= 'a' && *s <= 'z') *s = (char)(*s - 32);
}
static bool espace_rust(const unsigned char *p, size_t n, size_t *l)
{
    /* char::is_whitespace (White_Space d'Unicode), sur UTF-8 valide. */
    if (n >= 1 && (p[0] == ' ' || (p[0] >= 9 && p[0] <= 13))) {
        *l = 1;
        return true;
    }
    if (n >= 2 && p[0] == 0xc2 && (p[1] == 0x85 || p[1] == 0xa0)) {
        *l = 2;
        return true;
    }
    if (n >= 3 && p[0] == 0xe1 && p[1] == 0x9a && p[2] == 0x80) {
        *l = 3;
        return true;
    }
    if (n >= 3 && p[0] == 0xe2 && p[1] == 0x80 &&
        ((p[2] >= 0x80 && p[2] <= 0x8a) || p[2] == 0xa8 || p[2] == 0xa9 || p[2] == 0xaf)) {
        *l = 3;
        return true;
    }
    if (n >= 3 && p[0] == 0xe2 && p[1] == 0x81 && p[2] == 0x9f) {
        *l = 3;
        return true;
    }
    if (n >= 3 && p[0] == 0xe3 && p[1] == 0x80 && p[2] == 0x80) {
        *l = 3;
        return true;
    }
    return false;
}
/* Premier mot (split_whitespace) d'une commande texte. */
static void first_word(const char *s, size_t n, sg_txt *t)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0, l;
    while (i < n && espace_rust(p + i, n - i, &l)) i += l;
    size_t d = i;
    while (i < n && !espace_rust(p + i, n - i, &l)) i++;
    sg_cat_n(t, s + d, i - d);
}
/* `s.split(',').next().trim()` */
static void avant_virgule(const char *s, size_t n, sg_txt *t)
{
    const char *v = memchr(s, ',', n);
    size_t m = v ? (size_t)(v - s) : n;
    const unsigned char *p = (const unsigned char *)s;
    size_t a = 0, l;
    while (a < m && espace_rust(p + a, m - a, &l)) a += l;
    size_t b = m;
    for (;;) {
        /* espace en fin : on recule d'un caractère UTF-8 */
        if (b <= a) break;
        size_t c = b - 1;
        while (c > a && (p[c] & 0xC0) == 0x80) c--;
        if (espace_rust(p + c, b - c, &l) && l == b - c)
            b = c;
        else
            break;
    }
    sg_cat_n(t, s + a, b - a);
}

/* `reply` : rend false si la liaison se ferme. */
static bool reply(sg_rng *g, st_rx_model model, const st_rxcmd *c, vb *out)
{
    if (sg_chance(g, 1, 40)) return false;
    noise(g, out);
    uint64_t k = sg_below(g, 12);
    ge_ds by = {0};
    st_rxcmd_bytes(c, &by);
    if (c->kind == ST_RXCMD_UBX) {
        uint8_t cls = (uint8_t)by.s[2], id = (uint8_t)by.s[3];
        uint8_t p2[2] = {cls, id};
        if (k <= 5) {
            ubx_simple(out, 0x05, 0x01, p2, 2);
        } else if (k == 6) {
            ubx_simple(out, 0x05, 0x00, p2, 2);
        } else if (k == 7) {
            uint8_t q[2] = {cls, (uint8_t)(id ^ 1)};
            ubx_simple(out, 0x05, 0x01, q, 2);
        } else if (k == 8) {
            vb a = {0};
            ubx_simple(&a, 0x05, 0x01, p2, 2);
            a.b[9] ^= 0x40;
            vb_add(out, a.b, a.n);
            free(a.b);
        } else if (k == 9) {
            uint8_t q[3] = {cls, id, 0};
            ubx_simple(out, 0x05, (uint8_t)sg_below(g, 3), q, 3);
        } else if (k == 10) {
            vb a = {0};
            ubx_simple(&a, 0x05, 0x01, p2, 2);
            size_t m = (size_t)sg_below(g, 10);
            vb_add(out, a.b, m);
            free(a.b);
        }
    } else if (c->kind == ST_RXCMD_LOGIN) {
        static const char *const W[] = {"login", "lgi", "LOGIN", "logout", "setX"};
        const char *w = SG_PICK(g, W);
        sg_txt s = {0};
        if (k <= 5)
            sg_catf(&s, "USB1> $R: %s, base, ****\r\n", w);
        else if (k <= 8)
            sg_catf(&s, "$R? %s: Invalid user name or password base motdepasse-1\r\n", w);
        else if (k == 9)
            sg_catf(&s, "$r:%s\n", w);
        else if (k == 10)
            sg_catf(&s, "$R; %s\r\n", w);
        vb_add(out, s.s, s.n);
        sg_free(&s);
    } else {
        const char *s = c->text.s ? c->text.s : "";
        size_t sn = c->text.len;
        sg_txt name = {0};
        if (sg_chance(g, 1, 8)) {
            static const char *const NM[] = {"MODE", "CONFIG", "setX", "lstConfigFile", ""};
            sg_cat(&name, SG_PICK(g, NM));
        } else if (model == ST_RX_UNICORE_UM980) {
            first_word(s, sn, &name);
        } else {
            avant_virgule(s, sn, &name);
        }
        sg_cat_n(&name, "", 0);
        switch (sg_below(g, 4)) {
        case 0:
            ascii_low(name.s);
            break;
        case 1:
            ascii_up(name.s);
            break;
        default:
            break;
        }
        const char *nm = sg_str(&name);
        sg_txt t = {0};
        if (model == ST_RX_UNICORE_UM980 && k <= 5)
            sg_catf(&t, "$command,%.*s,response: OK*7C\r\n", (int)sn, s);
        else if (model == ST_RX_UNICORE_UM980 && (k == 6 || k == 7))
            sg_catf(&t, "$command,%s x,response: PARSING FAILD NO MATCHING FUNC  *43\r\n", nm);
        else if (model == ST_RX_UNICORE_UM980 && k == 8)
            sg_catf(&t, "$COMMAND,%s,RESPONSE:  ok\r\n", nm);
        else if (model == ST_RX_UNICORE_UM980 && k == 9)
            sg_catf(&t, "\xc2\xa0$command,%s,response: ERR,response: OK\n", nm);
        else if (model == ST_RX_UNICORE_UM980 && k == 10)
            sg_catf(&t, "$command,%s\r\n", nm);
        else if (model == ST_RX_SEPTENTRIO_MOSAIC && k <= 5)
            sg_catf(&t, "USB1> $R: %.*s\r\n  %s, ok\r\n", (int)sn, s, nm);
        else if (model == ST_RX_SEPTENTRIO_MOSAIC && (k == 6 || k == 7))
            sg_catf(&t, "$R? %s: Argument invalid!\r\n", nm);
        else if (model == ST_RX_SEPTENTRIO_MOSAIC && k == 8)
            sg_catf(&t, "$r:\xe2\x80\x83%s\r\n", nm);
        else if (model == ST_RX_SEPTENTRIO_MOSAIC && k == 9)
            sg_catf(&t, "x$R?%s\xc2\x85\n", nm);
        else if (k == 10)
            sg_catf(&t, "$R %s\r\n", nm);
        vb_add(out, t.s, t.n);
        sg_free(&t);
        sg_free(&name);
        if (sg_chance(g, 1, 6)) {
            size_t at = (size_t)sg_below(g, out->n + 1);
            uint8_t ff = 0xFF;
            vb_add(out, "", 1);
            memmove(out->b + at + 1, out->b + at, out->n - 1 - at);
            out->b[at] = ff;
        }
    }
    ge_ds_free(&by);
    if (sg_chance(g, 1, 60))
        for (int x = 0; x < 70000; x++) vb_add(out, ".", 1);
    return true;
}

static void verification(sg_rng *g, st_rx_model model, const uint16_t *exp, size_t ne, vb *v)
{
    noise(g, v);
    uint16_t types[80];
    size_t nt = 0;
    for (size_t k = 0; k < ne; k++) types[nt++] = exp[k];
    static const uint16_t EX[] = {1005, 1077, 1230, 4072, 999};
    for (size_t k = 0; k < SG_N(EX); k++) types[nt++] = EX[k];
    uint64_t n = sg_below(g, 12);
    for (uint64_t k = 0; k < n; k++) {
        uint16_t t = types[sg_below(g, nt)];
        rtcm_t(g, v, t);
        if (sg_chance(g, 1, 5)) noise(g, v);
    }
    if (model == ST_RX_UBLOX_RAW || sg_chance(g, 1, 4)) {
        uint64_t a = sg_below(g, 4);
        for (uint64_t k = 0; k < a; k++) {
            uint8_t p[16];
            sg_bytes(g, p, 16);
            ubx_simple(v, 0x02, 0x15, p, 16);
        }
        uint64_t b = sg_below(g, 3);
        for (uint64_t k = 0; k < b; k++) {
            uint8_t p[8];
            sg_bytes(g, p, 8);
            ubx_simple(v, 0x02, 0x13, p, 8);
        }
        if (sg_chance(g, 1, 4)) {
            uint8_t z[4] = {0};
            ubx_simple(v, 0x01, 0x07, z, 4);
        }
    }
    if (sg_chance(g, 1, 10)) v->n = v->n >= 3 ? v->n - 3 : 0;
}

static void p_apply(void)
{
    static const char *const MODELS[4] = {"x20p", "ublox_brut", "um980", "mosaic"};
    static const st_rx_port PORTS[4] = {ST_RXP_UART1, ST_RXP_UART2, ST_RXP_USB, ST_RXP_USB2};
    sg_rng g = {0x5c1a991ull};
    sb_t i = {0};
    for (int k = 0; k < 6000; k++) {
        size_t mi = (size_t)sg_below(&g, 4);
        st_rx_model model;
        ge_ds e = {0};
        if (st_rx_model_parse(MODELS[mi], &model, &e)) sg_panne("modèle");
        size_t pi = (size_t)sg_below(&g, 4);
        bool has_ecef = sg_chance(&g, 1, 2);
        bool persist = sg_chance(&g, 1, 3);
        sb_u(&i, mi);
        sb_u(&i, pi);
        sb_b(&i, has_ecef);
        sb_b(&i, persist);
        uint32_t systems[] = {'G', 'R', 'E', 'C'};
        st_base_setup s = {.port = PORTS[pi],
                           .rate_hz = 1,
                           .msm = 7,
                           .systems = systems,
                           .n_systems = 4,
                           .has_ecef = has_ecef,
                           .ecef = {4597000.123, 403000.5, 4381000.25},
                           .survey_s = 300,
                           .position_every_s = 10,
                           .ephemeris_every_s = 10,
                           .persist = persist};
        bool login = sg_chance(&g, 1, 2);
        sb_b(&i, login);
        st_rxlogin l = {0};
        if (login && !st_rxlogin_new(&l, "base", 4, "motdepasse-1", 12, &e)) sg_panne("login");
        st_rxcmds cmds;
        if (st_rx_commands(model, &s, login ? &l : nullptr, &cmds, &e)) {
            ge_ds_free(&e);
            if (login) st_rxlogin_free(&l);
            sg_cas(&O, "scl_apply", &i);
            continue;
        }
        uint16_t expected[64];
        size_t ne = st_rx_expected_for(model, &s, expected);
        bool all_ok = sg_chance(&g, 1, 3);
        for (size_t c = 0; c < cmds.n; c++) {
            vb r = {0};
            bool some = true;
            if (all_ok) {
                noise(&g, &r);
                const st_rxcmd *cmd = &cmds.v[c];
                if (cmd->kind == ST_RXCMD_UBX) {
                    ge_ds by = {0};
                    st_rxcmd_bytes(cmd, &by);
                    uint8_t p2[2] = {(uint8_t)by.s[2], (uint8_t)by.s[3]};
                    ubx_simple(&r, 0x05, 0x01, p2, 2);
                    ge_ds_free(&by);
                } else if (cmd->kind == ST_RXCMD_ASCII) {
                    sg_txt t = {0};
                    if (model == ST_RX_UNICORE_UM980)
                        sg_catf(&t, "$command,%.*s,response: OK*7C\r\n", (int)cmd->text.len, cmd->text.s ? cmd->text.s : "");
                    else
                        sg_catf(&t, "$R: %.*s\r\n", (int)cmd->text.len, cmd->text.s ? cmd->text.s : "");
                    vb_add(&r, t.s, t.n);
                    sg_free(&t);
                } else {
                    vb_add(&r, "$R: login\r\n", 11);
                }
            } else {
                some = reply(&g, model, &cmds.v[c], &r);
            }
            if (some) {
                sb_b(&i, true);
                sb_x(&i, r.b ? r.b : (const uint8_t *)"", r.n);
            } else {
                sb_b(&i, false);
            }
            free(r.b);
        }
        vb vf = {0};
        verification(&g, model, expected, ne, &vf);
        sb_x(&i, vf.b ? vf.b : (const uint8_t *)"", vf.n);
        free(vf.b);
        st_rxcmds_free(&cmds);
        if (login) st_rxlogin_free(&l);
        ge_ds_free(&e);
        sg_cas(&O, "scl_apply", &i);
    }
    sg_sb_free(&i);
}

int gel_generer(FILE *f)
{
    O = (sg_sortie){.f = f};
    const char *seuls = getenv("ST_GEL_SEULS");
    if (sg_veut(seuls, "toml")) p_toml();
    if (sg_veut(seuls, "build")) p_build();
    if (sg_veut(seuls, "add")) p_add();
    if (sg_veut(seuls, "sniff")) p_sniff();
    if (sg_veut(seuls, "survey")) p_survey();
    if (sg_veut(seuls, "apply")) p_apply();
    fprintf(stderr, "générateur de l'exécutable : %llu cas écrits\n", O.n);
    return O.erreur ? 1 : 0;
}
