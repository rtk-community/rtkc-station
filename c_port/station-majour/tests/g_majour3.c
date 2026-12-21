/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle des mises à jour : m_firmware.rs (Identification::parse,
 * UpgradeReport et journal, identify/upgrade sur la liaison simulée, load_suf), dans l'ordre de
 * main.rs : parse, rapport, procedure, charger. Les rapports sont écrits par les fonctions C de
 * la Station (st_fw_report_json), dont la forme serde est prouvée par smj_fw_report. */
#include "g_majour.h"

#include "station/st_firmware.h"

static const char *const FRAG[] = {
    "$R: lif, Identification\r\n", "$r: LIF, Identification\n", "$R: lif\r\n", "  $R: lif, x", "$R: li",
    "f, Identification\r\n", "Product: mosaic-X5\r\n", "product name : PolaRx5 \r\n", "hwplatform: mosaic\r\n",
    "HWPlatform:  X\r\n", "Firmware version: 4.14.10.1\r\n", "firmwareversion:4.15\n", "Serial number: 3081234\r\n",
    "serial:\r\n", ": vide\r\n", "a:b:c\r\n", "Product: second\r\n", "\302\240Product\342\200\203: x\343\200\200\r\n",
    "\377\376", "\323\000\002\076\320\021\042\063", "USB1>", "COM2>\r\n", "IP10>", "3>", "abcdefg>", "abcdefgh>",
    "USB 1>", ">", "Ready for SUF download...>", "\r", "\n", "plain line\r\n", "\303\251: \303\274\r\n",
    "KEY: Value\r\n", "key: v2\r\n", "Firmware: \342\202\r\n", "\360\237\230", "Serial: a\rb\r\n", "$R: lif, I\r\nUSB1>",
};
/* Longueur de chaque fragment (l'un contient des NUL). */
static size_t frag_n(size_t k) { return k == 19 ? 8 : strlen(FRAG[k]); }

static void texte(sg_rng *g, sg_txt *t)
{
    uint64_t n = sg_below(g, 14);
    for (uint64_t k = 0; k < n; k++) {
        size_t j = (size_t)sg_below(g, SG_N(FRAG));
        sg_cat_n(t, FRAG[j], frag_n(j));
    }
}

static void parse(void)
{
    sg_rng g = {0xf1a50001};
    sb_t i = {0};
    for (int n = 0; n < 6000; n++) {
        sg_txt t = {0};
        texte(&g, &t);
        sb_x(&i, sg_str(&t), t.n);
        mg_cas("smj_fw_parse", &i);
        sg_free(&t);
    }
    sg_sb_free(&i);
}

static void ident_alea(sg_rng *g, st_fw_ident *id)
{
    sg_txt t = {0};
    sg_cat(&t, "$R: lif, Identification\r\n");
    texte(g, &t);
    sg_cat(&t, "\r\nUSB1>");
    sg_txt l = {0};
    sg_utf8_lossy((const unsigned char *)sg_str(&t), t.n, &l);
    if (!st_fw_ident_parse(sg_str(&l), l.n, id)) sg_panne("Identification::parse (ident_alea)");
    sg_free(&l);
    sg_free(&t);
}

static uint64_t decale(sg_rng *g)
{
    uint64_t a = sg_next(g);
    return a >> sg_below(g, 64);
}

static char *dup_(const char *s)
{
    char *r = strdup(s);
    if (!r) sg_panne("mémoire");
    return r;
}

