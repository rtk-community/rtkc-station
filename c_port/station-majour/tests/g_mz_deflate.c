/* SPDX-License-Identifier: MIT
 *
 * Port C23 du compresseur deflate de miniz_oxide 0.9.1 (src/deflate/core.rs, stored.rs,
 * stream.rs) et de sa conduite par flate2 1.1.11 (zio::Writer : tampon de sortie de 32 Kio,
 * write_all puis finish), pour que le générateur des entrées de l'oracle des mises à jour
 * (g_majour*.c) refasse au bit près les archives .tar.gz de m_manualupd.rs. Essais seulement :
 * jamais lié à la Station. Emprunt provisoire inscrit à THIRD_PARTY.md (« à remplacer »).
 * Traduction ligne à ligne, mêmes décisions de blocs (y compris celles qui dépendent de la place
 * de sortie), mêmes tables.
 *
 * Mention de droits et licence de miniz_oxide (LICENSE-MIT.md de la crate) :
 *
 * MIT License
 *
 * Copyright 2013-2014 RAD Game Tools and Valve Software
 * Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC
 * Copyright (c) 2017 Frommi
 * Copyright (c) 2017-2024 oyvindln
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 *
 * Conduite par flate2 (zio::Writer) : flate2 1.1.11, licence MIT OR Apache-2.0, choisie ici sous
 * MIT, même texte que ci-dessus avec la mention « Copyright (c) 2014-2026 Alex Crichton ».
 */
#include "g_mz_deflate.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LZ_CODE_BUF_SIZE 65536u
#define LZ_CODE_BUF_MASK (LZ_CODE_BUF_SIZE - 1)
#define OUT_BUF_SIZE ((LZ_CODE_BUF_SIZE * 13) / 10)
#define LZ_DICT_SIZE 32768u
#define LZ_DICT_SIZE_MASK (LZ_DICT_SIZE - 1)
#define MIN_MATCH_LEN 3u
#define MAX_MATCH_LEN 258u
#define LZ_DICT_FULL_SIZE (LZ_DICT_SIZE + MAX_MATCH_LEN - 1 + 1)
#define LZ_HASH_BITS 15
#define LZ_HASH_SHIFT ((LZ_HASH_BITS + 2) / 3)
#define LZ_HASH_SIZE (1u << LZ_HASH_BITS)
#define MAX_PROBES_MASK 0xFFFu
#define LEVEL1_HASH_SIZE_MASK 4095u
#define COMP_FAST_LOOKAHEAD_SIZE 4096u
#define LEN_SYM_OFFSET 256u

#define F_WRITE_ZLIB_HEADER 0x00001000u
#define F_GREEDY_PARSING 0x00004000u
#define F_RLE_MATCHES 0x00010000u
#define F_FILTER_MATCHES 0x00020000u
#define F_FORCE_ALL_STATIC_BLOCKS 0x00040000u
#define F_FORCE_ALL_RAW_BLOCKS 0x00080000u

enum { FL_NONE = 0, FL_PARTIAL = 1, FL_SYNC = 2, FL_FULL = 3, FL_FINISH = 4, FL_PARTIALOPT = 5, FL_SYNCOPT = 6, FL_NOSYNC = 7 };
enum { ST_BADPARAM = -2, ST_PUTBUFFAILED = -1, ST_OKAY = 0, ST_DONE = 1 };

static const uint16_t NUM_PROBES[11] = {0, 1, 6, 32, 16, 32, 128, 256, 512, 768, 1500};
static const uint32_t BITMASKS[17] = {0x0000, 0x0001, 0x0003, 0x0007, 0x000F, 0x001F, 0x003F, 0x007F, 0x00FF,
                                      0x01FF, 0x03FF, 0x07FF, 0x0FFF, 0x1FFF, 0x3FFF, 0x7FFF, 0xFFFF};
static const uint8_t HUFFMAN_LENGTH_ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

static const uint8_t MZ_LEN_SYM[256] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 9, 10, 10, 11, 11, 12, 12,
    13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15, 16, 16, 16, 16,
    17, 17, 17, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 18, 18,
    19, 19, 19, 19, 19, 19, 19, 19, 20, 20, 20, 20, 20, 20, 20, 20,
    21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21,
    22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22,
    23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23,
    24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24,
    25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25,
    25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25, 25,
    26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26,
    26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26,
    27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27,
    27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27,
    28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
    28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 29,
};
static const uint8_t MZ_LEN_EXTRA[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
    4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
    4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
    4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
    4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 0,
};
static const uint8_t MZ_SMALL_DIST_SYM[512] = {
    0, 1, 2, 3, 4, 4, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7,
    8, 8, 8, 8, 8, 8, 8, 8, 9, 9, 9, 9, 9, 9, 9, 9,
    10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
    11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
    14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14,
    14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14,
    14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14,
    14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14,
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
    17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
    17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
    17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
    17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
    17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
    17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
    17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,
};
static const uint8_t MZ_SMALL_DIST_EXTRA[128] = {
    0, 1, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
};
static const uint8_t MZ_LARGE_DIST_SYM[128] = {
    0, 0, 18, 19, 20, 20, 21, 21, 22, 22, 22, 22, 23, 23, 23, 23,
    24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 25,
    26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26, 26,
    27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27, 27,
    28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
    28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
    29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29,
    29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29, 29,
};
static const uint8_t MZ_LARGE_DIST_EXTRA[128] = {
    0, 0, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 10, 10, 10, 10,
    11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
};

/* Une erreur interne (dépassement d'un tampon, que le Rust refuserait par une panique) arrête
 * le générateur : jamais d'octets faux en silence. */
[[noreturn]] static void mz_panne(const char *quoi)
{
    fprintf(stderr, "g_mz_deflate : %s\n", quoi);
    abort();
}

typedef struct {
    uint16_t key, sym_index;
} symfreq;

typedef struct {
    /* LZOxide */
    uint8_t codes[LZ_CODE_BUF_SIZE];
    size_t code_position, flag_position;
    uint32_t total_bytes, num_flags_left;
    /* ParamsOxide */
    uint32_t flags;
    bool greedy_parsing;
    uint32_t block_index;
    uint32_t saved_match_dist, saved_match_len;
    uint8_t saved_lit;
    int flush;
    uint32_t flush_ofs, flush_remaining;
    bool finished;
    size_t src_pos, out_buf_ofs;
    int prev_return_status;
    uint32_t saved_bit_buffer, saved_bits_in;
    uint8_t local_buf[OUT_BUF_SIZE];
    /* HuffmanOxide */
    uint16_t count[3][288];
    uint16_t hcodes[3][288];
    uint8_t code_sizes[3][288];
    /* DictOxide */
    uint32_t max_probes[2];
    uint8_t dict[LZ_DICT_FULL_SIZE];
    uint16_t next[LZ_DICT_SIZE];
    uint16_t hash[LZ_DICT_SIZE];
    size_t code_buf_dict_pos, lookahead_size, lookahead_pos, size;
    uint8_t loop_len;
} mzc;

typedef struct {
    const uint8_t *in;
    size_t in_len;
    uint8_t *out;
    size_t out_len;
} mzcb;

typedef struct {
    uint8_t *inner;
    size_t len, pos;
    bool local;
    uint32_t bit_buffer, bits_in;
} mzout;

typedef struct {
    size_t pos;
    uint32_t bit_buffer, bits_in;
    bool local;
} mzsaved;

