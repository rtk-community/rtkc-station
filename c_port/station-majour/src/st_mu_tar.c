/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* `manualupd::extract` : binaire de l'édition, l'envoi lui-même ou le membre de même nom d'une
 * archive `.tar.gz`, lu exactement comme le Rust : `flate2::read::GzDecoder` 1.1.11 (moteur
 * miniz_oxide 0.9.1 : décodage par tranches dans un anneau de 32 Kio, erreurs collantes, tampon
 * d'entrée de 32 Kio), puis `tar::Archive::entries` 0.4.46 (noms longs GNU, extensions PAX,
 * fichiers creux GNU, mêmes textes d'erreur), lectures `read_to_end` et `io::copy` de la
 * bibliothèque standard (mêmes tailles demandées : elles décident de ce qu'une fin tronquée
 * laisse passer). Le décodage DEFLATE lui-même est fait par zlib, appelée tranche par tranche
 * comme miniz_oxide (fenêtre initiale de 32 Kio de zéros : miniz ne refuse pas une distance qui
 * remonte avant le début). Voir st_manualupd.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_manualupd.h"

#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#include "gnss_codec/gc_rs.h"
#include "../../station/src/st_util.h"

/* ---- Erreurs (texte `{}` de std::io::Error) ------------------------------------------------ */
#define E_EOF "unexpected end of file"
#define E_BADHDR "invalid gzip header"
#define E_CORRUPT "corrupt gzip stream does not have a matching checksum"
#define E_DEFLATE "corrupt deflate stream"
#define E_INCOMPLETE "incomplete deflate stream"

/* ---- flate2::bufreader::BufReader<&[u8]> (32 Kio) ------------------------------------------ */
#define BUFSZ 32768u

typedef struct {
    const uint8_t *in;
    size_t n, off;           /* lecteur intérieur (&[u8]) */
    size_t start, pos, cap;  /* tampon : in[start .. start+cap), position pos */
} br_t;

static void br_fill(br_t *b, const uint8_t **p, size_t *len)
{
    if (b->pos == b->cap) {
        size_t k = b->n - b->off < BUFSZ ? b->n - b->off : BUFSZ;
        b->start = b->off;
        b->off += k;
        b->cap = k;
        b->pos = 0;
    }
    *p = b->in + b->start + b->pos;
    *len = b->cap - b->pos;
}

static void br_consume(br_t *b, size_t k) { b->pos = b->pos + k < b->cap ? b->pos + k : b->cap; }

static size_t br_read(br_t *b, uint8_t *dst, size_t len)
{
    if (b->pos == b->cap && len >= BUFSZ) {
        size_t k = b->n - b->off < len ? b->n - b->off : len;
        memcpy(dst, b->in + b->off, k);
        b->off += k;
        return k;
    }
    const uint8_t *p;
    size_t a;
    br_fill(b, &p, &a);
    size_t k = a < len ? a : len;
    if (k) memcpy(dst, p, k);
    br_consume(b, k);
    return k;
}

/* ---- flate2::read::GzDecoder ---------------------------------------------------------------- */
enum { ST_OK, ST_DONE, ST_HAS_MORE, ST_NEEDS_INPUT, ST_CANNOT, ST_FAILED };
enum { RS_OK, RS_BUF, RS_END, RS_ERR };

typedef struct {
    br_t b;
    enum { GZ_ERR, GZ_BODY, GZ_FINISHED, GZ_END } st;
    const char *herr; /* erreur d'en-tête gardée (rendue une seule fois) */
    z_stream z;
    bool zok;
    uint8_t *ring;
    size_t ofs, avail; /* anneau de miniz : avail octets décodés à partir de ofs */
    int last;          /* dernier état de tinfl */
    bool first_call, has_flushed;
    uLong crc;
    uint32_t amount;
    uint8_t tr[8];
    size_t tpos;
    bool oom;
} gz_t;

/* `read_into` : lecture non vide, ou E_EOF. */
static const char *read_into(br_t *b, uint8_t *buf, size_t len, size_t *got)
{
    *got = br_read(b, buf, len);
    return *got ? nullptr : E_EOF;
}

/* `read_to_nul` : au plus 65 535 octets avant le NUL. */
static const char *read_to_nul(br_t *b, uLong *crc, bool hcrc)
{
    size_t len = 0;
    for (;;) {
        uint8_t c;
        if (!br_read(b, &c, 1)) return E_EOF;
        if (c == 0) break;
        if (len == 65535) return "gzip header field too long";
        len++;
        if (hcrc) *crc = crc32(*crc, &c, 1);
    }
    if (hcrc) *crc = crc32(*crc, (const Bytef *)"", 1);
    return nullptr;
}

static const char *gzh_parse(br_t *b)
{
    uint8_t h[10];
    for (size_t c = 0; c < 10;) {
        size_t k;
        const char *e = read_into(b, h + c, 10 - c, &k);
        if (e) return e;
        c += k;
    }
    if (h[0] != 0x1f || h[1] != 0x8b || h[2] != 8) return E_BADHDR;
    uint8_t fl = h[3];
    if (fl & 0xe0) return E_BADHDR;
    bool hcrc = fl & 2;
    uLong crc = crc32(0, nullptr, 0);
    if (hcrc) crc = crc32(crc, h, 10);
    if (fl & 4) {
        uint8_t x[2];
        for (size_t c = 0; c < 2;) {
            size_t k;
            const char *e = read_into(b, x + c, 2 - c, &k);
            if (e) return e;
            c += k;
        }
        if (hcrc) crc = crc32(crc, x, 2);
        size_t xlen = (size_t)x[0] | (size_t)x[1] << 8;
        uint8_t *extra = xlen ? malloc(xlen) : nullptr;
        if (xlen && !extra) return "mémoire épuisée";
        for (size_t c = 0; c < xlen;) {
            size_t k;
            const char *e = read_into(b, extra + c, xlen - c, &k);
            if (e) {
                free(extra);
                return e;
            }
            c += k;
        }
        if (hcrc && xlen) crc = crc32(crc, extra, (uInt)xlen);
        free(extra);
    }
    if (fl & 8) {
        const char *e = read_to_nul(b, &crc, hcrc);
        if (e) return e;
    }
    if (fl & 16) {
        const char *e = read_to_nul(b, &crc, hcrc);
        if (e) return e;
    }
    if (hcrc) {
        uint8_t x[2];
        for (size_t c = 0; c < 2;) {
            size_t k;
            const char *e = read_into(b, x + c, 2 - c, &k);
            if (e) return e;
            c += k;
        }
        if (((unsigned)x[0] | (unsigned)x[1] << 8) != (crc & 0xffff)) return E_CORRUPT;
    }
    return nullptr;
}

static bool gz_init(gz_t *g, const uint8_t *in, size_t n)
{
    *g = (gz_t){.b = {.in = in, .n = n}, .first_call = true, .last = ST_OK};
    g->crc = crc32(0, nullptr, 0);
    g->herr = gzh_parse(&g->b);
    g->st = g->herr ? GZ_ERR : GZ_BODY;
    g->ring = malloc(BUFSZ);
    if (!g->ring) return false;
    if (inflateInit2(&g->z, -15) != Z_OK) return false;
    g->zok = true;
    /* miniz_oxide part d'un anneau de zéros : une distance au-delà du début lit des zéros */
    static const uint8_t zeros[BUFSZ];
    return inflateSetDictionary(&g->z, zeros, BUFSZ) == Z_OK;
}

static void gz_free(gz_t *g)
{
    if (g->zok) inflateEnd(&g->z);
    free(g->ring);
}

/* Une tranche de tinfl (`decompress` dans l'anneau, de ofs à la fin) par zlib : état rendu, octets
 * d'entrée consommés et de sortie produits. `finish` : plus aucune entrée à venir. */
static int unit(gz_t *g, const uint8_t *ip, size_t il, bool finish, size_t *used, size_t *made)
{
    size_t room = BUFSZ - g->ofs;
    g->z.next_in = (Bytef *)(uintptr_t)ip;
    g->z.avail_in = (uInt)il;
    g->z.next_out = g->ring + g->ofs;
    g->z.avail_out = (uInt)room;
    int r = inflate(&g->z, Z_NO_FLUSH);
    *used = il - g->z.avail_in;
    *made = room - g->z.avail_out;
    if (r == Z_STREAM_END) return ST_DONE;
    if (r != Z_OK && r != Z_BUF_ERROR) return ST_FAILED;
    if (g->z.avail_out != 0) return finish ? ST_CANNOT : ST_NEEDS_INPUT;
    if (!finish) return ST_HAS_MORE;
    /* Sortie pleine sans plus d'entrée : tinfl a décodé le symbole suivant s'il le pouvait
     * (écriture en attente : HasMoreOutput), sinon il manque des octets (FailedCannotMakeProgress). */
    z_stream c;
    if (inflateCopy(&c, &g->z) != Z_OK) {
        g->oom = true;
        return ST_FAILED;
    }
    uint8_t one[258];
    c.next_in = (Bytef *)(uintptr_t)ip;
    c.avail_in = 0;
    c.next_out = one;
    c.avail_out = sizeof one;
    int q = inflate(&c, Z_NO_FLUSH);
    bool progress = q == Z_STREAM_END || c.avail_out != sizeof one;
    inflateEnd(&c);
    return progress ? ST_HAS_MORE : ST_CANNOT;
}

static size_t push(gz_t *g, uint8_t *dst, size_t room)
{
    size_t k = g->avail < room ? g->avail : room;
    memcpy(dst, g->ring + g->ofs, k);
    g->avail -= k;
    g->ofs = (g->ofs + k) & (BUFSZ - 1);
    return k;
}

/* `miniz_oxide::inflate::stream::inflate` derrière `Decompress::decompress` de flate2. */
static int mz_inflate(gz_t *g, const uint8_t *ip, size_t il, uint8_t *dst, size_t D, bool finish, size_t *consumed,
                      size_t *written)
{
    *consumed = *written = 0;
    bool first = g->first_call;
    g->first_call = false;
    if (g->last == ST_CANNOT) return RS_BUF;
    if (g->last == ST_FAILED) return RS_ERR;
    if (g->has_flushed && !finish) return RS_ERR;
    g->has_flushed |= finish;
    if (finish && first) {
        /* sortie directe : rien en entrée (fin de fichier) */
        size_t u, m;
        int s = unit(g, ip, il, true, &u, &m);
        if (s == ST_DONE) {
            /* impossible sans entrée ; gardé pour l'exactitude */
            g->last = ST_DONE;
            g->avail = m;
            *written = push(g, dst, D);
            return g->avail ? RS_BUF : RS_END;
        }
        g->last = s == ST_FAILED ? ST_FAILED : ST_CANNOT;
        return s == ST_FAILED ? RS_ERR : RS_BUF;
    }
    if (g->avail) {
        *written = push(g, dst, D);
        return g->last == ST_DONE && g->avail == 0 ? RS_END : RS_OK;
    }
    size_t orig = il;
    for (;;) {
        size_t u, m;
        int s = unit(g, ip, il, finish, &u, &m);
        g->last = s;
        ip += u;
        il -= u;
        *consumed += u;
        g->avail = m;
        *written += push(g, dst + *written, D - *written);
        if (s == ST_CANNOT) return RS_BUF;
        if (s == ST_FAILED) return RS_ERR;
        if (s == ST_NEEDS_INPUT && orig == 0) return RS_BUF;
        if (finish) {
            if (s == ST_DONE) return g->avail ? RS_BUF : RS_END;
            if (D == *written) return RS_BUF;
        } else if (s == ST_DONE || il == 0 || D == *written || g->avail) {
            return s == ST_DONE && g->avail == 0 ? RS_END : RS_OK;
        }
    }
}

/* `flate2::zio::read` sur le décodeur : octets rendus, ou -1 (*err). */
static ptrdiff_t zio_read(gz_t *g, uint8_t *dst, size_t D, const char **err)
{
    for (;;) {
        const uint8_t *ip;
        size_t il;
        br_fill(&g->b, &ip, &il);
        bool eof = il == 0;
        size_t used, made;
        int r = mz_inflate(g, ip, il, dst, D, eof, &used, &made);
        br_consume(&g->b, used);
        if (r == RS_ERR) {
            *err = g->oom ? "mémoire épuisée" : E_DEFLATE;
            return -1;
        }
        if ((r == RS_OK || r == RS_BUF) && made == 0 && D) {
            if (!eof) continue;
            *err = E_INCOMPLETE;
            return -1;
        }
        return (ptrdiff_t)made;
    }
}

/* `GzDecoder::read` : octets rendus (0 : fin), ou -1 et *err. */
static ptrdiff_t gz_read(gz_t *g, uint8_t *dst, size_t D, const char **err)
{
    for (;;) {
        switch (g->st) {
        case GZ_ERR:
            *err = g->herr;
            g->st = GZ_END;
            return -1;
        case GZ_BODY: {
            if (!D) return 0;
            ptrdiff_t n = zio_read(g, dst, D, err);
            if (n < 0) return -1;
            if (n == 0) {
                g->st = GZ_FINISHED;
                g->tpos = 0;
                continue;
            }
            g->crc = crc32(g->crc, dst, (uInt)n);
            g->amount += (uint32_t)n;
            return n;
        }
        case GZ_FINISHED:
            if (g->tpos < 8) {
                size_t k;
                const char *e = read_into(&g->b, g->tr + g->tpos, 8 - g->tpos, &k);
                if (e) {
                    *err = e;
                    return -1;
                }
                g->tpos += k;
                continue;
            }
            {
                uint32_t crc = (uint32_t)g->tr[0] | (uint32_t)g->tr[1] << 8 | (uint32_t)g->tr[2] << 16 |
                               (uint32_t)g->tr[3] << 24;
                uint32_t amt = (uint32_t)g->tr[4] | (uint32_t)g->tr[5] << 8 | (uint32_t)g->tr[6] << 16 |
                               (uint32_t)g->tr[7] << 24;
                g->st = GZ_END;
                if (crc != (uint32_t)g->crc || amt != g->amount) {
                    *err = E_CORRUPT;
                    return -1;
                }
            }
            continue;
        case GZ_END:
            return 0;
        }
    }
}

/* ---- Lecteur vu par l'archive : `GzDecoder::take(max_archive + 1)` -------------------------- */
typedef struct {
    gz_t g;
    uint64_t limit; /* Take */
    uint64_t pos;   /* ArchiveInner::pos */
} rd_t;

static ptrdiff_t rd_read(rd_t *r, uint8_t *dst, size_t D, const char **err)
{
    if (r->limit == 0) return 0;
    if ((uint64_t)D > r->limit) D = (size_t)r->limit;
    ptrdiff_t n = gz_read(&r->g, dst, D, err);
    if (n > 0) {
        r->limit -= (uint64_t)n;
        r->pos += (uint64_t)n;
    }
    return n;
}

/* ---- std::io::default_read_to_end (taille d'indice absente) --------------------------------- */
typedef ptrdiff_t (*read_fn)(void *ctx, uint8_t *dst, size_t D, const char **err);

/* Croissance amortie de Vec<u8> pour au moins `need` octets. */
static size_t grow(size_t cap, size_t need)
{
    size_t c = cap * 2 > need ? cap * 2 : need;
    return c < 8 ? 8 : c;
}

static bool ds_reserve(ge_ds *d, size_t cap)
{
    if (d->cap >= cap + 1) return true;
    char *p = realloc(d->s, cap + 1);
    if (!p) return false;
    d->s = p;
    d->cap = cap + 1;
    return true;
}

/* `read_to_end` dans un Vec de capacité initiale `cap0` (vide), sans indice de taille : port de
 * `default_read_to_end` de la bibliothèque standard de Rust 1.99.1 (library/alloc/src/io/read.rs).
 * `vcap` : capacité modélisée ; `init_until` : octets initialisés du Vec (le lecteur n'implémente
 * que `read`, donc `read_buf` initialise tout le tampon demandé : `is_init` toujours vrai).
 * Rend faux si la lecture échoue (*err) ; les octets lus restent dans out. */
static bool read_to_end(read_fn rf, void *ctx, size_t cap0, ge_ds *out, uint64_t max_keep, const char **err)
{
    enum { PROBE = 32 };
    size_t vcap = cap0, len = 0, start_cap = cap0, max_read = 8192, init_until = 0;
    uint8_t probe[PROBE];
#define KEEP(p, k)                                                                                                      \
    do {                                                                                                               \
        if ((uint64_t)len + (k) > max_keep) {                                                                          \
            *err = "mémoire épuisée";                                                                                  \
            return false;                                                                                              \
        }                                                                                                              \
        ge_ds_catn(out, (const char *)(p), (k));                                                                       \
        if (out->oom) {                                                                                                \
            *err = "mémoire épuisée";                                                                                  \
            return false;                                                                                              \
        }                                                                                                              \
    } while (0)
    /* small_probe_read : lecture de PROBE octets dans un tampon de pile, puis extend_from_slice */
#define PROBE_READ()                                                                                                    \
    do {                                                                                                               \
        ptrdiff_t pn = rf(ctx, probe, PROBE, err);                                                                     \
        if (pn < 0) return false;                                                                                      \
        if (pn == 0) return true;                                                                                      \
        if (vcap - len < (size_t)pn) vcap = grow(vcap, len + (size_t)pn);                                              \
        KEEP(probe, (size_t)pn);                                                                                       \
        len += (size_t)pn;                                                                                             \
    } while (0)
    if (vcap - len < PROBE) PROBE_READ();
    for (;;) {
        if (vcap - len < PROBE && vcap == start_cap) {
            PROBE_READ();
            init_until = len;
            continue;
        }
        if (vcap - len < PROBE) {
            vcap = grow(vcap, len + PROBE); /* try_reserve(PROBE_SIZE) */
            init_until = len;
        }
        size_t buf_len = init_until > len + PROBE ? init_until - len : (max_read < vcap - len ? max_read : vcap - len);
        /* place réelle : le lecteur ne rend jamais plus que max_keep - len octets (taille de
         * l'entrée vérifiée avant) ; la taille demandée reste celle de la bibliothèque standard */
        size_t phys = (uint64_t)buf_len > max_keep - len ? (size_t)(max_keep - len) : buf_len;
        if (!ds_reserve(out, len + phys)) {
            *err = "mémoire épuisée";
            return false;
        }
        ptrdiff_t n = rf(ctx, (uint8_t *)out->s + len, buf_len, err);
        if (n < 0) {
            out->len = len;
            out->s[len] = 0;
            return false;
        }
        init_until = len + buf_len; /* is_init : read_buf par défaut initialise tout le tampon */
        len += (size_t)n;
        out->len = len;
        out->s[len] = 0;
        if (n == 0) return true;
        if ((size_t)n == max_read) max_read = max_read > SIZE_MAX / 2 ? SIZE_MAX : max_read * 2;
    }
#undef PROBE_READ
#undef KEEP
}

/* ---- tar 0.4.46 ------------------------------------------------------------------------------ */
typedef struct {
    rd_t *r;
    uint64_t next;
    bool done;
} ar_t;

/* Données d'une entrée : blocs (zéros ou lecture de l'archive), comme `Vec<EntryIo>`. */
typedef struct {
    bool pad;
    uint64_t left;
} io_t;

typedef struct {
    uint8_t h[512];
    uint8_t *long_path, *long_link, *pax; /* possédés (nullptr : absents) */
    size_t long_path_n, long_link_n, pax_n;
    uint64_t size;
    io_t *io;
    size_t nio, capio;
    ar_t *a;
} ent_t;

static void ent_free(ent_t *e)
{
    free(e->long_path);
    free(e->long_link);
    free(e->pax);
    free(e->io);
    *e = (ent_t){0};
}

static bool io_push(ent_t *e, bool pad, uint64_t n)
{
    if (e->nio == e->capio) {
        size_t c = e->capio ? e->capio * 2 : 4;
        io_t *p = realloc(e->io, c * sizeof *p);
        if (!p) return false;
        e->io = p;
        e->capio = c;
    }
    e->io[e->nio++] = (io_t){pad, n};
    return true;
}

/* `EntryFields::read` */
static ptrdiff_t ent_read(void *ctx, uint8_t *dst, size_t D, const char **err)
{
    ent_t *e = ctx;
    while (e->nio) {
        io_t *io = &e->io[0];
        size_t k = (uint64_t)D < io->left ? D : (size_t)io->left;
        ptrdiff_t n;
        if (io->left == 0) {
            n = 0;
        } else if (io->pad) {
            memset(dst, 0, k);
            n = (ptrdiff_t)k;
        } else {
            n = rd_read(e->a->r, dst, k, err);
            if (n < 0) return -1;
        }
        if (n == 0) {
            memmove(e->io, e->io + 1, (e->nio - 1) * sizeof *e->io);
            e->nio--;
            continue;
        }
        io->left -= (uint64_t)n;
        return n;
    }
    return 0;
}

static void lossy(ge_ds *d, const uint8_t *p, size_t n)
{
    size_t cap = 3 * n + 1, len = 0;
    char *b = malloc(cap);
    if (!b) {
        d->oom = true;
        return;
    }
    if (gc_utf8_lossy(p, n, b, cap, &len) == 0) ge_ds_catn(d, b, len);
    free(b);
}

static size_t trunc_len(const uint8_t *p, size_t n)
{
    const uint8_t *z = memchr(p, 0, n);
    return z ? (size_t)(z - p) : n;
}

static bool is_ustar(const uint8_t *h) { return !memcmp(h + 257, "ustar\0", 6) && !memcmp(h + 263, "00", 2); }
static bool is_gnu(const uint8_t *h) { return !memcmp(h + 257, "ustar ", 6) && !memcmp(h + 263, " \0", 2); }

/* `Header::path_bytes` */
static void header_path(ge_ds *d, const uint8_t *h)
{
    if (is_ustar(h) && !(h[345] == 0 && !memchr(h, '\\', 100))) {
        size_t pn = trunc_len(h + 345, 155);
        if (pn) {
            ge_ds_catn(d, (const char *)h + 345, pn);
            ge_ds_ch(d, '/');
        }
    }
    ge_ds_catn(d, (const char *)h, trunc_len(h, 100));
}

/* `u64::from_str_radix(s, radix)` : « + » de tête admis. */
static bool parse_u64(const char *s, size_t n, unsigned radix, uint64_t *out)
{
    if (n && s[0] == '+') {
        s++;
        n--;
    }
    if (!n) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned c = (unsigned char)s[i], d;
        if (c >= '0' && c <= '9') d = c - '0';
        else return false;
        if (d >= radix) return false;
        if (ckd_mul(&v, v, radix) || ckd_add(&v, v, d)) return false;
    }
    *out = v;
    return true;
}

