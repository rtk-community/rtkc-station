/* Port de `frame.rs`. */
#include "gnss_codec/gc_frame.h"

#include <stdlib.h>
#include <string.h>

#define CRC24Q_POLY UINT32_C(0x864CFB)
#define PENDING_MAX ((size_t)64 * 1024)

/* Table CRC-24Q (polynôme 0x864CFB), identique au `const fn crc_table` Rust. */
static const uint32_t crc_table[256] = {
    0x000000, 0x864CFB, 0x8AD50D, 0x0C99F6, 0x93E6E1, 0x15AA1A, 0x1933EC, 0x9F7F17,
    0xA18139, 0x27CDC2, 0x2B5434, 0xAD18CF, 0x3267D8, 0xB42B23, 0xB8B2D5, 0x3EFE2E,
    0xC54E89, 0x430272, 0x4F9B84, 0xC9D77F, 0x56A868, 0xD0E493, 0xDC7D65, 0x5A319E,
    0x64CFB0, 0xE2834B, 0xEE1ABD, 0x685646, 0xF72951, 0x7165AA, 0x7DFC5C, 0xFBB0A7,
    0x0CD1E9, 0x8A9D12, 0x8604E4, 0x00481F, 0x9F3708, 0x197BF3, 0x15E205, 0x93AEFE,
    0xAD50D0, 0x2B1C2B, 0x2785DD, 0xA1C926, 0x3EB631, 0xB8FACA, 0xB4633C, 0x322FC7,
    0xC99F60, 0x4FD39B, 0x434A6D, 0xC50696, 0x5A7981, 0xDC357A, 0xD0AC8C, 0x56E077,
    0x681E59, 0xEE52A2, 0xE2CB54, 0x6487AF, 0xFBF8B8, 0x7DB443, 0x712DB5, 0xF7614E,
    0x19A3D2, 0x9FEF29, 0x9376DF, 0x153A24, 0x8A4533, 0x0C09C8, 0x00903E, 0x86DCC5,
    0xB822EB, 0x3E6E10, 0x32F7E6, 0xB4BB1D, 0x2BC40A, 0xAD88F1, 0xA11107, 0x275DFC,
    0xDCED5B, 0x5AA1A0, 0x563856, 0xD074AD, 0x4F0BBA, 0xC94741, 0xC5DEB7, 0x43924C,
    0x7D6C62, 0xFB2099, 0xF7B96F, 0x71F594, 0xEE8A83, 0x68C678, 0x645F8E, 0xE21375,
    0x15723B, 0x933EC0, 0x9FA736, 0x19EBCD, 0x8694DA, 0x00D821, 0x0C41D7, 0x8A0D2C,
    0xB4F302, 0x32BFF9, 0x3E260F, 0xB86AF4, 0x2715E3, 0xA15918, 0xADC0EE, 0x2B8C15,
    0xD03CB2, 0x567049, 0x5AE9BF, 0xDCA544, 0x43DA53, 0xC596A8, 0xC90F5E, 0x4F43A5,
    0x71BD8B, 0xF7F170, 0xFB6886, 0x7D247D, 0xE25B6A, 0x641791, 0x688E67, 0xEEC29C,
    0x3347A4, 0xB50B5F, 0xB992A9, 0x3FDE52, 0xA0A145, 0x26EDBE, 0x2A7448, 0xAC38B3,
    0x92C69D, 0x148A66, 0x181390, 0x9E5F6B, 0x01207C, 0x876C87, 0x8BF571, 0x0DB98A,
    0xF6092D, 0x7045D6, 0x7CDC20, 0xFA90DB, 0x65EFCC, 0xE3A337, 0xEF3AC1, 0x69763A,
    0x578814, 0xD1C4EF, 0xDD5D19, 0x5B11E2, 0xC46EF5, 0x42220E, 0x4EBBF8, 0xC8F703,
    0x3F964D, 0xB9DAB6, 0xB54340, 0x330FBB, 0xAC70AC, 0x2A3C57, 0x26A5A1, 0xA0E95A,
    0x9E1774, 0x185B8F, 0x14C279, 0x928E82, 0x0DF195, 0x8BBD6E, 0x872498, 0x016863,
    0xFAD8C4, 0x7C943F, 0x700DC9, 0xF64132, 0x693E25, 0xEF72DE, 0xE3EB28, 0x65A7D3,
    0x5B59FD, 0xDD1506, 0xD18CF0, 0x57C00B, 0xC8BF1C, 0x4EF3E7, 0x426A11, 0xC426EA,
    0x2AE476, 0xACA88D, 0xA0317B, 0x267D80, 0xB90297, 0x3F4E6C, 0x33D79A, 0xB59B61,
    0x8B654F, 0x0D29B4, 0x01B042, 0x87FCB9, 0x1883AE, 0x9ECF55, 0x9256A3, 0x141A58,
    0xEFAAFF, 0x69E604, 0x657FF2, 0xE33309, 0x7C4C1E, 0xFA00E5, 0xF69913, 0x70D5E8,
    0x4E2BC6, 0xC8673D, 0xC4FECB, 0x42B230, 0xDDCD27, 0x5B81DC, 0x57182A, 0xD154D1,
    0x26359F, 0xA07964, 0xACE092, 0x2AAC69, 0xB5D37E, 0x339F85, 0x3F0673, 0xB94A88,
    0x87B4A6, 0x01F85D, 0x0D61AB, 0x8B2D50, 0x145247, 0x921EBC, 0x9E874A, 0x18CBB1,
    0xE37B16, 0x6537ED, 0x69AE1B, 0xEFE2E0, 0x709DF7, 0xF6D10C, 0xFA48FA, 0x7C0401,
    0x42FA2F, 0xC4B6D4, 0xC82F22, 0x4E63D9, 0xD11CCE, 0x575035, 0x5BC9C3, 0xDD8538,
};

