/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_toml.rs (documents
 * TOML tirés et altérés, fixtures), m_config.rs (station.toml tirés). */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

/* ---- Outils ------------------------------------------------------------------------------ */
static void cat_u8(sg_txt *t, uint32_t c)
{
    unsigned char b[4];
    size_t n;
    if (c < 0x80) {
        b[0] = (unsigned char)c;
        n = 1;
    } else if (c < 0x800) {
        b[0] = (unsigned char)(0xC0 | (c >> 6));
        b[1] = (unsigned char)(0x80 | (c & 0x3F));
        n = 2;
    } else if (c < 0x10000) {
        b[0] = (unsigned char)(0xE0 | (c >> 12));
        b[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
        b[2] = (unsigned char)(0x80 | (c & 0x3F));
        n = 3;
    } else {
        b[0] = (unsigned char)(0xF0 | (c >> 18));
        b[1] = (unsigned char)(0x80 | ((c >> 12) & 0x3F));
        b[2] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
        b[3] = (unsigned char)(0x80 | (c & 0x3F));
        n = 4;
    }
    sg_cat_n(t, b, n);
}

/* Points de code d'un texte UTF-8 valide. */
static uint32_t *decode(const char *s, size_t n, size_t *nc)
{
    uint32_t *v = malloc((n + 1) * sizeof *v);
    if (!v) sg_panne("mémoire");
    size_t k = 0, c = 0;
    while (k < n) {
        unsigned char b = (unsigned char)s[k];
        size_t l = gs_u8len(b);
        uint32_t x = l == 1 ? b : l == 2 ? b & 0x1F : l == 3 ? b & 0x0F : b & 0x07;
        for (size_t j = 1; j < l; j++) x = (x << 6) | ((unsigned char)s[k + j] & 0x3F);
        v[c++] = x;
        k += l;
    }
    *nc = c;
    return v;
}

static void cat_bin(sg_txt *t, uint64_t v)
{
    char b[65];
    int n = 0;
    if (!v) b[n++] = '0';
    while (v) {
        b[n++] = (char)('0' + (v & 1));
        v >>= 1;
    }
    for (int k = n - 1; k >= 0; k--) sg_cat_n(t, &b[k], 1);
}

/* serde_json::to_string(&str). */
static void jstr(sg_txt *t, const char *s, size_t n)
{
    sj *v = sg_j(sj_strn(s, n));
    sg_jtexte(t, v, false);
    sj_free(v);
}

/* ---- m_toml.rs --------------------------------------------------------------------------- */
static const char *const BARE[12] = {"a", "b", "c", "station", "pipeline", "id", "x-y", "_z", "1", "00", "A9", "k_k"};

static void cle_simple(sg_rng *g, sg_txt *t)
{
    switch (sg_below(g, 10)) {
    case 0: {
        sg_txt c = {0};
        sg_cat_n(&c, "", 0);
        sg_chaine(g, 4, &c);
        static const char *const R[] = {"\"", "\\", "\n", "\r", "\x01", "\x1f", "\x7f"};
        gs_retire(&c, R, SG_N(R));
        sg_cat(t, "\"");
        sg_cat_n(t, sg_str(&c), c.n);
        sg_cat(t, "\"");
        sg_free(&c);
        break;
    }
    case 1: {
        sg_txt c = {0};
        sg_cat_n(&c, "", 0);
        sg_chaine(g, 4, &c);
        static const char *const R[] = {"'", "\n", "\r", "\x01", "\x1f", "\x7f"};
        gs_retire(&c, R, SG_N(R));
        sg_cat(t, "'");
        sg_cat_n(t, sg_str(&c), c.n);
        sg_cat(t, "'");
        sg_free(&c);
        break;
    }
    case 2:
        sg_cat(t, "\"\xc3\xa9\\u00e9\\t\"");
        break;
    case 3:
        sg_cat(t, "''");
        break;
    default:
        sg_cat(t, SG_PICK(g, BARE));
        break;
    }
}

static void cle(sg_rng *g, sg_txt *t)
{
    cle_simple(g, t);
    if (sg_chance(g, 1, 4)) {
        static const char *const P[] = {".", " . ", ".\t"};
        sg_cat(t, SG_PICK(g, P));
        cle_simple(g, t);
    }
}

static void entier(sg_rng *g, sg_txt *t)
{
    switch (sg_below(g, 12)) {
    case 0:
        sg_catf(t, "%lld", (long long)(int64_t)sg_next(g));
        break;
    case 1: {
        uint64_t x = sg_next(g);
        sg_catf(t, "0x%llx", (unsigned long long)(x >> sg_below(g, 64)));
        break;
    }
    case 2: {
        uint64_t x = sg_next(g);
        sg_catf(t, "0o%llo", (unsigned long long)(x >> sg_below(g, 64)));
        break;
    }
    case 3: {
        uint64_t x = sg_next(g);
        sg_cat(t, "0b");
        cat_bin(t, x >> sg_range(g, 40, 63));
        break;
    }
    case 4: {
        static const char *const P[] = {"1_000", "+5", "-0", "+0", "9223372036854775807", "-9223372036854775808",
                                        "9223372036854775808", "18446744073709551615", "0xffffffffffffffff", "1__0", "_1",
                                        "1_", "01", "0_1", "0X1F", "+0x1", "0d10", "0o8", "0b2", "0x_1", "0xA_b"};
        sg_cat(t, SG_PICK(g, P));
        break;
    }
    default:
        sg_catf(t, "%lld", (long long)sg_range(g, -1000, 100000));
        break;
    }
}

static void flottant(sg_rng *g, sg_txt *t)
{
    switch (sg_below(g, 8)) {
    case 0:
        gs_f64_debug(t, sg_f64_in(g, 1e6));
        break;
    case 1:
        gs_f64_lexp(t, sg_f64_any(g));
        break;
    case 2: {
        static const char *const P[] = {"inf", "+inf", "-inf", "nan", "+nan", "-nan", "1e400", "-1e400", "1.", ".5",
                                        "1e", "1e+5", "1E05", "1_000.5_5", "1e_5", "00.5", "0.0", "-0.0", "3.14159",
                                        "6.02e23", "1e-400", "5e-324", "1.7976931348623157e308", "Inf", "NaN", "+.5",
                                        "1.5e3_0"};
        sg_cat(t, SG_PICK(g, P));
        break;
    }
    default: {
        int64_t a = sg_range(g, -500, 500);
        uint64_t b = sg_below(g, 100000);
        sg_catf(t, "%lld.%llu", (long long)a, (unsigned long long)b);
        break;
    }
    }
}

static void date(sg_rng *g, sg_txt *t)
{
    if (sg_below(g, 6) == 0) {
        static const char *const P[] = {
            "1979-05-27T07:32:00Z", "1979-05-27T00:32:00-07:00", "1979-05-27T00:32:00.999999+07:00", "1979-05-27 07:32:00",
            "1979-05-27t07:32:00z", "1979-05-27", "07:32:00", "00:32:00.999999", "07:32", "1979-05-27T07:32", "1979-05-27T07:32Z",
            "2024-02-29", "2023-02-29", "1979-13-01", "1979-05-32", "24:00:00", "23:60:00", "23:59:60", "1979-05-27T07:32:00+24:00",
            "1979-05-27T07:32:00+23:59", "1979-5-27", "1979-05-27T7:32:00", "07:32:00Z", "1979-05-27 07:32:00 Z", "1979-05-27  07:32",
            "1979-05-27T07:32:00.Z", "1979-05-27T07:32:00.1234567891234", "0000-01-01", "9999-12-31T23:59:59.000000000Z",
            "1979-05-27T07:32:00-00:00", "1979-05-27T07:32:00+0700", "1979-05-27T07:32:00.5-01:30",
        };
        sg_cat(t, SG_PICK(g, P));
        return;
    }
    int64_t y = sg_range(g, 0, 9999), m = sg_range(g, 0, 13), d = sg_range(g, 0, 32);
    sg_catf(t, "%04lld-%02lld-%02lld", (long long)y, (long long)m, (long long)d);
    if (sg_below(g, 4) != 0) {
        static const char *const S[] = {"T", " ", "t"};
        const char *s = SG_PICK(g, S);
        int64_t h = sg_range(g, 0, 24), mi = sg_range(g, 0, 60);
        sg_catf(t, "%s%02lld:%02lld", s, (long long)h, (long long)mi);
        if (sg_chance(g, 1, 2)) sg_catf(t, ":%02lld", (long long)sg_range(g, 0, 61));
    }
}

static void chaine_toml(sg_rng *g, sg_txt *t)
{
    sg_txt brut = {0};
    sg_cat_n(&brut, "", 0);
    sg_chaine(g, 8, &brut);
    switch (sg_below(g, 8)) {
    case 0: {
        static const char *const R[] = {"'", "\n", "\r"};
        gs_retire(&brut, R, SG_N(R));
        sg_cat(t, "'");
        sg_cat_n(t, sg_str(&brut), brut.n);
        sg_cat(t, "'");
        break;
    }
    case 1:
        gs_replace(&brut, "'''", "");
        sg_cat(t, "'''\n");
        sg_cat_n(t, sg_str(&brut), brut.n);
        sg_cat(t, "'''");
        break;
    case 2:
        gs_replace(&brut, "\\", "\\\\");
        gs_replace(&brut, "\"", "\\\"");
        sg_cat(t, "\"\"\"\n");
        sg_cat_n(t, sg_str(&brut), brut.n);
        sg_cat(t, "\\\n   fin\"\"\"");
        break;
    case 3: {
        static const char *const P[] = {
            "\"\\e\\x41\\u00E9\\U0001F600\"", "\"\\x\"", "\"\\u12\"", "\"\\uD800\"", "\"\\U00110000\"", "\"a\\qb\"", "\"\\ \"",
            "\"\"\"\"\"\"", "\"\"\"a\"\"\"\"\"", "\"\"\"a\"\"\"\"\"\"", "''''''", "'''a'''''", "'''a''''''", "\"\"\"\\\n\n  \\\n x\"\"\"",
            "\"\"\"\\  \n x\"\"\"", "\"\"\"\\ x\"\"\"", "\"tab\there\"", "\"\x7f\"", "'\x7f'", "\"\r\n\"", "\"\"\"a\rb\"\"\"",
            "\"\"\"a\r\nb\"\"\"", "'''\r\nx'''",
        };
        sg_cat(t, SG_PICK(g, P));
        break;
    }
    default: {
        sg_txt j = {0};
        jstr(&j, sg_str(&brut), brut.n);
        gs_replace(&j, "\\u007f", "\\u007F");
        sg_cat_n(t, sg_str(&j), j.n);
        sg_free(&j);
        break;
    }
    }
    sg_free(&brut);
}

static void valeur(sg_rng *g, unsigned prof, sg_txt *t)
{
    switch (prof > 2 ? sg_below(g, 6) : sg_below(g, 9)) {
    case 0:
    case 1:
        entier(g, t);
        break;
    case 2:
        flottant(g, t);
        break;
    case 3:
        date(g, t);
        break;
    case 4: {
        static const char *const P[] = {"true", "false", "True", "tru", "falsee"};
        sg_cat(t, SG_PICK(g, P));
        break;
    }
    case 5:
        chaine_toml(g, t);
        break;
    case 6:
    case 7: {
        uint64_t n = sg_below(g, 4);
        static const char *const SEP[] = {", ", ",", ",\n  ", " , # c\n", ",\r\n"};
        const char *sep = SG_PICK(g, SEP);
        gs_liste it = {0};
        for (uint64_t k = 0; k < n; k++) valeur(g, prof + 1, gs_lpush(&it));
        static const char *const O[] = {"", " ", "\n", "# x\n"};
        const char *o = SG_PICK(g, O);
        sg_cat(t, "[");
        sg_cat(t, o);
        gs_join(&it, sep, t);
        if (sg_chance(g, 1, 3)) sg_cat(t, ",");
        sg_cat(t, "]");
        gs_lfree(&it);
        break;
    }
    default: {
        uint64_t n = sg_below(g, 4);
        static const char *const SEP[] = {", ", ",", ",\n  "};
        const char *sep = SG_PICK(g, SEP);
        gs_liste it = {0};
        for (uint64_t k = 0; k < n; k++) {
            sg_txt *x = gs_lpush(&it);
            cle(g, x);
            sg_cat(x, " = ");
            valeur(g, prof + 1, x);
        }
        static const char *const O[] = {"", " ", "\n"};
        const char *o = SG_PICK(g, O);
        sg_cat(t, "{");
        sg_cat(t, o);
        gs_join(&it, sep, t);
        if (sg_chance(g, 1, 4)) sg_cat(t, ",");
        sg_cat(t, "}");
        gs_lfree(&it);
        break;
    }
    }
}

void gs_toml_document(sg_rng *g, sg_txt *t)
{
    sg_cat_n(t, "", 0);
    if (sg_chance(g, 1, 20)) sg_cat(t, "\xef\xbb\xbf");
    uint64_t n = sg_below(g, 14);
    for (uint64_t k = 0; k < n; k++) {
        switch (sg_below(g, 10)) {
        case 0:
            sg_cat(t, "[");
            cle(g, t);
            sg_cat(t, "]");
            break;
        case 1:
            sg_cat(t, "[[");
            cle(g, t);
            sg_cat(t, "]]");
            break;
        case 2: {
            static const char *const P[] = {"# commentaire \xc3\xa9", "", "   ", "#\x7f", "#\t", "[ a . b ]", "[[ a ]]", "[ [a] ]", "[a]]", "[]"};
            sg_cat(t, SG_PICK(g, P));
            break;
        }
        default: {
            static const char *const S[] = {" ", "", "\t"};
            cle(g, t);
            const char *a = SG_PICK(g, S);
            const char *b = SG_PICK(g, S);
            sg_cat(t, a);
            sg_cat(t, "=");
            sg_cat(t, b);
            valeur(g, 0, t);
            break;
        }
        }
        if (sg_chance(g, 1, 5)) sg_cat(t, " # fin");
        static const char *const F[] = {"\n", "\n", "\r\n", "\n\n"};
        sg_cat(t, SG_PICK(g, F));
    }
}

void gs_toml_alterer(sg_rng *g, const char *s, size_t n, sg_txt *t)
{
    size_t nc;
    uint32_t *b = decode(s, n, &nc);
    uint32_t *v = malloc((nc + 8) * sizeof *v);
    if (!v) sg_panne("mémoire");
    memcpy(v, b, nc * sizeof *v);
    free(b);
    int64_t m = sg_range(g, 1, 3);
    for (int64_t q = 0; q < m; q++) {
        if (!nc) break;
        size_t i = (size_t)sg_below(g, nc);
        switch (sg_below(g, 3)) {
        case 0:
            memmove(v + i, v + i + 1, (nc - i - 1) * sizeof *v);
            nc--;
            break;
        case 1: {
            static const uint32_t C[] = {'"', '\'', '[', ']', '{', '}', '=', '.', ',', '#', '\n', ' ', '\\', 0xE9, '\r', '_'};
            uint32_t c = SG_PICK(g, C);
            memmove(v + i + 1, v + i, (nc - i) * sizeof *v);
            v[i] = c;
            nc++;
            break;
        }
        default: {
            static const uint32_t C[] = {'"', '[', ']', '=', '.', ',', '\n', 'x', '0'};
            v[i] = SG_PICK(g, C);
            break;
        }
        }
    }
    sg_cat_n(t, "", 0);
    for (size_t k = 0; k < nc; k++) cat_u8(t, v[k]);
    free(v);
}

static void tables_k(sg_rng *g, sg_txt *t)
{
    int64_t n = sg_range(g, 1, 3);
    static const char *const K[] = {"a", "b", "c"};
    for (int64_t k = 0; k < n; k++) {
        if (k) sg_cat(t, ".");
        sg_cat(t, SG_PICK(g, K));
    }
}

void gs_toml_tables(sg_rng *g, sg_txt *t)
{
    sg_cat_n(t, "", 0);
    int64_t n = sg_range(g, 1, 8);
    for (int64_t k = 0; k < n; k++) {
        switch (sg_below(g, 6)) {
        case 0:
            sg_cat(t, "[");
            tables_k(g, t);
            sg_cat(t, "]\n");
            break;
        case 1:
            sg_cat(t, "[[");
            tables_k(g, t);
            sg_cat(t, "]]\n");
            break;
        case 2:
            tables_k(g, t);
            sg_cat(t, " = { ");
            tables_k(g, t);
            sg_cat(t, " = 1 }\n");
            break;
        case 3:
            tables_k(g, t);
            sg_cat(t, " = [{ x = 1 }]\n");
            break;
        default:
            tables_k(g, t);
            sg_catf(t, " = %llu\n", (unsigned long long)sg_below(g, 9));
            break;
        }
    }
}

static void cas_t(const char *nom, const sg_txt *t)
{
    sb_t i = {0};
    gs_xt(&i, t);
    gs_cas(nom, &i);
    sg_sb_free(&i);
}

void gs_toml(void)
{
    sg_rng g = {0x70A1ull};
    const gs_liste *fx = gs_fixtures();
    for (size_t k = 0; k < fx->n; k++) cas_t("st_toml_parse", &fx->v[k]);
    for (int k = 0; k < 15000; k++) {
        sg_txt t = {0};
        gs_toml_tables(&g, &t);
        cas_t("st_toml_parse", &t);
        sg_free(&t);
    }
    for (size_t k = 0; k < 30000; k++) {
        sg_txt t = {0};
        if (k % 5 == 0 && fx->n) {
            const sg_txt *b = &fx->v[k / 5 % fx->n];
            gs_toml_alterer(&g, sg_str(b), b->n, &t);
        } else if (k % 5 == 1) {
            sg_txt d = {0};
            gs_toml_document(&g, &d);
            gs_toml_alterer(&g, sg_str(&d), d.n, &t);
            sg_free(&d);
        } else {
            gs_toml_document(&g, &t);
        }
        cas_t("st_toml_parse", &t);
        sg_free(&t);
    }
}

/* ---- m_config.rs ------------------------------------------------------------------------- */
static bool VALIDE;

static void c_s(sg_rng *g, sg_txt *t)
{
    switch (VALIDE ? 3 + sg_below(g, 7) : sg_below(g, 10)) {
    case 0: {
        sg_txt c = {0};
        sg_cat_n(&c, "", 0);
        sg_chaine(g, 6, &c);
        static const char *const R[] = {"\"", "\\", "\n", "\r"};
        gs_retire(&c, R, SG_N(R));
        size_t nc;
        uint32_t *v = decode(sg_str(&c), c.n, &nc);
        sg_cat(t, "\"");
        for (size_t k = 0; k < nc; k++) {
            bool ctrl = v[k] < 0x20 || (v[k] >= 0x7F && v[k] <= 0x9F);
            if (!ctrl || v[k] == '\t') cat_u8(t, v[k]);
        }
        sg_cat(t, "\"");
        free(v);
        sg_free(&c);
        break;
    }
    case 1:
        sg_cat(t, "42");
        break;
    case 2:
        sg_cat(t, "true");
        break;
    case 3:
        sg_cat(t, "\"\"");
        break;
    default: {
        static const char *const P[] = {"base", "/dev/ttyACM0", "127.0.0.1:5015", "caster.example", "MP1", "\xc3\xa9",
                                        "secrets/pw", "0.0.0.0:2101", "3.04", "4.02", "MABA00FRA", "d\xc3\xa9p\xc3\xb4t:chemin"};
        sg_catf(t, "\"%s\"", SG_PICK(g, P));
        break;
    }
    }
}

static void c_u(sg_rng *g, sg_txt *t)
{
    if (VALIDE) {
        static const uint64_t V[] = {0, 1, 2, 10, 255, 2101, 4095};
        sg_catf(t, "%llu", (unsigned long long)SG_PICK(g, V));
        return;
    }
    static const char *const P[] = {"-1", "65536", "4294967296", "18446744073709551615", "18446744073709551616",
                                    "1.5", "\"5\"", "0x10", "255", "256"};
    uint64_t k = sg_below(g, 12);
    if (k < 10)
        sg_cat(t, P[k]);
    else
        sg_catf(t, "%llu", (unsigned long long)sg_below(g, 5000));
}

static void c_b(sg_rng *g, sg_txt *t)
{
    if (VALIDE) {
        static const char *const P[] = {"true", "false"};
        sg_cat(t, SG_PICK(g, P));
        return;
    }
    static const char *const P[] = {"true", "false", "true", "false", "1", "\"true\""};
    sg_cat(t, SG_PICK(g, P));
}

static void c_f(sg_rng *g, sg_txt *t)
{
    static const char *const P[] = {"inf", "nan", "340282366920938463463374607431768211455", "-9223372036854775808", "\"1.0\""};
    uint64_t k = VALIDE ? 5 : sg_below(g, 8);
    if (k < 5)
        sg_cat(t, P[k]);
    else
        gs_f64_display(t, sg_f64_in(g, 1000.0));
}

static void c_f3(sg_rng *g, sg_txt *t)
{
    switch (VALIDE ? 2 + sg_below(g, 4) : sg_below(g, 6)) {
    case 0:
        sg_cat(t, "[");
        c_f(g, t);
        sg_cat(t, ", ");
        c_f(g, t);
        sg_cat(t, "]");
        break;
    case 1:
        sg_cat(t, "[");
        for (int k = 0; k < 4; k++) {
            if (k) sg_cat(t, ", ");
            c_f(g, t);
        }
        sg_cat(t, "]");
        break;
    case 2:
        sg_cat(t, "[4201575.0, 189856.0, 4779066.0]");
        break;
    default:
        sg_cat(t, "[");
        for (int k = 0; k < 3; k++) {
            if (k) sg_cat(t, ", ");
            c_f(g, t);
        }
        sg_cat(t, "]");
        break;
    }
}

static void c_u16v(sg_rng *g, sg_txt *t)
{
    uint64_t n = sg_below(g, 4);
    sg_cat(t, "[");
    for (uint64_t k = 0; k < n; k++) {
        if (k) sg_cat(t, ", ");
        c_u(g, t);
    }
    sg_cat(t, "]");
}

static void c_role(sg_rng *g, sg_txt *t)
{
    static const char *const A[] = {"\"receiver\"", "\"ephemeris\""};
    static const char *const B[] = {"\"receiver\"", "\"ephemeris\"", "\"other\""};
    sg_cat(t, VALIDE ? SG_PICK(g, A) : SG_PICK(g, B));
}
static void c_antp(sg_rng *g, sg_txt *t)
{
    static const char *const A[] = {"\"declared\"", "\"null\""};
    static const char *const B[] = {"\"declared\"", "\"null\"", "\"Null\""};
    sg_cat(t, VALIDE ? SG_PICK(g, A) : SG_PICK(g, B));
}
static void c_period(sg_rng *g, sg_txt *t)
{
    static const char *const A[] = {"\"hourly\"", "\"daily\""};
    static const char *const B[] = {"\"hourly\"", "\"daily\"", "\"weekly\""};
    sg_cat(t, VALIDE ? SG_PICK(g, A) : SG_PICK(g, B));
}
static void c_glo(sg_rng *g, sg_txt *t)
{
    static const char *const A[] = {"\"aligned\"", "\"x\""};
    sg_cat(t, SG_PICK(g, A));
}
static void c_recip(sg_rng *g, sg_txt *t)
{
    sg_cat(t, "[");
    c_s(g, t);
    sg_cat(t, "]");
}

typedef void (*c_gen)(sg_rng *, sg_txt *);
typedef struct {
    const char *k;
    c_gen f;
} c_champ;

static void champs(sg_rng *g, sg_txt *t, const c_champ *known, size_t nk, const char *const *obl, size_t nobl)
{
    for (size_t q = 0; q < nk; q++) {
        bool est_obl = false;
        for (size_t z = 0; z < nobl; z++)
            if (strcmp(obl[z], known[q].k) == 0) est_obl = true;
        bool prend;
        if (est_obl && (VALIDE || !sg_chance(g, 1, 25)))
            prend = true;
        else
            prend = sg_chance(g, 1, 2);
        if (prend) {
            sg_catf(t, "%s = ", known[q].k);
            known[q].f(g, t);
            sg_cat(t, "\n");
        }
    }
    if (!VALIDE && sg_chance(g, 1, 20)) sg_cat(t, "inconnu = 1\n");
}
#define CHAMPS(g, t, known, ...)                                                                   \
    do {                                                                                           \
        static const char *const OBL_[] = {__VA_ARGS__};                                           \
        champs((g), (t), (known), SG_N(known), OBL_, SG_N(OBL_));                                  \
    } while (0)
/* Sans champ obligatoire (clang 18 refuse une liste variable vide en -Wpedantic). */
#define CHAMPS0(g, t, known) champs((g), (t), (known), SG_N(known), nullptr, 0)

static void c_entree(sg_rng *g, sg_txt *t)
{
    static const char *const A[] = {"serial", "tcp", "file", "ntrip", "chain"};
    static const char *const B[] = {"serial", "tcp", "file", "ntrip", "chain", "x"};
    const char *k = VALIDE ? SG_PICK(g, A) : SG_PICK(g, B);
    sg_catf(t, "[[pipeline.input]]\nkind = \"%s\"\n", k);
    if (!strcmp(k, "serial")) {
        static const c_champ C[] = {{"device", c_s}, {"baud", c_u}, {"role", c_role}};
        CHAMPS(g, t, C, "device");
    } else if (!strcmp(k, "tcp")) {
        static const c_champ C[] = {{"address", c_s}, {"role", c_role}};
        CHAMPS(g, t, C, "address");
    } else if (!strcmp(k, "file")) {
        static const c_champ C[] = {{"path", c_s}, {"realtime", c_b}, {"repeat", c_b}, {"role", c_role}};
        CHAMPS(g, t, C, "path");
    } else if (!strcmp(k, "ntrip")) {
        static const c_champ C[] = {{"host", c_s},          {"port", c_u},         {"mountpoint", c_s},
                                    {"user", c_s},          {"password_file", c_s}, {"password_env", c_s},
                                    {"tls", c_b},           {"ca_file", c_s},       {"role", c_role}};
        CHAMPS(g, t, C, "host", "mountpoint");
    } else {
        static const c_champ C[] = {{"id", c_s}};
        CHAMPS(g, t, C, "id");
    }
}

static void c_sortie(sg_rng *g, sg_txt *t)
{
    static const char *const A[] = {"ntrip", "ntrip_caster", "serial", "tcp_server", "file", "rinex"};
    static const char *const B[] = {"ntrip", "ntrip_caster", "serial", "tcp_server", "file", "rinex", "y"};
    const char *k = VALIDE ? SG_PICK(g, A) : SG_PICK(g, B);
    sg_catf(t, "[[pipeline.output]]\nkind = \"%s\"\n", k);
    if (!strcmp(k, "ntrip")) {
        static const c_champ C[] = {{"enabled", c_b},      {"host", c_s},      {"port", c_u},          {"mountpoint", c_s},
                                    {"version", c_u},      {"user", c_s},      {"password_file", c_s}, {"password_env", c_s},
                                    {"name", c_s},         {"drop_types", c_u16v}, {"keep_types", c_u16v}, {"antenna", c_antp},
                                    {"tls", c_b},          {"ca_file", c_s}};
        CHAMPS(g, t, C, "host", "mountpoint");
    } else if (!strcmp(k, "ntrip_caster")) {
        static const c_champ C[] = {{"enabled", c_b},       {"listen", c_s},       {"mountpoint", c_s}, {"user", c_s},
                                    {"password_file", c_s}, {"password_env", c_s}, {"max_clients", c_u}};
        CHAMPS(g, t, C, "listen", "mountpoint");
    } else if (!strcmp(k, "serial")) {
        static const c_champ C[] = {{"enabled", c_b}, {"device", c_s}, {"baud", c_u}};
        CHAMPS(g, t, C, "device");
    } else if (!strcmp(k, "tcp_server")) {
        static const c_champ C[] = {{"enabled", c_b}, {"listen", c_s}, {"max_clients", c_u}};
        CHAMPS(g, t, C, "listen");
    } else if (!strcmp(k, "file")) {
        static const c_champ C[] = {{"enabled", c_b}, {"dir", c_s}, {"keep_days", c_u}};
        CHAMPS(g, t, C, "dir");
    } else {
        static const c_champ C[] = {{"enabled", c_b},    {"dir", c_s},       {"version", c_s}, {"period", c_period},
                                    {"interval_s", c_f}, {"keep_days", c_u}, {"gzip", c_b},    {"hatanaka", c_b},
                                    {"marker", c_s},     {"push", c_s}};
        CHAMPS(g, t, C, "dir");
    }
}

static void c_chaine(sg_rng *g, sg_txt *t)
{
    sg_cat(t, "[[pipeline]]\n");
    static const c_champ P[] = {{"id", c_s}, {"enabled", c_b}, {"failover_after_s", c_u}};
    CHAMPS(g, t, P, "id");
    uint64_t n = sg_below(g, 3);
    for (uint64_t k = 0; k < n; k++) c_entree(g, t);
    if (sg_chance(g, 1, 2)) {
        sg_cat(t, "[pipeline.station]\n");
        static const c_champ S[] = {
            {"station_id", c_u},       {"ecef", c_f3},        {"llh", c_f3},           {"frame", c_s},
            {"origin", c_s},           {"antenna_height_m", c_f}, {"antenna", c_s},    {"antenna_serial", c_s},
            {"receiver", c_s},         {"firmware", c_s},     {"receiver_serial", c_s}, {"inject_every_s", c_u},
            {"glonass_biases", c_glo}, {"antenna_pco_l1_neu_mm", c_f3}, {"antenna_group", c_s},
        };
        CHAMPS0(g, t, S);
    }
    if (sg_chance(g, 1, 3)) {
        sg_cat(t, "[pipeline.filter]\n");
        static const c_champ F[] = {{"drop_types", c_u16v}, {"keep_types", c_u16v}};
        CHAMPS0(g, t, F);
    }
    n = sg_below(g, 3);
    for (uint64_t k = 0; k < n; k++) c_sortie(g, t);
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

static void c_hub_f(sg_rng *g, sg_txt *t)
{
    static const c_champ H[] = {
        {"url", c_s},     {"ca_file", c_s},  {"token_file", c_s}, {"pipeline", c_s},
        {"telemetry", c_b}, {"events", c_b}, {"reports", c_b},    {"metadata", c_b},
        {"update", c_b},  {"update_min_uptime_s", c_u}, {"update_signing_key", c_s}, {"update_key_history", c_s},
        {"receiver_updates", c_b}, {"receiver_target", c_s}, {"receiver_baud", c_u},
    };
    CHAMPS(g, t, H, "url", "token_file");
}

static void c_hub(sg_rng *g, sg_txt *t)
{
    switch (sg_below(g, 4)) {
    case 0:
        sg_cat(t, "[hub]\n");
        c_hub_f(g, t);
        break;
    case 1:
        sg_cat(t, "[[hub]]\n");
        c_hub_f(g, t);
        sg_cat(t, "[[hub]]\n");
        c_hub_f(g, t);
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
        c_hub_f(g, t);
        break;
    }
}

static void c_document(sg_rng *g, sg_txt *t)
{
    sg_cat_n(t, "", 0);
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
        static const c_champ S[] = {{"name", c_s}, {"tagline", c_s}, {"auto_receivers", c_b}, {"update_signing_key", c_s}};
        CHAMPS0(g, t, S);
    }
    if (sg_chance(g, 1, 3)) {
        sg_cat(t, "[api]\n");
        static const c_champ A[] = {{"listen", c_s}, {"user", c_s}, {"password_file", c_s}, {"admin_without_code", c_b},
                                    {"local_without_code", c_b}};
        CHAMPS0(g, t, A);
    }
    uint64_t n = sg_below(g, 4);
    for (uint64_t k = 0; k < n; k++) c_chaine(g, t);
    if (sg_chance(g, 1, 3)) c_hub(g, t);
    if (sg_chance(g, 1, 5)) {
        sg_cat(t, "[backup]\n");
        static const c_champ B[] = {{"dir", c_s}, {"remote", c_s}, {"recipients", c_recip}, {"every_h", c_u}, {"keep", c_u}};
        CHAMPS(g, t, B, "recipients");
    }
    if (sg_chance(g, 1, 5)) {
        sg_cat(t, "[notify]\n");
        static const c_champ N[] = {
            {"ntfy", c_s},          {"ntfy_token_file", c_s}, {"webhook", c_s},     {"webhook_token_file", c_s},
            {"telegram_chat_id", c_s}, {"telegram_token_file", c_s}, {"email_to", c_s}, {"email_smtp", c_s},
            {"email_user", c_s},    {"email_password_file", c_s}, {"email_from", c_s}, {"min_level", c_s},
            {"quiet_s", c_u},       {"resolved", c_b},
        };
        CHAMPS0(g, t, N);
    }
    if (sg_chance(g, 1, 5)) {
        sg_cat(t, "[snmp]\n");
        static const c_champ S[] = {{"listen", c_s}, {"community_file", c_s}, {"community_env", c_s}, {"root_oid", c_s},
                                    {"max_rate", c_u}};
        CHAMPS0(g, t, S);
    }
}

void gs_config(void)
{
    sg_rng g = {0xC0F1ull};
    const gs_liste *fx = gs_fixtures();
    for (size_t k = 0; k < fx->n; k++) cas_t("st_config_parse", &fx->v[k]);
    for (size_t k = 0; k < 30000; k++) {
        sg_txt t = {0};
        sg_cat_n(&t, "", 0);
        if (k % 6 == 0 && fx->n) {
            const sg_txt *b = &fx->v[(k / 6) % fx->n];
            gs_liste l = {0};
            gs_lines(&l, sg_str(b), b->n);
            if (l.n) {
                size_t i = (size_t)sg_below(&g, l.n);
                if (sg_chance(&g, 1, 2)) {
                    gs_lremove(&l, i);
                } else {
                    sg_txt c = {0};
                    sg_cat_n(&c, sg_str(&l.v[i]), l.v[i].n);
                    gs_linsert(&l, i, sg_str(&c), c.n);
                    sg_free(&c);
                }
            }
            gs_join(&l, "\n", &t);
            gs_lfree(&l);
        } else {
            VALIDE = k % 2 == 1;
            c_document(&g, &t);
            VALIDE = false;
        }
        cas_t("st_config_parse", &t);
        sg_free(&t);
    }
}
