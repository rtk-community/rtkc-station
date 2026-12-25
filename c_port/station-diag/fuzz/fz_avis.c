/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_hub_avis.h"
int LLVMFuzzerTestOneInput(const uint8_t *bytes, size_t n) {
  if (n > 262144)
    return 0;
  sj *h = sj_parse((const char *)bytes, n), *out = sj_arr();
  st_pipeline p = {.id = "r2"};
  st_hub_avis(out, h, &p, 1767226200000, 0, nullptr, 0, true);
  sj_free(out);
  sj_free(h);
  return 0;
}
