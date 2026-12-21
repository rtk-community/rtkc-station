/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (oracle-station), sans Rust (sortie du Rust,
 * étape 8 : c_port/station/gel-oracles/README.md). Refait, octet pour octet, la colonne des
 * entrées de l'oracle, dans le même ordre, avec les mêmes tirages (splitmix64 de tok.rs). Les
 * décisions de l'oracle qui dépendent d'une fonction de la Station (configuration lisible,
 * réponse d'une doublure, contenu d'un journal) sont prises par la même fonction du C, dont la
 * parité est celle de l'oracle.
 *
 *   GC_GEL_GENERER=<entrées> test_station /dev/null
 *   ST_GEL_SEULS=json,backoff,… : seulement ces familles (comme ST_ORACLE_SEULS)
 *
 * Ce fichier : main.rs, m_base.rs (JSON, backoff, capacity), m_texte.rs (redact, reports). */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

sg_sortie GS_O;

/* ---- gen::texte_nombre ------------------------------------------------------------------- */
static void texte_nombre(sg_rng *g, sg_txt *s)
{
    static const char *const FIXES[40] = {
        "0", "-0", "00", "01", "-01", "1.", "1.e5", ".5", "1e", "1e+", "1e-", "1E5", "1e400", "1e-400",
        "-1e400", "0e400", "0e999999999999", "1e-999999999999", "18446744073709551615",
        "18446744073709551616", "-9223372036854775808", "-9223372036854775809", "9223372036854775807",
        "9223372036854775808", "123456789012345678901234567890", "1234567890123456789012.5e-3",
        "0.000000000000000000000000000001", "2.2250738585072011e-308", "4.9e-324", "2.4e-324",
        "1.7976931348623157e308", "1.7976931348623159e308", "-", "+1", "1_0", "0x10", "Infinity",
        "NaN", "1e2147483647", "1e-2147483648",
    };
    switch (sg_below(g, 4)) {
    case 0:
        sg_cat(s, SG_PICK(g, FIXES));
        break;
    case 1: {
        if (sg_chance(g, 1, 3)) sg_cat(s, "-");
        int64_t n = sg_range(g, 1, 25);
        for (int64_t k = 0; k < n; k++) {
            char c = (char)('0' + sg_below(g, 10));
            sg_cat_n(s, &c, 1);
        }
        if (sg_chance(g, 1, 2)) {
            sg_cat(s, ".");
            int64_t m = sg_range(g, 0, 25);
            for (int64_t k = 0; k < m; k++) {
                char c = (char)('0' + sg_below(g, 10));
                sg_cat_n(s, &c, 1);
            }
        }
        if (sg_chance(g, 1, 2)) {
            static const char E[] = {'e', 'E'};
            char e = SG_PICK(g, E);
            sg_cat_n(s, &e, 1);
            if (sg_chance(g, 1, 2)) {
                static const char P[] = {'+', '-'};
                char p = SG_PICK(g, P);
                sg_cat_n(s, &p, 1);
            }
            sg_catf(s, "%lld", (long long)sg_range(g, 0, 400));
        }
        break;
    }
    case 2:
        gs_f64_display(s, sg_f64_any(g));
        break;
    default:
        gs_f64_lexp(s, sg_bits(sg_next(g)));
        break;
    }
}

static void cas_x(const char *nom, const char *p, size_t n)
{
    sb_t i = {0};
    sb_x(&i, p, n);
    gs_cas(nom, &i);
    sg_sb_free(&i);
}

