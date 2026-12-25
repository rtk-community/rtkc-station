/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../../station-reseau/src/st_hub_run.c"

int main(void)
{
    struct event_base *base = event_base_new();
    if (!base) return 2;
    st_hub_link l = {.metadata_state = "refused", .job = -1};
    l.ev_timer = evtimer_new(base, ev_timer_cb, &l);
    l.tick = evtimer_new(base, tick_cb, &l);
    if (!l.ev_timer || !l.tick) return 2;
    st_hub_cursor next = {.after = 7};
    bool kept = !persist(&l, &next, nullptr) && !l.resync && !strcmp(l.events_state, "error") &&
                !l.cur.after && evtimer_pending(l.ev_timer, nullptr);
    bool retry = st_hub_link_relancer(&l, 1000) && !strcmp(l.metadata_state, "pending") && l.resync;
    bool clock_ok = false;
    l.next_telemetry = 1815000;
    l.has_next_try = true;
    l.next_try_ms = 1802000;
    l.due_set[2] = true;
    l.next_due[2] = 1805000;
    link_clock(&l, 1800000, 0);
    link_clock(&l, 1000, 1000);
    clock_ok = l.next_telemetry == 15000 && l.next_try_ms == 2000 && l.next_due[2] == 5000;
    link_clock(&l, 3602000, 2000);
    clock_ok = clock_ok && l.next_telemetry == 3615000 && l.next_try_ms == 3602000 && l.next_due[2] == 3605000;
    event_free(l.ev_timer);
    event_free(l.tick);
    event_base_free(base);
    printf("Curseur %d / nouvelle déclaration %d / échéances %d\n", (int)kept, (int)retry, (int)clock_ok);
    return kept && retry && clock_ok ? 0 : 1;
}