/* `octal_from` : texte d'erreur dans e (sans le suffixe). */
static bool octal_from(const uint8_t *p, size_t n, uint64_t *v, ge_ds *e)
{
    size_t t = trunc_len(p, n);
    if (!ge_utf8_valid((const char *)p, t)) {
        ge_ds_cat(e, "numeric field did not have utf-8 text: ");
        lossy(e, p, t);
        return false;
    }
    size_t a, b;
    gc_str_trim((const char *)p, t, &a, &b);
    if (!parse_u64((const char *)p + a, b - a, 8, v)) {
        ge_ds_cat(e, "numeric field was not a number: ");
        ge_ds_catn(e, (const char *)p, t);
        return false;
    }
    return true;
}

/* `num_field_wrapper_from` */
static bool num_field(const uint8_t *p, size_t n, uint64_t *v, ge_ds *e)
{
    if (p[0] & 0x80) {
        uint64_t d = 0;
        size_t skip = 1;
        if (n == 8) d = (uint64_t)(p[0] ^ 0x80);
        else skip = n - 8;
        for (size_t i = skip; i < n; i++) d = d << 8 | p[i];
        *v = d;
        return true;
    }
    return octal_from(p, n, v, e);
}

static void header_path_lossy(ge_ds *d, const uint8_t *h)
{
    ge_ds p = {0};
    header_path(&p, h);
    lossy(d, (const uint8_t *)(p.s ? p.s : ""), p.len);
    ge_ds_free(&p);
}

