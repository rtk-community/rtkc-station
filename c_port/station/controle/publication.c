/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Lié uniquement à la copie d'essai. Aucune option de remplacement dans la Station. */
#include <stdlib.h>

const char *__wrap_st_online_key(void);
const char *__wrap_st_online_key(void)
{
    return getenv("ESSAI_PUBLICATION");
}
