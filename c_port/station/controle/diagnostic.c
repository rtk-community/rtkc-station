/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_agents.h"
#include <stdio.h>
#include <string.h>

int main(void)
{
    st_ag_out output = {.kind = "ntrip", .host = "example.invalid", .label = "DEMO", .state = "error"};
    st_ag_chain chain = {.id = "r1", .outputs = &output, .n_outputs = 1};
    st_ag_obs obs = {.chains = &chain, .n_chains = 1};
    st_ag_finding one = {.agent = "flux", .level = "warning", .class_ = "flux.caster_unreachable",
                         .chain = "r1", .text = "sortie indisponible"};
    st_ag_diag *diags = nullptr;
    size_t n = 0;
    if (!st_ag_coordinate(&obs, &one, 1, &diags, &n)) return 2;
    bool ok = n == 1 && !strcmp(diags[0].title, "Caster injoignable") &&
              !strstr(diags[0].cause, "fonctionne") && !strstr(diags[0].cause, "coupé");
    printf("Diagnostic %s\n", ok ? "OK" : "ECHEC");
    st_ag_diags_free(diags, n);
    return ok ? 0 : 1;
}