/* ---- m_base::json ------------------------------------------------------------------------ */
void gs_json(void)
{
    sg_rng g = {0x1500001ull};
    for (int k = 0; k < 20000; k++) {
        sg_txt t = {0};
        sg_texte_json(&g, &t);
        cas_x("sj_parse", sg_str(&t), t.n);
        sg_free(&t);
    }
    for (int k = 0; k < 20000; k++) {
        sg_txt t = {0};
        texte_nombre(&g, &t);
        cas_x("sj_parse", sg_str(&t), t.n);
        sg_txt u = {0};
        sg_catf(&u, "[%s,1]", sg_str(&t));
        cas_x("sj_parse", sg_str(&u), u.n);
        sg_vide(&u);
        sg_catf(&u, " %s ", sg_str(&t));
        cas_x("sj_parse", sg_str(&u), u.n);
        sg_free(&u);
        sg_free(&t);
    }
    for (int d = 120; d <= 130; d++) {
        for (int obj = 0; obj < 2; obj++) {
            sg_txt t = {0};
            for (int k = 0; k < d; k++) sg_cat(&t, obj ? "{\"a\":" : "[");
            sg_cat(&t, "1");
            for (int k = 0; k < d; k++) sg_cat(&t, obj ? "}" : "]");
            cas_x("sj_parse", sg_str(&t), t.n);
            sg_free(&t);
        }
    }
    static const char *const ESC[] = {
        "\"\xc3\xa9\"", "\"\xf0\x9f\x98\x80\"", "\"\\ud83d\"", "\"\\ude00\"", "\"\\ud83dA\"", "\"\\ud83dx\"", "\"\\u12\"",
        "\"\\uZZZZ\"", "\"\\x\"", "\"a\001b\"", "\"\\/\\b\\f\\n\\r\\t\"", "{\"b\":1,\"a\":2,\"b\":3}", "{\"\":0}",
        "\"\x7f\"", "[1,]", "{\"a\":1,}", "[1 2]", "nul", "tru", "falsee", "", " ", "[]", "{}", "[[]]", "-", "--1",
        "\xef\xbb\2771",
    };
    for (size_t k = 0; k < SG_N(ESC); k++) cas_x("sj_parse", ESC[k], strlen(ESC[k]));
}

/* ---- m_base::backoff --------------------------------------------------------------------- */
void gs_backoff(void)
{
    sg_rng g = {0xB0FFull};
    for (int k = 0; k < 6000; k++) {
        uint64_t n = k < 100 ? 30 : (uint64_t)sg_range(&g, 1, 40);
        sb_t i = {0};
        sb_u(&i, n);
        for (uint64_t q = 0; q < n; q++) {
            if (sg_chance(&g, 1, 6)) {
                uint64_t s, ns = 0;
                switch (sg_below(&g, 4)) {
                case 0:
                    s = 60;
                    break;
                case 1:
                    s = 59;
                    ns = 999999999;
                    break;
                case 2:
                    s = sg_below(&g, 200);
                    break;
                default:
                    s = sg_below(&g, 100);
                    ns = sg_below(&g, 1000000000);
                    break;
                }
                sb_u(&i, 1);
                sb_u(&i, s);
                sb_u(&i, ns);
            } else {
                uint64_t cs = sg_below(&g, 4);
                if (k % 3 == 0) cs = 1;
                double j;
                switch (sg_below(&g, 5)) {
                case 0: {
                    const double J[] = {0.5, 1.0, 0.75, 0.0, 2.0, sg_bits(0x7ff8000000000000ull), sg_bits(0x7ff0000000000000ull),
                                        -1.0, 0.5000000000000001};
                    j = SG_PICK(&g, J);
                    break;
                }
                case 1:
                    j = sg_f64_any(&g);
                    break;
                default:
                    j = 0.5 + (double)(sg_next(&g) >> 11) / 9007199254740992.0 * 0.5;
                    break;
                }
                sb_u(&i, 0);
                sb_u(&i, cs);
                sb_f(&i, j);
            }
        }
        gs_cas("st_backoff", &i);
        sg_sb_free(&i);
    }
}

/* ---- m_base::capacity -------------------------------------------------------------------- */
typedef struct {
    bool has_model;
    sg_txt model;
    const char *arch;
    uint64_t cores;
    bool has_total, has_avail, has_load, has_lat;
    uint64_t total, avail;
    double load;
    uint64_t receivers;
    bool ssr;
    int64_t lat;
    uint64_t lagged;
} cap_in;

