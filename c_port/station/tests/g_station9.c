/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle du socle (suite, voir g_station.c) : m_records.rs.
 *
 * Les tirages après une résolution (`resolve`) dépendent de son succès, donc des fichiers : le
 * générateur bâtit la même arborescence que le banc (h_records.c), dans son propre dossier, et
 * décide par les fonctions C de records (resolve, delete), dont la parité vient de l'oracle.
 *
 * Fichiers gzip : flate2 (niveau 6) ne compresse pas comme la zlib du système. Les membres gzip
 * de contenus fixes (texte d'essai, « premier », « second », vide, octets hors UTF-8, 500 000 et
 * 500 001 fins de ligne, CRINEX d'essai, « x ») ont été produits une fois par le Rust et figés
 * dans gel-socle/gzip-flate2.bin (README de gel-oracles : commande, somme SHA-256). Les contenus
 * tirés au hasard (64 et 300 octets) sont incompressibles : flate2 les range en un bloc « stored »,
 * que le C refait ici (en-tête, bloc, CRC-32, longueur) ; l'égalité des entrées au bit près avec le
 * corpus figé le prouve pour chaque cas. Le CRINEX d'essai est recalculé par le C
 * (ge_crx_compress) à partir du fichier du moteur lu en place, puis comparé à l'artefact. */
#define _POSIX_C_SOURCE 200809L
#include "g_station.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "gnss_engine/ge_crinex.h"
#include "station/st_config.h"
#include "station/st_records.h"

/* ---- Artefacts gzip -------------------------------------------------------------------- */
enum { GZ_TEXTE, GZ_PREMIER, GZ_SECOND, GZ_VIDE, GZ_C328, GZ_NL500000, GZ_NL500001, GZ_CRX, GZ_X, GZ_N };
static const char *const GZ_NOMS[GZ_N] = {"texte", "premier", "second", "vide", "c328", "nl500000", "nl500001", "crx", "x"};
static sg_txt GZ[GZ_N];
static sg_txt CRX;

static void gz_lus(void)
{
    if (GZ[0].n) return;
    sg_txt t = {0};
    const char *dir = getenv("ST_GEL_SOCLE");
    char p[1024];
    snprintf(p, sizeof p, "%s/gzip-flate2.bin", dir && *dir ? dir : "station/tests/gel-socle");
    FILE *f = fopen(p, "rb");
    if (!f) sg_panne("gzip-flate2.bin illisible");
    char b[65536];
    size_t r;
    while ((r = fread(b, 1, sizeof b, f)) > 0) sg_cat_n(&t, b, r);
    fclose(f);
    size_t k = 0;
    for (int q = 0; q < GZ_N; q++) {
        size_t l = strlen(GZ_NOMS[q]);
        if (k + l + 1 > t.n || memcmp(t.s + k, GZ_NOMS[q], l) || t.s[k + l] != ' ') sg_panne("gzip-flate2.bin mal formé");
        char *e;
        unsigned long long n = strtoull(t.s + k + l + 1, &e, 10);
        if (*e != '\n' || (size_t)(e + 1 - t.s) + n + 1 > t.n) sg_panne("gzip-flate2.bin mal formé");
        k = (size_t)(e + 1 - t.s);
        sg_cat_n(&GZ[q], t.s + k, (size_t)n);
        k += (size_t)n + 1;
    }
    if (k != t.n) sg_panne("gzip-flate2.bin : reste inattendu");
    sg_free(&t);
    /* CRINEX d'essai (m_records.rs, crinex()) : en-tête et première époque du fichier du moteur. */
    sg_txt rnx = {0};
    gs_lire_racine("crates/gnss-engine/tests/data/tlsg-galileo-extrait.rnx", &rnx);
    sg_txt out = {0};
    sg_cat_n(&out, "", 0);
    int ep = 0;
    for (size_t a = 0; a < rnx.n;) {
        const char *nl = memchr(rnx.s + a, '\n', rnx.n - a);
        size_t e = nl ? (size_t)(nl - rnx.s) + 1 : rnx.n;
        if (rnx.s[a] == '>' && ++ep == 2) break;
        sg_cat_n(&out, rnx.s + a, e - a);
        a = e;
    }
    ge_string c = {0};
    ge_crx_error err = {0};
    if (ge_crx_compress(sg_str(&out), out.n, "oracle", 6, "21-Nov-26 00:00", 15, &c, &err) != 0) sg_panne("CRINEX d'essai");
    sg_cat_n(&CRX, c.s ? c.s : "", c.len);
    ge_string_free(&c);
    ge_crx_error_free(&err);
    sg_free(&out);
    sg_free(&rnx);
    /* L'artefact gzip du CRINEX doit être celui de ce texte. */
    unsigned char *d = malloc(CRX.n + 64);
    if (!d) sg_panne("mémoire");
    z_stream z = {0};
    if (inflateInit2(&z, 31) != Z_OK) sg_panne("zlib");
    z.next_in = (unsigned char *)GZ[GZ_CRX].s;
    z.avail_in = (uInt)GZ[GZ_CRX].n;
    z.next_out = d;
    z.avail_out = (uInt)(CRX.n + 64);
    int zr = inflate(&z, Z_FINISH);
    bool ok = zr == Z_STREAM_END && z.total_out == CRX.n && memcmp(d, CRX.s, CRX.n) == 0;
    inflateEnd(&z);
    free(d);
    if (!ok) sg_panne("gzip-flate2.bin : le membre « crx » n'est pas le CRINEX recalculé");
}
[[gnu::destructor]] static void gz_libres(void)
{
    for (int q = 0; q < GZ_N; q++) sg_free(&GZ[q]);
    sg_free(&CRX);
}

static void le32(sg_txt *t, uint32_t v)
{
    unsigned char b[4] = {(unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24)};
    sg_cat_n(t, b, 4);
}
/* Membre gzip à un bloc « stored » (en-tête de GzEncoder de flate2 : mtime 0, xfl 0, OS 255). */
static void gz_stored(sg_txt *t, const uint8_t *p, size_t n)
{
    static const unsigned char H[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff};
    if (n > 65535) sg_panne("bloc stored");
    sg_cat_n(t, H, 10);
    unsigned char b[5] = {1, (unsigned char)n, (unsigned char)(n >> 8), (unsigned char)~n, (unsigned char)(~n >> 8)};
    sg_cat_n(t, b, 5);
    sg_cat_n(t, p, n);
    le32(t, (uint32_t)crc32(0, p, (uInt)n));
    le32(t, (uint32_t)n);
}

static void gz_entete(sg_txt *t, int quoi, uint8_t flags, bool crc_faux)
{
    sg_txt h = {0};
    unsigned char h0[10] = {0x1f, 0x8b, 8, flags, 0, 0, 0, 0, 0, 3};
    sg_cat_n(&h, h0, 10);
    if (flags & 4) sg_cat_n(&h, "\x03\000abc", 5);
    if (flags & 8) sg_cat_n(&h, "nom.rnx", 8);
    if (flags & 16) sg_cat_n(&h, "commentaire", 12);
    if (flags & 2) {
        uint16_t v = (uint16_t)crc32(0, (const unsigned char *)h.s, (uInt)h.n) ^ (crc_faux ? 1 : 0);
        unsigned char b[2] = {(unsigned char)v, (unsigned char)(v >> 8)};
        sg_cat_n(&h, b, 2);
    }
    sg_cat_n(&h, GZ[quoi].s + 10, GZ[quoi].n - 10);
    sg_cat_n(t, h.s, h.n);
    sg_free(&h);
}

/* `banque` : contenu (octets) et nombre de fins de ligne. */
static uint64_t banque(sg_rng *g, sg_txt *b)
{
    static const char TEXTE[] = "     3.04           OBSERVATION DATA\nligne 2\r\nfin";
    switch (sg_below(g, 26)) {
    case 0:
        return 0;
    case 1:
    case 2:
        sg_cat(b, TEXTE);
        return 0;
    case 3:
        sg_cat(b, "\xc3\xa9t\xc3\xa9 non ASCII\n");
        return 0;
    case 4:
        sg_cat_n(b, "\xff\xfe\n", 3);
        return 0;
    case 5:
    case 6:
        sg_cat_n(b, GZ[GZ_TEXTE].s, GZ[GZ_TEXTE].n);
        return 0;
    case 7:
        sg_cat_n(b, GZ[GZ_PREMIER].s, GZ[GZ_PREMIER].n);
        sg_cat_n(b, GZ[GZ_SECOND].s, GZ[GZ_SECOND].n);
        if (sg_chance(g, 1, 3)) sg_cat_n(b, GZ[GZ_VIDE].s, GZ[GZ_VIDE].n);
        return 0;
    case 8: {
        sg_cat_n(b, GZ[GZ_TEXTE].s, GZ[GZ_TEXTE].n);
        static const struct {
            const char *p;
            size_t n;
        } S[4] = {{"x", 1}, {"\0\0\0\0", 4}, {"\x1f\x8b", 2}, {"\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03", 10}};
        size_t k = (size_t)sg_below(g, 4);
        sg_cat_n(b, S[k].p, S[k].n);
        return 0;
    }
    case 9: {
        size_t n = (size_t)sg_below(g, GZ[GZ_TEXTE].n);
        sg_cat_n(b, GZ[GZ_TEXTE].s, n);
        return 0;
    }
    case 10: {
        sg_cat_n(b, GZ[GZ_TEXTE].s, GZ[GZ_TEXTE].n);
        size_t n = b->n;
        size_t k = n - 1 - (size_t)sg_below(g, 8);
        unsigned s = (unsigned)sg_below(g, 8);
        b->s[k] = (char)((unsigned char)b->s[k] ^ (1u << s));
        return 0;
    }
    case 11: {
        static const uint8_t F[] = {2, 4, 8, 16, 30, 32, 64, 128, 0x1e};
        uint8_t flags = SG_PICK(g, F);
        bool faux = sg_chance(g, 1, 4);
        gz_entete(b, GZ_TEXTE, flags, faux);
        return 0;
    }
    case 12: {
        static const int Q[] = {GZ_NL500000, GZ_NL500001};
        int q = SG_PICK(g, Q);
        sg_cat_n(b, GZ[q].s, GZ[q].n);
        return 0;
    }
    case 13:
        sg_cat_n(b, CRX.s, CRX.n);
        return 0;
    case 15: {
        sg_cat_n(b, CRX.s, CRX.n);
        size_t n = b->n;
        size_t k = 200 + (size_t)sg_below(g, n - 200);
        static const char P[] = {'&', ' ', 'x', '\n'};
        b->s[k] = SG_PICK(g, P);
        return 0;
    }
    case 16:
        sg_cat_n(b, GZ[GZ_CRX].s, GZ[GZ_CRX].n);
        return 0;
    case 17:
        sg_cat(b, "3.0 CRINEX VERS / TYPE\nrien\n");
        return 0;
    case 18:
        sg_cat_n(b, GZ[GZ_C328].s, GZ[GZ_C328].n);
        return 0;
    case 19: {
        static const uint64_t N[] = {499999, 500000, 500001};
        return SG_PICK(g, N);
    }
    case 20:
    case 21: {
        uint8_t r[300];
        sg_bytes(g, r, 300);
        gz_stored(b, r, 300);
        size_t k = 10 + (size_t)sg_below(g, b->n - 10);
        b->s[k] = (char)(uint8_t)sg_below(g, 256);
        return 0;
    }
    case 22: {
        uint8_t r[64];
        sg_bytes(g, r, 64);
        gz_stored(b, r, 64);
        return 0;
    }
    case 23:
        if (sg_chance(g, 1, 40)) {
            static const size_t L[] = {65534, 65535, 65536};
            size_t l = SG_PICK(g, L);
            unsigned char h0[10] = {0x1f, 0x8b, 8, 8, 0, 0, 0, 0, 0, 3};
            sg_cat_n(b, h0, 10);
            char *nn = malloc(l);
            if (!nn) sg_panne("mémoire");
            memset(nn, 'n', l);
            sg_cat_n(b, nn, l);
            free(nn);
            sg_cat_n(b, "", 1);
            sg_cat_n(b, GZ[GZ_X].s + 10, GZ[GZ_X].n - 10);
            return 0;
        }
        break;
    case 24:
        sg_cat(b, "3.0");
        return 0;
    default:
        break;
    }
    size_t n = (size_t)sg_below(g, 40);
    uint8_t r[40];
    sg_bytes(g, r, n);
    sg_cat_n(b, r, n);
    return 0;
}

/* ---- Dossiers (mêmes gestes que h_records.c) ------------------------------------------- */
static void rm_rf(const char *p)
{
    struct stat st;
    if (lstat(p, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(p);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char q[4096];
                snprintf(q, sizeof q, "%s/%s", p, e->d_name);
                rm_rf(q);
            }
            closedir(d);
        }
        rmdir(p);
    } else {
        unlink(p);
    }
}
static void mkdirs(const char *p)
{
    char b[4096];
    snprintf(b, sizeof b, "%s", p);
    for (char *c = b + 1; *c; c++)
        if (*c == '/') {
            *c = 0;
            mkdir(b, 0777);
            *c = '/';
        }
    mkdir(b, 0777);
}
static void put(const char *p, const void *b, size_t n)
{
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0) return;
    const char *c = b;
    while (n) {
        ssize_t w = write(fd, c, n);
        if (w <= 0) break;
        c += w;
        n -= (size_t)w;
    }
    close(fd);
}

