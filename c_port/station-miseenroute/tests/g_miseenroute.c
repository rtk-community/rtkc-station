/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle de la mise en route (oracle-station-miseenroute), sans Rust
 * (sortie du Rust, étape 5 : c_port/station/gel-oracles/LISEZ-MOI.md). Refait, octet pour octet,
 * la colonne des entrées de l'oracle, dans le même ordre, avec les mêmes tirages (splitmix64 de
 * tok.rs). Les sorties sont calculées par les gestionnaires du programme d'essai, puis comparées
 * aux sommes figées des sorties du Rust (tools/gel_sommes.py).
 *
 *   GC_GEL_GENERER=<entrées> test_station_miseenroute /dev/null
 *   ST_GEL_SEULS=rxlogin,rtkbase,osupdate,setup : seulement ces parties (comme ST_ORACLE_SEULS) */
#define _POSIX_C_SOURCE 200809L
#include "st_test/sgel.h"

#include "station/st_rxlogin.h"

static sg_sortie O;

/* ---- rxlogin (m_rxlogin.rs) --------------------------------------------------------------- */
static const char *const MORCEAUX[] = {
    "login", "LOGIN", "Lgi", "lgi", "logout", ",", ", ", " ,", "base", "motdepasse-1", "Usine", "usine-2", " ", "\t",
    "\r", "\n", "\r\n", "\xc2\xa0", "\xe3\x80\x80", "\xc2\x85", "\x7f", "\x01", "\xc3\xa9", "\xce\xa3", "#", "$R:", "$R?",
    "$r:", "$R", ": ", "Invalid password", "setPVTMode, Static", "USB1> ", "x", "0123456789012345678901234567890123456789",
    "a,b",
};

static void texte(sg_rng *g, uint64_t max, sg_txt *t)
{
    uint64_t n = sg_below(g, max + 1);
    for (uint64_t k = 0; k < n; k++) sg_cat(t, SG_PICK(g, MORCEAUX));
}

static void champ(sg_rng *g, sg_txt *t)
{
    static const char *const A[] = {"base", "admin", "\xce\xa3\xce\xbf\xcf\x86\xce\xaf\xce\xb1", "motdepasse-1",
                                    "p@ss w0rd", "x"};
    switch (sg_below(g, 6)) {
    case 0:
        texte(g, 3, t);
        break;
    case 1: {
        uint64_t n = sg_below(g, 70) + 1;
        for (uint64_t k = 0; k < n; k++) sg_cat(t, "u");
        break;
    }
    default:
        sg_cat(t, SG_PICK(g, A));
    }
}

static void file_text(const char *u, const char *p, sg_txt *out)
{
    st_rxlogin l;
    ge_ds e = {0}, d = {0};
    if (!st_rxlogin_new(&l, u, strlen(u), p, strlen(p), &e)) sg_panne("RxLogin::new");
    st_rxlogin_file_text(&l, &d);
    sg_cat_n(out, d.s ? d.s : "", d.len);
    ge_ds_free(&d);
    ge_ds_free(&e);
    st_rxlogin_free(&l);
}