uint32_t gc_crc24q(const uint8_t *data, size_t len)
{
    uint32_t crc = 0;
    if (!data) return 0;
    for (size_t k = 0; k < len; k++) {
        uint32_t idx = ((crc >> 16) & 0xFFu) ^ data[k];
        crc = ((crc << 8) ^ crc_table[idx]) & UINT32_C(0xFFFFFF);
    }
    return crc;
}

uint16_t gc_msg_type(const uint8_t *payload, size_t len)
{
    if (!payload || len < 2) return 0;
    return (uint16_t)(((unsigned)payload[0] << 4) | ((unsigned)payload[1] >> 4));
}

int gc_try_encode_frame(const uint8_t *payload, size_t len, uint8_t *out, size_t cap,
                        size_t *out_len, gc_frame_error *err)
{
    if (!payload && len) return GC_ERR_NULL;
    if (len > GC_MAX_PAYLOAD) {
        if (err) err->payload_len = len;
        return GC_ERR_DOMAIN;
    }
    size_t total;
    if (ckd_add(&total, len, (size_t)6)) return GC_ERR_BUF; /* inaccessible : len <= 1 023 */
    if (out_len) *out_len = total;
    if (!out || cap < total) return out || !cap ? GC_ERR_BUF : GC_ERR_NULL;
    out[0] = GC_PREAMBLE;
    out[1] = (uint8_t)((len >> 8) & 0x03);
    out[2] = (uint8_t)(len & 0xFF);
    if (len) memmove(out + 3, payload, len);
    uint32_t crc = gc_crc24q(out, len + 3);
    out[len + 3] = (uint8_t)(crc >> 16);
    out[len + 4] = (uint8_t)(crc >> 8);
    out[len + 5] = (uint8_t)crc;
    return GC_OK;
}

int gc_encode_frame(const uint8_t *payload, size_t len, uint8_t *out, size_t cap,
                    size_t *out_len)
{
    gc_frame_error e;
    int rc = gc_try_encode_frame(payload, len, out, cap, out_len, &e);
    if (rc == GC_ERR_DOMAIN) {
        if (out_len) *out_len = 0;
        return GC_OK;
    }
    return rc;
}

void gc_frame_payload(const uint8_t *raw, size_t len, size_t *offset, size_t *payload_len)
{
    if (raw && len >= 6) {
        *offset = 3;
        *payload_len = len - 6;
    } else {
        *offset = 0;
        *payload_len = 0;
    }
}

uint16_t gc_frame_msg_type(const uint8_t *raw, size_t len)
{
    size_t off, n;
    gc_frame_payload(raw, len, &off, &n);
    return n ? gc_msg_type(raw + off, n) : 0;
}

void gc_framer_init(gc_framer *f)
{
    if (!f) return;
    memset(f, 0, sizeof *f);
}

void gc_framer_free(gc_framer *f)
{
    if (!f) return;
    /* Données reçues du réseau : effacées avant libération. */
    cp_memzero_secure(f->buf, f->buf_cap);
    free(f->buf);
    if (f->ready) cp_memzero_secure(f->ready, f->ready_cap * sizeof *f->ready);
    free(f->ready);
    memset(f, 0, sizeof *f);
}

size_t gc_framer_pending(const gc_framer *f) { return f ? f->buf_len - f->pos : 0; }

