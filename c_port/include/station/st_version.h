/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Numéro de la Station (MAJEUR.MINEUR.CORRECTIF), un seul pour tout le programme : donné par le
 * Makefile (c_port/station/station.mk) depuis c_port/station/VERSION, ou, pour les preuves de
 * parité, depuis le Cargo.toml de la Station Rust de référence. Jamais écrit en dur ailleurs. */
#ifndef ST_VERSION_H
#define ST_VERSION_H

#ifndef ST_VERSION
#error "ST_VERSION non défini : compiler par c_port/Makefile (station/station.mk le donne depuis station/VERSION)"
#endif

#endif