static void rxl_simples(void)
{
    sg_rng g = {0x78109a11ull};
    sb_t i = {0};
    sg_txt u = {0}, p = {0}, t = {0}, a = {0};
    for (int k = 0; k < 3000; k++) {
        sg_vide(&u);
        sg_vide(&p);
        champ(&g, &u);
        champ(&g, &p);
        sb_x(&i, u.s, u.n);
        sb_x(&i, p.s, p.n);
        st_rxlogin l;
        ge_ds e = {0};
        if (st_rxlogin_new(&l, sg_str(&u), u.n, sg_str(&p), p.n, &e)) {
            st_rxlogin_free(&l);
            sg_vide(&t);
            texte(&g, 8, &t);
            sg_cat_n(&t, p.s, p.n);
            texte(&g, 4, &t);
            sg_cat_n(&t, p.s, p.n);
            sb_x(&i, t.s, t.n);
        } else {
            sb_x(&i, "", 0);
        }
        ge_ds_free(&e);
        sg_cas(&O, "sm_rxl_new", &i);
    }
    for (int k = 0; k < 4000; k++) {
        sg_vide(&t);
        switch (k % 4) {
        case 0:
            texte(&g, 12, &t);
            break;
        case 1:
            champ(&g, &t);
            sg_cat(&t, "\n");
            champ(&g, &t);
            sg_cat(&t, "\n");
            break;
        case 2:
            texte(&g, 3, &t);
            sg_cat(&t, "login, ");
            champ(&g, &t);
            sg_cat(&t, ", ");
            champ(&g, &t);
            texte(&g, 3, &t);
            sg_cat(&t, "\n");
            texte(&g, 6, &t);
            break;
        default:
            champ(&g, &t);
            sg_cat(&t, "\r\n");
            texte(&g, 2, &t);
            champ(&g, &t);
            sg_cat(&t, "\n\n");
        }
        sb_x(&i, t.s, t.n);
        sg_cas(&O, "sm_rxl_parse", &i);
    }
    static const char *const U1[] = {"base", "\xce\xa3", "admin"};
    static const char *const P1[] = {"motdepasse-1", "pw", "\xce\xa3x", "a b"};
    for (int k = 0; k < 3000; k++) {
        const char *uu = SG_PICK(&g, U1);
        const char *pp = SG_PICK(&g, P1);
        sg_vide(&a);
        file_text(uu, pp, &a);
        sg_vide(&t);
        texte(&g, 14, &t);
        sb_x(&i, a.s, a.n);
        sb_x(&i, t.s, t.n);
        sg_cas(&O, "sm_rxl_reply", &i);
    }
    sg_free(&u);
    sg_free(&p);
    sg_free(&t);
    sg_free(&a);
    sg_sb_free(&i);
}

static void rxl_fichiers(void)
{
    sg_rng g = {0x7810f11eull};
    sb_t i = {0};
    sg_txt body = {0}, a = {0};
    static const uint64_t MODES[] = {0600, 0644, 0640, 0400, 0604, 0700};
    static const char *const U2[] = {"base", "\xce\xa3"};
    static const char *const P2[] = {"motdepasse-1", "a b"};
    for (int k = 0; k < 400; k++) {
        int kind = k % 4;
        uint64_t mode = SG_PICK(&g, MODES);
        sg_vide(&body);
        switch (sg_below(&g, 5)) {
        case 0:
            sg_cat_n(&body, "\xff\xfe" "a\n", 4);
            break;
        case 1:
            texte(&g, 8, &body);
            break;
        default:
            champ(&g, &body);
            sg_cat(&body, "\n");
            champ(&g, &body);
            sg_cat(&body, "\n");
        }
        sb_u(&i, (uint64_t)kind);
        sb_u(&i, mode);
        sb_x(&i, body.s, body.n);
        bool bloque = sg_chance(&g, 1, 5);
        sb_b(&i, bloque);
        const char *uu = SG_PICK(&g, U2);
        const char *pp = SG_PICK(&g, P2);
        sg_vide(&a);
        file_text(uu, pp, &a);
        sb_x(&i, a.s, a.n);
        sg_cas(&O, "sm_rxl_fichier", &i);
    }
    sg_free(&body);
    sg_free(&a);
    sg_sb_free(&i);
}

/* ---- rtkbase (m_rtkbase.rs) --------------------------------------------------------------- */
static const char *const IDS[] = {"usb_1", "usb_2", "main", "", "\xce\xa3", "x y", "Usb-3", "a.b"};

#define PK(...)                                                                                                        \
    do {                                                                                                               \
        static const char *const T_[] = {__VA_ARGS__};                                                                 \
        v = SG_PICK(g, T_);                                                                                            \
    } while (0)

