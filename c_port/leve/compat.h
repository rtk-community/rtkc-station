/*
 * Norme du hub en C (décision du propriétaire, 20/11/2026, seconde décision) : C23 seul,
 * -std=c23 avec gcc 14 et clang 18, sans compatibilité C17.
 *
 * Sous-ensemble commun aux deux compilateurs (docs/hub-c/regles-c.md § 0) : nullptr,
 * bool/true/false sans <stdbool.h>, typeof, [[nodiscard]], [[maybe_unused]], [[fallthrough]],
 * static_assert sans message, <stdckdint.h>. Interdits : constexpr (absent de clang 18), #embed,
 * memset_explicit (absent de la glibc 2.39), littéraux binaires (extension GNU pour clang 18
 * en -Wpedantic).
 *
 *   NODISCARD   [[nodiscard]] : sur TOUTE fonction qui rend une erreur ; ignorer le résultat
 *               est refusé à la compilation (-Werror).
 *   ckd_add/ckd_sub/ckd_mul (<stdckdint.h>) : vrai si le résultat déborde. Obligatoire pour toute
 *               longueur ou taille lue dans une requête.
 *   mh_wipe     effacement d'un secret que le compilateur ne peut pas supprimer
 *               (OPENSSL_cleanse : memset_explicit manque à la glibc 2.39).
 */
#ifndef MH_COMPAT_H
#define MH_COMPAT_H

/* gcc 14 annonce 202000L en -std=c23 (norme pas encore publiée à sa sortie), clang 18 202311L. */
#if !defined(__STDC_VERSION__) || __STDC_VERSION__ < 202000L
#error "le hub C se compile en C23 (-std=c23 : gcc 14 ou clang 18)"
#endif

#include <openssl/crypto.h>
#include <stdckdint.h>
#include <stddef.h>
#include <string.h>

#define NODISCARD [[nodiscard]]

#define mh_wipe(p, n) OPENSSL_cleanse((p), (n))

#endif