/* ---- m_records.rs ------------------------------------------------------------------------ */
static const char *const JOURS[6] = {"20261107", "20261108", "20261231", "2026110", "abcdefgh", "20261107x"};
static const char *const R_NOMS[12] = {
    "a.rnx", "b.crx.gz", "c.gz", ".cache", "x.tmp", "esp ace", "nom.gz", "sub", "lien", "fifo", "e-f_g.26O",
    "nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn",
};
static const char *const DOSSIERS[9] = {"archive", "archive",      "archive",   "rinex",           "absent",
                                        "lien-dossier", "@/archive", "@/archive", "archive/../rinex"};

static void r_config(sg_rng *g, sg_txt *t)
{
    int64_t np = sg_range(g, 1, 2);
    for (int64_t p = 0; p < np; p++) {
        sg_catf(t, "[[pipeline]]\nid = \"p%lld\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:1\"\n", (long long)p);
        int64_t no = sg_range(g, 1, 3);
        for (int64_t q = 0; q < no; q++) {
            switch (sg_below(g, 7)) {
            case 0:
                sg_cat(t, "[[pipeline.output]]\nkind = \"tcp_server\"\nlisten = \"127.0.0.1:2101\"\n");
                break;
            case 1:
            case 2:
                sg_catf(t, "[[pipeline.output]]\nkind = \"file\"\ndir = \"%s\"\n", SG_PICK(g, DOSSIERS));
                if (sg_chance(g, 1, 2)) sg_catf(t, "keep_days = %llu\n", (unsigned long long)sg_below(g, 40));
                break;
            default:
                sg_catf(t, "[[pipeline.output]]\nkind = \"rinex\"\ndir = \"%s\"\n", SG_PICK(g, DOSSIERS));
                if (sg_chance(g, 1, 2)) sg_cat(t, "period = \"daily\"\n");
                break;
            }
        }
    }
}

