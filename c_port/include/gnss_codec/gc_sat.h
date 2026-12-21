/* Satellites, signaux et fréquences. Port de `sat.rs`. */
#ifndef GC_SAT_H
#define GC_SAT_H

#include "gc_common.h"

/* Vitesse de la lumière (m/s). */
#define GC_C 299792458.0

typedef struct {
    gc_constellation sys;
    uint8_t prn;
} gc_sat;

/* `Sat::new`. */
gc_sat gc_sat_new(gc_constellation sys, uint8_t prn);
/* `Sat::letter()` / `sys_letter` : lettre RINEX, 0 pour une valeur invalide. */
char gc_sys_letter(gc_constellation sys);
/* `sys_from_letter(c)` (c point de code Unicode). */
[[nodiscard]] int gc_sys_from_letter(uint32_t c, gc_constellation *out);
/* `Sat::parse(s)` (s en UTF-8). */
[[nodiscard]] int gc_sat_parse(const char *s, size_t len, gc_sat *out);
/* `Display` de Sat : « G05 ». Même convention que snprintf (rend la longueur complète). */
size_t gc_sat_format(gc_sat s, char *out, size_t cap);
/* Ordre `Ord` dérivé (système puis numéro) : -1, 0, 1. */
[[nodiscard]] int gc_sat_cmp(gc_sat a, gc_sat b);

/* `Signal::new`. */
gc_signal gc_signal_new(uint8_t band, uint32_t attr);
/* `Signal::parse(s)`. */
[[nodiscard]] int gc_signal_parse(const char *s, size_t len, gc_signal *out);
/* `Display` de Signal : bande puis attribut en UTF-8. */
size_t gc_signal_format(gc_signal s, char *out, size_t cap);
/* Ordre `Ord` dérivé (bande puis attribut). */
[[nodiscard]] int gc_signal_cmp(gc_signal a, gc_signal b);
bool gc_signal_eq(gc_signal a, gc_signal b);

/* `frequency(sys, band, glo_channel)` : `has_channel` faux = `None`. GC_OK ou GC_NONE. */
[[nodiscard]] int gc_frequency(gc_constellation sys, uint8_t band, bool has_channel, int8_t glo_channel,
                 double *out);
/* `wavelength`. */
[[nodiscard]] int gc_wavelength(gc_constellation sys, uint8_t band, bool has_channel, int8_t glo_channel,
                  double *out);

#endif