static void val(sg_rng *g, const char *k, sg_txt *t)
{
    const char *v = "x";
    if (!strcmp(k, "com_port"))
        PK("ttyACM0", "/dev/ttyUSB0", "/dev/serial/by-id/usb-u-blox-if00", " ttyS1 ", "", "  ");
    else if (!strcmp(k, "com_port_settings"))
        PK("115200:8:n:1", "460800:8:n:1", " 921600 :8", "abc", "", "+9600", "4294967296:8");
    else if (!strcmp(k, "receiver"))
        PK("u-blox ZED-F9P", "Septentrio_Mosaic-X5", "unknown", "", " UM980 ", "Mosaic", "x20p \"q\"");
    else if (!strcmp(k, "receiver_format") || !strcmp(k, "format"))
        PK("rtcm3", "RTCM3.3", "ubx", " sbf ", "unicore", "", "binex", "UBX");
    else if (!strcmp(k, "receiver_firmware"))
        PK("4.15.1", "4.14.10.1", "4", "", " 5 . 0", "4.15", "x.y", "3.99");
    else if (!strcmp(k, "position"))
        PK("47.0 2.5 120.25", "47.123456789123 -1.5 inf", "0 0 10", "91 0 1", "45 181 1", "45 2", "45 2 3 4",
           "-0.0 -0.0 -0.0", "48.5\u30002.25 NaN", "a 45 2 3", "", "45.000000000499 2.0000000005 1.00005");
    else if (!strcmp(k, "antenna_info"))
        PK("ADVNULLANTENNA", " TRM59800.00 NONE ", "", "a\\b\"c");
    else if (!strcmp(k, "svr_port") || !strcmp(k, "local_ntripc_port") || !strcmp(k, "rtcm_svr_port"))
        PK("2101", "80", "", "65536", "+2102", " 2101", "0");
    else if (!strcmp(k, "svr_addr"))
        PK("caster.centipede.fr", " rtk2go.com ", "", "a\"b");
    else if (!strcmp(k, "mnt_name") || !strcmp(k, "local_ntripc_mnt_name"))
        PK("BASE1", "Your_mount_name", "", " M2 ", "LOCAL", "  ");
    else if (!strcmp(k, "svr_pwd") || !strcmp(k, "local_ntripc_pwd"))
        PK("secret", "", " pw ", "x");
    else if (!strcmp(k, "source"))
        PK("main", "usb_1", "usb_2", "", " main ", "inconnu", "\xce\xa3");
    else if (!strcmp(k, "receiver_options"))
        PK("", "-TADJ=1", "  ");
    else if (!strcmp(k, "rtcm_msg"))
        PK("1004,1005(10),1006,1230(10)", "1077,1087", "", " 1230", "11230");
    else if (!strcmp(k, "label"))
        PK("F9P toit", "", "  ", "Mosaic sud", "\xce\xa3 base", "u-blox");
    else if (!strcmp(k, "device"))
        PK("/dev/serial/by-id/usb-x-if00", "/dev/ttyACM1", "", " ");
    else if (!strcmp(k, "baudrate"))
        PK("115200", " 460800 ", "x", "");
    else if (!strcmp(k, "local_ntripc_user"))
        PK("user", "", " u ");
    switch (sg_below(g, 5)) {
    case 0:
        sg_catf(t, "'%s'", v);
        break;
    case 1:
        sg_catf(t, "\"%s\"", v);
        break;
    default:
        sg_cat(t, v);
    }
}

