/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_TABLE_H
#define ST_TABLE_H
#include "station/st_lcaster.h"

typedef struct {
    uint16_t type;
    uint64_t last, period;
    unsigned carriers;
} st_detail;
typedef struct {
    st_detail details[64];
    size_t count;
    struct { uint64_t second, bytes; } bins[31];
    uint64_t start, last, position_at;
    bool positioned, identified;
    uint16_t id;
    double lat, lon;
    const void *source;
} st_table;

void st_table_note(st_table *s, const uint8_t *f, size_t n, uint64_t now, const void *source);
void st_table_describe(ge_ds *d, const st_lc_settings *s, const st_table *table, uint64_t now);
void st_table_response(ge_ds *d, const st_lc_settings *s, bool v2, const st_table *table, uint64_t now);
#endif
