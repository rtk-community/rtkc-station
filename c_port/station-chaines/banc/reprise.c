/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Même callback libevent que la Station, sans récepteur, sans écriture sur disque. */
#include "../../station-rinex/src/st_rinex_run.c"

static void compter_reprise(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    unsigned *count = arg;
    (*count)++;
}

int main(void)
{
    struct event_base *base = event_base_new();
    if (!base) return 1;
    unsigned count = 0;
    st_rinex_task t = {.base = base, .phase = PH_LOOP, .pressure = true, .sure = true,
                       .has_current = true, .spool = -1, .flush_ms = 60000};
    t.attente.fd = 0;
    t.tick = event_new(base, -1, EV_PERSIST, tick_cb, &t);
    t.pump = event_new(base, -1, 0, compter_reprise, &count);
    int rc = 1;
    if (!t.tick || !t.pump) goto fin;
    if (event_add(t.tick, &(struct timeval){0, 1000})) goto fin;
    if (event_base_loop(base, EVLOOP_ONCE) < 0 || count || !t.deferred) goto fin;
    /* Toujours sous pression. Un deuxième report empêcherait la reprise. */
    if (event_base_loopexit(base, &(struct timeval){4, 0})) goto fin;
    if (event_base_dispatch(base) < 0 || count != 1 || t.deferred) goto fin;
    struct timeval end, now;
    if (!event_pending(t.tick, EV_TIMEOUT, &end) || gettimeofday(&now, nullptr)) goto fin;
    if (end.tv_sec - now.tv_sec < 50 || end.tv_sec - now.tv_sec > 61) goto fin;
    puts("RINEX : report unique, reprise et prochaine échéance vérifiés sous charge");
    rc = 0;
fin:
    if (t.tick) event_free(t.tick);
    if (t.pump) event_free(t.pump);
    event_base_free(base);
    return rc;
}