static void settings(sg_rng *g, sg_txt *t)
{
    sg_txt v = {0};
    if (sg_chance(g, 1, 6)) sg_cat(t, "# RTKBase\n; commentaire\nversion=2.6\n");
    if (!sg_chance(g, 1, 8)) {
        sg_cat(t, "[main]\n");
        static const char *const K[] = {"com_port", "com_port_settings", "receiver", "receiver_format",
                                        "receiver_firmware", "position", "antenna_info"};
        static const char *const EG[] = {"=", " = ", "  =\t"};
        for (size_t q = 0; q < SG_N(K); q++) {
            if (sg_chance(g, 4, 5)) {
                sg_vide(&v);
                val(g, K[q], &v);
                const char *e = SG_PICK(g, EG);
                sg_catf(t, "%s%s%s\n", K[q], e, sg_str(&v));
            }
        }
    }
    bool multi = sg_chance(g, 1, 2);
    if (multi) {
        uint64_t n = sg_below(g, 4);
        static const char *const F[] = {"label", "device", "baudrate", "format"};
        for (uint64_t r = 0; r < n; r++) {
            const char *id = SG_PICK(g, IDS);
            sg_catf(t, "[ receiver_stream_%s ]\n", id);
            for (size_t q = 0; q < SG_N(F); q++) {
                if (sg_chance(g, 3, 4)) {
                    sg_vide(&v);
                    val(g, F[q], &v);
                    sg_catf(t, "stream_%s_%s=%s\n", id, F[q], sg_str(&v));
                }
            }
        }
    }
    for (char l = 'A'; l <= 'F'; l++) {
        if (!sg_chance(g, 1, 2)) continue;
        char low = (char)(l - 'A' + 'a');
        bool petit = sg_chance(g, 1, 10);
        sg_catf(t, "[ntrip_%c]\n", petit ? low : l);
        static const char *const FMT[][2] = {
            {"svr_addr_%c", "svr_addr"}, {"svr_port_%c", "svr_port"}, {"mnt_name_%c", "mnt_name"},
            {"svr_pwd_%c", "svr_pwd"},   {"ntrip_%c_source", "source"}, {"ntrip_%c_receiver_options", "receiver_options"},
            {"rtcm_msg_%c", "rtcm_msg"},
        };
        for (size_t q = 0; q < SG_N(FMT); q++) {
            if (sg_chance(g, 5, 6)) {
                sg_vide(&v);
                val(g, FMT[q][1], &v);
                char key[64];
                snprintf(key, sizeof key, FMT[q][0], low);
                sg_catf(t, "%s=%s\n", key, sg_str(&v));
            }
        }
    }
    if (sg_chance(g, 1, 2)) {
        sg_cat(t, "[local_ntrip_caster]\n");
        static const char *const K[] = {"local_ntripc_port", "local_ntripc_mnt_name", "local_ntripc_user",
                                        "local_ntripc_pwd"};
        for (size_t q = 0; q < SG_N(K); q++) {
            sg_vide(&v);
            val(g, K[q], &v);
            sg_catf(t, "%s=%s\n", K[q], sg_str(&v));
        }
    }
    if (sg_chance(g, 1, 3)) {
        sg_vide(&v);
        val(g, "rtcm_svr_port", &v);
        sg_catf(t, "[rtcm_svr]\nrtcm_svr_port=%s\n", sg_str(&v));
    }
    if (sg_chance(g, 1, 10)) sg_cat(t, "[main]\ncom_port=/dev/ttyUSB9\n[\nligne sans \xc3\xa9gal\n[]\n=vide\n");
    sg_free(&v);
}

static const char *const SERVICES[] = {
    "ntrip_a", "NTRIP_B", "ntrip_c", "ntrip_f", "ntrip_g", "ntrip_", "ntrip_ab", "local_caster", "local_ntrip_caster",
    "rtcm_server", "rtcm_svr", "file", "File", "inconnu", "ntrip_\xc3\x89", " ", "",
};

/* Ensemble trié de chaînes (BTreeMap / BTreeSet de Rust : ordre des octets). */
typedef struct {
    const char *k[8], *v[8];
    size_t n;
} sg_carte;

static void carte_mettre(sg_carte *c, const char *k, const char *v)
{
    for (size_t q = 0; q < c->n; q++)
        if (!strcmp(c->k[q], k)) {
            c->v[q] = v;
            return;
        }
    size_t q = c->n;
    while (q > 0 && strcmp(c->k[q - 1], k) > 0) {
        c->k[q] = c->k[q - 1];
        c->v[q] = c->v[q - 1];
        q--;
    }
    c->k[q] = k;
    c->v[q] = v;
    c->n++;
}

