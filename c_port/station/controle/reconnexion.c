/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_monitor.h"
#include <stdio.h>
#include <string.h>

static int check(const char *state, const char *before, const char *want)
{
    st_mon_out o = {.name = "DEMO", .state = state};
    st_mon_pipe p = {.id = "A", .input_state = "ok", .outputs = &o, .n_outputs = 1};
    st_mon_host h = {0};
    st_mon_alert a = {.key = "output:A:0", .level = (char *)before};
    st_mon_alerts active = {.v = &a, .n = before ? 1u : 0u};
    st_mon_cond *v = nullptr;
    size_t n = 0;
    if (!st_mon_conditions(&h, &p, 1, &active, nullptr, 0, &v, &n)) return 2;
    bool ok = !want;
    for (size_t j = 0; j < n; j++)
        if (!strcmp(v[j].key, a.key)) ok = want && !strcmp(v[j].level, want);
    st_mon_conds_free(v, n);
    printf("%s %s\n", state, ok ? "OK" : "ECHEC");
    return ok ? 0 : 1;
}
int main(void)
{
    return check("retry", nullptr, "warning") + check("connecting", "warning", "warning") +
           check("connecting", "critical", "critical") + check("connecting", nullptr, nullptr) +
           check("connected", "warning", nullptr);
}
