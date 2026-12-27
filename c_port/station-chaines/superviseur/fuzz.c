/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stddef.h>
#include "veille.h"
int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    rtkc_guard s;
    uint32_t now = UINT32_MAX - 1000;
    rtkc_guard_init(&s, now, 30000, 4500, 4800);
    for (size_t i = 0; i < n; i++) {
        now += 1 + (p[i] == 0xff ? 1000u : 0);
        rtkc_guard_rx(&s, now, p[i]);
        if (i) rtkc_guard_adc(&s, now, (uint16_t)(p[i - 1] * 256u + p[i]));
        (void)rtkc_guard_tick(&s, now);
    }
    return 0;
}
