/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_tedit.rs. Les
 * tirages d'une opération ne dépendent pas du document (les arguments sont tirés aussi quand le
 * chemin manque) ; seul le choix des documents lisibles passe par st_te_parse, dont la parité
 * vient de st_te_rt. */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include "station/st_tedit.h"

static const char *const SP[6] = {"", " ", "  ", "\t", " \t ", "   "};
static const char *const NL[4] = {"\n", "\n", "\r\n", "\n\n"};

static void com(sg_rng *g, sg_txt *t)
{
    if (!sg_chance(g, 1, 3)) return;
    sg_cat(t, SG_PICK(g, SP));
    sg_cat(t, "# ");
    sg_txt c = {0};
    sg_cat_n(&c, "", 0);
    sg_chaine(g, 10, &c);
    /* replace(['\n', '\r', '\x7f'], " ") puis garder les caractères ≥ ' ' et la tabulation. */
    for (size_t k = 0; k < c.n;) {
        unsigned char b = (unsigned char)c.s[k];
        size_t l = gs_u8len(b);
        if (b == '\n' || b == '\r' || b == 0x7f)
            sg_cat(t, " ");
        else if (b >= 0x20 || b == '\t')
            sg_cat_n(t, c.s + k, l);
        k += l;
    }
    sg_free(&c);
}

static void nl(sg_rng *g, sg_txt *t)
{
    com(g, t);
    sg_cat(t, SG_PICK(g, NL));
    if (sg_chance(g, 1, 5)) {
        uint64_t n = sg_below(g, 99);
        sg_catf(t, "# note %llu%s", (unsigned long long)n, SG_PICK(g, NL));
    }
}

static void kv(sg_rng *g, sg_txt *t, const char *k, const char *v)
{
    const char *a = SP[sg_below(g, 3)];
    const char *b = SG_PICK(g, SP);
    const char *c = SG_PICK(g, SP);
    sg_catf(t, "%s%s%s=%s%s", a, k, b, c, v);
    nl(g, t);
}

static void sval(sg_rng *g, sg_txt *t)
{
    if (sg_below(g, 5) == 0) {
        sg_txt c = {0};
        sg_cat_n(&c, "", 0);
        sg_chaine(g, 6, &c);
        static const char *const R[] = {"'", "\n", "\r"};
        gs_retire(&c, R, 3);
        sg_cat(t, "'");
        sg_cat_n(t, sg_str(&c), c.n);
        sg_cat(t, "'");
        sg_free(&c);
    } else {
        static const char *const V[] = {"base", "a", "MABASE", "caster.example.org", "aligned", "x y", "\xc3\xa9"};
        sg_catf(t, "\"%s\"", SG_PICK(g, V));
    }
}

static void coords(sg_rng *g, sg_txt *t)
{
    static const char *const SEP[] = {", ", ",", " , ", ",\n  "};
    static const char *const V[] = {"4100000.123", "-1.5", "0", "48.8", "2.35", "1e3", "100"};
    const char *sep = SG_PICK(g, SEP);
    const char *v[3];
    for (int k = 0; k < 3; k++) v[k] = SG_PICK(g, V);
    static const char *const O[] = {"", " "};
    const char *o = SG_PICK(g, O);
    const char *f = sg_chance(g, 1, 4) ? "," : "";
    sg_catf(t, "[%s%s%s%s%s%s%s]", o, v[0], sep, v[1], sep, v[2], f);
}

static void coords_p(sg_rng *g, bool propre, bool llh, sg_txt *t)
{
    if (!propre) {
        coords(g, t);
        return;
    }
    static const char *const SEP[] = {", ", ",", " , ", ",\n  "};
    const char *sep = SG_PICK(g, SEP);
    sg_txt v = {0};
    sg_cat_n(&v, "", 0);
    const double B[2][3] = {{4.2e6, 1.7e5, 4.78e6}, {43.0, 2.0, 100.0}};
    const double M[2][3] = {{1e4, 1e4, 1e4}, {5.0, 3.0, 90.0}};
    for (int k = 0; k < 3; k++) {
        if (k) sg_cat(&v, sep);
        double x = B[llh][k] + sg_f64_in(g, M[llh][k]);
        gs_f64_debug(&v, x);
    }
    static const char *const O[] = {"", " "};
    const char *o = SG_PICK(g, O);
    const char *f = sg_chance(g, 1, 4) ? "," : "";
    sg_catf(t, "[%s%s%s]", o, sg_str(&v), f);
    sg_free(&v);
}

