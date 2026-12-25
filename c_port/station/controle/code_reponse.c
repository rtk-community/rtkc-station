/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_backoff.h"
#include <stdio.h>

int main(void)
{
    bool a = st_backoff_classify(ST_NTRIP_BAD_RESPONSE, "HTTP/1.1 503 TEST409") == ST_CAUSE_DISCONNECT;
    bool b = st_backoff_classify(ST_NTRIP_BAD_RESPONSE, "HTTP/1.0 409 Conflict") == ST_CAUSE_CONFLICT;
    bool c = st_backoff_classify(ST_NTRIP_BAD_RESPONSE, "409 Conflict") == ST_CAUSE_CONFLICT;
    bool d = st_backoff_classify(ST_NTRIP_BAD_RESPONSE, "4090") == ST_CAUSE_DISCONNECT;
    printf("Codes de réponse %d %d %d %d\n", (int)a, (int)b, (int)c, (int)d);
    bool ok = st_backoff_classify(ST_NTRIP_BAD_RESPONSE, "statut HTTP 503 BASE409") == ST_CAUSE_DISCONNECT;
    return a && b && c && d && ok ? 0 : 1;
}
