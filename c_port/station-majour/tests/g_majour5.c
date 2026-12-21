/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle des mises à jour : m_unicore.rs (pkg_product, Version,
 * packet, Report, version/upgrade sur la liaison simulée, load_pkg), dans l'ordre de main.rs :
 * pures, rapport, procedure, charger. Les rapports sont écrits par st_fwu_report_json (forme
 * serde prouvée par smj_fwu_report). */
#include "g_majour.h"

#include "station/st_firmware_unicore.h"

static uint64_t decale(sg_rng *g)
{
    uint64_t a = sg_next(g);
    return a >> sg_below(g, 64);
}
static uint32_t decale32(sg_rng *g)
{
    uint32_t a = (uint32_t)sg_next(g);
    return a >> sg_below(g, 32);
}

/* `entete(g)`. */
static mg_oct entete(sg_rng *g)
{
    static const size_t L[] = {0, 4, 0xBF, 0xC0, 0xC0, 0xC0, 0x200};
    size_t l = SG_PICK(g, L);
    mg_oct v = {.p = calloc(l ? l : 1, 1), .n = l};
    if (!v.p) sg_panne("mémoire");
    if (l >= 4 && !sg_chance(g, 1, 8)) memcpy(v.p, "\245\244\243\242", 4);
    if (l >= 0xC0) {
        static const char *const N[] = {"UM980", "UM982", "", "UM 98", "um980x", "\303\251", "A", "UM980-",
                                        "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"};
        const char *nom = SG_PICK(g, N);
        size_t n = strlen(nom);
        if (n > 0xC0 - 0x9C) n = 0xC0 - 0x9C;
        memcpy(v.p + 0x9C, nom, n);
        if (sg_chance(g, 1, 6))
            for (size_t k = 0x9C + n; k < 0xC0; k++) v.p[k] = 'Z';
        if (sg_chance(g, 1, 10)) {
            size_t at = 0x9C + (size_t)sg_below(g, 36);
            v.p[at] = (uint8_t)sg_below(g, 256);
        }
    }
    return v;
}

static void pures(void)
{
    sg_rng g = {0x0c0e0001};
    sb_t i = {0};
    for (int n = 0; n < 3000; n++) {
        mg_oct b = entete(&g);
        sb_x(&i, b.p, b.n);
        mg_cas("smj_fwu_product", &i);
        mg_oct_free(&b);
    }
    static const char *const FR[] = {
        "#VERSIONA,COM1,0,97.0,FINE,2290,375490,0,0,18,813;\"UM980\",\"R4.10Build11833\",\"ff3b\",\"2023/01/19\"*a2d9\r\n",
        "#VERSIONA,COM1;\"UM982\",\"R4.10Build\"\r\n", "#VERSIONA;UM980,R4.10Build99999999999999999999\n",
        "#VERSIONA;\" UM980 \",\"\"\"Build7\"\"\"\n", "#VERSIONA;\"\",\"x\"\r\n", "#VERSIONA;onlymodel\r\n",
        "junk#VERSIONA;a;b,c\n", "#versiona;\"UM980\",\"x\"\n", "#VERSIONA\n", "\377\376", "\r\n",
        "$devicename,COM1*67\r\n", "#VERSIONA;\302\240m\302\240,Build+12\n", "#VERSIONA;m,Build0012x\n",
        "#VERSIONA;m,BuildBuild5\n", "#VERSIONA,a;\"UM980\" , \" R4.10Build20739 \" ,z\r\n", "#VERSIONA;m,f",
        "#VERSIONA;m,\342\200\203Build3\342\200\203\n",
    };
    for (int n = 0; n < 4000; n++) {
        sg_txt t = {0};
        uint64_t m = sg_below(&g, 5);
        for (uint64_t k = 0; k < m; k++) sg_cat(&t, SG_PICK(&g, FR));
        sb_x(&i, sg_str(&t), t.n);
        mg_cas("smj_fwu_version", &i);
        sg_free(&t);
    }
    for (int n = 0; n < 1500; n++) {
        uint64_t seq = sg_below(&g, 256);
        static const size_t L[] = {0, 1, 10, 1023, 1024, 1025, 1100};
        size_t l = SG_PICK(&g, L);
        if (sg_chance(&g, 1, 3)) l = (size_t)sg_below(&g, 1101);
        mg_oct d = mg_bytes(&g, l);
        sb_u(&i, seq);
        sb_x(&i, d.p, d.n);
        mg_cas("smj_fwu_packet", &i);
        mg_oct_free(&d);
    }
    sg_sb_free(&i);
}