static void rapport(void)
{
    sg_rng g = {0xf1a50002};
    sb_t i = {0};
    static const char *const FILE_[] = {"", "a.suf", "\303\251\"\\\n\001.suf", "\177\342\200\250"};
    static const char *const SHA[] = {"", "00ff", "x\"y"};
    static const char *const MSG[] = {"", "firmware 1 \342\206\222 2", "\000\t"};
    static const size_t MSGN[] = {0, 16, 2};
    static const char *const DEV[] = {"/dev/ttyACM0", "127.0.0.1:1", "\303\251\""};
    for (int n = 0; n < 1500; n++) {
        st_fw_report r = {0};
        r.file = dup_(SG_PICK(&g, FILE_));
        r.size = decale(&g);
        snprintf(r.sha256, sizeof r.sha256, "%s", SG_PICK(&g, SHA));
        if (!sg_chance(&g, 1, 4)) ident_alea(&g, &r.before);
        if (sg_chance(&g, 1, 2)) {
            r.has_ready = true;
            r.ready_ms = decale(&g);
        }
        r.bytes_sent = decale(&g);
        r.send_ms = decale(&g);
        if (sg_chance(&g, 1, 2)) {
            r.has_after = true;
            ident_alea(&g, &r.after);
        }
        if (sg_chance(&g, 1, 2)) {
            r.has_restart = true;
            r.restart_ms = decale(&g);
        }
        r.ok = sg_chance(&g, 1, 2);
        size_t m = (size_t)sg_below(&g, 3);
        r.message.p = malloc(MSGN[m] + 1);
        if (!r.message.p) sg_panne("mémoire");
        memcpy(r.message.p, MSG[m], MSGN[m]);
        r.message.p[MSGN[m]] = 0;
        r.message.n = MSGN[m];
        const char *device = sg_chance(&g, 1, 3) ? "" : SG_PICK(&g, DEV);
        ge_ds d = {0};
        st_fw_report_json(&d, &r);
        sb_x(&i, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        sb_xs(&i, device);
        mg_cas("smj_fw_report", &i);
        st_fw_report_free(&r);
    }
    sg_sb_free(&i);
}

static void charger(void)
{
    sg_rng g = {0xf1a50003};
    sb_t i = {0};
    static const char *const NOMS[] = {"x.suf", "X.SUF", "a.Suf", "x.bin", "suf", ".suf", "\303\251.suf", "a.suf.bak",
                                       "fw.sUf"};
    for (int n = 0; n < 1200; n++) {
        const char *nom = SG_PICK(&g, NOMS);
        uint64_t a = sg_below(&g, 3);
        uint64_t b = sg_below(&g, 3000);
        mg_oct c = mg_bytes(&g, (size_t)(a * b));
        sg_txt hx = {0};
        mg_hex(&hx, c.p, c.n);
        mg_oct_free(&c);
        sg_txt sc = {0}, p = {0};
        const char *h = sg_str(&hx);
        switch (sg_below(&g, 10)) {
        case 0:
            sg_catf(&sc, "d %s 755", nom);
            sg_cat(&p, nom);
            break;
        case 1:
            sg_catf(&sc, "f cible 644 %s\nl %s cible", h, nom);
            sg_cat(&p, nom);
            break;
        case 2:
            sg_catf(&sc, "l %s absent", nom);
            sg_cat(&p, nom);
            break;
        case 3:
            sg_catf(&sc, "p %s", nom);
            sg_cat(&p, nom);
            break;
        case 4:
            sg_catf(&sc, "f %s 644 %s", nom, h);
            sg_catf(&p, "%s/", nom);
            break;
        case 5:
            sg_catf(&sc, "d d 755\nf d/%s 644 %s", nom, h);
            sg_catf(&p, "d/%s/.", nom);
            break;
        case 6:
            sg_catf(&sc, "f %s 644 %s", nom, h);
            sg_catf(&p, "absent/%s", nom);
            break;
        case 7:
            sg_catf(&sc, "d %s 755\nf %s/y 644 %s", nom, nom, h);
            sg_catf(&p, "%s/..", nom);
            break;
        default:
            sg_catf(&sc, "f %s 644 %s", nom, h);
            sg_cat(&p, nom);
            break;
        }
        sb_x(&i, sg_str(&sc), sc.n);
        sb_x(&i, sg_str(&p), p.n);
        mg_cas("smj_fw_suf", &i);
        sg_free(&sc);
        sg_free(&p);
        sg_free(&hx);
    }
    static const char *const BORNES[3][2] = {
        {"s gros.suf 134217728", "gros.suf"}, {"s gros.suf 134217729", "gros.suf"}, {"s gros.SUF 1", "gros.SUF"}};
    for (int k = 0; k < 3; k++) {
        sb_xs(&i, BORNES[k][0]);
        sb_xs(&i, BORNES[k][1]);
        mg_cas("smj_fw_suf", &i);
    }
    sg_sb_free(&i);
}

static void reponses(sg_rng *g, const char *pw, sg_txt *t)
{
    uint64_t n = 1 + sg_below(g, 6);
    for (uint64_t k = 0; k < n; k++) {
        switch (sg_below(g, 16)) {
        case 0:
            sg_cat(t, "$R: login\r\n");
            break;
        case 1:
            sg_catf(t, "$R? login: Invalid user name or password %s!\r\nUSB1>", pw);
            break;
        case 2:
            sg_cat(t, "  $R?  lgi: refus\r\n");
            break;
        case 3:
            sg_cat(t, "$R: exeResetReceiver, Upgrade, none\r\nReady for SUF download...\r\n");
            break;
        case 4:
            sg_cat(t, "READY FOR SUF DOWNLOAD");
            break;
        case 5:
            sg_cat(t, "$R? exeResetReceiver: Not authorized! Please use the \"login\" command\r\n");
            break;
        case 6:
            sg_cat(t, "$R? exeResetReceiver: Invalid argument\r\n");
            break;
        case 7:
            sg_cat(t, "$R? EXERESETRECEIVER");
            break;
        case 8:
            sg_cat(t, "$R? exeResetReceiver: \377 Not Authorized\r\nsuite");
            break;
        case 9:
            sg_cat(t, "\r\n");
            break;
        default:
            texte(g, t);
            break;
        }
    }
}

static void procedure(void)
{
    sg_rng g = {0xf1a50004};
    sb_t i = {0};
    static const char *const LOGINS[3][2] = {{"base", "bon-mot"}, {"\303\251 u", "p@ss \303\251"}, {"a", "b"}};
    for (int k = 0; k < 5000; k++) {
        sg_txt flux = {0};
        uint64_t nr = sg_below(&g, 5);
        for (uint64_t r = 0; r < nr; r++) {
            reponses(&g, "bon-mot", &flux);
            if (sg_chance(&g, 1, 12)) {
                size_t l = 30000 + (size_t)sg_below(&g, 50000);
                mg_oct bruit = mg_bytes(&g, l);
                if (sg_chance(&g, 1, 2)) {
                    size_t at = (size_t)sg_below(&g, bruit.n - 30);
                    memcpy(bruit.p + at, "$R: lif, Identification", 23);
                }
                sg_cat_n(&flux, bruit.p, bruit.n);
                mg_oct_free(&bruit);
            }
        }
        size_t nch = 0, cap = 16;
        size_t *deb = malloc(cap * sizeof *deb), *lon = malloc(cap * sizeof *lon);
        if (!deb || !lon) sg_panne("mémoire");
        size_t at = 0;
        while (at < flux.n) {
            size_t l;
            switch (sg_below(&g, 4)) {
            case 0:
                l = 1 + (size_t)sg_below(&g, 8);
                break;
            case 1:
                l = 1 + (size_t)sg_below(&g, 200);
                break;
            case 2:
                l = 1 + (size_t)sg_below(&g, 10000);
                break;
            default:
                l = flux.n;
                break;
            }
            if (l > flux.n - at) l = flux.n - at;
            if (nch == cap) {
                cap *= 2;
                deb = realloc(deb, cap * sizeof *deb);
                lon = realloc(lon, cap * sizeof *lon);
                if (!deb || !lon) sg_panne("mémoire");
            }
            deb[nch] = at;
            lon[nch] = l;
            nch++;
            at += l;
        }
        bool has_fail = sg_chance(&g, 1, 8);
        uint64_t fail_at = has_fail ? 1 + sg_below(&g, 6) : 0;
        sb_u(&i, nch);
        for (size_t c = 0; c < nch; c++) sb_x(&i, flux.s + deb[c], lon[c]);
        sb_ou(&i, has_fail, fail_at);
        free(deb);
        free(lon);
        sg_free(&flux);
        if (k % 5 == 0) {
            static const uint64_t TO[] = {0, 5000};
            uint64_t to = SG_PICK(&g, TO);
            sb_u(&i, 0);
            sb_u(&i, to);
        } else {
            size_t l = (size_t)sg_below(&g, 40);
            mg_oct bytes = mg_bytes(&g, l);
            static const char *const NOMS[] = {"m.suf", "\303\251\".suf"};
            const char *name = SG_PICK(&g, NOMS);
            int up = sg_chance(&g, 1, 3) ? (int)sg_below(&g, 3) : -1;
            static const char *const EV[] = {"4.15.0", "4.14.10.1", "", "x"};
            static const char *const EP[] = {"mosaic-X5", " MOSAIC-x5 ", "PolaRx5", "", "x"};
            const char *ev = sg_chance(&g, 1, 3) ? nullptr : SG_PICK(&g, EV);
            const char *ep = sg_chance(&g, 1, 3) ? nullptr : SG_PICK(&g, EP);
            static const uint64_t ID[] = {0, 5000}, RD[] = {0, 30000};
            uint64_t idt = SG_PICK(&g, ID);
            uint64_t rdt = SG_PICK(&g, RD);
            uint64_t chunk = sg_below(&g, 12);
            sb_u(&i, 1);
            sb_u(&i, idt);
            sb_u(&i, rdt);
            sb_u(&i, chunk);
            sb_xs(&i, name);
            sb_x(&i, bytes.p, bytes.n);
            const char *v[2] = {ev, ep};
            for (int j = 0; j < 2; j++) {
                sb_b(&i, v[j] != nullptr);
                if (v[j]) sb_xs(&i, v[j]);
            }
            sb_b(&i, up >= 0);
            if (up >= 0) {
                sb_xs(&i, LOGINS[up][0]);
                sb_xs(&i, LOGINS[up][1]);
            }
            mg_oct_free(&bytes);
        }
        mg_cas("smj_fw_proc", &i);
    }
    sg_sb_free(&i);
}

void mg_firmware(void)
{
    parse();
    rapport();
    procedure();
    charger();
}