static bool cap_mem(sg_rng *g, uint64_t *v)
{
    static const uint64_t M[] = {0, 1, 255, 256, 511, 512, 2047, 2048, UINT64_MAX, 4096};
    switch (sg_below(g, 8)) {
    case 0:
        return false;
    case 1:
        *v = SG_PICK(g, M);
        return true;
    default:
        *v = sg_below(g, 8192);
        return true;
    }
}

static void cap_inputs(sg_rng *g, cap_in *m)
{
    *m = (cap_in){0};
    m->has_total = cap_mem(g, &m->total);
    m->has_model = sg_chance(g, 1, 2);
    if (m->has_model) sg_chaine(g, 12, &m->model);
    static const char *const ARCH[] = {"aarch64", "arm", "x86_64", ""};
    m->arch = SG_PICK(g, ARCH);
    static const uint64_t CORES[] = {0, 1, 2, 4, 8, UINT64_MAX};
    m->cores = SG_PICK(g, CORES);
    switch (sg_below(g, 4)) {
    case 0:
        break;
    case 1:
        m->has_avail = m->has_total;
        m->avail = m->total / 2;
        break;
    case 2:
        m->has_avail = m->has_total;
        m->avail = m->total / 11;
        break;
    default:
        m->has_avail = cap_mem(g, &m->avail);
        break;
    }
    switch (sg_below(g, 4)) {
    case 0:
        break;
    case 1:
        m->has_load = true;
        m->load = sg_f64_any(g);
        break;
    default:
        m->has_load = true;
        m->load = fabs(sg_f64_in(g, 20.0));
        break;
    }
    m->receivers = sg_below(g, 5);
    m->ssr = sg_chance(g, 1, 3);
    switch (sg_below(g, 3)) {
    case 0:
        break;
    case 1: {
        static const int64_t L[] = {2000, 2001, 3500, -5, INT64_MAX, INT64_MIN, 0};
        m->has_lat = true;
        m->lat = SG_PICK(g, L);
        break;
    }
    default:
        m->has_lat = true;
        m->lat = sg_range(g, -100, 10000);
        break;
    }
    if (sg_chance(g, 1, 2)) {
        m->lagged = 0;
    } else {
        uint64_t x = sg_next(g);
        m->lagged = x >> sg_below(g, 64);
    }
}

static void cap_write(sb_t *i, const cap_in *m)
{
    if (m->has_model)
        gs_xt(i, &m->model);
    else
        sb_none(i);
    sb_xs(i, m->arch);
    sb_u(i, m->cores);
    sb_ou(i, m->has_total, m->total);
    sb_ou(i, m->has_avail, m->avail);
    if (m->has_load)
        sb_f(i, m->load);
    else
        sb_none(i);
    sb_u(i, m->receivers);
    sb_b(i, m->ssr);
    if (m->has_lat)
        sb_i(i, m->lat);
    else
        sb_none(i);
    sb_u(i, m->lagged);
}

static sj *obj1(const char *k, sj *v)
{
    sj *o = sg_j(sj_obj());
    sg_jset(o, k, v);
    return o;
}