/* ---- OutputBufferOxide ---------------------------------------------------------------------- */
static void put_bits(mzout *o, uint32_t bits, uint32_t len)
{
    if (bits > ((1u << len) - 1u)) mz_panne("put_bits");
    o->bit_buffer |= bits << o->bits_in;
    o->bits_in += len;
    while (o->bits_in >= 8) {
        if (o->pos >= o->len) mz_panne("sortie pleine");
        o->inner[o->pos++] = (uint8_t)o->bit_buffer;
        o->bit_buffer >>= 8;
        o->bits_in -= 8;
    }
}
static void put_bits_no_flush(mzout *o, uint32_t bits, uint32_t len)
{
    o->bit_buffer |= bits << o->bits_in;
    o->bits_in += len;
}
static mzsaved save(const mzout *o) { return (mzsaved){o->pos, o->bit_buffer, o->bits_in, o->local}; }
static void load(mzout *o, mzsaved s)
{
    o->pos = s.pos;
    o->bit_buffer = s.bit_buffer;
    o->bits_in = s.bits_in;
    o->local = s.local;
}
static void pad_to_bytes(mzout *o)
{
    if (o->bits_in != 0) put_bits(o, 0, 8 - o->bits_in);
}
static void write_bytes(mzout *o, const uint8_t *b, size_t n)
{
    if (o->pos + n > o->len) mz_panne("sortie pleine");
    memcpy(o->inner + o->pos, b, n);
    o->pos += n;
}

typedef struct {
    uint64_t bit_buffer;
    uint32_t bits_in;
} bitbuf;

static void put_fast(bitbuf *b, uint64_t bits, uint32_t len)
{
    b->bit_buffer |= bits << b->bits_in;
    b->bits_in += len;
}
static bool bb_flush(bitbuf *b, mzout *o)
{
    if (o->pos + 8 > o->len) mz_panne("sortie pleine (8 octets)");
    for (int k = 0; k < 8; k++) o->inner[o->pos + (size_t)k] = (uint8_t)(b->bit_buffer >> (8 * k));
    size_t n = o->pos + (b->bits_in >> 3);
    if (n > o->len) return false;
    o->pos = n;
    b->bit_buffer >>= b->bits_in & ~7u;
    b->bits_in &= 7;
    return true;
}

/* ---- HuffmanOxide ----------------------------------------------------------------------------- */
typedef struct {
    uint32_t z_count;
    uint16_t repeat_count;
    uint8_t prev_code_size;
} rle_t;

static bool pk_write(const uint8_t *src, size_t n, uint8_t *dst, size_t cap, size_t *pos)
{
    if (*pos + n > cap) return false;
    memcpy(dst + *pos, src, n);
    *pos += n;
    return true;
}

static bool rle_prev(rle_t *r, uint8_t *pk, size_t cap, size_t *pp, mzc *d)
{
    uint16_t *counts = d->count[2];
    if (r->repeat_count != 0) {
        if (r->repeat_count < 3) {
            counts[r->prev_code_size] = (uint16_t)(counts[r->prev_code_size] + r->repeat_count);
            uint8_t c[3] = {r->prev_code_size, r->prev_code_size, r->prev_code_size};
            if (!pk_write(c, r->repeat_count, pk, cap, pp)) return false;
        } else {
            counts[16] = (uint16_t)(counts[16] + 1);
            uint8_t c[2] = {16, (uint8_t)(r->repeat_count - 3)};
            if (!pk_write(c, 2, pk, cap, pp)) return false;
        }
        r->repeat_count = 0;
    }
    return true;
}

static bool rle_zero(rle_t *r, uint8_t *pk, size_t cap, size_t *pp, mzc *d)
{
    uint16_t *counts = d->count[2];
    if (r->z_count != 0) {
        if (r->z_count < 3) {
            counts[0] = (uint16_t)(counts[0] + r->z_count);
            static const uint8_t z[3] = {0, 0, 0};
            if (!pk_write(z, r->z_count, pk, cap, pp)) return false;
        } else if (r->z_count <= 10) {
            counts[17] = (uint16_t)(counts[17] + 1);
            uint8_t c[2] = {17, (uint8_t)(r->z_count - 3)};
            if (!pk_write(c, 2, pk, cap, pp)) return false;
        } else {
            counts[18] = (uint16_t)(counts[18] + 1);
            uint8_t c[2] = {18, (uint8_t)(r->z_count - 11)};
            if (!pk_write(c, 2, pk, cap, pp)) return false;
        }
        r->z_count = 0;
    }
    return true;
}

static symfreq *radix_sort_symbols(symfreq *s0, symfreq *s1, size_t n)
{
    size_t hist[2][256];
    memset(hist, 0, sizeof hist);
    for (size_t k = 0; k < n; k++) {
        hist[0][s0[k].key & 0xFF] += 1;
        hist[1][(s0[k].key >> 8) & 0xFF] += 1;
    }
    size_t n_passes = 2;
    if (n == hist[1][0]) n_passes -= 1;
    symfreq *cur = s0, *nw = s1;
    for (size_t pass = 0; pass < n_passes; pass++) {
        size_t offsets[256];
        size_t offset = 0;
        for (size_t i = 0; i < 256; i++) {
            offsets[i] = offset;
            offset += hist[pass][i];
        }
        for (size_t k = 0; k < n; k++) {
            size_t j = (size_t)((cur[k].key >> (pass * 8)) & 0xFF);
            nw[offsets[j]] = cur[k];
            offsets[j] += 1;
        }
        symfreq *t = cur;
        cur = nw;
        nw = t;
    }
    return cur;
}

static void calculate_minimum_redundancy(symfreq *s, size_t n)
{
    if (n == 0) return;
    if (n == 1) {
        s[0].key = 1;
        return;
    }
    s[0].key = (uint16_t)(s[0].key + s[1].key);
    size_t root = 0, leaf = 2;
    for (size_t next = 1; next < n - 1; next++) {
        if (leaf >= n || s[root].key < s[leaf].key) {
            s[next].key = s[root].key;
            s[root].key = (uint16_t)next;
            root += 1;
        } else {
            s[next].key = s[leaf].key;
            leaf += 1;
        }
        if (leaf >= n || (root < next && s[root].key < s[leaf].key)) {
            s[next].key = (uint16_t)(s[next].key + s[root].key);
            s[root].key = (uint16_t)next;
            root += 1;
        } else {
            s[next].key = (uint16_t)(s[next].key + s[leaf].key);
            leaf += 1;
        }
    }
    s[n - 2].key = 0;
    for (size_t next = n - 2; next-- > 0;) s[next].key = (uint16_t)(s[s[next].key].key + 1);
    int avbl = 1, used = 0;
    uint16_t dpth = 0;
    long rootl = (long)n - 2, nextl = (long)n - 1;
    while (avbl > 0) {
        while (rootl >= 0 && s[rootl].key == dpth) {
            used += 1;
            rootl -= 1;
        }
        while (avbl > used) {
            s[nextl].key = dpth;
            nextl -= 1;
            avbl -= 1;
        }
        avbl = 2 * used;
        dpth = (uint16_t)(dpth + 1);
        used = 0;
    }
}

static void enforce_max_code_size(int32_t *num_codes, size_t code_list_len, size_t max_code_size)
{
    if (code_list_len <= 1) return;
    for (size_t i = max_code_size + 1; i <= 32; i++) num_codes[max_code_size] += num_codes[i];
    uint32_t total = 0;
    for (size_t i = 0; i < max_code_size; i++) total += (uint32_t)num_codes[max_code_size - i] << i;
    for (uint32_t it = 1u << max_code_size; it < total; it++) {
        num_codes[max_code_size] -= 1;
        for (size_t i = max_code_size - 1; i >= 1; i--) {
            if (num_codes[i] != 0) {
                num_codes[i] -= 1;
                num_codes[i + 1] += 2;
                break;
            }
        }
    }
}

