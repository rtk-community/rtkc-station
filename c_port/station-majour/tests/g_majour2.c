/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle des mises à jour : m_manualupd.rs (tailles de lecture,
 * archives .tar.gz construites bloc par bloc puis abîmées, scènes de `state`, envois d'`install`).
 * Le deflate est celui de flate2/miniz_oxide (g_mz_deflate.c) ; le faux exécutable que l'oracle
 * compile pendant son passage est relu depuis gel-majour/faux-exe.bin (artefact figé, voir
 * station/gel-oracles/README.md). */
#include "g_majour.h"

#include "g_mz_deflate.h"

/* ---- Octets extensibles ------------------------------------------------------------------ */
typedef sg_txt mg_v; /* même tampon que le texte : octets quelconques */
static void v_put(mg_v *v, const void *p, size_t n) { sg_cat_n(v, p, n); }
static void v_byte(mg_v *v, uint8_t b) { sg_cat_n(v, &b, 1); }
static void v_rep(mg_v *v, uint8_t b, size_t n)
{
    for (size_t k = 0; k < n; k++) v_byte(v, b);
}
static uint8_t *v_p(mg_v *v) { return (uint8_t *)v->s; }
static void v_trunc(mg_v *v, size_t n)
{
    if (n < v->n) {
        v->n = n;
        v->s[n] = 0;
    }
}
static void v_alea(mg_v *v, sg_rng *g, uint64_t max)
{
    mg_oct o = mg_nb(g, max);
    v_put(v, o.p, o.n);
    mg_oct_free(&o);
}
static void v_bytes(mg_v *v, sg_rng *g, size_t n)
{
    mg_oct o = mg_bytes(g, n);
    v_put(v, o.p, o.n);
    mg_oct_free(&o);
}

/* ---- CRC-32 (flate2::Crc) ---------------------------------------------------------------- */
static uint32_t crc32_(const uint8_t *p, size_t n)
{
    static uint32_t T[256];
    static bool pret;
    if (!pret) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            T[i] = c;
        }
        pret = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = T[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* ---- tailles ------------------------------------------------------------------------------ */
static void tailles(void)
{
    sg_rng g = {0x7e111e55};
    sb_t i = {0};
    for (int c = 0; c < 3000; c++) {
        uint64_t n = sg_below(&g, 12);
        uint32_t s[12];
        for (uint64_t k = 0; k < n; k++) {
            switch (sg_below(&g, 5)) {
            case 0:
                s[k] = (uint32_t)sg_below(&g, 40);
                break;
            case 1:
                s[k] = 1 + (uint32_t)sg_below(&g, 9000);
                break;
            case 2:
                s[k] = 1u << sg_below(&g, 20);
                break;
            case 3:
                s[k] = 512;
                break;
            default:
                s[k] = 32768 + (uint32_t)sg_below(&g, 70000);
                break;
            }
        }
        uint64_t mode = sg_below(&g, 3);
        uint64_t cap0 = mode == 1 ? sg_below(&g, 140000) : 0;
        sb_u(&i, mode);
        sb_u(&i, cap0);
        sb_u(&i, n);
        for (uint64_t k = 0; k < n; k++) sb_u(&i, s[k]);
        mg_cas("smj_mu_rte", &i);
    }
    sg_sb_free(&i);
}

/* ---- archives ----------------------------------------------------------------------------- */
/* `octal(v, w)`. */
static void octal(uint8_t *out, uint64_t v, size_t w)
{
    char b[64];
    int n = snprintf(b, sizeof b, "%0*llo", (int)(w - 1), (unsigned long long)v);
    size_t l = (size_t)n;
    const char *p = b;
    if (l > w - 1) p = b + (l - (w - 1));
    memcpy(out, p, w - 1);
    out[w - 1] = 0;
}

typedef struct {
    uint64_t o, l;
} bloc;
typedef struct {
    mg_v name;
    uint8_t typ;
    mg_v data;
    uint8_t magic;
    mg_v prefix;
    bool has_size;
    uint8_t size_field[12];
    bool bad_cksum;
    bool has_sparse;
    bloc *blocs;
    size_t nb;
    uint64_t reel;
} ent;
static void ent_free(ent *e)
{
    sg_free(&e->name);
    sg_free(&e->data);
    sg_free(&e->prefix);
    free(e->blocs);
    *e = (ent){0};
}

static void header(const ent *e, uint64_t size, uint8_t h[512])
{
    memset(h, 0, 512);
    size_t n = e->name.n < 100 ? e->name.n : 100;
    if (n) memcpy(h, e->name.s, n);
    octal(h + 100, 0755, 8);
    octal(h + 108, 0, 8);
    octal(h + 116, 0, 8);
    if (e->has_size)
        memcpy(h + 124, e->size_field, 12);
    else
        octal(h + 124, size, 12);
    octal(h + 136, 1700000000, 12);
    h[156] = e->typ;
    if (e->magic == 1) {
        memcpy(h + 257, "ustar\0", 6);
        memcpy(h + 263, "00", 2);
        size_t p = e->prefix.n < 155 ? e->prefix.n : 155;
        if (p) memcpy(h + 345, e->prefix.s, p);
    } else if (e->magic == 2) {
        memcpy(h + 257, "ustar ", 6);
        memcpy(h + 263, " \0", 2);
        memcpy(h + 265, "root", 4);
        memcpy(h + 297, "wheel", 5);
    }
    if (e->has_sparse) {
        for (size_t k = 0; k < e->nb && k < 4; k++) {
            octal(h + 386 + 24 * k, e->blocs[k].o, 12);
            octal(h + 398 + 24 * k, e->blocs[k].l, 12);
        }
        h[482] = e->nb > 4;
        octal(h + 483, e->reel, 12);
    }
    uint32_t sum = 0;
    for (size_t i = 0; i < 512; i++) sum += (i >= 148 && i < 156) ? 32u : h[i];
    uint32_t ck = e->bad_cksum ? sum + 1 : sum;
    octal(h + 148, ck, 8);
}

static void tar(const ent *ents, size_t ne, size_t fin, mg_v *t)
{
    for (size_t k = 0; k < ne; k++) {
        const ent *e = &ents[k];
        uint8_t h[512];
        header(e, e->data.n, h);
        v_put(t, h, 512);
        if (e->has_sparse && e->nb > 4) {
            size_t reste = e->nb - 4;
            size_t nch = (reste + 20) / 21;
            for (size_t c = 0; c < nch; c++) {
                uint8_t x[512] = {0};
                for (size_t j = 0; j < 21 && 4 + 21 * c + j < e->nb; j++) {
                    const bloc *b = &e->blocs[4 + 21 * c + j];
                    octal(x + 24 * j, b->o, 12);
                    octal(x + 24 * j + 12, b->l, 12);
                }
                x[504] = c + 1 < nch;
                v_put(t, x, 512);
            }
        }
        v_put(t, e->data.s ? e->data.s : "", e->data.n);
        size_t pad = (512 - e->data.n % 512) % 512;
        v_rep(t, 0, pad);
    }
    v_rep(t, 0, fin);
}

/* En-tête gzip de `gzip(data, level, g)` (tirages de l'en-tête) ; *fl : drapeaux. */
static void gzip_entete(sg_rng *g, mg_v *h, uint8_t *fl_out)
{
    static const uint8_t H0[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
    size_t d0 = h->n; /* début du membre (h peut déjà contenir un membre) */
    v_put(h, H0, 10);
    uint8_t fl = 0;
    mg_v queue = {0};
    if (sg_chance(g, 1, 6)) {
        fl |= 4;
        size_t n;
        if (sg_chance(g, 1, 8))
            n = 40000 + (size_t)sg_below(g, 30000);
        else
            n = (size_t)sg_below(g, 30);
        uint16_t n16 = (uint16_t)n;
        v_byte(&queue, (uint8_t)n16);
        v_byte(&queue, (uint8_t)(n16 >> 8));
        v_bytes(&queue, g, n);
    }
    if (sg_chance(g, 1, 4)) {
        fl |= 8;
        size_t n;
        if (sg_chance(g, 1, 20))
            n = 65535 + (size_t)sg_below(g, 2);
        else
            n = (size_t)sg_below(g, 20);
        v_rep(&queue, 'n', n);
        v_byte(&queue, 0);
    }
    if (sg_chance(g, 1, 6)) {
        fl |= 16;
        v_put(&queue, "commentaire", 11);
        v_byte(&queue, 0);
    }
    bool hcrc = sg_chance(g, 1, 6);
    if (hcrc) fl |= 2;
    v_p(h)[d0 + 3] = fl;
    v_put(h, queue.s ? queue.s : "", queue.n);
    sg_free(&queue);
    if (hcrc) {
        uint16_t c = (uint16_t)crc32_(v_p(h) + d0, h->n - d0);
        if (sg_chance(g, 1, 5)) c ^= 1;
        v_byte(h, (uint8_t)c);
        v_byte(h, (uint8_t)(c >> 8));
    }
    *fl_out = fl;
}
/* Corps gzip : deflate, CRC et taille. */
static void gzip_corps(const uint8_t *data, size_t n, unsigned level, mg_v *z)
{
    size_t m;
    uint8_t *d = g_mz_deflate(data, n, level, &m);
    v_put(z, d, m);
    free(d);
    uint32_t c = crc32_(data, n);
    uint32_t l = (uint32_t)n;
    uint8_t q[8] = {(uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16), (uint8_t)(c >> 24),
                    (uint8_t)l, (uint8_t)(l >> 8), (uint8_t)(l >> 16), (uint8_t)(l >> 24)};
    v_put(z, q, 8);
}
static void gzip(const mg_v *data, unsigned level, sg_rng *g, mg_v *z)
{
    uint8_t fl;
    gzip_entete(g, z, &fl);
    gzip_corps(v_p((mg_v *)data), data->n, level, z);
}

static void contenu(sg_rng *g, bool elf, mg_v *v)
{
    size_t n;
    uint64_t c = sg_below(g, 10);
    if (c <= 5)
        n = (size_t)sg_below(g, 1500);
    else if (c <= 7)
        n = (size_t)sg_below(g, 9000);
    else if (c == 8)
        n = 30000 + (size_t)sg_below(g, 120000);
    else
        n = 0;
    if (elf) v_put(v, "\177ELF\002\001\001", 7);
    if (sg_chance(g, 1, 3)) {
        v_bytes(v, g, n);
    } else {
        mg_oct motif = mg_bytes(g, 1 + (size_t)sg_below(g, 64));
        while (v->n < n) {
            v_put(v, motif.p, motif.n);
            if (sg_chance(g, 1, 50)) v_alea(v, g, 30);
        }
        mg_oct_free(&motif);
        size_t t = n > (size_t)(elf ? 7 : 0) ? n : (size_t)(elf ? 7 : 0);
        v_trunc(v, t);
    }
}

static const char *const NOMS[] = {
    "rtkc-station", "rtkc-station-master", "a/rtkc-station", "./rtkc-station",
    "rtkc-station/", "rtkc-station/.", "rtkc-station/..", "x/../rtkc-station",
    "/rtkc-station", "station-aarch64/rtkc-station-master", "rtkc-station.sig", "README",
    "rtkc-statio", "a//rtkc-station//", "", ".", "..", "rtkc-station\\x",
};

static ent ent_(sg_rng *g)
{
    ent e = {0};
    if (sg_chance(g, 1, 12)) {
        size_t r = 12 + (size_t)sg_below(g, 4);
        for (size_t k = 0; k < r; k++) sg_cat(&e.name, "tres-long/");
        static const char *const F[] = {"rtkc-station", "autre"};
        sg_cat(&e.name, SG_PICK(g, F));
    } else
        sg_cat(&e.name, SG_PICK(g, NOMS));
    static const uint8_t T[] = {'0', '0', '0', '0', 0, '2', '5', '1', '7', 'g', 'S', '3'};
    e.typ = SG_PICK(g, T);
    e.magic = (uint8_t)sg_below(g, 3);
    if (e.typ == '0' || e.typ == 0 || e.typ == '7' || e.typ == 'g') {
        bool elf = sg_chance(g, 4, 5);
        contenu(g, elf, &e.data);
    }
    if (e.magic == 1 && sg_chance(g, 1, 4)) {
        static const char *const P[] = {"pre", "a/b", "", "rtkc-station"};
        sg_cat(&e.prefix, SG_PICK(g, P));
        if (sg_chance(g, 1, 3)) {
            static const char *const N[] = {"rtkc-station", "x\\rtkc-station"};
            sg_vide(&e.name);
            sg_cat(&e.name, SG_PICK(g, N));
        }
    }
    if (e.typ == 'S') {
        e.magic = sg_chance(g, 5, 6) ? 2 : 1;
        size_t nb = (size_t)sg_below(g, 30);
        e.blocs = calloc(nb ? nb : 1, sizeof *e.blocs);
        if (!e.blocs) sg_panne("mémoire");
        uint64_t off = 0;
        mg_v data = {0};
        static const uint64_t L[] = {0, 512, 1024, 100};
        for (size_t k = 0; k < nb; k++) {
            off += sg_below(g, 3) * 512;
            uint64_t l = SG_PICK(g, L);
            uint64_t o = sg_chance(g, 1, 30) ? (off > 600 ? off - 600 : 0) : off;
            e.blocs[k] = (bloc){o, l};
            off += l;
            v_rep(&data, 'z', (size_t)l);
        }
        e.nb = nb;
        e.reel = sg_chance(g, 1, 6) ? off + 1 : off;
        e.has_sparse = true;
        sg_free(&e.data);
        e.data = data;
        if (sg_chance(g, 1, 6)) v_trunc(&e.data, e.data.n > 512 ? e.data.n - 512 : 0);
    }
    if (sg_chance(g, 1, 25)) e.bad_cksum = true;
    if (sg_chance(g, 1, 25)) {
        static const uint8_t S[6][12] = {
            {'0', '0', '0', '0', '0', '0', '0', '0', '0', '1', 0, 0},
            {' ', '7', '7', ' ', 0, 0, 0, 0, 0, 0, 0, 0},
            {'+', '1', '2', 0, 0, 0, 0, 0, 0, 0, 0, 0},
            {'9', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
            {0xff, 0xfe, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0},
            {0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x40},
        };
        e.has_size = true;
        memcpy(e.size_field, S[sg_below(g, 6)], 12);
    }
    return e;
}

static void rec(mg_v *d, const char *k, const char *v, bool faux)
{
    mg_v corps = {0};
    sg_cat(&corps, " ");
    sg_cat(&corps, k);
    sg_cat(&corps, "=");
    sg_cat(&corps, v);
    sg_cat(&corps, "\n");
    size_t n = corps.n + 1;
    for (;;) {
        char b[32];
        size_t t = corps.n + (size_t)snprintf(b, sizeof b, "%zu", n);
        if (t == n) break;
        n = t;
    }
    if (faux) n++;
    sg_catf(d, "%zu", n);
    v_put(d, corps.s, corps.n);
    sg_free(&corps);
}

static ent extension(sg_rng *g, const char *cible)
{
    ent e = {0};
    switch (sg_below(g, 3)) {
    case 0:
        sg_cat(&e.data, cible);
        if (sg_chance(g, 3, 4)) v_byte(&e.data, 0);
        sg_cat(&e.name, "././@LongLink");
        e.typ = 'L';
        e.magic = 2;
        return e;
    case 1:
        sg_cat(&e.name, "././@LongLink");
        e.typ = 'K';
        v_put(&e.data, "cible\0", 6);
        e.magic = 2;
        return e;
    default: {
        uint64_t n = sg_below(g, 4);
        for (uint64_t k = 0; k < n; k++) {
            switch (sg_below(g, 7)) {
            case 0:
                rec(&e.data, "path", cible, false);
                break;
            case 1: {
                static const char *const V[] = {"0", "10", "+3", "x", "99999999999999999999"};
                rec(&e.data, "size", SG_PICK(g, V), false);
                break;
            }
            case 2:
                rec(&e.data, "path", cible, true);
                break;
            case 3:
                rec(&e.data, "uid", "1000", false);
                break;
            case 4:
                sg_cat(&e.data, "\n");
                break;
            case 5:
                rec(&e.data, "comment", "\377", false);
                break;
            default: {
                bool f = sg_chance(g, 1, 2);
                rec(&e.data, "size", "512", f);
                break;
            }
            }
        }
        sg_cat(&e.name, "PaxHeaders/x");
        e.typ = 'x';
        static const uint8_t M[] = {1, 2, 0};
        e.magic = SG_PICK(g, M);
        return e;
    }
    }
}

static void archive(sg_rng *g, mg_v *z)
{
    ent ents[16];
    size_t ne = 0;
    uint64_t n = 1 + sg_below(g, 5);
    for (uint64_t k = 0; k < n; k++) {
        if (sg_chance(g, 1, 5)) {
            const char *nm = SG_PICK(g, NOMS);
            ents[ne++] = extension(g, nm);
            if (sg_chance(g, 1, 6)) ents[ne++] = extension(g, "autre");
        }
        ents[ne++] = ent_(g);
    }
    static const size_t FIN[] = {1024, 1024, 512, 0, 10240 - 512, 3};
    size_t fin = SG_PICK(g, FIN);
    mg_v t = {0};
    tar(ents, ne, fin, &t);
    for (size_t k = 0; k < ne; k++) ent_free(&ents[k]);
    switch (sg_below(g, 8)) {
    case 0: {
        uint64_t r = 1 + sg_below(g, 3);
        for (uint64_t k = 0; k < r; k++)
            if (t.n) {
                size_t at = (size_t)sg_below(g, t.n);
                v_p(&t)[at] ^= (uint8_t)(1u << sg_below(g, 8));
            }
        break;
    }
    case 1:
        v_trunc(&t, (size_t)sg_below(g, t.n + 1));
        break;
    case 2:
        v_alea(&t, g, 700);
        break;
    default:
        break;
    }
    static const unsigned LV[] = {0, 1, 6, 9, 9};
    unsigned level = SG_PICK(g, LV);
    gzip(&t, level, g, z);
    sg_free(&t);
    if (sg_chance(g, 1, 8)) {
        ent e = ent_(g);
        mg_v t2 = {0};
        tar(&e, 1, 1024, &t2);
        ent_free(&e);
        gzip(&t2, 6, g, z);
        sg_free(&t2);
    }
    switch (sg_below(g, 10)) {
    case 0: {
        size_t at = 2 + (size_t)sg_below(g, z->n - 2);
        v_p(z)[at] ^= (uint8_t)(1u << sg_below(g, 8));
        break;
    }
    case 1:
        v_trunc(z, 2 + (size_t)sg_below(g, z->n - 1));
        break;
    case 2: {
        size_t nn = z->n;
        uint64_t lim = 12 < (uint64_t)(nn - 2) ? 12 : (uint64_t)(nn - 2);
        size_t at = nn - 1 - (size_t)sg_below(g, lim);
        v_p(z)[at] ^= (uint8_t)(1u << sg_below(g, 8));
        break;
    }
    case 3:
        v_alea(z, g, 40);
        break;
    case 4: {
        static const uint8_t B[] = {7, 9, 0};
        v_p(z)[2] = SG_PICK(g, B);
        break;
    }
    case 5: {
        static const uint8_t B[] = {0x20, 0x40, 0x80};
        v_p(z)[3] |= SG_PICK(g, B);
        break;
    }
    default:
        break;
    }
}

static void extraire(void)
{
    sg_rng g = {0xe7a2c7e5};
    sb_t i = {0};
    for (int k = 0; k < 9000; k++) {
        bool master = sg_chance(&g, 1, 4);
        mg_v up = {0};
        switch (sg_below(&g, 20)) {
        case 0:
            contenu(&g, true, &up);
            break;
        case 1:
            v_alea(&up, &g, 30);
            break;
        case 2:
            v_put(&up, "\x1f\x8b", 2);
            v_alea(&up, &g, 30);
            break;
        default:
            archive(&g, &up);
            break;
        }
        sb_b(&i, master);
        sb_u(&i, 0);
        sb_x(&i, up.s ? up.s : "", up.n);
        mg_cas("smj_mu_extract", &i);
        sg_free(&up);
    }
    const uint64_t GROS[2] = {(128ull << 20) + 1, 128ull << 20};
    for (int k = 0; k < 2; k++) {
        sb_b(&i, false);
        sb_u(&i, 1);
        sb_u(&i, GROS[k]);
        mg_cas("smj_mu_extract", &i);
    }
    const uint64_t BOMBES[3] = {(257ull << 20) + 1, (257ull << 20) + 2, 2ull << 20};
    for (int k = 0; k < 3; k++) {
        uint64_t n = BOMBES[k];
        ent e = {0};
        sg_cat(&e.name, "rtkc-station");
        e.typ = '0';
        e.magic = 2;
        mg_v t = {0};
        tar(&e, 1, 0, &t);
        ent_free(&e);
        size_t l0 = t.n;
        v_rep(&t, 0, (size_t)n - l0);
        sg_rng g2 = {n};
        /* `while gz.is_empty() || gz[3] != 0 { gz = gzip(&t, 9, &mut g2) }` : seul l'en-tête
         * tiré change d'un tour à l'autre ; le deflate (identique) n'est fait qu'au dernier. */
        mg_v h = {0};
        uint8_t fl;
        do {
            sg_vide(&h);
            gzip_entete(&g2, &h, &fl);
        } while (fl != 0);
        gzip_corps(v_p(&t), t.n, 9, &h);
        sg_free(&t);
        sb_b(&i, false);
        sb_u(&i, 0);
        sb_x(&i, h.s, h.n);
        mg_cas("smj_mu_extract", &i);
        sg_free(&h);
    }
    sg_sb_free(&i);
}

/* ---- state -------------------------------------------------------------------------------- */
static void scene_etat(sg_rng *g, sg_txt *s)
{
    sg_cat(s, "d outside 755");
    switch (sg_below(g, 10)) {
    case 0:
        return;
    case 1:
        sg_cat(s, "\nd base 755\nf base/bin 644 00");
        return;
    case 2:
        sg_cat(s, "\nd base 755\nl base/bin ../outside\nd outside/history 755");
        return;
    default:
        sg_cat(s, "\nd base 755\nd base/bin 755");
        break;
    }
    if (sg_chance(g, 1, 2)) {
        static const char *const C[] = {"2.0.0-abcd1234", "system-1", "../x", "\303\251"};
        sg_catf(s, "\nl base/bin/current %s", SG_PICK(g, C));
    }
    if (sg_chance(g, 1, 2)) {
        static const char *const P[] = {"1.0.0", "system-2"};
        sg_catf(s, "\nl base/bin/previous %s", SG_PICK(g, P));
    }
    if (sg_chance(g, 1, 3)) sg_cat(s, "\nf base/bin/pending.json 600 7b226f726967696e223a226d616e75616c227d");
    if (sg_chance(g, 1, 4)) sg_cat(s, "\nf base/bin/rollback.json 600 5b5d");
    switch (sg_below(g, 8)) {
    case 0:
        break;
    case 1:
        sg_cat(s, "\nf base/bin/history 644 00");
        break;
    case 2:
        sg_cat(s, "\nl base/bin/history ../outside");
        break;
    default: {
        sg_cat(s, "\nd base/bin/history 755");
        uint64_t n = sg_chance(g, 1, 60) ? 4097 + sg_below(g, 2) : sg_below(g, 20);
        for (uint64_t k = 0; k < n; k++) {
            char nom[64];
            switch (sg_below(g, 8)) {
            case 0:
                snprintf(nom, sizeof nom, "%llu-pending.txt", (unsigned long long)k);
                break;
            case 1:
                snprintf(nom, sizeof nom, "d%llu.json", (unsigned long long)k);
                break;
            default:
                snprintf(nom, sizeof nom, "%08x-%llu.json", (unsigned)(uint32_t)sg_next(g), (unsigned long long)k);
                break;
            }
            if (nom[0] == 'd' && n < 100)
                sg_catf(s, "\nd base/bin/history/%s 755", nom);
            else if (k % 13 == 5 && n < 100)
                sg_catf(s, "\nl base/bin/history/%s ../../../outside", nom);
            else {
                sg_catf(s, "\nf base/bin/history/%s 644 7b7d", nom);
                sg_catf(s, "\nt base/bin/history/%s %llu", nom,
                        (unsigned long long)(1700000000 + sg_below(g, n > 100 ? 1000 : 5)));
            }
        }
        break;
    }
    }
}

static void etat(void)
{
    sg_rng g = {0x57a7e000};
    sb_t i = {0};
    for (int n = 0; n < 700; n++) {
        sg_txt sc = {0};
        scene_etat(&g, &sc);
        bool master = sg_chance(&g, 1, 3);
        sb_x(&i, sg_str(&sc), sc.n);
        sb_b(&i, master);
        mg_cas("smj_mu_state", &i);
        sg_free(&sc);
    }
    sg_sb_free(&i);
}

/* ---- install ------------------------------------------------------------------------------ */
/* Faux exécutable de `faux()` (artefact figé). */
static mg_v faux(void)
{
    const char *r = getenv("ST_GEL_RACINE");
    if (!r || !*r) sg_panne("ST_GEL_RACINE absente (racine du dépôt, pour gel-majour/faux-exe.bin)");
    char p[4096];
    snprintf(p, sizeof p, "%s/c_port/station-majour/tests/gel-majour/faux-exe.bin", r);
    FILE *f = fopen(p, "rb");
    if (!f) sg_panne("gel-majour/faux-exe.bin illisible");
    mg_v v = {0};
    char b[8192];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) v_put(&v, b, n);
    fclose(f);
    return v;
}

static void envoi(sg_rng *g, const mg_v *base, bool master, mg_v *b, sg_txt *version)
{
    v_put(b, base->s, base->n);
    const char *nom = master ? "Station de RTK Community Master" : "Station de RTK Community";
    const char *autre = master ? "Station de RTK Community" : "Station de RTK Community Master";
    static const char *const V[] = {"9.9.9", "1.2.3-rc.1+b", "0.1.0"};
    const char *v = SG_PICK(g, V);
    uint8_t mode = 'p', code = 0;
    mg_v texte = {0};
    uint64_t c = sg_below(g, 16);
    if (c <= 5)
        sg_catf(&texte, "%s %s\n", nom, v);
    else if (c == 6)
        sg_catf(&texte, "  \343\200\200%s %s\t\r\n", nom, v);
    else if (c == 7) {
        code = 1;
        sg_catf(&texte, "%s %s\n", nom, v);
    } else if (c == 8)
        sg_catf(&texte, "%s 9.9.8\n", nom);
    else if (c == 9)
        sg_catf(&texte, "%s %s\n", autre, v);
    else if (c == 10) {
        static const char *const B[] = {"\377abc", "Mill\303", "ab\340\200z", "\360\220\200", "\355\240\200"};
        sg_cat(&texte, SG_PICK(g, B));
    } else if (c == 11)
        sg_catf(&texte, "%s 9.9.9 x", nom);
    else if (c == 12)
        sg_catf(&texte, "%s 9/9", nom);
    else if (c == 13) {
        sg_catf(&texte, "%s ", nom);
        v_rep(&texte, '1', 1000 + (size_t)sg_below(g, 40));
    } else if (c == 14)
        mode = 'l';
    else
        sg_cat(&texte, nom);
    v_put(b, "@@MJCFG@@", 9);
    v_byte(b, mode);
    v_byte(b, code);
    v_put(b, texte.s ? texte.s : "", texte.n);
    sg_free(&texte);
    sg_cat(version, v);
}

static void installer(void)
{
    mg_v base = faux();
    sg_rng g = {0x1a57a11e};
    sb_t i = {0};
    mg_cle k = mg_cle_tirer(&g);
    for (int n = 0; n < 520; n++) {
        bool master = sg_chance(&g, 1, 4);
        mg_v bin = {0};
        sg_txt version = {0};
        envoi(&g, &base, master, &bin, &version);
        if (n == 7 || n == 8) {
            sg_vide(&bin);
            v_put(&bin, base.s, base.n);
            v_put(&bin, "@@MJCFG@@", 9);
            v_byte(&bin, n == 7 ? 's' : 'c');
            v_byte(&bin, 0);
            sg_vide(&version);
            sg_cat(&version, "9.9.9");
        }
        switch (sg_below(&g, 30)) {
        case 0:
            v_p(&bin)[18] = 0x28;
            break;
        case 1:
            v_p(&bin)[4] = 9;
            break;
        case 2:
            v_trunc(&bin, 19);
            break;
        case 3:
            v_p(&bin)[0] = '#';
            break;
        default:
            break;
        }
        char arch[32];
        const char *edn = st_upd_identity(master, arch);
        char hb[65];
        mg_sha(bin.s, bin.n, hb);
        sj *m = sg_j(sj_obj());
        mg_set(m, "version", mg_sn(version.s, version.n));
        mg_set(m, "edition", mg_s(edn));
        mg_set(m, "arch", mg_s(arch));
        mg_set(m, "size", mg_u(bin.n));
        mg_set(m, "sha256", mg_s(hb));
        mg_v up = {0};
        v_put(&up, bin.s, bin.n);
        if (sg_chance(&g, 1, 5)) {
            ent ents[2] = {0};
            const char *noms[2] = {"rtkc-station", "rtkc-station-master"};
            for (int j = 0; j < 2; j++) {
                sg_catf(&ents[j].name, "station-x86_64/%s", noms[j]);
                ents[j].typ = '0';
                ents[j].magic = 1;
                bool le_bin = (j == 1) == master;
                if (le_bin)
                    v_put(&ents[j].data, bin.s, bin.n);
                else
                    v_put(&ents[j].data, "\177ELFautre", 9);
            }
            mg_v t = {0};
            tar(ents, 2, 1024, &t);
            ent_free(&ents[0]);
            ent_free(&ents[1]);
            sg_vide(&up);
            gzip(&t, 6, &g, &up);
            sg_free(&t);
        }
        bool has_key = true;
        sg_txt key = {0};
        sg_cat(&key, k.pk);
        bool has_shaq = false;
        sg_txt shaq = {0};
        const mg_cle *rel_cle = &k;
        mg_cle k2 = mg_cle_tirer(&g);
        char hu[65];
        mg_sha(up.s, up.n, hu);
        switch (sg_below(&g, 26)) {
        case 0:
            has_key = false;
            sg_vide(&key);
            break;
        case 1:
            sg_vide(&key);
            break;
        case 2:
            rel_cle = &k2;
            break;
        case 3:
            mg_set(m, "edition", mg_s(master ? "station" : "master"));
            break;
        case 4:
            mg_set(m, "arch", mg_s("aarch64-musl"));
            break;
        case 5: {
            static const char *const V[] = {"", "a b", "1.0/2", "\303\251"};
            mg_set(m, "version", mg_s(SG_PICK(&g, V)));
            break;
        }
        case 6: {
            size_t l = 128 + (size_t)sg_below(&g, 2);
            char a[130];
            memset(a, 'a', l);
            mg_set(m, "version", mg_sn(a, l));
            break;
        }
        case 7:
            mg_set(m, "size", mg_u(bin.n + 1));
            break;
        case 8: {
            char hx[65];
            mg_sha("x", 1, hx);
            mg_set(m, "sha256", mg_s(hx));
            break;
        }
        case 9:
            has_shaq = true;
            sg_cat(&shaq, hu);
            break;
        case 10: {
            has_shaq = true;
            sg_cat(&shaq, " \342\200\203");
            for (int j = 0; j < 64; j++) {
                char ch = hu[j] >= 'a' && hu[j] <= 'z' ? (char)(hu[j] - 32) : hu[j];
                sg_cat_n(&shaq, &ch, 1);
            }
            sg_cat(&shaq, "\n");
            break;
        }
        case 11: {
            char hx[65];
            mg_sha("autre", 5, hx);
            has_shaq = true;
            sg_cat(&shaq, hx);
            break;
        }
        case 12:
            has_shaq = true;
            sg_cat(&shaq, "abc");
            break;
        case 13:
            has_shaq = true;
            sg_cat(&shaq, "  ");
            break;
        case 14:
            has_shaq = true;
            sg_cat_n(&shaq, hu, 63);
            sg_cat(&shaq, "g");
            break;
        case 15:
            mg_set(m, "version", mg_u(7));
            break;
        default:
            break;
        }
        sg_txt sig = {0};
        mg_signe(rel_cle, m, &sig);
        sj *release = sg_j(sj_obj());
        mg_set(release, "manifest", m);
        mg_set(release, "signature", mg_s(sg_str(&sig)));
        switch (sg_below(&g, 30)) {
        case 0:
            sj_free(release);
            release = sg_j(sj_null());
            break;
        case 1:
            mg_set(release, "signature", mg_u(5));
            break;
        case 2:
            sj_remove(release, "manifest");
            break;
        case 3: {
            sg_txt t = {0};
            mg_replace(&t, sg_str(&sig), sig.n, "ed25519:", "");
            mg_set(release, "signature", mg_s(sg_str(&t)));
            sg_free(&t);
            break;
        }
        default:
            break;
        }
        sg_txt sc = {0};
        switch (sg_below(&g, 12)) {
        case 0:
            sg_cat(&sc, "f base 644 00");
            break;
        case 1:
            sg_cat(&sc, "d base 755\nl base/bin ../x");
            break;
        case 2:
            sg_cat(&sc, "d base 755\nd base/bin 755\nd base/bin/");
            sg_cat_n(&sc, version.s, version.n);
            sg_catf(&sc, "-%.8s 755", hb);
            break;
        case 3:
            sg_cat(&sc, "d base 555");
            break;
        default:
            sg_cat(&sc, "d base 755");
            break;
        }
        sb_x(&i, sg_str(&sc), sc.n);
        sb_b(&i, master);
        sb_x(&i, up.s, up.n);
        sb_b(&i, has_shaq);
        sb_x(&i, sg_str(&shaq), shaq.n);
        sb_b(&i, has_key);
        sb_x(&i, sg_str(&key), key.n);
        mg_xj(&i, release);
        mg_cas("smj_mu_install", &i);
        sj_free(release);
        sg_free(&sc);
        sg_free(&sig);
        sg_free(&shaq);
        sg_free(&key);
        mg_cle_free(&k2);
        sg_free(&up);
        sg_free(&bin);
        sg_free(&version);
    }
    mg_cle_free(&k);
    sg_free(&base);
    sg_sb_free(&i);
}

void mg_manualupd(void)
{
    tailles();
    extraire();
    etat();
    installer();
}
