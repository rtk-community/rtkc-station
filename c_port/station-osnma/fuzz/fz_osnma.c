/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* libFuzzer : entrées extérieures d'OSNMA en lecture seule. FZ_CIBLE : 0 = bloc seul (st_osnma_parse),
 * 1 = flux d'octets d'une entrée (prise st_osnma_tap, morceaux de taille tirée dans l'entrée),
 * 2 = osnma.json (réglages), 3 = vue en JSON avec des réglages et une date tirés, 4 = filtre de blocage
 * (st_osnma_bloc.h) sur un flux de trames RTCM tiré de l'entrée, avec une vue tirée. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "station/st_osnma.h"
#include "station/st_osnma_bloc.h"
#include "gnss_codec/gc_frame.h"

#ifndef FZ_CIBLE
#define FZ_CIBLE 0
#endif

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n);
int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
#if FZ_CIBLE == 0
    st_osnma_view v = {0};
    (void)st_osnma_parse(d, n, &v);
    if (n >= 8) (void)ge_sbf_block_id(d, n);
#elif FZ_CIBLE == 1
    st_osnma_tap t = {0};
    size_t pos = 0;
    int64_t now = 1000;
    while (pos < n) {
        size_t k = (size_t)d[pos] % 61 + 1; /* taille du morceau tirée de l'entrée */
        pos++;
        if (k > n - pos) k = n - pos;
        if (!st_osnma_tap_push(&t, d + pos, k, now)) break;
        pos += k;
        now += 250;
    }
    st_osnma_settings s;
    st_osnma_settings_default(&s);
    s.alerte = true;
    sj *j = st_osnma_view_json(&t.v, &s, now + (int64_t)n * 100);
    sj_free(j);
    st_osnma_tap_free(&t);
#elif FZ_CIBLE == 2
    sj *p = sj_parse((const char *)d, n);
    if (p) {
        st_osnma_settings s;
        st_osnma_settings_default(&s);
        ge_ds e = {0};
        (void)st_osnma_settings_patch(&s, p, &e);
        sj_free(st_osnma_settings_json(&s));
        ge_ds_free(&e);
        sj_free(p);
    }
#elif FZ_CIBLE == 4
    /* octet 0 : bits 0 vu, 1 masque authentifié, 2 masque refusé, 3 option, 4 en service ; puis deux masques */
    if (n < 17) return 0;
    st_osnma_view v = {0};
    v.seen = d[0] & 1;
    v.has_auth = d[0] & 2;
    v.has_spoof = d[0] & 4;
    v.code = (d[0] & 16) ? ST_OSNMA_C_ACTIVE : ST_OSNMA_C_INIT;
    memcpy(&v.auth_mask, d + 1, 8);
    memcpy(&v.spoof_mask, d + 9, 8);
    v.last_ms = 1000;
    st_osnma_settings s = {true, true, 30, d[0] & 8};
    st_osnma_gate g = {0};
    int64_t now = 1000;
    for (size_t i = 17; i + 6 <= n; i++) {
        if (d[i] != 0xD3) continue;
        size_t len = ((size_t)(d[i + 1] & 3) << 8) | d[i + 2];
        if (i + len + 6 > n) continue;
        uint8_t *o = nullptr;
        size_t on = 0;
        int r = st_osnma_gate_frame(&g, d + i, len + 6, &v, &s, now, &o, &on);
        if (r == ST_GATE_REWRITTEN) {
            /* invariants : trame plus courte, même type, CRC valide */
            if (!o || on < 6 || on >= len + 6 + 1 || o[0] != 0xD3 || gc_crc24q(o, on - 3) != ((uint32_t)o[on - 3] << 16 | (uint32_t)o[on - 2] << 8 | o[on - 1]) ||
                gc_msg_type(o + 3, on - 6) != gc_msg_type(d + i + 3, len))
                abort();
            free(o);
        } else if (o) {
            abort();
        }
        now += 100;
        i += len + 5;
    }
#else
    if (n < 36) return 0;
    st_osnma_view v = {0};
    v.seen = d[0] & 1;
    v.code = d[1];
    v.has_auth = d[0] & 2;
    v.has_spoof = d[0] & 4;
    v.has_time_delta = d[0] & 8;
    memcpy(&v.auth_mask, d + 2, 8);
    memcpy(&v.spoof_mask, d + 10, 8);
    memcpy(&v.time_delta_s, d + 18, 4);
    memcpy(&v.last_ms, d + 22, 6);
    memcpy(&v.code_since_ms, d + 28, 6);
    st_osnma_settings s = {d[0] & 16, d[0] & 32, 30 + (uint32_t)d[1] * 300, d[0] & 64};
    int64_t now = 0;
    memcpy(&now, d + 24, 6);
    sj_free(st_osnma_view_json(&v, &s, now));
#endif
    return 0;
}