static void optimize_table(mzc *d, size_t t, size_t table_len, size_t code_size_limit, bool static_table)
{
    int32_t num_codes[33] = {0};
    uint32_t next_code[16] = {0};
    if (static_table) {
        for (size_t i = 0; i < table_len; i++) num_codes[d->code_sizes[t][i]] += 1;
    } else {
        symfreq s0[288], s1[288];
        memset(s0, 0, sizeof s0);
        memset(s1, 0, sizeof s1);
        size_t used = 0;
        for (size_t i = 0; i < table_len; i++) {
            if (d->count[t][i] != 0) s0[used++] = (symfreq){d->count[t][i], (uint16_t)i};
        }
        symfreq *s = radix_sort_symbols(s0, s1, used);
        calculate_minimum_redundancy(s, used);
        for (size_t k = 0; k < used; k++) num_codes[s[k].key] += 1;
        enforce_max_code_size(num_codes, used, code_size_limit);
        memset(d->code_sizes[t], 0, sizeof d->code_sizes[t]);
        memset(d->hcodes[t], 0, sizeof d->hcodes[t]);
        size_t last = used;
        for (size_t i = 1; i <= code_size_limit; i++) {
            size_t first = last - (size_t)num_codes[i];
            for (size_t k = first; k < last; k++) d->code_sizes[t][s[k].sym_index] = (uint8_t)i;
            last = first;
        }
    }
    int32_t j = 0;
    next_code[1] = 0;
    for (size_t i = 2; i <= code_size_limit; i++) {
        j = (j + num_codes[i - 1]) << 1;
        next_code[i] = (uint32_t)j;
    }
    for (size_t i = 0; i < table_len; i++) {
        uint8_t cs = d->code_sizes[t][i];
        if (cs == 0) continue;
        uint32_t code = next_code[cs];
        next_code[cs] += 1;
        uint16_t c = (uint16_t)code, r = 0;
        for (int b = 0; b < 16; b++) r = (uint16_t)(r | (((c >> b) & 1u) << (15 - b)));
        d->hcodes[t][i] = (uint16_t)(r >> (16 - cs));
    }
}

static void start_static_block(mzc *d, mzout *o)
{
    memset(d->code_sizes[0], 8, 144);
    memset(d->code_sizes[0] + 144, 9, 112);
    memset(d->code_sizes[0] + 256, 7, 24);
    memset(d->code_sizes[0] + 280, 8, 8);
    memset(d->code_sizes[1], 5, 32);
    optimize_table(d, 0, 288, 15, true);
    optimize_table(d, 1, 32, 15, true);
    put_bits(o, 1, 2);
}

static bool start_dynamic_block(mzc *d, mzout *o)
{
    d->count[0][256] = 1;
    optimize_table(d, 0, 288, 15, false);
    optimize_table(d, 1, 32, 15, false);
    size_t z = 0;
    for (size_t i = 285; i >= 257 && d->code_sizes[0][i] == 0; i--) z++;
    size_t num_lit_codes = 286 - z;
    z = 0;
    for (size_t i = 29; i >= 1 && d->code_sizes[1][i] == 0; i--) z++;
    size_t num_dist_codes = 30 - z;
    uint8_t to_pack[320] = {0}, packed[320] = {0};
    size_t total = num_lit_codes + num_dist_codes;
    memcpy(to_pack, d->code_sizes[0], num_lit_codes);
    memcpy(to_pack + num_lit_codes, d->code_sizes[1], num_dist_codes);
    rle_t r = {0, 0, 0xFF};
    memset(d->count[2], 0, 19 * sizeof(uint16_t));
    size_t pp = 0;
    for (size_t k = 0; k < total; k++) {
        uint8_t cs = to_pack[k];
        if (cs == 0) {
            if (!rle_prev(&r, packed, sizeof packed, &pp, d)) return false;
            r.z_count += 1;
            if (r.z_count == 138 && !rle_zero(&r, packed, sizeof packed, &pp, d)) return false;
        } else {
            if (!rle_zero(&r, packed, sizeof packed, &pp, d)) return false;
            if (cs != r.prev_code_size) {
                if (!rle_prev(&r, packed, sizeof packed, &pp, d)) return false;
                d->count[2][cs] = (uint16_t)(d->count[2][cs] + 1);
                if (!pk_write(&cs, 1, packed, sizeof packed, &pp)) return false;
            } else {
                r.repeat_count += 1;
                if (r.repeat_count == 6 && !rle_prev(&r, packed, sizeof packed, &pp, d)) return false;
            }
        }
        r.prev_code_size = cs;
    }
    if (r.repeat_count != 0) {
        if (!rle_prev(&r, packed, sizeof packed, &pp, d)) return false;
    } else {
        if (!rle_zero(&r, packed, sizeof packed, &pp, d)) return false;
    }
    optimize_table(d, 2, 19, 7, false);
    put_bits_no_flush(o, 2, 2);
    put_bits_no_flush(o, (uint32_t)(num_lit_codes - 257), 5);
    put_bits_no_flush(o, (uint32_t)(num_dist_codes - 1), 5);
    size_t zz = 0;
    for (size_t k = 19; k-- > 0 && d->code_sizes[2][HUFFMAN_LENGTH_ORDER[k]] == 0;) zz++;
    if (zz > 18) mz_panne("longueurs de codes");
    size_t nbl = 18 - zz;
    nbl = nbl + 1 > 4 ? nbl + 1 : 4;
    put_bits(o, (uint32_t)nbl - 4, 4);
    for (size_t k = 0; k < nbl; k++) put_bits(o, d->code_sizes[2][HUFFMAN_LENGTH_ORDER[k]], 3);
    size_t idx = 0;
    while (idx < pp) {
        size_t code = packed[idx++];
        if (code >= 19) mz_panne("code des longueurs");
        put_bits(o, d->hcodes[2][code], d->code_sizes[2][code]);
        if (code >= 16) {
            static const uint32_t EX[3] = {2, 3, 7};
            put_bits(o, packed[idx], EX[code - 16]);
            idx += 1;
        }
    }
    return true;
}

/* ---- DictOxide -------------------------------------------------------------------------------- */
static uint16_t rd16(const mzc *d, size_t pos)
{
    if (pos + 1 >= LZ_DICT_FULL_SIZE) mz_panne("lecture du dictionnaire");
    return (uint16_t)(d->dict[pos] | (d->dict[pos + 1] << 8));
}
static uint32_t rd32(const mzc *d, size_t pos)
{
    pos &= LZ_DICT_SIZE_MASK;
    return (uint32_t)d->dict[pos] | ((uint32_t)d->dict[pos + 1] << 8) | ((uint32_t)d->dict[pos + 2] << 16) |
           ((uint32_t)d->dict[pos + 3] << 24);
}
static uint64_t rd64(const mzc *d, size_t pos)
{
    pos &= LZ_DICT_SIZE_MASK;
    uint64_t v = 0;
    for (int k = 7; k >= 0; k--) v = (v << 8) | d->dict[pos + (size_t)k];
    return v;
}