/* ---- PAX ----------------------------------------------------------------------------------- */
typedef struct {
    const uint8_t *p, *end;
    bool fini;
} pax_it;

/* Prochaine extension : 1 (clé, valeur), 0 (fin), -1 (« malformed pax extension »). */
static int pax_next(pax_it *it, const uint8_t **k, size_t *kn, const uint8_t **v, size_t *vn)
{
    if (it->fini) return 0;
    const uint8_t *nl = memchr(it->p, '\n', (size_t)(it->end - it->p));
    const uint8_t *line = it->p;
    size_t ln = nl ? (size_t)(nl - line) : (size_t)(it->end - line);
    if (nl) it->p = nl + 1;
    else it->fini = true;
    if (ln == 0) {
        it->fini = true;
        return 0;
    }
    const uint8_t *sp = memchr(line, ' ', ln);
    if (!sp) return -1;
    size_t i = (size_t)(sp - line);
    uint64_t rep;
    if (!ge_utf8_valid((const char *)line, i) || !parse_u64((const char *)line, i, 10, &rep)) return -1;
    if ((uint64_t)ln + 1 != rep) return -1;
    const uint8_t *eq = memchr(line + i + 1, '=', ln - i - 1);
    if (!eq) return -1;
    *k = line + i + 1;
    *kn = (size_t)(eq - *k);
    *v = eq + 1;
    *vn = (size_t)(line + ln - *v);
    return 1;
}