static int ready_push(gc_framer *f, const gc_frame *fr)
{
    if (f->ready_head + f->ready_len == f->ready_cap) {
        if (f->ready_head > 0) {
            memmove(f->ready, f->ready + f->ready_head, f->ready_len * sizeof *f->ready);
            f->ready_head = 0;
        } else {
            size_t nc = 16, bytes;
            if (f->ready_cap && ckd_mul(&nc, f->ready_cap, (size_t)2)) return GC_ERR_NOMEM;
            if (ckd_mul(&bytes, nc, sizeof(gc_frame))) return GC_ERR_NOMEM;
            gc_frame *p = realloc(f->ready, bytes);
            if (!p) return GC_ERR_NOMEM;
            f->ready = p;
            f->ready_cap = nc;
        }
    }
    f->ready[f->ready_head + f->ready_len] = *fr;
    f->ready_len++;
    return GC_OK;
}

/* `Framer::scan` : GC_OK si une trame a été trouvée (dans *out), GC_NONE sinon. */
static int scan(gc_framer *f, gc_frame *out)
{
    int found = GC_NONE;
    for (;;) {
        size_t n = f->buf_len - f->pos;
        /* Tampon jamais alloué (aucun octet poussé) : pas d'arithmétique sur nullptr. */
        const uint8_t *avail = n ? f->buf + f->pos : nullptr;
        const uint8_t *p = n ? memchr(avail, GC_PREAMBLE, n) : nullptr;
        if (!p) {
            f->discarded += n;
            f->pos = f->buf_len;
            break;
        }
        size_t start = (size_t)(p - avail);
        f->discarded += start;
        f->pos += start;
        avail = f->buf + f->pos;
        n = f->buf_len - f->pos;
        if (n < 3) break;
        size_t len = ((size_t)(avail[1] & 0x03) << 8) | avail[2];
        size_t total, end;
        /* len <= 1 023 (10 bits) : ces additions ne débordent pas, vérifiées tout de même. */
        if (ckd_add(&total, len, (size_t)6) || ckd_add(&end, f->pos, total)) break;
        if (n < total) break;
        uint32_t crc = gc_crc24q(avail, len + 3);
        uint32_t got = ((uint32_t)avail[len + 3] << 16) | ((uint32_t)avail[len + 4] << 8) |
                       avail[len + 5];
        if (crc == got) {
            memcpy(out->raw, avail, total);
            out->len = total;
            f->pos += total;
            found = GC_OK;
            break;
        }
        /* Faux préambule : on avance d'un octet et on recommence. */
        f->crc_errors++;
        f->discarded++;
        f->pos++;
    }
    if (f->pos == f->buf_len) {
        f->buf_len = 0;
        f->pos = 0;
    } else if (f->pos > PENDING_MAX / 4) {
        memmove(f->buf, f->buf + f->pos, f->buf_len - f->pos);
        f->buf_len -= f->pos;
        f->pos = 0;
    }
    return found;
}

int gc_framer_push(gc_framer *f, const uint8_t *data, size_t len)
{
    if (!f || (!data && len)) return GC_ERR_NULL;
    size_t chunk = PENDING_MAX / 2;
    for (size_t off = 0; off < len; off += chunk) {
        size_t m = len - off < chunk ? len - off : chunk;
        size_t need;
        if (ckd_add(&need, f->buf_len, m)) return GC_ERR_NOMEM;
        if (need > f->buf_cap) {
            size_t nc = f->buf_cap ? f->buf_cap : 4096;
            while (nc < need)
                if (ckd_mul(&nc, nc, (size_t)2)) return GC_ERR_NOMEM;
            uint8_t *p = realloc(f->buf, nc);
            if (!p) return GC_ERR_NOMEM;
            f->buf = p;
            f->buf_cap = nc;
        }
        memcpy(f->buf + f->buf_len, data + off, m);
        f->buf_len += m;
        if (f->buf_len - f->pos > PENDING_MAX) {
            gc_frame fr;
            while (scan(f, &fr) == GC_OK) {
                int rc = ready_push(f, &fr);
                if (rc != GC_OK) return rc;
            }
        }
    }
    return GC_OK;
}

int gc_framer_next_frame(gc_framer *f, gc_frame *out)
{
    if (!f || !out) return GC_ERR_NULL;
    if (f->ready_len) {
        *out = f->ready[f->ready_head];
        f->ready_head++;
        f->ready_len--;
        if (!f->ready_len) f->ready_head = 0;
        return GC_OK;
    }
    return scan(f, out);
}