static void rtkbase(void)
{
    sg_rng g = {0x47cba5e0ull};
    sb_t i = {0};
    sg_txt t = {0};
    for (int k = 0; k < 3000; k++) {
        uint64_t n = sg_below(&g, 5);
        const char *list[5];
        for (uint64_t q = 0; q < n; q++) list[q] = SG_PICK(&g, SERVICES);
        const char *sep = sg_chance(&g, 1, 2) ? "," : " , ";
        sg_vide(&t);
        for (uint64_t q = 0; q < n; q++) {
            if (q) sg_cat(&t, sep);
            sg_cat(&t, list[q]);
        }
        sb_x(&i, t.s ? t.s : "", t.n);
        sg_cas(&O, "sm_rtk_enabled", &i);
    }
    static const char *const DEVV[] = {"/dev/serial/by-id/usb-Y-if00", "/dev/ttyACM3", "/dev/serial/by-path/p"};
    static const char *const READY[] = {"main", "usb_1", "all", "\xce\xa3", "usb_2"};
    static const char *const CFG[] = {
        "setSBFOutput, Stream1, USB1\nlogin, base, motdepasse-1, Usine, usine-2\n",
        "# rien\n",
        "LGI, admin, pw\n",
        "login, , x\n",
    };
    for (int k = 0; k < 6000; k++) {
        sg_vide(&t);
        settings(&g, &t);
        sb_x(&i, t.s ? t.s : "", t.n);
        bool has_en = sg_chance(&g, 1, 2);
        sb_b(&i, has_en);
        if (has_en) {
            bool e[9];
            for (int q = 0; q < 6; q++) e[q] = sg_chance(&g, 2, 3);
            e[6] = sg_chance(&g, 1, 2);
            e[7] = sg_chance(&g, 1, 2);
            e[8] = sg_chance(&g, 1, 2);
            for (int q = 0; q < 9; q++) sb_b(&i, e[q]);
        }
        sg_carte devs = {0};
        uint64_t nd = sg_below(&g, 3);
        for (uint64_t q = 0; q < nd; q++) {
            const char *a = SG_PICK(&g, IDS);
            const char *b = SG_PICK(&g, DEVV);
            carte_mettre(&devs, a, b);
        }
        sb_u(&i, devs.n);
        for (size_t q = 0; q < devs.n; q++) {
            sb_xs(&i, devs.k[q]);
            sb_xs(&i, devs.v[q]);
        }
        sg_carte ready = {0};
        uint64_t nr = sg_below(&g, 3);
        for (uint64_t q = 0; q < nr; q++) carte_mettre(&ready, SG_PICK(&g, READY), "");
        sb_u(&i, ready.n);
        for (size_t q = 0; q < ready.n; q++) sb_xs(&i, ready.k[q]);
        sb_b(&i, sg_chance(&g, 1, 3));
        if (sg_chance(&g, 1, 2))
            sb_xs(&i, SG_PICK(&g, CFG));
        else
            sb_none(&i);
        sg_cas(&O, "sm_rtk_import", &i);
    }
    sg_free(&t);
    sg_sb_free(&i);
}

/* ---- osupdate (m_osupdate.rs) ------------------------------------------------------------- */
static void osupdate(void)
{
    sg_rng g = {0x050bda7eull};
    sb_t i = {0};
    sg_txt t = {0};
    static const char *const ETATS[] = {
        "running", "done", "failed", "idle", "", "running upgrade", "done refresh 1700000000 reboot=1",
        "failed upgrade 1700000000 upgrade", "running refresh 1699990000", "running upgrade -9223372036854775808",
        "done upgrade +17 reboot=0", "failed refresh x", "  running\tupgrade 1700000000  ",
        "done upgrade 1700000000 reboot=1 reboot=0",
    };
    static const char *const LIGNES[] = {
        "phase:update", "phase:upgrade", "phase:x", "dlstatus:1:12.5:Retrieving file 1 of 3", "dlstatus:2:100:",
        "pmstatus:dpkg:37.25:Unpacking libc6", "pmstatus:x:150:Configuring", "pmstatus:x:-3", "pmerror:pkg:20:dpkg error: boom",
        "pmerror:pkg:20", "dlstatus:a:NaN:m", "dlstatus:a:inf:m:avec:deux:points", "  dlstatus:a: 55 :  espaces  ",
        "inconnu:a:10:m", "dlstatus:a", "", "pmstatus:z:99.95:\xce\xa3 \xc3\xa9tape", "pmstatus:z:0.04:", "dlstatus:a:1e2:m",
    };
    static const char *const A[] = {"running", "done", "failed"};
    static const char *const B[] = {"upgrade", "refresh"};
    sg_txt st = {0};
    for (int k = 0; k < 4000; k++) {
        sg_vide(&st);
        if (sg_chance(&g, 1, 4)) {
            const char *a = SG_PICK(&g, A);
            const char *b = SG_PICK(&g, B);
            int64_t r = sg_range(&g, 1699000000, 1700100000);
            sg_catf(&st, "%s %s %lld", a, b, (long long)r);
        } else {
            sg_cat(&st, SG_PICK(&g, ETATS));
        }
        uint64_t n = sg_below(&g, 12);
        const char *prog[12];
        for (uint64_t q = 0; q < n; q++) prog[q] = SG_PICK(&g, LIGNES);
        const char *sep = sg_chance(&g, 1, 5) ? "\r\n" : "\n";
        sg_vide(&t);
        for (uint64_t q = 0; q < n; q++) {
            if (q) sg_cat(&t, sep);
            sg_cat(&t, prog[q]);
        }
        int64_t now = 1700000000 + sg_range(&g, -20000, 20000);
        sb_x(&i, st.s, st.n);
        sb_x(&i, t.s ? t.s : "", t.n);
        sb_i(&i, now);
        sg_cas(&O, "sm_os_parse", &i);
    }
    static const char *const SIM[] = {
        "Inst libc6 [2.36-9] (2.36-9+deb12u4 Debian:12.5/stable [arm64])", "Inst  nouveau (1.0 Debian)", "Inst x", "Inst ",
        "Conf libc6 (2.36-9+deb12u4 Debian:12.5/stable [arm64])", "Inst a [1] (", "Inst a [1] (  2.0  x)", "NOTE: simulation",
        "Inst \xce\xa3 (\xc3\xa9)", "Inst\tb (1)",
    };
    for (int k = 0; k < 2000; k++) {
        uint64_t n = sg_below(&g, 8);
        sg_vide(&t);
        for (uint64_t q = 0; q < n; q++) {
            if (q) sg_cat(&t, "\n");
            sg_cat(&t, SG_PICK(&g, SIM));
        }
        sb_x(&i, t.s ? t.s : "", t.n);
        sg_cas(&O, "sm_os_sim", &i);
    }
    static const char *const NOYAUX[] = {
        "6.1.0-21-arm64", "6.1.0-22-arm64", "6.6.20+rpt-rpi-v8", "6.6.31+rpt-rpi-v8", "6.6.31+rpt-rpi-2712", "",
        "6.1.0-21-amd64", "18446744073709551616.1-v8", "6.6-v8", "6.6.31", "x-v8", "6.10.0-1-arm64",
    };
    for (int k = 0; k < 2000; k++) {
        const char *r = SG_PICK(&g, NOYAUX);
        uint64_t n = sg_below(&g, 5);
        const char *inst[5];
        for (uint64_t q = 0; q < n; q++) inst[q] = SG_PICK(&g, NOYAUX);
        sb_xs(&i, r);
        sb_u(&i, n);
        for (uint64_t q = 0; q < n; q++) sb_xs(&i, inst[q]);
        sg_cas(&O, "sm_os_kernel", &i);
    }
    sg_free(&t);
    sg_free(&st);
    sg_sb_free(&i);
}

