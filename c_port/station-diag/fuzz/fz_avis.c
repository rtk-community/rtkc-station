/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_hub_avis.h"
int LLVMFuzzerTestOneInput(const uint8_t *bytes, size_t n) {
  if (n > 262144)
    return 0;
  sj *h = sj_parse((const char *)bytes, n), *out = sj_arr();
  st_pipeline p = {.id = "r2"};
  p.station.frame = (char *)st_avis_str(h, "frame");
  st_hub_avis(out, h, &p, 1767226200000, 0, nullptr, 0, true);
  const sj *pc = sj_get(sj_get(sj_get(h, "resources"), "position_check"), "body");
  const char *frame = st_avis_str(h, "frame"); /* repère de la Station : texte libre */
  if (!st_avis_different_frame(pc, frame)) (void)st_avis_frame_unknown(pc, frame);
  (void)st_avis_notify(sj_at(sj_get(h, "events"), 0), 1767226200000);
  sj_free(out);
  sj_free(h);
  return 0;
}
