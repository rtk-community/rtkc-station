/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* `rtkc-station --second-calcul` seul, pour les essais : même code, sans le reste de la Station. */
#include "station/st_pride.h"

int main(int argc, char **argv)
{
    return st_pride_commande(argc - 1, argv + 1);
}