static void find_match(const mzc *d, size_t lookahead_pos, size_t max_dist, uint32_t max_match_len,
                       uint32_t *pdist, uint32_t *plen)
{
    uint32_t match_dist = *pdist, match_len = *plen;
    if (max_match_len > MAX_MATCH_LEN) max_match_len = MAX_MATCH_LEN;
    if (match_len < 1) match_len = 1;
    if (max_match_len <= match_len) goto fin;
    size_t pos = lookahead_pos & LZ_DICT_SIZE_MASK;
    size_t probe_pos = pos;
    uint32_t num_probes_left = match_len < 32 ? d->max_probes[0] : d->max_probes[1];
    uint16_t c01 = rd16(d, pos + match_len - 1);
    uint16_t s01 = rd16(d, pos);
    for (;;) {
        size_t dist = 0;
        for (;;) {
            num_probes_left -= 1;
            if (num_probes_left == 0) goto fin;
            int k;
            for (k = 0; k < 3; k++) {
                size_t next_probe_pos = d->next[probe_pos];
                dist = (lookahead_pos - next_probe_pos) & 0xFFFF;
                if (next_probe_pos == 0 || dist > max_dist || (size_t)match_len - 1 >= MAX_MATCH_LEN) goto fin;
                probe_pos = next_probe_pos & LZ_DICT_SIZE_MASK;
                if (rd16(d, probe_pos + match_len - 1) == c01) break;
            }
            if (k < 3) break;
        }
        if (dist == 0) goto fin;
        if (rd16(d, probe_pos) != s01) continue;
        size_t p = pos + 2, q = probe_pos + 2;
        bool suite = false;
        for (int it = 0; it < (int)d->loop_len; it++) {
            uint64_t x = rd64(d, p) ^ rd64(d, q);
            if (x == 0) {
                p += 8;
                q += 8;
            } else {
                unsigned tz = (unsigned)__builtin_ctzll(x);
                size_t probe_len = p - pos + (tz >> 3);
                if (probe_len > match_len) {
                    match_dist = (uint32_t)dist;
                    match_len = probe_len < max_match_len ? (uint32_t)probe_len : max_match_len;
                    if (match_len >= max_match_len) goto fin;
                    size_t a = pos + match_len;
                    c01 = rd16(d, a ? a - 1 : 0);
                }
                suite = true;
                break;
            }
        }
        if (suite) continue;
        *pdist = (uint32_t)dist;
        *plen = max_match_len < MAX_MATCH_LEN ? max_match_len : MAX_MATCH_LEN;
        return;
    }
fin:
    *pdist = match_dist;
    *plen = match_len;
}

/* ---- LZOxide ------------------------------------------------------------------------------------ */
static void write_code(mzc *d, uint8_t v)
{
    d->codes[(uint16_t)d->code_position] = v;
    d->code_position += 1;
}
static uint8_t *get_flag(mzc *d) { return &d->codes[(uint16_t)d->flag_position]; }
static void init_flag(mzc *d)
{
    if (d->num_flags_left == 8) {
        *get_flag(d) = 0;
        d->code_position -= 1;
    } else {
        *get_flag(d) = (uint8_t)(*get_flag(d) >> d->num_flags_left);
    }
}
static void plant_flag(mzc *d)
{
    d->flag_position = d->code_position;
    d->code_position += 1;
}
static void consume_flag(mzc *d)
{
    d->num_flags_left -= 1;
    if (d->num_flags_left == 0) {
        d->num_flags_left = 8;
        plant_flag(d);
    }
}

static bool compress_lz_codes(mzc *d, mzout *o, size_t used_len)
{
    uint32_t flags = 1;
    bitbuf bb = {o->bit_buffer, o->bits_in};
    if (used_len > LZ_CODE_BUF_SIZE) used_len = LZ_CODE_BUF_SIZE;
    const uint8_t *buf = d->codes;
    size_t i = 0;
    while (i < used_len) {
        if (flags == 1) {
            flags = (uint32_t)buf[i] | 0x100;
            i += 1;
        }
        if ((flags & 1) == 1) {
            flags >>= 1;
            size_t match_len = buf[i & LZ_CODE_BUF_MASK];
            uint16_t match_dist =
                (uint16_t)(buf[(i + 1) & LZ_CODE_BUF_MASK] | (buf[(i + 2) & LZ_CODE_BUF_MASK] << 8));
            i += 3;
            size_t len_sym = (size_t)(MZ_LEN_SYM[match_len] & 31) + LEN_SYM_OFFSET;
            put_fast(&bb, d->hcodes[0][len_sym], d->code_sizes[0][len_sym]);
            put_fast(&bb, (uint64_t)match_len & BITMASKS[MZ_LEN_EXTRA[match_len] & 7], MZ_LEN_EXTRA[match_len]);
            size_t sym, nxb;
            if (match_dist < 512) {
                sym = MZ_SMALL_DIST_SYM[match_dist];
                nxb = MZ_SMALL_DIST_EXTRA[match_dist >> 2];
            } else {
                sym = MZ_LARGE_DIST_SYM[match_dist >> 8];
                nxb = MZ_LARGE_DIST_EXTRA[match_dist >> 8];
            }
            put_fast(&bb, d->hcodes[1][sym], d->code_sizes[1][sym]);
            put_fast(&bb, (uint64_t)match_dist & BITMASKS[nxb & 15], (uint32_t)nxb);
        } else {
            for (int k = 0; k < 3; k++) {
                flags >>= 1;
                uint8_t lit = buf[i & LZ_CODE_BUF_MASK];
                i += 1;
                put_fast(&bb, d->hcodes[0][lit], d->code_sizes[0][lit]);
                if ((flags & 1) == 1 || i >= used_len) break;
            }
        }
        if (!bb_flush(&bb, o)) return false;
    }
    o->bits_in = 0;
    o->bit_buffer = 0;
    while (bb.bits_in != 0) {
        uint32_t n = bb.bits_in < 16 ? bb.bits_in : 16;
        put_bits(o, (uint32_t)bb.bit_buffer & BITMASKS[n], n);
        bb.bit_buffer >>= n;
        bb.bits_in -= n;
    }
    put_bits(o, d->hcodes[0][256], d->code_sizes[0][256]);
    return true;
}

static bool compress_block(mzc *d, mzout *o, bool static_block)
{
    if (static_block) {
        start_static_block(d, o);
    } else if (!start_dynamic_block(d, o)) {
        return false;
    }
    return compress_lz_codes(d, o, d->code_position);
}

/* Rend flush_remaining (>= 0), ou *err (Err de Rust). */
static int cb_flush_output(mzcb *cb, mzsaved s, mzc *d)
{
    if (s.pos == 0) return (int)d->flush_remaining;
    if (s.local) {
        size_t room = cb->out_len - d->out_buf_ofs;
        size_t n = s.pos < room ? s.pos : room;
        memcpy(cb->out + d->out_buf_ofs, d->local_buf, n);
        d->out_buf_ofs += n;
        if (s.pos != n) {
            d->flush_ofs = (uint32_t)n;
            d->flush_remaining = (uint32_t)(s.pos - n);
        }
    } else {
        d->out_buf_ofs += s.pos;
    }
    return (int)d->flush_remaining;
}

