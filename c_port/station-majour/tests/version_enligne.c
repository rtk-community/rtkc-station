/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_manualupd.h"
#ifdef ST_ONLINE_TEST
#include <assert.h>
#include <stdio.h>
#include <string.h>

static bool check(const char *text, bool master, const char *want)
{
    ge_ds ver = {0}, err = {0};
    bool ok = st_mu_version_text((const uint8_t *)text, strlen(text), master, &ver, &err);
    if (ok && want) ok = !strcmp(ver.s, want);
    ge_ds_free(&ver);
    ge_ds_free(&err);
    return ok;
}

int main(void)
{
    char output[256];
    assert(fgets(output, sizeof output, stdin));
    assert(check(output, false, nullptr));
    assert(check("RTKC Station 1.0.0-rc.2", false, "1.0.0-rc.2"));
    assert(check("Station de RTK Community 1.0.0", false, "1.0.0"));
    assert(!check("RTKC Station 1.0.0", true, nullptr));
    assert(!check("RTKC Station", false, nullptr));
    assert(!check("RTKC Station 1.0.0 test", false, nullptr));
    assert(!check("Station de RTK Community Master 1.0.0", false, nullptr));
    puts("Nom et version du programme OK");
}
#endif