void gs_records(void)
{
    gz_lus();
    sg_rng g = {0x2EC0ull};
    mkdir("/tmp/essai-0", 0700);
    for (int k = 0; k < 3000; k++) {
        char base[256];
        snprintf(base, sizeof base, "/tmp/essai-0/station-gen-rec-%ld-%d", (long)getpid(), k);
        rm_rf(base);
        mkdirs(base);
        sb_t i = {0};
        sg_txt toml = {0};
        sg_cat_n(&toml, "", 0);
        r_config(&g, &toml);
        gs_xt(&i, &toml);
        int64_t n = sg_range(&g, 2, 20);
        gs_liste faits = {0};
        sb_i(&i, n);
        for (int64_t q = 0; q < n; q++) {
            static const char *const D[] = {"archive", "rinex", "archive", "archive", "autre"};
            const char *d = SG_PICK(&g, D);
            const char *j;
            if (sg_chance(&g, 4, 5))
                j = JOURS[sg_below(&g, 3)];
            else
                j = SG_PICK(&g, JOURS);
            const char *nom = SG_PICK(&g, R_NOMS);
            int kind = !strcmp(nom, "sub") ? 0 : !strcmp(nom, "lien") ? 2 : !strcmp(nom, "fifo") ? 3 : 1;
            char p[2048], f[4096];
            snprintf(p, sizeof p, "%s/%s/%s", base, d, j);
            mkdirs(p);
            snprintf(f, sizeof f, "%s/%s", p, nom);
            sg_catf(gs_lpush(&faits), "%s/%s", j, nom);
            sg_catf(gs_lpush(&faits), "%s/%s", j, nom);
            sg_cat(gs_lpush(&faits), j);
            sb_xs(&i, d);
            sb_xs(&i, j);
            sb_xs(&i, nom);
            sb_u(&i, (uint64_t)kind);
            if (kind == 0) {
                char q2[4200];
                snprintf(q2, sizeof q2, "%s/x", f);
                mkdirs(q2);
                snprintf(q2, sizeof q2, "%s/x/y", f);
                struct stat st;
                if (stat(f, &st) == 0 && S_ISDIR(st.st_mode)) put(q2, "abc", 3);
            } else if (kind == 1) {
                sg_txt b = {0};
                sg_cat_n(&b, "", 0);
                uint64_t nl = banque(&g, &b);
                int64_t s = 1700000000 + (int64_t)sg_below(&g, 100000000);
                int64_t ns = (int64_t)sg_below(&g, 1000000000);
                gs_xt(&i, &b);
                sb_u(&i, nl);
                sb_i(&i, s);
                sb_i(&i, ns);
                struct stat st;
                bool exists = stat(f, &st) == 0;
                bool isfile = lstat(f, &st) == 0 && S_ISREG(st.st_mode);
                if (!exists || isfile) {
                    if (nl) {
                        char *v = malloc(nl);
                        if (!v) sg_panne("mémoire");
                        memset(v, '\n', nl);
                        put(f, v, nl);
                        free(v);
                    } else {
                        put(f, b.s, b.n);
                    }
                    struct timespec ts[2] = {{.tv_sec = s, .tv_nsec = ns}, {.tv_sec = s, .tv_nsec = ns}};
                    (void)utimensat(AT_FDCWD, f, ts, 0);
                }
                sg_free(&b);
            } else if (kind == 2) {
                static const char *const T[] = {"a.rnx", "../20261108", "/etc/hostname", "sub"};
                const char *t = SG_PICK(&g, T);
                sb_xs(&i, t);
                if (symlink(t, f) != 0) {
                }
            } else {
                (void)mkfifo(f, 0600);
            }
        }
        if (sg_chance(&g, 1, 4)) {
            sb_u(&i, 1);
            char q2[512];
            snprintf(q2, sizeof q2, "%s/lien-dossier", base);
            if (symlink("archive", q2) != 0) {
            }
        } else {
            sb_u(&i, 0);
        }
        sg_txt tb = {0};
        sg_cat_n(&tb, "", 0);
        for (size_t c = 0; c < toml.n; c++)
            if (toml.s[c] == '@')
                sg_cat(&tb, base);
            else
                sg_cat_n(&tb, toml.s + c, 1);
        st_config cfg;
        if (!st_config_parse(sg_str(&tb), tb.n, &cfg)) sg_panne("records : configuration refusée");
        sg_free(&tb);
        int64_t nops = sg_range(&g, 1, 9);
        sb_i(&i, nops);
        for (int64_t q = 0; q < nops; q++) {
            uint64_t op = sg_below(&g, 4);
            sb_u(&i, op);
            if (op == 0) {
                uint64_t e, fi, d, no;
                if (sg_chance(&g, 1, 3)) {
                    e = 16384;
                    fi = 4096;
                    d = 366;
                    no = 64;
                } else {
                    e = sg_below(&g, 30);
                    fi = sg_below(&g, 12);
                    d = sg_below(&g, 5);
                    no = sg_below(&g, 4);
                }
                sb_u(&i, e);
                sb_u(&i, fi);
                sb_u(&i, d);
                sb_u(&i, no);
                continue;
            }
            static const char *const P[] = {"p0", "p0", "p0", "p0", "p1", "p9"};
            const char *p = SG_PICK(&g, P);
            uint64_t idx = sg_chance(&g, 4, 5) ? sg_below(&g, 2) : sg_below(&g, 4);
            const char *rel;
            sg_txt relb = {0};
            if (faits.n && sg_chance(&g, 3, 5)) {
                rel = sg_str(&faits.v[sg_below(&g, faits.n)]);
            } else if (sg_chance(&g, 1, 6)) {
                static const char *const R[] = {"",        "20261107/",          "20261107/a.rnx/x", "2026110/a.rnx",
                                                "20261107/.cache", "../x", "20261107/esp ace"};
                rel = SG_PICK(&g, R);
            } else if (sg_chance(&g, 1, 3)) {
                rel = SG_PICK(&g, JOURS);
            } else {
                const char *j = JOURS[sg_below(&g, 3)];
                const char *nm = SG_PICK(&g, R_NOMS);
                sg_catf(&relb, "%s/%s", j, nm);
                rel = sg_str(&relb);
            }
            sb_xs(&i, p);
            sb_u(&i, idx);
            sb_xs(&i, rel);
            st_record rr;
            ge_ds err = {0};
            st_rec_status s = st_records_resolve(&cfg, base, p, idx, rel, &rr, &err);
            ge_ds_free(&err);
            sg_free(&relb);
            if (s) continue;
            if (op == 2) {
                static const uint64_t RAW[] = {0, 3, 20, 47, 100, 4096, 1u << 20};
                static const uint64_t TXT[] = {0, 3, 20, 47, 100, 4096, 600000};
                uint64_t raw = SG_PICK(&g, RAW);
                uint64_t txt = SG_PICK(&g, TXT);
                sb_u(&i, raw);
                sb_u(&i, txt);
            } else if (op == 3) {
                uint64_t freed = 0;
                (void)st_records_delete(rr.parent, rr.name, &freed, &err);
                ge_ds_free(&err);
            }
            st_record_close(&rr);
        }
        gs_cas("st_records", &i);
        sg_sb_free(&i);
        st_config_free(&cfg);
        gs_lfree(&faits);
        sg_free(&toml);
        rm_rf(base);
    }
}