static int flush_block(mzc *d, mzcb *cb, int flush, bool *err)
{
    *err = false;
    mzout o;
    size_t buf_len = OUT_BUF_SIZE - 16;
    if (cb->out_len - d->out_buf_ofs >= OUT_BUF_SIZE) {
        o = (mzout){cb->out + d->out_buf_ofs, buf_len, 0, false, 0, 0};
    } else {
        o = (mzout){d->local_buf, buf_len, 0, true, 0, 0};
    }
    o.bit_buffer = d->saved_bit_buffer;
    o.bits_in = d->saved_bits_in;
    if ((d->flags & F_WRITE_ZLIB_HEADER) && d->block_index == 0) mz_panne("en-tête zlib non porté");
    if (d->total_bytes > 0 || flush == FL_FINISH) {
        bool use_raw = (d->flags & F_FORCE_ALL_RAW_BLOCKS) && (d->lookahead_pos - d->code_buf_dict_pos) <= d->size;
        d->flush_ofs = 0;
        d->flush_remaining = 0;
        init_flag(d);
        put_bits(&o, flush == FL_FINISH, 1);
        mzsaved sv = save(&o);
        bool comp_success = false;
        if (!use_raw) {
            bool use_static = (d->flags & F_FORCE_ALL_STATIC_BLOCKS) || d->total_bytes < 48;
            if (!compress_block(d, &o, use_static)) {
                *err = true;
                return -1;
            }
            comp_success = true;
        }
        bool expanded = d->total_bytes > 32 && (o.pos - sv.pos + 1 >= d->total_bytes) &&
                        (d->lookahead_pos - d->code_buf_dict_pos <= d->size);
        if (use_raw || expanded) {
            load(&o, sv);
            put_bits(&o, 0, 2);
            pad_to_bytes(&o);
            put_bits(&o, d->total_bytes & 0xFFFF, 16);
            put_bits(&o, ~d->total_bytes & 0xFFFF, 16);
            size_t start = d->code_buf_dict_pos & LZ_DICT_SIZE_MASK;
            size_t end = (d->code_buf_dict_pos + d->total_bytes) & LZ_DICT_SIZE_MASK;
            if (start < end) {
                write_bytes(&o, d->dict + start, end - start);
            } else if (d->total_bytes > 0) {
                write_bytes(&o, d->dict + start, LZ_DICT_SIZE - start);
                write_bytes(&o, d->dict, end);
            }
        } else if (!comp_success) {
            load(&o, sv);
            if (!compress_block(d, &o, true)) {
                *err = true;
                return -1;
            }
        }
    }
    switch (flush) {
    case FL_FINISH:
        pad_to_bytes(&o);
        break;
    case FL_PARTIAL:
        put_bits(&o, 2, 10);
        break;
    case FL_PARTIALOPT:
        if (o.bits_in != 0) put_bits(&o, 2, 10);
        break;
    case FL_SYNC:
    case FL_FULL:
        put_bits(&o, 0, 3);
        pad_to_bytes(&o);
        put_bits(&o, 0, 16);
        put_bits(&o, 0xFFFF, 16);
        break;
    case FL_SYNCOPT:
        if (o.bits_in != 0) {
            put_bits(&o, 0, 3);
            pad_to_bytes(&o);
            put_bits(&o, 0, 16);
            put_bits(&o, 0xFFFF, 16);
        }
        break;
    default:
        break;
    }
    memset(d->count[0], 0, 288 * sizeof(uint16_t));
    memset(d->count[1], 0, 32 * sizeof(uint16_t));
    d->code_position = 1;
    d->flag_position = 0;
    d->num_flags_left = 8;
    d->code_buf_dict_pos += d->total_bytes;
    d->total_bytes = 0;
    d->block_index += 1;
    mzsaved sv = save(&o);
    d->saved_bit_buffer = sv.bit_buffer;
    d->saved_bits_in = sv.bits_in;
    return cb_flush_output(cb, sv, d);
}

static void record_literal(mzc *d, uint8_t lit)
{
    d->total_bytes += 1;
    write_code(d, lit);
    *get_flag(d) = (uint8_t)(*get_flag(d) >> 1);
    consume_flag(d);
    d->count[0][lit] = (uint16_t)(d->count[0][lit] + 1);
}

static void record_match(mzc *d, uint32_t match_len, uint32_t match_dist)
{
    d->total_bytes += match_len;
    match_dist -= 1;
    uint8_t ml = (uint8_t)(match_len - MIN_MATCH_LEN);
    write_code(d, ml);
    write_code(d, (uint8_t)match_dist);
    write_code(d, (uint8_t)(match_dist >> 8));
    *get_flag(d) = (uint8_t)(*get_flag(d) >> 1);
    *get_flag(d) |= 0x80;
    consume_flag(d);
    size_t symbol = match_dist < 512 ? MZ_SMALL_DIST_SYM[match_dist] : MZ_LARGE_DIST_SYM[(match_dist >> 8) & 127];
    d->count[1][symbol] = (uint16_t)(d->count[1][symbol] + 1);
    size_t ls = (size_t)(MZ_LEN_SYM[ml] & 31) + LEN_SYM_OFFSET;
    d->count[0][ls] = (uint16_t)(d->count[0][ls] + 1);
}

static uint16_t update_hash(uint16_t h, uint8_t b) { return (uint16_t)(((h << LZ_HASH_SHIFT) ^ b) & (LZ_HASH_SIZE - 1)); }

