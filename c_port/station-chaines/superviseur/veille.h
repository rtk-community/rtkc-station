/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RTKC_VEILLE_H
#define RTKC_VEILLE_H
#include <stdint.h>

enum {
    RTKC_WAITING = 1u,   /* aucune fin d'époque validée */
    RTKC_GAP = 2u,       /* délai de surveillance dépassé */
    RTKC_POWER = 4u,     /* tension basse confirmée */
    RTKC_SENSOR = 8u     /* mesure d'alimentation périmée */
};

typedef struct {
    uint32_t first_ms, last_epoch_ms, byte_ms, adc_ms, since_ms;
    uint32_t silence_ms, crc, epochs, bad_crc;
    uint16_t pos, size, low_mv, restore_mv;
    uint8_t header[7];
    bool seen, power, candidate, measured, gap, stale;
} rtkc_guard;

/* Toutes les entrées sont passives. Horloge monotone de la carte en ms. */
bool rtkc_guard_init(rtkc_guard *s, uint32_t now, uint32_t silence_ms, uint16_t low_mv, uint16_t restore_mv);
void rtkc_guard_rx(rtkc_guard *s, uint32_t now, uint8_t octet);
void rtkc_guard_adc(rtkc_guard *s, uint32_t now, uint16_t millivolts);
unsigned rtkc_guard_tick(rtkc_guard *s, uint32_t now);
#endif
