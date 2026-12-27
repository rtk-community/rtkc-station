/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include "veille.h"
#include "gnss_codec/gc_frame.h"

static void message(rtkc_guard *s, uint32_t now, bool more, bool corrupt)
{
    /* Une cellule GPS MSM7. Encodage et CRC du socle, indépendants du superviseur. */
    uint8_t bytes[64], msg[36] = {0x43, 0x50, 1};
    msg[6] = more ? 2 : 0;
    msg[9] = 0x40;
    msg[17] = 0x20;
    msg[21] = 0x51;
    msg[22] = 0x80;
    size_t n;
    assert(gc_encode_frame(msg, sizeof msg, bytes, sizeof bytes, &n) == GC_OK);
    if (corrupt) bytes[n - 1] ^= 0x80;
    for (size_t i = 0; i < n; i++) rtkc_guard_rx(s, now, bytes[i]);
}

int main(void)
{
    rtkc_guard s;
    uint32_t start = UINT32_MAX - 1100;
    assert(!rtkc_guard_init(&s, 0, 0, 20, 10));
    assert(rtkc_guard_init(&s, start, 180000, 4600, 4800));
    assert(rtkc_guard_tick(&s, start) == (RTKC_SENSOR | RTKC_WAITING));
    rtkc_guard_rx(&s, start, 0xd3);
    rtkc_guard_rx(&s, start, 3);
    message(&s, start + 1200, true, false);
    message(&s, start + 1300, false, true);
    assert(!s.epochs && s.bad_crc == 1);
    message(&s, start + 1400, false, false);
    assert(s.epochs == 1 && rtkc_guard_tick(&s, start + 1400) == RTKC_SENSOR);
    for (unsigned i = 0; i <= 7000; i += 100) {
        uint32_t t = start + 1500 + i;
        rtkc_guard_adc(&s, t, i <= 600 ? 4550 : i < 2000 ? 4700 : 4900);
        assert(rtkc_guard_tick(&s, t) == (i >= 500 && i < 7000 ? RTKC_POWER : 0u));
    }
    assert(rtkc_guard_tick(&s, start + 9000) == RTKC_SENSOR);
    rtkc_guard_adc(&s, start + 10000, 4500);
    rtkc_guard_adc(&s, start + 11000, 4500);
    assert(!rtkc_guard_tick(&s, start + 11000));
    /* Plus d'un tour complet de l'horloge milliseconde 32 bits. */
    uint32_t t = start + 1400;
    for (unsigned i = 0; i < 86400; i++) {
        t += 60000;
        assert(!(rtkc_guard_tick(&s, t) & RTKC_GAP));
        message(&s, t, false, false);
    }
    assert(s.epochs == 86401);
    assert(rtkc_guard_tick(&s, t + 180000) & RTKC_GAP);
    message(&s, t + 181000, false, false);
    assert(!(rtkc_guard_tick(&s, t + 181000) & RTKC_GAP));
    assert(rtkc_guard_init(&s, 0, 0, 4600, 4800));
    assert(!(rtkc_guard_tick(&s, UINT32_MAX) & RTKC_GAP));
    printf("Superviseur : 60 jours simulés, état de %zu octets\n", sizeof s);
}