static sj *cap_snapshot(sg_rng *g)
{
    if (sg_chance(g, 1, 10)) return sg_valeur(g, 0);
    sj *pipes = sg_j(sj_arr());
    uint64_t np = sg_below(g, 5);
    for (uint64_t q = 0; q < np; q++) {
        sj *ins = sg_j(sj_arr());
        uint64_t ni = sg_below(g, 3);
        for (uint64_t k = 0; k < ni; k++) {
            switch (sg_below(g, 6)) {
            case 0:
                sg_jpush(ins, sj_obj());
                break;
            case 1:
                sg_jpush(ins, obj1("state", sj_u64(3)));
                break;
            default: {
                static const char *const S[] = {"absent", "disabled", "ok", "stale", ""};
                sg_jpush(ins, obj1("state", sj_str(SG_PICK(g, S))));
                break;
            }
            }
        }
        sj *outs = sg_j(sj_arr());
        uint64_t no = sg_below(g, 3);
        for (uint64_t k = 0; k < no; k++) {
            switch (sg_below(g, 4)) {
            case 0:
                sg_jpush(outs, obj1("lagged_frames", sj_i64(-1)));
                break;
            case 1:
                sg_jpush(outs, obj1("lagged_frames", sj_f64(1.5)));
                break;
            default:
                sg_jpush(outs, obj1("lagged_frames", sj_u64(sg_below(g, 1000))));
                break;
            }
        }
        sj *p = sg_j(sj_obj());
        sg_jset(p, "inputs", ins);
        sg_jset(p, "outputs", outs);
        switch (sg_below(g, 4)) {
        case 0:
            break;
        case 1: {
            int64_t l = sg_range(g, -10, 9000);
            sg_jset(p, "obs", obj1("latency_ms", l < 0 ? sj_i64(l) : sj_u64((uint64_t)l)));
            break;
        }
        case 2:
            sg_jset(p, "obs", obj1("latency_ms", sj_u64(UINT64_MAX)));
            break;
        default:
            sg_jset(p, "obs", obj1("latency_ms", sj_f64(2500.5)));
            break;
        }
        if (sg_chance(g, 1, 10)) sg_jset(p, "inputs", sj_str("x"));
        sg_jpush(pipes, p);
    }
    return obj1("pipelines", pipes);
}

void gs_capacity(void)
{
    sg_rng g = {0xCA9Aull};
    for (int k = 0; k < 12000; k++) {
        cap_in m;
        cap_inputs(&g, &m);
        sb_t i = {0};
        cap_write(&i, &m);
        gs_cas("st_capacity_evaluate", &i);
        sg_sb_free(&i);
        sg_free(&m.model);
    }
    for (int k = 0; k < 4000; k++) {
        cap_in m;
        cap_inputs(&g, &m);
        sj *s = cap_snapshot(&g);
        bool ssr = sg_chance(&g, 1, 4);
        sb_t i = {0};
        cap_write(&i, &m);
        sg_sb_json(&i, s);
        sb_b(&i, ssr);
        gs_cas("st_capacity_current", &i);
        sg_sb_free(&i);
        sj_free(s);
        sg_free(&m.model);
    }
    static const char *const KEYS[] = {"MemTotal:", "MemAvailable:", "Mem", ""};
    for (int k = 0; k < 4000; k++) {
        const char *key = SG_PICK(&g, KEYS);
        sg_txt t = {0};
        sg_cat_n(&t, "", 0);
        uint64_t n = sg_below(&g, 5);
        for (uint64_t q = 0; q < n; q++) {
            static const char *const K[] = {"MemTotal:", "MemAvailable:", "MemFree:", "Swap:", "MemTotal"};
            const char *kk = SG_PICK(&g, K);
            sg_txt v = {0};
            switch (sg_below(&g, 6)) {
            case 0:
                sg_cat(&v, "  509732 kB");
                break;
            case 1:
                sg_catf(&v, " %llu", (unsigned long long)sg_next(&g));
                break;
            case 2:
                sg_catf(&v, "\t%llu kB ", (unsigned long long)sg_below(&g, 1ull << 40));
                break;
            case 3:
                sg_cat(&v, " kB");
                break;
            case 4:
                sg_catf(&v, " %llukBkB", (unsigned long long)sg_below(&g, 99999));
                break;
            default:
                sg_cat(&v, " ");
                sg_chaine(&g, 4, &v);
                break;
            }
            sg_cat(&t, kk);
            sg_cat_n(&t, sg_str(&v), v.n);
            static const char *const SEP[] = {"\n", "\r\n", ""};
            sg_cat(&t, SG_PICK(&g, SEP));
            sg_free(&v);
        }
        sb_t i = {0};
        sb_xs(&i, key);
        gs_xt(&i, &t);
        gs_cas("st_capacity_meminfo", &i);
        sg_sb_free(&i);
        sg_free(&t);
    }
}

