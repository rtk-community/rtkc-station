/*
 * À inclure EN DERNIER dans chaque fichier C du hub : interdit les fonctions sans borne.
 * Toute utilisation devient une erreur de compilation (docs/hub-c/architecture.md, section 5).
 */
#ifndef MH_COMMON_H
#define MH_COMMON_H

/* Avec _FORTIFY_SOURCE, clang et la glibc en font des macros : on les retire avant de les
 * interdire (inutile de fortifier une fonction qu'aucun code ne peut plus appeler). */
#undef strcpy
#undef strcat
#undef sprintf
#undef vsprintf
#undef gets
#undef strtok
#pragma GCC poison strcpy strcat sprintf vsprintf gets strtok
/* alloca est une macro de la glibc : interdite par -Walloca (Makefile), pas empoisonnée. */

#endif