static void fws(st_fw_s *s, const char *p, size_t n)
{
    s->p = malloc(n + 1);
    if (!s->p) sg_panne("mémoire");
    memcpy(s->p, p, n);
    s->p[n] = 0;
    s->n = n;
}

static bool opt_v(sg_rng *g, st_fwu_version *v)
{
    if (sg_chance(g, 1, 3)) return false;
    static const char *const M[] = {"UM980", "", "\303\251\"\000"};
    static const size_t MN[] = {5, 0, 4};
    static const char *const F[] = {"R4.10Build11833", "", "\342\200\250"};
    size_t m = (size_t)sg_below(g, 3);
    fws(&v->model, M[m], MN[m]);
    size_t f = (size_t)sg_below(g, 3);
    fws(&v->firmware, F[f], strlen(F[f]));
    return true;
}

static char *dup_(const char *s)
{
    char *r = strdup(s);
    if (!r) sg_panne("mémoire");
    return r;
}

static void rapport(void)
{
    sg_rng g = {0x0c0e0002};
    sb_t i = {0};
    static const char *const FILE_[] = {"", "a.pkg", "\303\251\"\\\n\001.pkg"};
    static const char *const SHA[] = {"", "00ff", "x\"y"};
    static const char *const PROD[] = {"UM980", "", "\177"};
    static const char *const MSG[] = {"", "firmware 1 \342\206\222 2", "\000\t"};
    static const size_t MSGN[] = {0, 16, 2};
    static const char *const DEV[] = {"/dev/ttyUSB0", "127.0.0.1:1", "\303\251\""};
    for (int n = 0; n < 1500; n++) {
        st_fwu_report r = {0};
        r.file = dup_(SG_PICK(&g, FILE_));
        r.size = decale(&g);
        snprintf(r.sha256, sizeof r.sha256, "%s", SG_PICK(&g, SHA));
        r.product = dup_(SG_PICK(&g, PROD));
        r.has_before = opt_v(&g, &r.before);
        if (sg_chance(&g, 1, 2)) {
            r.has_menu = true;
            r.menu_ms = decale(&g);
        }
        r.packets = decale32(&g);
        r.resent = decale32(&g);
        r.bytes_sent = decale(&g);
        r.send_ms = decale(&g);
        r.verified = sg_chance(&g, 1, 2);
        r.has_after = opt_v(&g, &r.after);
        r.ok = sg_chance(&g, 1, 2);
        size_t m = (size_t)sg_below(&g, 3);
        fws(&r.message, MSG[m], MSGN[m]);
        const char *device = SG_PICK(&g, DEV);
        ge_ds d = {0};
        st_fwu_report_json(&d, &r);
        sb_x(&i, d.s ? d.s : "", d.len);
        ge_ds_free(&d);
        sb_xs(&i, device);
        mg_cas("smj_fwu_report", &i);
        st_fwu_report_free(&r);
    }
    sg_sb_free(&i);
}