/* ---- setup (m_setup.rs) ------------------------------------------------------------------- */
static void setup(void)
{
    sg_rng g = {0x5e7a9001ull};
    sb_t i = {0};
    static const double S[] = {0.001, 0.02, 1.5, 300.0};
    for (int k = 0; k < 3000; k++) {
        uint64_t n = k % 50 == 0 ? 0 : sg_below(&g, 40) + 1;
        double base[3];
        switch (sg_below(&g, 5)) {
        case 0:
            base[0] = 4201000.123, base[1] = 177000.456, base[2] = 4779000.789;
            break;
        case 1:
            base[0] = -2700000.0, base[1] = -4300000.0, base[2] = 3850000.0;
            break;
        case 2:
            base[0] = 0.0, base[1] = 0.0, base[2] = 6356752.3;
            break;
        case 3:
            base[0] = 6378137.0, base[1] = 0.0, base[2] = 0.0;
            break;
        default:
            base[0] = sg_f64_any(&g);
            base[1] = sg_f64_any(&g);
            base[2] = sg_f64_any(&g);
        }
        double s = SG_PICK(&g, S);
        sb_u(&i, n);
        for (uint64_t q = 0; q < n; q++) {
            for (int c = 0; c < 3; c++) {
                double d = (double)sg_below(&g, 2001) - 1000.0;
                volatile double m = d * s;
                double p = base[c] + m / 1000.0;
                sb_f(&i, p);
            }
        }
        sg_cas(&O, "sm_mean_std", &i);
    }
    sg_sb_free(&i);
}

int gel_generer(FILE *f)
{
    O = (sg_sortie){.f = f};
    const char *seuls = getenv("ST_GEL_SEULS");
    if (sg_veut(seuls, "rxlogin")) {
        rxl_simples();
        rxl_fichiers();
    }
    if (sg_veut(seuls, "rtkbase")) rtkbase();
    if (sg_veut(seuls, "osupdate")) osupdate();
    if (sg_veut(seuls, "setup")) setup();
    fprintf(stderr, "générateur de la mise en route : %llu cas écrits\n", O.n);
    return O.erreur ? 1 : 0;
}
