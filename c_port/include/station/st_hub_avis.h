/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_HUB_AVIS_H
#define ST_HUB_AVIS_H
#include "station/st_correction.h"
const char *st_avis_str(const sj *o, const char *k);
int64_t st_avis_num(const sj *o, const char *k);
/* Repère de la référence du hub, vide si le hub ne l'envoie pas. */
const char *st_avis_hub_frame(const sj *pc);
/* L'écart vient d'une position retenue par le hub et l'un des deux repères n'est pas connu. */
bool st_avis_frame_unknown(const sj *pc, const char *frame);
bool st_avis_different_frame(const sj *pc, const char *frame);
bool st_avis_notify(const sj *event, int64_t now);
bool st_avis_read_key(char key[512], const sj *hub, const char *id);
bool st_avis_blocked(const sj *pc, const sj *log, const char *id,
                     const char *frame, const sj *generations, int64_t now);
void st_hub_avis(sj *out, const sj *hub, const st_pipeline *p, int64_t now,
                 int64_t changed, const sj *log, int64_t read, bool precise);
void st_avis_sort(sj *out);
#endif
