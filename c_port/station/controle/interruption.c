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
    interrupted_result(&r, &(outcome){0}, "identification impossible");
    bool before = strstr(S(&r.reason), "identification impossible") && strstr(S(&r.reason), "rien n'a été envoyé");
    st_rxj_result_free(&r);
    r = (st_rxj_result){0};
    interrupted_result(&r, &(outcome){.interrupted = true, .sent = 512}, "liaison perdue");
    bool known = !strcmp(S(&r.state), "failed") && strstr(S(&r.reason), "512 octets") && strstr(S(&r.reason),"liaison perdue");
    st_rxj_result_free(&r);
    r = (st_rxj_result){0};
    interrupted_result(&r, &(outcome){.interrupted = true}, "délai dépassé");
    bool unknown = !strcmp(S(&r.state), "failed") && strstr(S(&r.reason), "interrompue") &&
                   !strstr(S(&r.reason), "rien") && strstr(S(&r.reason),"délai dépassé");
    st_rxj_result_free(&r);
    printf("Horloge %d, écriture interrompue %d, quantité inconnue %d\n", (int)clock_ok, (int)known, (int)unknown);
    printf("Avant commande %d\n", (int)before);
    return clock_ok && before && known && unknown ? 0 : 1;
}