static bool compress_normal(mzc *d, mzcb *cb)
{
    const uint8_t *in = cb->in;
    size_t in_len = cb->in_len;
    size_t src_pos = d->src_pos;
    size_t lookahead_size = d->lookahead_size;
    size_t lookahead_pos = d->lookahead_pos;
    uint8_t saved_lit = d->saved_lit;
    uint32_t saved_match_dist = d->saved_match_dist;
    uint32_t saved_match_len = d->saved_match_len;

    while (src_pos < in_len || (d->flush != FL_NONE && lookahead_size != 0)) {
        size_t left = in_len - src_pos;
        size_t num = left < MAX_MATCH_LEN - lookahead_size ? left : MAX_MATCH_LEN - lookahead_size;
        const uint8_t *bytes = in + src_pos;
        if (lookahead_size + d->size >= MIN_MATCH_LEN - 1 && num > 0) {
            size_t dst_pos = (lookahead_pos + lookahead_size) & LZ_DICT_SIZE_MASK;
            size_t ins_pos = lookahead_pos + lookahead_size - 2;
            uint16_t hash = update_hash(d->dict[ins_pos & LZ_DICT_SIZE_MASK], d->dict[(ins_pos + 1) & LZ_DICT_SIZE_MASK]);
            lookahead_size += num;
            for (size_t k = 0; k < num; k++) {
                uint8_t c = bytes[k];
                d->dict[dst_pos] = c;
                if (dst_pos < MAX_MATCH_LEN - 1) d->dict[LZ_DICT_SIZE + dst_pos] = c;
                hash = update_hash(hash, c);
                d->next[ins_pos & LZ_DICT_SIZE_MASK] = d->hash[hash];
                d->hash[hash] = (uint16_t)ins_pos;
                dst_pos = (dst_pos + 1) & LZ_DICT_SIZE_MASK;
                ins_pos += 1;
            }
            src_pos += num;
        } else {
            for (size_t k = 0; k < num; k++) {
                uint8_t c = bytes[k];
                size_t dst_pos = (lookahead_pos + lookahead_size) & LZ_DICT_SIZE_MASK;
                d->dict[dst_pos] = c;
                if (dst_pos < MAX_MATCH_LEN - 1) d->dict[LZ_DICT_SIZE + dst_pos] = c;
                lookahead_size += 1;
                if (lookahead_size + d->size >= MIN_MATCH_LEN) {
                    size_t ins_pos = lookahead_pos + lookahead_size - 3;
                    uint32_t hash = (((uint32_t)d->dict[ins_pos & LZ_DICT_SIZE_MASK] << (LZ_HASH_SHIFT * 2)) ^
                                     (((uint32_t)d->dict[(ins_pos + 1) & LZ_DICT_SIZE_MASK] << LZ_HASH_SHIFT) ^ c)) &
                                    (LZ_HASH_SIZE - 1);
                    d->next[ins_pos & LZ_DICT_SIZE_MASK] = d->hash[hash];
                    d->hash[hash] = (uint16_t)ins_pos;
                }
            }
            src_pos += num;
        }
        d->size = LZ_DICT_SIZE - lookahead_size < d->size ? LZ_DICT_SIZE - lookahead_size : d->size;
        if (d->flush == FL_NONE && lookahead_size < MAX_MATCH_LEN) break;

        size_t len_to_move = 1;
        uint32_t cur_match_dist = 0;
        uint32_t cur_match_len = saved_match_len != 0 ? saved_match_len : MIN_MATCH_LEN - 1;
        size_t cur_pos = lookahead_pos & LZ_DICT_SIZE_MASK;
        if (d->flags & F_RLE_MATCHES) {
            mz_panne("RLE non porté");
        } else {
            find_match(d, lookahead_pos, d->size, (uint32_t)lookahead_size, &cur_match_dist, &cur_match_len);
        }
        bool far_and_small = cur_match_len == MIN_MATCH_LEN && cur_match_dist >= 8 * 1024;
        bool filter_small = (d->flags & F_FILTER_MATCHES) && cur_match_len <= 5;
        if (far_and_small || filter_small || cur_pos == (size_t)cur_match_dist) {
            cur_match_dist = 0;
            cur_match_len = 0;
        }
        if (saved_match_len != 0) {
            if (cur_match_len > saved_match_len) {
                record_literal(d, saved_lit);
                if (cur_match_len >= 128) {
                    record_match(d, cur_match_len, cur_match_dist);
                    saved_match_len = 0;
                    len_to_move = cur_match_len;
                } else {
                    saved_lit = d->dict[cur_pos];
                    saved_match_dist = cur_match_dist;
                    saved_match_len = cur_match_len;
                }
            } else {
                record_match(d, saved_match_len, saved_match_dist);
                len_to_move = saved_match_len - 1;
                saved_match_len = 0;
            }
        } else if (cur_match_dist == 0) {
            record_literal(d, d->dict[cur_pos < LZ_DICT_FULL_SIZE - 1 ? cur_pos : LZ_DICT_FULL_SIZE - 1]);
        } else if (d->greedy_parsing || (d->flags & F_RLE_MATCHES) || cur_match_len >= 128) {
            record_match(d, cur_match_len, cur_match_dist);
            len_to_move = cur_match_len;
        } else {
            saved_lit = d->dict[cur_pos < LZ_DICT_FULL_SIZE - 1 ? cur_pos : LZ_DICT_FULL_SIZE - 1];
            saved_match_dist = cur_match_dist;
            saved_match_len = cur_match_len;
        }
        lookahead_pos += len_to_move;
        if (lookahead_size < len_to_move) mz_panne("lookahead");
        lookahead_size -= len_to_move;
        d->size = d->size + len_to_move < LZ_DICT_SIZE ? d->size + len_to_move : LZ_DICT_SIZE;

        bool lz_buf_tight = d->code_position > LZ_CODE_BUF_SIZE - 8;
        bool fat = ((d->code_position * 115) >> 7) >= (size_t)d->total_bytes;
        bool buf_fat = d->total_bytes > 31 * 1024 && fat;
        if (lz_buf_tight || buf_fat) {
            d->src_pos = src_pos;
            d->lookahead_size = lookahead_size;
            d->lookahead_pos = lookahead_pos;
            bool err;
            int n = flush_block(d, cb, FL_NONE, &err);
            if (err) n = ST_PUTBUFFAILED;
            if (n != 0) {
                d->saved_lit = saved_lit;
                d->saved_match_dist = saved_match_dist;
                d->saved_match_len = saved_match_len;
                return n > 0;
            }
        }
    }
    d->src_pos = src_pos;
    d->lookahead_size = lookahead_size;
    d->lookahead_pos = lookahead_pos;
    d->saved_lit = saved_lit;
    d->saved_match_dist = saved_match_dist;
    d->saved_match_len = saved_match_len;
    return true;
}