/* `pax_extensions_value(a, "size")` */
static bool pax_size(const uint8_t *a, size_t n, uint64_t *out)
{
    pax_it it = {a, a + n, false};
    const uint8_t *k, *v;
    size_t kn, vn;
    int r;
    while ((r = pax_next(&it, &k, &kn, &v, &vn)) != 0) {
        if (r < 0) return false;
        if (!(kn == 4 && !memcmp(k, "size", 4))) continue;
        if (!ge_utf8_valid((const char *)v, vn)) return false;
        return parse_u64((const char *)v, vn, 10, out);
    }
    return false;
}

/* ---- Lecture de l'archive ------------------------------------------------------------------ */

/* `try_read_all` : 1 lu, 0 fin, -1 erreur (*err). */
static int try_read_all(ar_t *a, uint8_t *buf, size_t n, const char **err)
{
    size_t got = 0;
    while (got < n) {
        ptrdiff_t k = rd_read(a->r, buf + got, n - got, err);
        if (k < 0) return -1;
        if (k == 0) {
            if (got == 0) return 0;
            *err = "failed to read entire block";
            return -1;
        }
        got += (size_t)k;
    }
    return 1;
}

static bool skip(ar_t *a, uint64_t amt, const char **err)
{
    static uint8_t buf[32768];
    while (amt > 0) {
        size_t n = amt < sizeof buf ? (size_t)amt : sizeof buf;
        ptrdiff_t k = rd_read(a->r, buf, n, err);
        if (k < 0) return false;
        if (k == 0) {
            *err = "unexpected EOF during skip";
            return false;
        }
        amt -= (uint64_t)k;
    }
    return true;
}

