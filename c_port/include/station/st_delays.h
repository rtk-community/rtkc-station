/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_DELAYS_H
#define ST_DELAYS_H

#include <stdint.h>

static inline bool st_monitor_starting(uint64_t start_ns, uint64_t now_ns)
{
    return now_ns < start_ns || now_ns - start_ns < UINT64_C(30000000000);
}

#endif
