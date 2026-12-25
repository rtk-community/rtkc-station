/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../../station-majour/src/st_rxjob.c"

int main(void)
{
    unsetenv("NOTIFY_SOCKET");
    keepalive k;
    ka_start(&k);
    bool clock_ok = k.clock == CLOCK_MONOTONIC;
    ka_stop(&k);
    st_rxj_result r = {0};
    interrupted_result(&r, &(outcome){.interrupted = true, .sent = 512});
    bool known = !strcmp(S(&r.state), "failed") && strstr(S(&r.reason), "512 octets");
    st_rxj_result_free(&r);
    r = (st_rxj_result){0};
    interrupted_result(&r, &(outcome){.interrupted = true});
    bool unknown = !strcmp(S(&r.state), "failed") && strstr(S(&r.reason), "interrompue") &&
                   !strstr(S(&r.reason), "rien");
    st_rxj_result_free(&r);
    printf("Horloge %d, écriture interrompue %d, quantité inconnue %d\n", (int)clock_ok, (int)known, (int)unknown);
    return clock_ok && known && unknown ? 0 : 1;
}