/* Erreur d'entrée/sortie à texte construit (rangé dans e). */
typedef struct {
    const char *s; /* texte fixe, ou nullptr : voir d */
    ge_ds d;
} terr;

static void terr_set(terr *t, const char *s) { t->s = s; }

/* `next_entry_raw` : 1 entrée, 0 fin, -1 erreur. */
static int next_raw(ar_t *a, const uint8_t *pax, size_t pax_n, ent_t *e, terr *t)
{
    *e = (ent_t){.a = a};
    const char *err = nullptr;
    for (;;) {
        if (!skip(a, a->next - a->r->pos, &err)) {
            terr_set(t, err);
            return -1;
        }
        int r = try_read_all(a, e->h, 512, &err);
        if (r < 0) {
            terr_set(t, err);
            return -1;
        }
        if (r == 0) return 0;
        bool zero = true;
        for (size_t i = 0; i < 512 && zero; i++) zero = e->h[i] == 0;
        if (!zero) {
            a->next += 512;
            break;
        }
        return 0;
    }
    uint32_t sum = 8 * 32;
    for (size_t i = 0; i < 512; i++)
        if (i < 148 || i >= 156) sum += e->h[i];
    uint64_t ck;
    ge_ds m = {0};
    if (!octal_from(e->h + 148, 8, &ck, &m)) {
        ge_ds_cat(&m, " when getting cksum for ");
        header_path_lossy(&m, e->h);
        t->d = m;
        return -1;
    }
    if (sum != (uint32_t)ck) {
        terr_set(t, "archive header checksum mismatch");
        return -1;
    }
    uint8_t ty = e->h[156];
    bool ext = ty == 'L' || ty == 'K' || ty == 'x' || ty == 'g';
    bool has_pax_size = false;
    uint64_t psize = 0;
    if (pax && !ext) has_pax_size = pax_size(pax, pax_n, &psize);
    uint64_t size;
    if (!num_field(e->h + 124, 12, &size, &m)) {
        ge_ds_cat(&m, " when getting size for ");
        header_path_lossy(&m, e->h);
        t->d = m;
        return -1;
    }
    if (has_pax_size) size = psize;
    e->size = size;
    if (!io_push(e, false, size)) {
        terr_set(t, "mémoire épuisée");
        return -1;
    }
    uint64_t s2;
    if (ckd_add(&s2, size, (uint64_t)511) || ckd_add(&a->next, a->next, s2 & ~(uint64_t)511)) {
        terr_set(t, "size overflow");
        return -1;
    }
    return 1;
}