static void charger(void)
{
    sg_rng g = {0x0c0e0003};
    sb_t i = {0};
    static const char *const NOMS[] = {"x.pkg", "X.PKG", "UM980_R4.10Build20739.pkg", "x.suf", "pkg", ".pkg",
                                       "\303\251.pKg"};
    for (int n = 0; n < 1200; n++) {
        const char *nom = SG_PICK(&g, NOMS);
        mg_oct c = entete(&g);
        uint64_t a = sg_below(&g, 3);
        uint64_t b = sg_below(&g, 2000);
        mg_oct s = mg_bytes(&g, (size_t)(a * b));
        sg_txt hx = {0};
        mg_hex(&hx, c.p, c.n);
        mg_hex(&hx, s.p, s.n);
        mg_oct_free(&c);
        mg_oct_free(&s);
        const char *h = sg_str(&hx);
        sg_txt sc = {0}, p = {0};
        switch (sg_below(&g, 9)) {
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
            sg_catf(&sc, "f %s 644 %s", nom, h);
            sg_catf(&p, "%s/", nom);
            break;
        case 4:
            sg_catf(&sc, "d d 755\nf d/%s 644 %s", nom, h);
            sg_catf(&p, "d/%s/.", nom);
            break;
        case 5:
            sg_catf(&sc, "f %s 644 %s", nom, h);
            sg_catf(&p, "absent/%s", nom);
            break;
        case 6:
            sg_catf(&sc, "f %s 644 ", nom);
            sg_cat(&p, nom);
            break;
        default:
            sg_catf(&sc, "f %s 644 %s", nom, h);
            sg_cat(&p, nom);
            break;
        }
        sb_x(&i, sg_str(&sc), sc.n);
        sb_x(&i, sg_str(&p), p.n);
        mg_cas("smj_fwu_pkg", &i);
        sg_free(&sc);
        sg_free(&p);
        sg_free(&hx);
    }
    static const char *const B[2] = {"s gros.pkg 67108864", "s gros.pkg 67108865"};
    for (int k = 0; k < 2; k++) {
        sb_xs(&i, B[k]);
        sb_xs(&i, "gros.pkg");
        mg_cas("smj_fwu_pkg", &i);
    }
    sg_sb_free(&i);
}

static const char *const FRAG[] = {
    "#VERSIONA,COM1,0,97.0,FINE,2290,375490,0,0,18,813;\"UM980\",\"R4.10Build11833\",\"ff3b\"*a2d9\r\n",
    "#VERSIONA,COM1;\"UM980\",\"R4.10Build20739\",\"x\"\r\n", "#VERSIONA;\"UM982\",\"R4.10Build1\"\r\n",
    "#VERSIONA;\"um980\",\"R5\"\r\n", "\r\nbooting...\r\n", "\r\n1. write efuse from uart\r\n2. download to flash\r\n6. exit\r\n> ",
    "EFUSE FROM UART", "efuse from", " uart", "download to flash, waiting for file\r\n", "DOWNLOAD TO", "\025", "\006",
    "\030", "\025\025\025\025", "\006\006\006", "x", "backup succeed\r\n", "backup failed, image check error\r\n", "BACKUP FAIL",
    "check error", "resetting the cpu\r\n", "$devicename,COM1*67\r\n", "$DEVICENAME", "\377\376", "\r\n",
};

typedef struct {
    char **f;
    size_t n, cap;
} frags;
static void fr_ins(frags *v, size_t at, const char *s)
{
    if (v->n == v->cap) {
        v->cap = v->cap ? 2 * v->cap : 16;
        v->f = realloc(v->f, v->cap * sizeof *v->f);
        if (!v->f) sg_panne("mémoire");
    }
    memmove(v->f + at + 1, v->f + at, (v->n - at) * sizeof *v->f);
    v->f[at] = dup_(s);
    v->n++;
}
static void fr_push(frags *v, const char *s) { fr_ins(v, v->n, s); }

