/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../src/st_capture.c"
/* Tampon seulement. Aucun support ouvert par le fuzzer. */
int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    st_capture c = {.fd = -1};
    for (size_t i = 0; i < n;) {
        size_t k = (size_t)p[i] + 1;
        if (k > n - i) k = n - i;
        st_capture_frame(&c, i, 0, p + i, k);
        i += k;
    }
    st_capture_frame(&c, n, 0, p, n);
    return 0;
}