/* ---- m_texte.rs -------------------------------------------------------------------------- */
static const char *const SECRET_NAMES[12] = {"password", "passwd", "pwd",       "pass",   "token",  "secret",
                                             "api_key",  "apikey", "auth",      "community", "cookie", "credential"};

static const char *const MOTS[60] = {
    "password=", "Password=", "passwd:", "pwd=", "pass=", "token:", "TOKEN=", "\"token\":\"", "'secret': '",
    "smtp_password: \"", "api_key=", "apikey:", "auth=", "auth_required=", "community=", "cookie:",
    "credential=", "x-token=", "token_file=", "authority=", "Authorization: ", "authorization:",
    "Basic ", "basic", "Bearer ", "bearer", "YmFzZTpzZWNyZXQ=", "abc123", "abcdefghijkl", "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2",
    "ntrip://base:Tr3sS3cret@caster.example:2101/MP", "https://u:p@hub", "http://exemple.fr/a@b",
    "ntrip://user@host", "://", "@", ":", "=", "\"", "'", ",", ";", "&", "}", ")", " ", "  ", "\t", "\n",
    "ABCDE-FGHJK", "NBV83-8TTQN", "BAS1A-B0001", "XABCDE-FGHJK", "abcde-fghjk", "\xc3\xa9", "\xe3\x80\x80",
    "st1.abc", "rv1.x", "$GPGGA,123", "$GPG\xc3\251A",
};

void gs_phrase(sg_rng *g, sg_txt *s)
{
    uint64_t n = sg_below(g, 14);
    for (uint64_t k = 0; k < n; k++) {
        if (sg_chance(g, 1, 4))
            sg_chaine(g, 6, s);
        else
            sg_cat(s, SG_PICK(g, MOTS));
    }
}

static void cles(sg_rng *g, sg_txt *t)
{
    switch (sg_below(g, 4)) {
    case 0:
        sg_chaine(g, 6, t);
        break;
    case 1:
        sg_cat(t, SG_PICK(g, SECRET_NAMES));
        break;
    default: {
        static const char *const K[] = {
            "hub", "url", "token_file", "enabled", "notify", "smtp_password", "webhook_url", "pipeline", "outputs",
            "host", "password_file", "user", "snmp", "community", "auth_required", "\"pass\"", "my-token", "Secret",
            "tokens", "passage", "authorization",
        };
        sg_cat(t, SG_PICK(g, K));
        break;
    }
    }
}

static sj *tx_config(sg_rng *g, unsigned prof)
{
    switch (prof > 3 ? sg_below(g, 4) : sg_below(g, 7)) {
    case 0: {
        sg_txt t = {0};
        gs_phrase(g, &t);
        sj *v = sg_j(sj_strn(sg_str(&t), t.n));
        sg_free(&t);
        return v;
    }
    case 1:
        return sg_valeur(g, 3);
    case 2:
        return sg_j(sj_bool(sg_chance(g, 1, 2)));
    case 3:
        return sg_j(sj_null());
    case 4:
    case 5: {
        sj *m = sg_j(sj_obj());
        uint64_t n = sg_below(g, 6);
        for (uint64_t k = 0; k < n; k++) {
            sg_txt key = {0};
            cles(g, &key);
            sj *v = tx_config(g, prof + 1);
            sg_jsetn(m, sg_str(&key), key.n, v);
            sg_free(&key);
        }
        return m;
    }
    default: {
        sj *a = sg_j(sj_arr());
        uint64_t n = sg_below(g, 4);
        for (uint64_t k = 0; k < n; k++) sg_jpush(a, tx_config(g, prof + 1));
        return a;
    }
    }
}

