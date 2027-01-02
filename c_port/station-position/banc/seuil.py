#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""Le seuil d'accord avec PRIDE du programme est celui de l'épreuve (docs/pride/epreuve-seuil.md).

Usage : python3 -I station-position/banc/seuil.py   (depuis c_port)"""
import pathlib
import re
import sys

PORT = pathlib.Path(__file__).resolve().parents[2]


def nombre(fichier, nom):
    m = re.findall(rf"(?m)^#define {nom} +([0-9.]+)", (PORT / fichier).read_text(encoding="utf-8"))
    return float(m[0]) if len(m) == 1 else None


rapport = (PORT.parent / "docs/pride/epreuve-seuil.md").read_text(encoding="utf-8")
m = re.search(r"Seuil gelé avant l'épreuve : \*\*(\d+) mm à plat, (\d+) mm en hauteur\*\*", rapport)
assert m, "seuil introuvable dans le rapport de l'épreuve"
plat, haut = float(m[1]), float(m[2])
produit = {
    "st_suivi.h ST_CTRL_PLAT_M": (nombre("include/station/st_suivi.h", "ST_CTRL_PLAT_M"), plat / 1000),
    "st_suivi.h ST_CTRL_HAUT_M": (nombre("include/station/st_suivi.h", "ST_CTRL_HAUT_M"), haut / 1000),
    "pr_compare.c PLAT_MM": (nombre("station-pride/src/pr_compare.c", "PLAT_MM"), plat),
    "pr_compare.c HAUT_MM": (nombre("station-pride/src/pr_compare.c", "HAUT_MM"), haut),
}
faux = [f"{n} : {lu}, éprouvé {attendu}" for n, (lu, attendu) in produit.items() if lu != attendu]
if faux:
    sys.exit("seuil différent de celui de l'épreuve : " + " ; ".join(faux))
print(f"seuil du programme = seuil éprouvé ({plat:g} mm à plat, {haut:g} mm en hauteur)")
