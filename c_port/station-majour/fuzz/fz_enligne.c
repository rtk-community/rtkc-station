/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_enligne.h"
#include "station/st_hub_avis.h"
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t n)
{
    if (n > 8192) return 0;
    char url[8193];
    memcpy(url, data, n);
    url[n] = 0;
    (void)st_online_url(url);
    sj *r = sj_parse(url, n);
    (void)st_online_valid(r, st_online_key(), "x86_64-musl", "2.0.0");
    (void)st_online_newer(st_avis_str(r, "tag_name"), "1.0.0", false);
    sj_free(r);
    return 0;
}
