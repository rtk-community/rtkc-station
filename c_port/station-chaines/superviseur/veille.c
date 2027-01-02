/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* C23 autonome, sans allocation, interruption, système de fichiers ou port d'émission. */
#include "veille.h"

static_assert(sizeof(rtkc_guard) <= 80);

bool rtkc_guard_init(rtkc_guard *s, uint32_t now, uint32_t silence_ms, uint16_t low_mv, uint16_t restore_mv)
{
    if (!low_mv || low_mv >= restore_mv || silence_ms > 86400000u) return false;
    *s = (rtkc_guard){.first_ms = now, .silence_ms = silence_ms, .low_mv = low_mv,
                      .restore_mv = restore_mv, .stale = true};
    return true;
}

static uint32_t crc_byte(uint32_t crc, uint8_t b)
{
    crc ^= (uint32_t)b << 16;
    for (int i = 0; i < 8; i++) {
        crc <<= 1;
        if (crc & 0x1000000u) crc ^= 0x1864cfbu;
    }
    return crc;
}

static void count(uint32_t *p)
{
    if (*p != UINT32_MAX) (*p)++;
}

/* Le CRC porte aussi sur les trois octets de contrôle. Seul l'en-tête
 * utile est retenu. Une fin MSM ne garantit pas la qualité d'un FIX. */
void rtkc_guard_rx(rtkc_guard *s, uint32_t now, uint8_t octet)
{
    if (now - s->byte_ms >= 1000 || (s->pos == 1 && (octet & 0xfc))) s->pos = 0;
    s->byte_ms = now;
    if (!s->pos) {
        if (octet != 0xd3) return;
        s->crc = 0;
        s->size = 0;
    }
    s->crc = crc_byte(s->crc, octet);
    if (s->pos == 1) s->size = (uint16_t)octet << 8;
    if (s->pos == 2) s->size += octet;
    if (s->pos >= 3 && s->pos < 10) s->header[s->pos - 3] = octet;
    s->pos++;
    if (s->pos != s->size + 6u) return;
    if (s->crc) count(&s->bad_crc);
    else if (s->size >= 22) {
        unsigned type = ((unsigned)s->header[0] << 4) | (s->header[1] >> 4);
        /* Sept familles MSM. Évite une routine de division sur Cortex-M0. */
        bool msm = false;
        for (unsigned base = 1070; base <= 1130; base += 10)
            if (type > base && type <= base + 7) msm = true;
        if (msm && !(s->header[6] & 2)) {
            s->last_epoch_ms = now;
            s->seen = true;
            s->gap = false;
            count(&s->epochs);
        }
    }
    s->pos = 0;
}

/* ADC attendu au moins à 10 Hz. Une lacune réinitialise la confirmation
 * mais ne lève jamais à elle seule une alerte d'alimentation. */
void rtkc_guard_adc(rtkc_guard *s, uint32_t now, uint16_t millivolts)
{
    if (s->stale || now - s->adc_ms > 250) s->candidate = false;
    s->adc_ms = now;
    s->measured = true;
    s->stale = false;
    bool change = s->power ? millivolts >= s->restore_mv : millivolts <= s->low_mv;
    if (!change) s->candidate = false;
    else if (!s->candidate) {
        s->since_ms = now;
        s->candidate = true;
    } else if (now - s->since_ms >= (s->power ? 5000u : 500u)) {
        s->power = !s->power;
        s->candidate = false;
    }
}

unsigned rtkc_guard_tick(rtkc_guard *s, uint32_t now)
{
    if (s->pos && now - s->byte_ms >= 1000) s->pos = 0;
    uint32_t start = s->seen ? s->last_epoch_ms : s->first_ms;
    if (s->silence_ms && now - start >= s->silence_ms) s->gap = true;
    if (!s->measured || now - s->adc_ms > 250) s->stale = true;
    return (s->seen ? 0u : RTKC_WAITING) | (s->gap ? RTKC_GAP : 0u) |
           (s->power ? RTKC_POWER : 0u) | (s->stale ? RTKC_SENSOR : 0u);
}