/* Lecture complète d'une entrée d'extension (`read_all`). */
static bool ent_read_all(ent_t *e, uint8_t **out, size_t *on, terr *t)
{
    ge_ds d = {0};
    const char *err = nullptr;
    size_t cap = e->size < 128 * 1024 ? (size_t)e->size : 128 * 1024;
    /* borne : jamais plus que ce que la limite d'archive laisse lire */
    if (!read_to_end(ent_read, e, cap, &d, UINT64_MAX, &err)) {
        ge_ds_free(&d);
        terr_set(t, err);
        return false;
    }
    *on = d.len;
    *out = (uint8_t *)d.s;
    if (!*out) {
        *out = malloc(1);
        if (!*out) {
            terr_set(t, "mémoire épuisée");
            return false;
        }
    }
    return true;
}

static bool sparse_num(const uint8_t *p, const char *what, uint64_t *v, terr *t)
{
    ge_ds m = {0};
    if (num_field(p, 12, v, &m)) return true;
    st_ds_printf(&m, " when getting %s from sparse header", what);
    t->d = m;
    return false;
}

/* `parse_sparse_header` */
static bool parse_sparse(ar_t *a, ent_t *e, terr *t)
{
    if (e->h[156] != 'S') return true;
    if (!is_gnu(e->h)) {
        terr_set(t, "sparse entry type listed but not GNU header");
        return false;
    }
    e->nio = 0;
    uint64_t cur = 0, remaining = e->size, size = e->size;
    uint8_t ext[512];
    const uint8_t *blocks = e->h + 386;
    size_t nb = 4;
    bool more = e->h[482] == 1;
    for (;;) {
        for (size_t i = 0; i < nb; i++) {
            const uint8_t *b = blocks + 24 * i;
            if (b[0] == 0 || b[12] == 0) continue;
            uint64_t off, len;
            if (!sparse_num(b, "offset", &off, t) || !sparse_num(b + 12, "length", &len, t)) return false;
            if (len != 0 && (size - remaining) % 512 != 0) {
                terr_set(t, "previous block in sparse file was not aligned to 512-byte boundary");
                return false;
            } else if (off < cur) {
                terr_set(t, "out of order or overlapping sparse blocks");
                return false;
            } else if (cur < off) {
                if (!io_push(e, true, off - cur)) {
                    terr_set(t, "mémoire épuisée");
                    return false;
                }
            }
            if (ckd_add(&cur, off, len)) {
                terr_set(t, "more bytes listed in sparse file than u64 can hold");
                return false;
            }
            if (len > remaining) {
                terr_set(t, "sparse file consumed more data than the header listed");
                return false;
            }
            remaining -= len;
            if (!io_push(e, false, len)) {
                terr_set(t, "mémoire épuisée");
                return false;
            }
        }
        if (!more) break;
        const char *err = nullptr;
        int r = try_read_all(a, ext, 512, &err);
        if (r < 0) {
            terr_set(t, err);
            return false;
        }
        if (r == 0) {
            terr_set(t, "failed to read extension");
            return false;
        }
        a->next += 512;
        blocks = ext;
        nb = 21;
        more = ext[504] == 1;
    }
    uint64_t real;
    ge_ds m = {0};
    if (!num_field(e->h + 483, 12, &real, &m)) {
        ge_ds_cat(&m, " when getting real_size for ");
        lossy(&m, e->h + 297, trunc_len(e->h + 297, 32));
        ge_ds_ch(&m, ':');
        lossy(&m, e->h + 265, trunc_len(e->h + 265, 32));
        t->d = m;
        return false;
    }
    if (cur != real) {
        terr_set(t, "mismatch in sparse file chunks and size in header");
        return false;
    }
    e->size = cur;
    if (remaining > 0) {
        terr_set(t, "mismatch in sparse file chunks and entry size in header");
        return false;
    }
    return true;
}

