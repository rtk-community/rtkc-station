/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../src/st_imu.h"
int LLVMFuzzerTestOneInput(const uint8_t *p, size_t n)
{
    st_imu s = {0};
    for (size_t i = 0; i < n;) {
        size_t k = 1u + p[i] % 64;
        if (k > n - i) k = n - i;
        st_imu_feed(&s, p + i, k, i * 1000);
        i += k;
    }
    st_imu_feed(&s, "\n", 1, n * 1000);
    return 0;
}