static bool compress_fast(mzc *d, mzcb *cb)
{
    size_t src_pos = d->src_pos;
    size_t lookahead_size = d->lookahead_size;
    size_t lookahead_pos = d->lookahead_pos;
    size_t cur_pos = lookahead_pos & LZ_DICT_SIZE_MASK;
    const uint8_t *in = cb->in;
    size_t in_len = cb->in_len;

    while (src_pos < in_len || (d->flush != FL_NONE && lookahead_size > 0)) {
        size_t dst_pos = (lookahead_pos + lookahead_size) & LZ_DICT_SIZE_MASK;
        size_t num = in_len - src_pos < COMP_FAST_LOOKAHEAD_SIZE - lookahead_size ? in_len - src_pos
                                                                                   : COMP_FAST_LOOKAHEAD_SIZE - lookahead_size;
        lookahead_size += num;
        while (num != 0) {
            size_t n = LZ_DICT_SIZE - dst_pos < num ? LZ_DICT_SIZE - dst_pos : num;
            memcpy(d->dict + dst_pos, in + src_pos, n);
            if (dst_pos < MAX_MATCH_LEN - 1) {
                size_t m = n < MAX_MATCH_LEN - 1 - dst_pos ? n : MAX_MATCH_LEN - 1 - dst_pos;
                memcpy(d->dict + dst_pos + LZ_DICT_SIZE, in + src_pos, m);
            }
            src_pos += n;
            dst_pos = (dst_pos + n) & LZ_DICT_SIZE_MASK;
            num -= n;
        }
        d->size = LZ_DICT_SIZE - lookahead_size < d->size ? LZ_DICT_SIZE - lookahead_size : d->size;
        if (d->flush == FL_NONE && lookahead_size < COMP_FAST_LOOKAHEAD_SIZE) break;

        while (lookahead_size >= 4) {
            uint32_t cur_match_len = 1;
            uint32_t first_trigram = rd32(d, cur_pos) & 0xFFFFFF;
            uint32_t hash = (first_trigram ^ (first_trigram >> (24 - (LZ_HASH_BITS - 8)))) & LEVEL1_HASH_SIZE_MASK;
            size_t probe_pos = d->hash[hash];
            d->hash[hash] = (uint16_t)lookahead_pos;
            uint16_t cur_match_dist = (uint16_t)(lookahead_pos - probe_pos);
            if ((size_t)cur_match_dist <= d->size) {
                probe_pos &= LZ_DICT_SIZE_MASK;
                uint32_t trigram = rd32(d, probe_pos) & 0xFFFFFF;
                if (first_trigram == trigram) {
                    size_t p = cur_pos + 3, q = probe_pos + 3;
                    bool trouve = false;
                    for (int it = 0; it < 32; it++) {
                        uint64_t x = rd64(d, p) ^ rd64(d, q);
                        if (x == 0) {
                            p += 8;
                            q += 8;
                        } else {
                            unsigned tz = (unsigned)__builtin_ctzll(x);
                            cur_match_len = (uint32_t)p - (uint32_t)cur_pos + (tz >> 3);
                            trouve = true;
                            break;
                        }
                    }
                    if (!trouve) cur_match_len = cur_match_dist == 0 ? 0 : MAX_MATCH_LEN;
                    if (cur_match_len < MIN_MATCH_LEN || (cur_match_len == MIN_MATCH_LEN && cur_match_dist >= 8 * 1024)) {
                        uint8_t lit = (uint8_t)first_trigram;
                        cur_match_len = 1;
                        write_code(d, lit);
                        *get_flag(d) = (uint8_t)(*get_flag(d) >> 1);
                        d->count[0][lit] = (uint16_t)(d->count[0][lit] + 1);
                    } else {
                        if (cur_match_len > lookahead_size) cur_match_len = (uint32_t)lookahead_size;
                        cur_match_dist = (uint16_t)(cur_match_dist - 1);
                        write_code(d, (uint8_t)(cur_match_len - MIN_MATCH_LEN));
                        write_code(d, (uint8_t)cur_match_dist);
                        write_code(d, (uint8_t)(cur_match_dist >> 8));
                        *get_flag(d) = (uint8_t)(*get_flag(d) >> 1);
                        *get_flag(d) |= 0x80;
                        size_t s = cur_match_dist < 512 ? MZ_SMALL_DIST_SYM[cur_match_dist]
                                                        : MZ_LARGE_DIST_SYM[cur_match_dist >> 8];
                        d->count[1][s] = (uint16_t)(d->count[1][s] + 1);
                        size_t ls = (size_t)(MZ_LEN_SYM[(cur_match_len - MIN_MATCH_LEN) & 255] & 31) + LEN_SYM_OFFSET;
                        d->count[0][ls] = (uint16_t)(d->count[0][ls] + 1);
                    }
                } else {
                    write_code(d, (uint8_t)first_trigram);
                    *get_flag(d) = (uint8_t)(*get_flag(d) >> 1);
                    d->count[0][(uint8_t)first_trigram] = (uint16_t)(d->count[0][(uint8_t)first_trigram] + 1);
                }
                consume_flag(d);
                d->total_bytes += cur_match_len;
                lookahead_pos += cur_match_len;
                d->size = d->size + cur_match_len < LZ_DICT_SIZE ? d->size + cur_match_len : LZ_DICT_SIZE;
                cur_pos = (cur_pos + cur_match_len) & LZ_DICT_SIZE_MASK;
                lookahead_size -= cur_match_len;
                if (d->code_position > LZ_CODE_BUF_SIZE - 8) {
                    d->lookahead_size = lookahead_size;
                    d->lookahead_pos = lookahead_pos;
                    bool err;
                    int n = flush_block(d, cb, FL_NONE, &err);
                    if (err) {
                        d->src_pos = src_pos;
                        d->prev_return_status = ST_PUTBUFFAILED;
                        return false;
                    }
                    if (n != 0) {
                        d->src_pos = src_pos;
                        return n > 0;
                    }
                    lookahead_size = d->lookahead_size;
                    lookahead_pos = d->lookahead_pos;
                }
            }
        }
        while (lookahead_size != 0) {
            uint8_t lit = d->dict[cur_pos];
            d->total_bytes += 1;
            write_code(d, lit);
            *get_flag(d) = (uint8_t)(*get_flag(d) >> 1);
            consume_flag(d);
            d->count[0][lit] = (uint16_t)(d->count[0][lit] + 1);
            lookahead_pos += 1;
            d->size = d->size + 1 < LZ_DICT_SIZE ? d->size + 1 : LZ_DICT_SIZE;
            cur_pos = (cur_pos + 1) & LZ_DICT_SIZE_MASK;
            lookahead_size -= 1;
            if (d->code_position > LZ_CODE_BUF_SIZE - 8) {
                d->lookahead_size = lookahead_size;
                d->lookahead_pos = lookahead_pos;
                bool err;
                int n = flush_block(d, cb, FL_NONE, &err);
                if (err) {
                    d->prev_return_status = ST_PUTBUFFAILED;
                    d->src_pos = src_pos;
                    return false;
                }
                if (n != 0) {
                    d->src_pos = src_pos;
                    return n > 0;
                }
                lookahead_size = d->lookahead_size;
                lookahead_pos = d->lookahead_pos;
            }
        }
    }
    d->src_pos = src_pos;
    d->lookahead_size = lookahead_size;
    d->lookahead_pos = lookahead_pos;
    return true;
}

static bool compress_stored(mzc *d, mzcb *cb)
{
    const uint8_t *in = cb->in;
    size_t in_len = cb->in_len;
    d->saved_match_len = 0;
    uint32_t bytes_written = d->total_bytes;
    size_t src_pos = d->src_pos;
    size_t lookahead_size = d->lookahead_size;
    size_t lookahead_pos = d->lookahead_pos;
    while (src_pos < in_len || (d->flush != FL_NONE && lookahead_size != 0)) {
        size_t left = in_len - src_pos;
        size_t num = left < MAX_MATCH_LEN - lookahead_size ? left : MAX_MATCH_LEN - lookahead_size;
        if (lookahead_size + d->size >= MIN_MATCH_LEN - 1 && num > 0) {
            size_t dst_pos = (lookahead_pos + lookahead_size) & LZ_DICT_SIZE_MASK;
            lookahead_size += num;
            for (size_t k = 0; k < num; k++) {
                uint8_t c = in[src_pos + k];
                d->dict[dst_pos] = c;
                if (dst_pos < MAX_MATCH_LEN - 1) d->dict[LZ_DICT_SIZE + dst_pos] = c;
                dst_pos = (dst_pos + 1) & LZ_DICT_SIZE_MASK;
            }
        } else {
            for (size_t k = 0; k < num; k++) {
                uint8_t c = in[src_pos + k];
                size_t dst_pos = (lookahead_pos + lookahead_size) & LZ_DICT_SIZE_MASK;
                d->dict[dst_pos] = c;
                if (dst_pos < MAX_MATCH_LEN - 1) d->dict[LZ_DICT_SIZE + dst_pos] = c;
                lookahead_size += 1;
            }
        }
        src_pos += num;
        d->size = LZ_DICT_SIZE - lookahead_size < d->size ? LZ_DICT_SIZE - lookahead_size : d->size;
        if (d->flush == FL_NONE && lookahead_size < MAX_MATCH_LEN) break;
        bytes_written += 1;
        lookahead_pos += 1;
        lookahead_size -= 1;
        d->size = d->size + 1 < LZ_DICT_SIZE ? d->size + 1 : LZ_DICT_SIZE;
        if (bytes_written > 31 * 1024) {
            d->total_bytes = bytes_written;
            d->src_pos = src_pos;
            d->lookahead_size = lookahead_size;
            d->lookahead_pos = lookahead_pos;
            bool err;
            int n = flush_block(d, cb, FL_NONE, &err);
            if (err) n = ST_PUTBUFFAILED;
            if (n != 0) return n > 0;
            bytes_written = d->total_bytes;
        }
    }
    d->total_bytes = bytes_written;
    d->src_pos = src_pos;
    d->lookahead_size = lookahead_size;
    d->lookahead_pos = lookahead_pos;
    return true;
}

typedef struct {
    int status;
    size_t in, out;
} mzres;