void gs_redact(void)
{
    sg_rng g = {0x5EC4E7ull};
    static const char *const ESSAIS[] = {
        "connexion ntrip://base:Tr3sS3cret@caster.example:2101/MP",
        "password=abc123 suite",
        "smtp_password: \"x y z\" fin",
        "{\"token\":\"eyJhbGciOi\",\"user\":\"moi\"}",
        "Authorization: Basic YmFzZTpzZWNyZXQ=",
        "Bearer abcdefghijkl",
        "code ABCDE-FGHJK",
        "caster caster.example:2101 reli\xc3\xa9, 12 satellites, key=temp",
        "http://exemple.fr/a@b",
        "\xc3\xa9 password=\xc3\xa9 suite",
        "code d'action : NBV83-8TTQN \xe2\x80\x94 fichier secrets/action-code",
        "assistant \xe2\x80\x94 code ABCDE-FGHJK",
        "BAS1A-B0001",
        "XABCDE-FGHJK",
        "abcde-fghjk \xc3\xa9",
        "\xc3\xa9 ABCDE-FGHJK.",
    };
    for (size_t k = 0; k < 30000; k++) {
        sg_txt s = {0};
        if (k < SG_N(ESSAIS))
            sg_cat(&s, ESSAIS[k]);
        else
            gs_phrase(&g, &s);
        cas_x("st_redact_text", sg_str(&s), s.n);
        sg_free(&s);
    }
    for (int k = 0; k < 6000; k++) {
        sg_txt s = {0};
        if (sg_chance(&g, 1, 2))
            cles(&g, &s);
        else
            gs_phrase(&g, &s);
        cas_x("st_redact_secret_name", sg_str(&s), s.n);
        sg_free(&s);
    }
    static const char ESSAI[] =
        "{\"auth_required\":true,\"hub\":{\"enabled\":true,\"token_file\":\"/etc/x\",\"url\":\"https://u:p@hub.example\"},"
        "\"notify\":{\"smtp_password\":\"abc\",\"webhook_url\":\"https://hooks/x?token=zz\"},"
        "\"pipeline\":[{\"outputs\":[{\"host\":\"caster.example\",\"password_file\":\"(fichier)\",\"user\":\"base\"}]}],"
        "\"snmp\":{\"community\":\"public\"}}";
    for (int k = 0; k < 6000; k++) {
        if (k == 0) {
            cas_x("st_redact_json", ESSAI, strlen(ESSAI));
            continue;
        }
        sj *v = tx_config(&g, 0);
        sb_t i = {0};
        sg_sb_json(&i, v);
        gs_cas("st_redact_json", &i);
        sg_sb_free(&i);
        sj_free(v);
    }
}

