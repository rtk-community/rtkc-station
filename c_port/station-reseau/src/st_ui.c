/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Fichiers de l'interface (table engendrée par gen_ui.py). */
#include "station/st_ui.h"

#include <string.h>

const st_ui_file *st_ui_find(const char *name)
{
    for (const st_ui_file *f = ST_UI_FILES; f->name; f++)
        if (strcmp(f->name, name) == 0) return f;
    return nullptr;
}
