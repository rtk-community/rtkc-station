/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_rinex.h"
#include <stdio.h>
#include <string.h>

static int check(double seconds, const char *want)
{
    ge_ds obs = {0};
    st_rinex_file_names("DEMO00FRA", 0, ST_RINEX_HOURLY, seconds, &obs, nullptr);
    int status = !obs.s || !strstr(obs.s, want);
    printf("%.0f s %s\n", seconds, status ? "ECHEC" : "OK");
    ge_ds_free(&obs);
    return status;
}

int main(void)
{
    return check(300, "_05M_") + check(1, "_01S_") + check(99, "_99S_") + check(120, "_02M_") +
           check(100, "_00U_") + check(7200, "_02H_") + check(0, "_00U_");
}