void gs_reports(void)
{
    sg_rng g = {0x4E90475ull};
    static const char *const ESSAIS[] = {
        "connexion refus\xc3\251e token=st1.abcdef sur https://hub",
        "password=xyz user=moi",
        "Authorization: Bearer abc.def",
        "erreur ntrip://u:p@caster:2101/MP",
        "url (https://user:pw@host/path) fin",
        "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47",
        "$GPGG\xc3\xa9,1",
        "token: abc",
        "token:",
        "password= x",
        "Basic Basic abc",
    };
    for (size_t k = 0; k < 30000; k++) {
        sg_txt s = {0};
        if (k < SG_N(ESSAIS)) {
            sg_cat(&s, ESSAIS[k]);
        } else if (k % 50 == 0) {
            static const char *const B[] = {"\xc3\xa9 ", "ab ", "\xf0\x9f\x98\x80", "x"};
            int64_t n = sg_range(&g, 300, 900);
            for (int64_t q = 0; q < n; q++) sg_cat(&s, SG_PICK(&g, B));
        } else {
            gs_phrase(&g, &s);
        }
        cas_x("st_reports_scrub", sg_str(&s), s.n);
        sg_free(&s);
    }
    for (int k = 0; k < 6000; k++) {
        sg_txt code = {0}, msg = {0};
        sg_chaine(&g, 6, &code);
        switch (sg_below(&g, 3)) {
        case 0:
            gs_phrase(&g, &msg);
            break;
        case 1:
            sg_chaine(&g, 3, &msg);
            sg_catf(&msg, " 12 a 3.5 0x1f %llu", (unsigned long long)sg_next(&g));
            break;
        default:
            sg_chaine(&g, 10, &msg);
            break;
        }
        sb_t i = {0};
        gs_xt(&i, &code);
        gs_xt(&i, &msg);
        gs_cas("st_reports_fingerprint", &i);
        sg_sb_free(&i);
        sg_free(&code);
        sg_free(&msg);
    }
    for (int k = 0; k < 3000; k++) {
        int64_t n = sg_range(&g, 1, 80);
        sb_t i = {0};
        sb_i(&i, n);
        static const int64_t T0[] = {0, -1, 3599999, 1700000000000, -3600001, INT64_MIN, INT64_MAX - 10};
        int64_t t = SG_PICK(&g, T0);
        for (int64_t q = 0; q < n; q++) {
            static const int64_t D[] = {0, 1, 60000, 1800000, 3600000, -3600000};
            int64_t d = SG_PICK(&g, D);
            int64_t r;
            t = __builtin_add_overflow(t, d, &r) ? (d > 0 ? INT64_MAX : INT64_MIN) : r;
            uint64_t m = (uint64_t)sg_range(&g, 1, 50);
            char fp[32];
            snprintf(fp, sizeof fp, "c|%llu", (unsigned long long)sg_below(&g, m));
            sb_i(&i, t);
            sb_xs(&i, fp);
        }
        gs_cas("st_reports_hour_filter", &i);
        sg_sb_free(&i);
    }
    for (int k = 0; k < 2000; k++) {
        static const char *const LV[] = {"error", "warning"};
        const char *level = SG_PICK(&g, LV);
        sg_txt code = {0}, msg = {0};
        sg_chaine(&g, 8, &code);
        gs_phrase(&g, &msg);
        static const char *const SW[] = {"station", "station-master", "\xc3\xa9"};
        const char *sw = SG_PICK(&g, SW);
        char id[40], when[40];
        snprintf(id, sizeof id, "%032llx", (unsigned long long)sg_next(&g));
        snprintf(when, sizeof when, "2026-11-%02lldT00:00:00.000Z", (long long)sg_range(&g, 1, 30));
        sb_t i = {0};
        sb_xs(&i, level);
        gs_xt(&i, &code);
        gs_xt(&i, &msg);
        sb_xs(&i, sw);
        sb_xs(&i, id);
        sb_xs(&i, when);
        gs_cas("st_reports_body", &i);
        sg_sb_free(&i);
        sg_free(&code);
        sg_free(&msg);
    }
}

/* ---- main.rs ----------------------------------------------------------------------------- */
typedef struct {
    const char *nom;
    void (*f)(void);
} gs_famille;

static const gs_famille FAMILLES[] = {
    {"json", gs_json},         {"backoff", gs_backoff},     {"capacity", gs_capacity},     {"redact", gs_redact},
    {"reports", gs_reports},   {"unicode", gs_unicode},     {"rapport", gs_rapport},       {"state", gs_state},
    {"autonomous", gs_autonomous}, {"sky", gs_sky},         {"flux", gs_flux},             {"sigqual", gs_sigqual},
    {"etats", gs_etats},       {"lifecycle", gs_lifecycle}, {"toml", gs_toml},             {"config", gs_config},
    {"valid", gs_valid},       {"garde", gs_garde},         {"position", gs_position},     {"files", gs_files},
    {"ubx", gs_ubx},           {"mode", gs_mode},           {"secret", gs_secret},         {"records", gs_records},
    {"correction", gs_correction}, {"tedit", gs_tedit},     {"reecriture", gs_reecriture}, {"settings", gs_settings},
    {"url", gs_url},           {"intent", gs_intent},       {"keyrot", gs_keyrot},         {"rinex", gs_rinex},
};

int gel_generer(FILE *f)
{
    GS_O = (sg_sortie){.f = f};
    const char *seuls = getenv("ST_GEL_SEULS");
    for (size_t k = 0; k < SG_N(FAMILLES); k++)
        if (sg_veut(seuls, FAMILLES[k].nom)) FAMILLES[k].f();
    fprintf(stderr, "générateur du socle : %llu cas écrits\n", GS_O.n);
    return GS_O.erreur ? 1 : 0;
}
