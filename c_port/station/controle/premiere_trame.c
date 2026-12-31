/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Sans descripteur réseau, la première trame reste dans le tampon de sortie.
 * Aucun autre message ne vient réveiller la chaîne. */
#include "../../station-chaines/src/st_chaines.c"
#include "../../station-chaines/src/st_ntrip.c"
#include <assert.h>

static uint64_t test_max_age(void *arg)
{
    (void)arg;
    return 2000;
}

static void rien(evutil_socket_t fd, short quoi, void *arg)
{
    (void)fd;
    (void)quoi;
    (void)arg;
}

int main(void)
{
    struct event_base *base = event_base_new();
    assert(base);
    st_ntrip_conn *conn = calloc(1, sizeof *conn);
    assert(conn);
    conn->bev = bufferevent_socket_new(base, -1, 0);
    assert(conn->bev);
    st_chaines chaines = {.base = base, .opts.max_age_ms = test_max_age};
    pipe_rt pr = {.c = &chaines};
    st_output_status status = {0};
    st_output conf = {.host = "caster.test", .port = 2101, .mountpoint = "ESSAI"};
    bsub sub = {0};
    out_rt out = {.pr = &pr, .o = &conf, .st = &status, .sub = &sub};
    out.idle = evtimer_new(base, rien, nullptr);
    out.wtimer = evtimer_new(base, rien, nullptr);
    out.fr.ev = evtimer_new(base, rien, nullptr);
    assert(out.idle && out.wtimer && out.fr.ev);
    const uint8_t message[] = {0x3e, 0xd0, 0};
    const size_t cap = 9;
    out.first = malloc(cap);
    assert(out.first);
    assert(gc_encode_frame(message, sizeof message, out.first, cap, &out.first_n) == GC_OK);
    out.first_t = mono_ms();
    src_connected(&out, conn, nullptr);
    struct timeval ecriture, fraicheur;
    bool arme = out.writing && evtimer_pending(out.wtimer, &ecriture) && evtimer_pending(out.fr.ev, &fraicheur) &&
                evutil_timercmp(&fraicheur, &ecriture, <);
    printf("Premier envoi, contrôle de fraîcheur avant la limite d’écriture %s\n", arme ? "OK" : "ECHEC");
    /* Une milliseconde peut passer entre le contrôle et le réarmement. */
    event_del(out.fr.ev);
    fresh_arm(&out.fr, &sub, conn->bev, true, out.fr.cur_t + 2001, 2000);
    bool echeance = evtimer_pending(out.fr.ev, nullptr) != 0;
    printf("Échéance atteinte pendant le réarmement %s\n", echeance ? "OK" : "ECHEC");
    event_free(out.idle);
    event_free(out.wtimer);
    event_free(out.fr.ev);
    st_ntrip_conn_free(conn);
    event_base_free(base);
    return arme && echeance ? 0 : 1;
}