/* `EntriesFields::next` (non brut) : 1 entrée, 0 fin, -1 erreur. */
static int next_entry(ar_t *a, ent_t *out, terr *t)
{
    if (a->done) return 0;
    uint8_t *lp = nullptr, *ll = nullptr, *px = nullptr;
    size_t lpn = 0, lln = 0, pxn = 0;
    unsigned processed = 0;
    int ret;
    for (;;) {
        processed++;
        ent_t e;
        int r = next_raw(a, px, pxn, &e, t);
        if (r < 0) {
            ent_free(&e);
            ret = -1;
            break;
        }
        if (r == 0) {
            ent_free(&e);
            if (processed > 1) {
                terr_set(t, "members found describing a future member but no future member found");
                ret = -1;
            } else {
                ret = 0;
            }
            break;
        }
        bool rec = is_gnu(e.h) || is_ustar(e.h);
        uint8_t ty = e.h[156];
        if (rec && (ty == 'L' || ty == 'K' || ty == 'x')) {
            uint8_t **slot = ty == 'L' ? &lp : ty == 'K' ? &ll : &px;
            size_t *sn = ty == 'L' ? &lpn : ty == 'K' ? &lln : &pxn;
            if (*slot) {
                terr_set(t, ty == 'x' ? "two pax extensions entries describing the same member"
                                      : "two long name entries describing the same member");
                ent_free(&e);
                ret = -1;
                break;
            }
            bool ok = ent_read_all(&e, slot, sn, t);
            ent_free(&e);
            if (!ok) {
                ret = -1;
                break;
            }
            continue;
        }
        e.long_path = lp;
        e.long_path_n = lpn;
        e.long_link = ll;
        e.long_link_n = lln;
        e.pax = px;
        e.pax_n = pxn;
        lp = ll = px = nullptr;
        if (!parse_sparse(a, &e, t)) {
            ent_free(&e);
            ret = -1;
            break;
        }
        *out = e;
        return 1;
    }
    free(lp);
    free(ll);
    free(px);
    a->done = true;
    return ret;
}

/* `EntryFields::path_bytes` */
static void ent_path(ge_ds *d, const ent_t *e)
{
    if (e->long_path) {
        size_t n = e->long_path_n;
        if (n && e->long_path[n - 1] == 0) n--;
        ge_ds_catn(d, (const char *)e->long_path, n);
        return;
    }
    if (e->pax) {
        pax_it it = {e->pax, e->pax + e->pax_n, false};
        const uint8_t *k, *v;
        size_t kn, vn;
        int r;
        while ((r = pax_next(&it, &k, &kn, &v, &vn)) != 0)
            if (r > 0 && kn == 4 && !memcmp(k, "path", 4)) {
                ge_ds_catn(d, (const char *)v, vn);
                return;
            }
    }
    header_path(d, e->h);
}

/* `Path::file_name() == Some(want)` : dernier composant ni vide, ni « . », ni « .. ». */
static bool file_name_is(const char *p, size_t n, const char *want)
{
    size_t end = n;
    for (;;) {
        while (end && p[end - 1] == '/') end--;
        size_t start = end;
        while (start && p[start - 1] != '/') start--;
        size_t len = end - start;
        if (len == 0) return false;
        if (len == 1 && p[start] == '.') {
            end = start;
            continue;
        }
        if (len == 2 && p[start] == '.' && p[start + 1] == '.') return false;
        return len == strlen(want) && !memcmp(p + start, want, len);
    }
}

