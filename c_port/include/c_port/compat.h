/*
 * Norme du port : C23 seulement (gcc 14 -std=c23, clang 18 -std=c23), sans repli C11/C17.
 *
 * Sous-ensemble C23 commun aux deux compilateurs, utilisé directement dans le code :
 * nullptr, bool/true/false (mots-clés), typeof, [[nodiscard]], [[maybe_unused]],
 * [[fallthrough]], static_assert sans message, <stdckdint.h> (ckd_add, ckd_sub, ckd_mul).
 * Non utilisés car absents ici : constexpr (clang 18), #embed (gcc 14, clang 18),
 * memset_explicit (glibc 2.39), littéraux binaires 0b… (signalés par clang 18 en -Wpedantic).
 *
 * Ce fichier vérifie la norme et la présence de <stdckdint.h>, et fournit
 * cp_memzero_secure (écriture volatile, que le compilateur ne peut pas supprimer).
 */
#ifndef C_PORT_COMPAT_H
#define C_PORT_COMPAT_H

/* gcc 14 annonce 202000L en -std=c23, clang 18 202311L : tout ce qui dépasse C17 est accepté,
 * les fonctions effectivement utilisées sont vérifiées ci-dessous. */
#if !defined(__STDC_VERSION__) || __STDC_VERSION__ <= 201710L
#error "c_port exige C23 (-std=c23)"
#endif

#include <stdckdint.h>
#include <stddef.h>

#if !defined(ckd_add) || !defined(ckd_sub) || !defined(ckd_mul)
#error "<stdckdint.h> ne fournit pas ckd_add/ckd_sub/ckd_mul"
#endif
/* Marqueur vérifié par le banc d'essai : l'arithmétique vérifiée vient de <stdckdint.h>. */
#define CP_CKD_IMPL "stdckdint.h"

static_assert(sizeof(size_t) >= 4);

/* ---- cp_memzero_secure ------------------------------------------------------------------- */
static inline void cp_memzero_secure(void *p, size_t n)
{
    if (!p || !n) return;
    volatile unsigned char *q = (volatile unsigned char *)p;
    while (n--) *q++ = 0;
}

#endif