static mzres flush_output_buffer(mzcb *cb, mzc *d)
{
    mzres r = {ST_OKAY, d->src_pos, 0};
    size_t room = cb->out_len - d->out_buf_ofs;
    size_t n = room < d->flush_remaining ? room : d->flush_remaining;
    if (n != 0) memcpy(cb->out + d->out_buf_ofs, d->local_buf + d->flush_ofs, n);
    d->flush_ofs += (uint32_t)n;
    d->flush_remaining -= (uint32_t)n;
    d->out_buf_ofs += n;
    r.out = d->out_buf_ofs;
    if (d->finished && d->flush_remaining == 0) r.status = ST_DONE;
    return r;
}

static mzres compress_inner(mzc *d, mzcb *cb, int flush)
{
    d->out_buf_ofs = 0;
    d->src_pos = 0;
    bool prev_ok = d->prev_return_status == ST_OKAY;
    bool flush_finish_once = d->flush != FL_FINISH || flush == FL_FINISH;
    d->flush = flush;
    if (!prev_ok || !flush_finish_once) {
        d->prev_return_status = ST_BADPARAM;
        return (mzres){ST_BADPARAM, 0, 0};
    }
    if (d->flush_remaining != 0 || d->finished) {
        mzres r = flush_output_buffer(cb, d);
        d->prev_return_status = r.status;
        return r;
    }
    bool one_probe = (d->flags & MAX_PROBES_MASK) == 1;
    bool greedy = d->flags & F_GREEDY_PARSING;
    bool filter_or_rle = d->flags & (F_FILTER_MATCHES | F_FORCE_ALL_RAW_BLOCKS);
    bool raw = d->flags & F_FORCE_ALL_RAW_BLOCKS;
    bool ok;
    if (raw) {
        ok = compress_stored(d, cb);
    } else if (one_probe && greedy && !filter_or_rle) {
        ok = compress_fast(d, cb);
    } else {
        ok = compress_normal(d, cb);
    }
    if (!ok) return (mzres){d->prev_return_status, d->src_pos, d->out_buf_ofs};
    bool flush_none = d->flush == FL_NONE;
    size_t in_left = cb->in_len - d->src_pos;
    bool remaining = in_left != 0 || d->flush_remaining != 0;
    if (!flush_none && d->lookahead_size == 0 && !remaining) {
        bool err;
        int x = flush_block(d, cb, d->flush, &err);
        if (err) {
            d->prev_return_status = ST_PUTBUFFAILED;
            return (mzres){d->prev_return_status, d->src_pos, d->out_buf_ofs};
        }
        if (x < 0) return (mzres){d->prev_return_status, d->src_pos, d->out_buf_ofs};
        d->finished = d->flush == FL_FINISH;
        if (d->flush == FL_FULL) {
            memset(d->hash, 0, sizeof d->hash);
            memset(d->next, 0, sizeof d->next);
            d->size = 0;
        }
    }
    mzres r = flush_output_buffer(cb, d);
    d->prev_return_status = r.status;
    return r;
}

/* stream::deflate : rend 0 (Ok), 1 (StreamEnd), -1 (Err(Buf)), -2 (autre erreur). */
static int stream_deflate(mzc *d, const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len, int flush,
                          size_t *consumed, size_t *written)
{
    *consumed = 0;
    *written = 0;
    if (out_len == 0) return -1;
    if (d->prev_return_status == ST_DONE) return flush == FL_FINISH ? 1 : -1;
    for (;;) {
        mzcb cb = {in, in_len, out, out_len};
        mzres r = compress_inner(d, &cb, flush);
        in += r.in;
        in_len -= r.in;
        out += r.out;
        out_len -= r.out;
        *consumed += r.in;
        *written += r.out;
        if (r.status == ST_BADPARAM || r.status == ST_PUTBUFFAILED) return -2;
        if (r.status == ST_DONE) return 1;
        if (out_len == 0) return 0;
        if (in_len == 0 && flush != FL_FINISH) {
            bool changed = *written > 0 || *consumed > 0;
            return (flush != FL_NONE || changed) ? 0 : -1;
        }
    }
}

typedef struct {
    uint8_t *v;
    size_t n, cap;
    bool oom;
} mzvec;

static void vec_add(mzvec *v, const uint8_t *p, size_t n)
{
    if (v->oom || n == 0) return;
    if (v->n + n > v->cap) {
        size_t c = v->cap ? v->cap : 4096;
        while (c < v->n + n) c *= 2;
        uint8_t *x = realloc(v->v, c);
        if (!x) {
            v->oom = true;
            return;
        }
        v->v = x;
        v->cap = c;
    }
    memcpy(v->v + v->n, p, n);
    v->n += n;
}

uint8_t *g_mz_deflate(const uint8_t *data, size_t len, unsigned level, size_t *n)
{
    *n = 0;
    mzc *d = calloc(1, sizeof *d);
    if (!d) return nullptr;
    /* CompressorOxide::default() (niveau 4, en-tête zlib) puis set_format_and_level(Raw, level). */
    unsigned lv = level > 10 ? 10 : level;
    uint32_t flags = NUM_PROBES[lv] | (level <= 3 ? F_GREEDY_PARSING : 0);
    if (level == 0) flags |= F_FORCE_ALL_RAW_BLOCKS;
    d->flags = flags;
    d->greedy_parsing = flags & F_GREEDY_PARSING;
    d->max_probes[0] = 1 + ((flags & 0xFFF) + 2) / 3;
    d->max_probes[1] = 1 + (((flags & 0xFFF) >> 2) + 2) / 3;
    d->code_position = 1;
    d->flag_position = 0;
    d->num_flags_left = 8;
    d->loop_len = 32;
    d->prev_return_status = ST_OKAY;
    d->flush = FL_NONE;

    enum { CAP = 32 * 1024 };
    static const uint8_t VIDE[1] = {0};
    uint8_t *buf = malloc(CAP);
    if (!buf) {
        free(d);
        return nullptr;
    }
    if (!data) data = VIDE;
    size_t blen = 0;
    mzvec out = {0};
    uint64_t total_in = 0, total_out = 0;
    /* write_all(data) : Writer::write_with_status en boucle. */
    const uint8_t *p = data;
    size_t rest = len;
    while (rest > 0) {
        size_t written;
        for (;;) {
            vec_add(&out, buf, blen); /* dump */
            blen = 0;
            uint64_t before_in = total_in;
            size_t c, w;
            int st = stream_deflate(d, p, rest, buf + blen, CAP - blen, FL_NONE, &c, &w);
            total_in += c;
            total_out += w;
            blen += w < CAP - blen ? w : CAP - blen;
            if (st == -2) mz_panne("compress_failed");
            written = (size_t)(total_in - before_in);
            bool stream_end = st == 1;
            if (written == 0 && !stream_end && blen != 0) continue;
            break;
        }
        if (written == 0) mz_panne("write_all : WriteZero");
        p += written;
        rest -= written;
    }
    /* finish() */
    for (;;) {
        vec_add(&out, buf, blen);
        blen = 0;
        uint64_t before = total_out;
        size_t c, w;
        int st = stream_deflate(d, VIDE, 0, buf, CAP, FL_FINISH, &c, &w);
        total_in += c;
        total_out += w;
        blen += w;
        if (st == -2) mz_panne("compress_failed (finish)");
        if (st == 1) {
            vec_add(&out, buf, blen);
            blen = 0;
            break;
        }
        if (before == total_out) break;
    }
    free(d);
    free(buf);
    if (out.oom) {
        free(out.v);
        return nullptr;
    }
    *n = out.n;
    if (!out.v) {
        out.v = malloc(1);
        if (!out.v) return nullptr;
    }
    return out.v;
}
