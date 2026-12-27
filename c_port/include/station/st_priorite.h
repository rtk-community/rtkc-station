/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_PRIORITE_H
#define ST_PRIORITE_H
#include <stdint.h>

typedef struct {
    uint64_t previous;
    unsigned quiet;
} st_priority;

/* Le tic existant vaut une seconde. Pas de sondage du processeur, du
 * matériel ou du disque. Une entrée lente ne constitue pas un retard. */
static inline bool st_priority_tick(st_priority *s, uint64_t now, bool late)
{
    bool stalled = s->previous && now > s->previous && now - s->previous >= 1100;
    s->previous = now;
    if (late || stalled) s->quiet = 5;
    else if (s->quiet) s->quiet--;
    return s->quiet != 0;
}

static inline unsigned st_replay_limit(bool busy) { return busy ? 4 : 64; }
static inline unsigned st_drain_limit(bool busy) { return busy ? 16 : 256; }
static inline bool st_defer_flush(bool busy, bool deferred, uint32_t period)
{
    return busy && !deferred && period >= 60000;
}
#endif