void gs_tedit_doc_station(sg_rng *g, bool propre, sg_txt *t)
{
    sg_cat_n(t, "", 0);
    sg_txt v = {0};
    if (sg_chance(g, 1, 3)) {
        uint64_t n = sg_below(g, 100);
        sg_catf(t, "# Station %llu%s", (unsigned long long)n, SG_PICK(g, NL));
    }
    if (sg_chance(g, 1, 2)) {
        sg_cat(t, "[station]");
        nl(g, t);
        sg_vide(&v);
        if (propre)
            sg_cat(&v, "\"Essai\"");
        else
            sval(g, &v);
        kv(g, t, "name", sg_str(&v));
    }
    if (!propre && sg_chance(g, 1, 6)) {
        sg_cat(t, "[hub]");
        nl(g, t);
        kv(g, t, "url", "\"https://hub.example.org\"");
    }
    int64_t np = propre ? sg_range(g, 1, 3) : sg_range(g, 0, 3);
    static const char *const IDS[] = {"\"base\"", "\"a\"", "\"b\""};
    for (int64_t p = 0; p < np; p++) {
        static const char *const PRE[] = {"", "\n", "# cha\xc3\xaene\n"};
        sg_cat(t, SG_PICK(g, PRE));
        static const char *const E[] = {"", " "};
        const char *a = SG_PICK(g, E);
        const char *b = SG_PICK(g, E);
        sg_catf(t, "[[%spipeline%s]]", a, b);
        nl(g, t);
        sg_vide(&v);
        if (!propre && sg_chance(g, 1, 6))
            sval(g, &v);
        else
            sg_cat(&v, IDS[p]);
        kv(g, t, "id", sg_str(&v));
        uint64_t st = sg_below(g, 6);
        if (st == 1) {
            sg_vide(&v);
            sg_cat(&v, "{ station_id = 7, ecef = ");
            coords_p(g, propre, false, &v);
            sg_cat(&v, " }");
            kv(g, t, "station", sg_str(&v));
        } else if (st == 2) {
            sg_vide(&v);
            coords_p(g, propre, false, &v);
            kv(g, t, "station.ecef", sg_str(&v));
            kv(g, t, "station.station_id", "3");
        }
        uint64_t ni = sg_below(g, 3) + (propre ? 1 : 0);
        for (uint64_t q = 0; q < ni; q++) {
            sg_cat(t, "[[pipeline.input]]");
            nl(g, t);
            if (propre && sg_chance(g, 1, 3)) {
                kv(g, t, "kind", "\"serial\"");
                sg_vide(&v);
                sg_catf(&v, "\"/dev/ttyACM%llu\"", (unsigned long long)sg_below(g, 4));
                kv(g, t, "device", sg_str(&v));
                kv(g, t, "baud", "115200");
            } else {
                kv(g, t, "kind", "\"tcp\"");
                kv(g, t, "address", "\"127.0.0.1:5015\"");
            }
        }
        if (st == 3 || st == 4) {
            sg_cat(t, "[pipeline.station]");
            nl(g, t);
            sg_vide(&v);
            sg_catf(&v, "%llu", (unsigned long long)sg_below(g, 4096));
            kv(g, t, "station_id", sg_str(&v));
            if (sg_chance(g, 1, 4)) sg_cat(t, "# position d\xc3\251clar\xc3\251e\n");
            switch (sg_below(g, 3)) {
            case 0:
                sg_vide(&v);
                coords_p(g, propre, false, &v);
                kv(g, t, "ecef", sg_str(&v));
                break;
            case 1:
                sg_vide(&v);
                coords_p(g, propre, true, &v);
                kv(g, t, "llh", sg_str(&v));
                break;
            default:
                break;
            }
        }
        uint64_t no = sg_below(g, 3);
        for (uint64_t q = 0; q < no; q++) {
            sg_cat(t, "[[pipeline.output]]");
            nl(g, t);
            kv(g, t, "kind", "\"ntrip\"");
            kv(g, t, "host", "\"caster.example.org\"");
            static const char *const MP[] = {"\"MABASE\"", "\"AUTRE\"", "'MABASE'"};
            kv(g, t, "mountpoint", SG_PICK(g, MP));
            if (propre) kv(g, t, "password_env", "\"PW\"");
            if (sg_chance(g, 1, 2)) {
                static const char *const DT[] = {"[1230]", "[ 1004 , 1012 ]", "[]", "[1230,]", "[\n  1230, # x\n]"};
                kv(g, t, "drop_types", SG_PICK(g, DT));
            }
        }
        if (st == 5) {
            sg_cat(t, "[pipeline.station]");
            nl(g, t);
            kv(g, t, "antenna", "\"TRM59800.00 NONE\"");
        }
    }
    if (!propre && sg_chance(g, 1, 4)) {
        sg_cat(t, "[a.b]");
        nl(g, t);
        kv(g, t, "c", "1");
    }
    if (!propre && sg_chance(g, 1, 4)) {
        sg_cat(t, "[a]");
        nl(g, t);
        kv(g, t, "x", "{ y = 1, z.w = 2 }");
    }
    if (sg_chance(g, 1, 3)) {
        static const char *const F[] = {"# fin", "\n\n", "  ", "# fin\n"};
        sg_cat(t, SG_PICK(g, F));
    }
    sg_free(&v);
}