static void ctx_err(ge_ds *err, const char *ctx, const terr *t)
{
    ge_ds_cat(err, ctx);
    ge_ds_cat(err, ": ");
    if (t->s) ge_ds_cat(err, t->s);
    else if (t->d.s) ge_ds_catn(err, t->d.s, t->d.len);
}

static ptrdiff_t copy_read(void *ctx, uint8_t *dst, size_t D, const char **err) { return rd_read(ctx, dst, D, err); }

bool st_mu_extract(const uint8_t *up, size_t n, bool master, size_t max_binary, uint64_t max_archive, ge_ds *bin,
                   ge_ds *err)
{
    if (n > max_binary) {
        ge_ds_cat(err, "envoi trop volumineux");
        return false;
    }
    if (n >= 4 && !memcmp(up, "\x7f" "ELF", 4)) {
        ge_ds_catn(bin, (const char *)up, n);
        if (bin->oom) {
            ge_ds_cat(err, "mémoire épuisée");
            return false;
        }
        return true;
    }
    if (!(n >= 2 && up[0] == 0x1f && up[1] == 0x8b)) {
        ge_ds_cat(err, "ni un exécutable ni une archive .tar.gz");
        return false;
    }
    const char *want = master ? "rtkc-station-master" : "rtkc-station";
    rd_t *r = calloc(1, sizeof *r);
    if (!r || !gz_init(&r->g, up, n)) {
        if (r) gz_free(&r->g);
        free(r);
        ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    r->limit = max_archive + 1;
    ar_t a = {.r = r};
    bool found = false, ok = false;
    for (;;) {
        ent_t e;
        terr t = {0};
        int k = next_entry(&a, &e, &t);
        if (k < 0) {
            ctx_err(err, "archive illisible", &t);
            ge_ds_free(&t.d);
            goto out;
        }
        if (k == 0) break;
        ge_ds p = {0};
        ent_path(&p, &e);
        bool match = file_name_is(p.s ? p.s : "", p.len, want);
        ge_ds_free(&p);
        if (match) {
            uint8_t ty = e.h[156];
            if (!(ty == 0 || ty == '0')) {
                st_ds_printf(err, "%s n'est pas un fichier ordinaire", want);
                ent_free(&e);
                goto out;
            }
            if (found) {
                st_ds_printf(err, "plusieurs binaires %s dans l'archive", want);
                ent_free(&e);
                goto out;
            }
            if (e.size > (uint64_t)max_binary) {
                st_ds_printf(err, "%s trop gros dans l'archive", want);
                ent_free(&e);
                goto out;
            }
            const char *re = nullptr;
            ge_ds v = {0};
            bool rok = read_to_end(ent_read, &e, 0, &v, max_binary, &re);
            ent_free(&e);
            if (!rok) {
                ge_ds_free(&v);
                terr tt = {.s = re};
                ctx_err(err, "lecture de l'archive", &tt);
                goto out;
            }
            ge_ds_free(bin);
            *bin = v;
            if (!bin->s) ge_ds_cat(bin, "");
            found = true;
            continue;
        }
        ent_free(&e);
    }
    /* `io::copy(&mut decoder, &mut sink())` : tampon de 8 Kio */
    {
        uint8_t *buf = malloc(8192);
        if (!buf) {
            ge_ds_cat(err, "mémoire épuisée");
            goto out;
        }
        for (;;) {
            const char *ce = nullptr;
            ptrdiff_t k = copy_read(r, buf, 8192, &ce);
            if (k < 0) {
                terr tt = {.s = ce};
                ctx_err(err, "archive gzip incomplète", &tt);
                free(buf);
                goto out;
            }
            if (k == 0) break;
        }
        free(buf);
    }
    if (r->limit == 0) {
        ge_ds_cat(err, "archive décompressée trop volumineuse");
        goto out;
    }
    if (!found) {
        st_ds_printf(err, "l'archive ne contient pas %s (édition de cette station)", want);
        goto out;
    }
    ok = true;
out:
    if (!ok) {
        ge_ds_free(bin);
        *bin = (ge_ds){0};
    }
    gz_free(&r->g);
    free(r);
    return ok;
}

/* Essai de l'émulation de read_to_end et io::copy (tailles demandées) : script des longueurs
 * rendues, journal des tailles demandées. */
typedef struct {
    const uint32_t *script;
    size_t n, i;
    uint32_t *log;
    size_t nlog, caplog;
} rte_t;

static ptrdiff_t rte_read(void *ctx, uint8_t *dst, size_t D, const char **err)
{
    (void)err;
    rte_t *t = ctx;
    if (t->nlog < t->caplog) t->log[t->nlog++] = (uint32_t)(D > UINT32_MAX ? UINT32_MAX : D);
    if (t->i >= t->n) return 0;
    size_t k = t->script[t->i++];
    if (k > D) k = D;
    memset(dst, 'a', k);
    return (ptrdiff_t)k;
}

size_t st_mu_rte_sizes(const uint32_t *script, size_t n, size_t cap0, bool copy, uint32_t *log, size_t caplog)
{
    rte_t t = {script, n, 0, log, 0, caplog};
    if (copy) {
        uint8_t buf[8192];
        for (;;) {
            const char *e = nullptr;
            if (rte_read(&t, buf, sizeof buf, &e) <= 0) break;
        }
    } else {
        ge_ds d = {0};
        const char *e = nullptr;
        (void)read_to_end(rte_read, &t, cap0, &d, UINT64_MAX, &e);
        ge_ds_free(&d);
    }
    return t.nlog;
}
