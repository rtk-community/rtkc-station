/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_vigie_ui.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 8192) return 0;
    char field[8193];
    memcpy(field, data, size);
    field[size] = 0;
    int e = st_web_encoding(field);
    if (e < -1 || e > 1) abort();
    (void)st_web_matches(field, "\"a,b\"");
    st_web_file f = {.gzip = data, .size = size, .original = 4096};
    free(st_web_decode(&f));
    return 0;
}