/* `script(g)` : morceaux (texte, sans NUL) ajoutés à l'entrée. */
static void script(sg_rng *g, sb_t *i)
{
    frags fr = {0};
    static const size_t VI[] = {0, 1, 1, 2, 3};
    if (sg_chance(g, 4, 5)) {
        fr_push(&fr, FRAG[SG_PICK(g, VI)]);
        fr_push(&fr, "\r\nbooting...\r\n1. write efuse from uart\r\n2. download to flash\r\n6. exit\r\n> ");
        fr_push(&fr, "download to flash, waiting for file\r\n");
        fr_push(&fr, "\025");
        uint64_t n = sg_below(g, 7);
        static const char *const A[] = {"\006", "\006", "\006", "\006", "\025", "\030", "z\006"};
        for (uint64_t k = 0; k < n; k++) fr_push(&fr, SG_PICK(g, A));
        static const char *const B[] = {"backup succeed\r\n", "backup succeed\r\n", "backup failed, image check error\r\n"};
        fr_push(&fr, SG_PICK(g, B));
        fr_push(&fr, "\r\n1. write efuse from uart\r\n");
        fr_push(&fr, "resetting the cpu\r\n");
        fr_push(&fr, "$devicename,COM1*67\r\n");
        fr_push(&fr, FRAG[SG_PICK(g, VI)]);
        uint64_t m = sg_below(g, 3);
        for (uint64_t k = 0; k < m; k++) {
            size_t at = (size_t)sg_below(g, fr.n);
            if (sg_chance(g, 1, 2)) {
                free(fr.f[at]);
                memmove(fr.f + at, fr.f + at + 1, (fr.n - at - 1) * sizeof *fr.f);
                fr.n--;
            } else
                fr_ins(&fr, at, SG_PICK(g, FRAG));
        }
    } else {
        uint64_t n = sg_below(g, 10);
        for (uint64_t k = 0; k < n; k++) fr_push(&fr, SG_PICK(g, FRAG));
    }
    sg_txt ch = {0}; /* morceaux, séparés par leur longueur */
    size_t nch = 0;
    size_t *lon = nullptr, cap = 0;
    size_t k = 0;
    while (k < fr.n) {
        sg_txt f = {0};
        sg_cat(&f, fr.f[k]);
        k++;
        while (k < fr.n && sg_chance(g, 1, 8)) {
            sg_cat(&f, fr.f[k]);
            k++;
        }
        size_t parts[2], np = 0;
        if (sg_chance(g, 1, 6) && f.n > 1) {
            size_t cut = 1 + (size_t)sg_below(g, f.n - 1);
            parts[np++] = cut;
            parts[np++] = f.n - cut;
        } else
            parts[np++] = f.n;
        for (size_t p = 0; p < np; p++) {
            if (nch == cap) {
                cap = cap ? 2 * cap : 16;
                lon = realloc(lon, cap * sizeof *lon);
                if (!lon) sg_panne("mémoire");
            }
            lon[nch++] = parts[p];
        }
        sg_cat_n(&ch, sg_str(&f), f.n);
        sg_free(&f);
    }
    sb_u(i, nch);
    size_t at = 0;
    for (size_t c = 0; c < nch; c++) {
        sb_x(i, sg_str(&ch) + at, lon[c]);
        at += lon[c];
    }
    free(lon);
    sg_free(&ch);
    for (size_t c = 0; c < fr.n; c++) free(fr.f[c]);
    free(fr.f);
}

static void procedure(void)
{
    sg_rng g = {0x0c0e0004};
    sb_t i = {0};
    for (int k = 0; k < 3000; k++) {
        script(&g, &i);
        bool has_fail = sg_chance(&g, 1, 10);
        uint64_t fail_at = has_fail ? 1 + sg_below(&g, 8) : 0;
        sb_ou(&i, has_fail, fail_at);
        if (k % 6 == 0) {
            static const uint64_t TO[] = {0, 3000};
            uint64_t to = SG_PICK(&g, TO);
            sb_u(&i, 0);
            sb_u(&i, to);
        } else {
            static const char *const PROD[] = {"UM980", "UM980", "UM982", "um980"};
            const char *prod = SG_PICK(&g, PROD);
            static const size_t L[] = {1, 500, 1024 - 0xC0, 1500, 2900};
            size_t l = SG_PICK(&g, L);
            mg_oct payload = mg_bytes(&g, l);
            bool has_eb = sg_chance(&g, 1, 2);
            static const uint64_t EB[] = {20739, 11833, 1};
            uint64_t eb = has_eb ? SG_PICK(&g, EB) : 0;
            static const uint64_t V[] = {0, 3000, 3000, 3000, 3000}, M[] = {0, 15000, 15000, 15000, 15000},
                                  A[] = {0, 30000, 30000}, W[] = {0, 90000, 90000};
            uint64_t v = SG_PICK(&g, V);
            uint64_t m = SG_PICK(&g, M);
            uint64_t a = SG_PICK(&g, A);
            uint64_t w = SG_PICK(&g, W);
            sb_u(&i, 1);
            sb_u(&i, v);
            sb_u(&i, m);
            sb_u(&i, a);
            sb_u(&i, w);
            sb_ou(&i, has_eb, eb);
            sb_xs(&i, prod);
            sb_x(&i, payload.p, payload.n);
            mg_oct_free(&payload);
        }
        mg_cas("smj_fwu_proc", &i);
    }
    sg_sb_free(&i);
}

void mg_unicore(void)
{
    pures();
    rapport();
    procedure();
    charger();
}