static const char *const KEYS[22] = {"station", "ecef", "llh", "drop_types", "glonass_biases", "id", "name", "kind",
                                     "output",  "input", "pipeline", "hub", "a", "b", "c", "x", "x y", "\xc3\xa9",
                                     "a.b",     "",      "'q\"", "tab\t"};

typedef struct {
    bool a;
    const char *k;
    uint64_t i;
} etape;
typedef struct {
    etape s[2];
    size_t n;
} chemin_t;

static void chemin(sg_rng *g, chemin_t *c)
{
    c->n = 0;
    switch (sg_below(g, 8)) {
    case 0:
        break;
    case 1: {
        static const char *const K[] = {"station", "a", "hub"};
        c->s[c->n++] = (etape){false, SG_PICK(g, K), 0};
        break;
    }
    case 2: {
        static const char *const K[] = {"b", "x"};
        c->s[c->n++] = (etape){false, "a", 0};
        c->s[c->n++] = (etape){false, SG_PICK(g, K), 0};
        break;
    }
    default: {
        uint64_t r = sg_below(g, 3);
        c->s[c->n++] = (etape){true, "pipeline", r};
        switch (sg_below(g, 4)) {
        case 0:
            break;
        case 1: {
            static const char *const K[] = {"output", "input"};
            const char *k = SG_PICK(g, K);
            uint64_t r2 = sg_below(g, 3);
            c->s[c->n++] = (etape){true, k, r2};
            break;
        }
        default:
            c->s[c->n++] = (etape){false, "station", 0};
            break;
        }
        break;
    }
    }
}

static void texte_val(sg_rng *g, sg_txt *t)
{
    if (sg_below(g, 5) == 0) {
        static const char *const V[] = {"",        "a'b",      "a\"b", "a\\b",      "l1\nl2",      "'''",
                                        "\"\"\"",  "x\x01y",   "tab\t", "\xc3\xa9", "aligned",     "a.b/c: d",
                                        "\r",      "''\n'''",  "a\"\"\"b\n"};
        sg_cat(t, SG_PICK(g, V));
    } else {
        sg_chaine(g, 12, t);
    }
}

static double flottant(sg_rng *g)
{
    switch (sg_below(g, 6)) {
    case 0: {
        const double P[] = {0.0, -0.0, 1.0, -2.0, 1e300, 1e-300, 0.1, 4100000.1234, sg_bits(0x7ff0000000000000ull),
                            sg_bits(0xfff0000000000000ull), 1e16, 123456789012345680.0, 5e-324};
        return SG_PICK(g, P);
    }
    case 1:
        return round(sg_f64_in(g, 1e7) * 1e4) / 1e4;
    default:
        return sg_f64_any(g);
    }
}

