/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define main resources_main
#include "../banc/ressources.c"
#undef main

int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    volatile bool complete = header_ok((const char *)p, n);
    (void)complete;
    return 0;
}
