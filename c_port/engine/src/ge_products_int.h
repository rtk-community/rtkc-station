/* Outils internes de products (lecture et écriture). */
#ifndef GE_PRODUCTS_INT_H
#define GE_PRODUCTS_INT_H

#include "ge_text.h"
#include "gnss_engine/ge_products.h"

typedef enum { GE_TIMESYS_GPS = 0, GE_TIMESYS_UTC, GE_TIMESYS_BDT } ge_time_sys;

bool ge_grow(void **p, size_t *cap, size_t need, size_t elem);
/* Remplace *dst par une copie de v (GC_ERR_NOMEM : faux, *dst inchangé). */
bool ge_str_set(ge_string *dst, ge_sv v);
ge_sv ge_str_sv(const ge_string *s);
/* `parse_f` de products.rs. */
bool ge_parse_f(ge_sv s, double *out);
/* `x as i8`. */
int8_t ge_f64_as_i8(double x);
ge_epoch ge_epoch_from_fields(int64_t y, uint32_t m, uint32_t d, uint32_t h, uint32_t mi, double s, ge_time_sys sys);

#endif