static void op(sg_rng *g, sb_t *i)
{
    chemin_t c;
    chemin(g, &c);
    sg_txt k = {0};
    sg_cat_n(&k, "", 0);
    if (sg_chance(g, 1, 10))
        sg_chaine(g, 5, &k);
    else
        sg_cat(&k, SG_PICK(g, KEYS));
    uint64_t code = sg_below(g, 12);
    sb_u(i, code);
    sb_u(i, c.n);
    for (size_t q = 0; q < c.n; q++) {
        sb_tok(i, c.s[q].a ? "a" : "k");
        sb_xs(i, c.s[q].k);
        if (c.s[q].a) sb_u(i, c.s[q].i);
    }
    gs_xt(i, &k);
    sg_free(&k);
    switch (code) {
    case 0: {
        sg_txt s = {0};
        sg_cat_n(&s, "", 0);
        texte_val(g, &s);
        gs_xt(i, &s);
        sg_free(&s);
        break;
    }
    case 1:
        sb_i(i, (int64_t)sg_next(g));
        break;
    case 2:
        sb_f(i, flottant(g));
        break;
    case 3:
        sb_b(i, sg_chance(g, 1, 2));
        break;
    case 4:
    case 9: {
        uint64_t n = sg_below(g, 4);
        sb_u(i, n);
        for (uint64_t q = 0; q < n; q++) sb_i(i, sg_range(g, -5, 2000));
        break;
    }
    case 8:
        sb_u(i, sg_below(g, 3));
        break;
    default:
        break;
    }
}

void gs_tedit(void)
{
    sg_rng g = {0x7ED1ull};
    const gs_liste *fx = gs_fixtures();
    gs_liste textes = {0};
    for (size_t k = 0; k < fx->n; k++) gs_lpushs(&textes, sg_str(&fx->v[k]), fx->v[k].n);
    for (int k = 0; k < 4000; k++) gs_toml_tables(&g, gs_lpush(&textes));
    for (size_t k = 0; k < 16000; k++) {
        sg_txt *t = gs_lpush(&textes);
        size_t m = k % 6;
        if (m == 0 && fx->n) {
            const sg_txt *f = &fx->v[k / 6 % fx->n];
            gs_toml_alterer(&g, sg_str(f), f->n, t);
        } else if (m == 1) {
            sg_txt d = {0};
            sg_cat_n(&d, "", 0);
            gs_toml_document(&g, &d);
            gs_toml_alterer(&g, sg_str(&d), d.n, t);
            sg_free(&d);
        } else if (m == 2 || m == 3) {
            gs_tedit_doc_station(&g, false, t);
        } else {
            gs_toml_document(&g, t);
        }
    }
    static const char *const AB[2][2] = {{"[", "]"}, {"{x=", "}"}};
    for (int q = 0; q < 2; q++)
        for (int n = 79; n <= 81; n++) {
            sg_txt *t = gs_lpush(&textes);
            sg_cat(t, "v = ");
            for (int z = 0; z < n; z++) sg_cat(t, AB[q][0]);
            sg_cat(t, "1");
            for (int z = 0; z < n; z++) sg_cat(t, AB[q][1]);
            sg_cat(t, "\n");
        }
    for (int n = 78; n <= 81; n++) {
        sg_txt *t = gs_lpush(&textes);
        for (int z = 0; z < n; z++) sg_cat(t, z ? ".a" : "a");
        sg_cat(t, " = 1\n");
        t = gs_lpush(&textes);
        sg_cat(t, "[");
        for (int z = 0; z < n; z++) sg_cat(t, z ? ".a" : "a");
        sg_cat(t, "]\n");
    }
    for (size_t k = 0; k < textes.n; k++) {
        sb_t i = {0};
        gs_xt(&i, &textes.v[k]);
        gs_cas("st_te_rt", &i);
        sg_sb_free(&i);
    }
    gs_lfree(&textes);
    for (size_t k = 0; k < 12000; k++) {
        sg_txt t = {0};
        sg_cat_n(&t, "", 0);
        if (k % 7 == 0 && fx->n) {
            const sg_txt *f = &fx->v[k / 7 % fx->n];
            sg_cat_n(&t, sg_str(f), f->n);
        } else {
            gs_tedit_doc_station(&g, false, &t);
        }
        st_te_doc d;
        int r = st_te_parse(sg_str(&t), t.n, &d);
        if (r < 0) sg_panne("mémoire (st_te_parse)");
        if (r) {
            sg_free(&t);
            continue;
        }
        st_te_doc_free(&d);
        sb_t i = {0};
        gs_xt(&i, &t);
        int64_t n = sg_range(&g, 1, 7);
        sb_i(&i, n);
        for (int64_t q = 0; q < n; q++) op(&g, &i);
        gs_cas("st_te_ops", &i);
        sg_sb_free(&i);
        sg_free(&t);
    }
}
