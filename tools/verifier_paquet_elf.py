#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Contrôler le fichier ELF de la Station tel qu'il sera livré, après réduction."""
import os
import re
import subprocess
import sys


def verifier(texte):
    """Sortie de GNU readelf -W, en anglais. Une information manquante est un refus."""
    erreurs = []
    if not re.search(r"^\s*Type:\s+DYN\s", texte, re.M):
        erreurs.append("type DYN attendu")
    if not re.search(r"^\s*GNU_RELRO\s", texte, re.M):
        erreurs.append("segment GNU_RELRO absent")
    piles = [l.split() for l in texte.splitlines() if l.lstrip().startswith("GNU_STACK ")]
    if len(piles) != 1 or len(piles[0]) < 8 or piles[0][6:-1] != ["RW"]:
        erreurs.append("pile GNU_STACK RW attendue")
    if re.search(r"^\s*INTERP\s|\(NEEDED\)|Requesting program interpreter", texte, re.M):
        erreurs.append("interpréteur ou bibliothèque dynamique")
    if not re.search(r"\(FLAGS(?:_1)?\).*\b(?:BIND_NOW|NOW)\b", texte):
        erreurs.append("résolution immédiate absente")
    if not re.search(r"\(FLAGS_1\).*\bPIE\b", texte):
        erreurs.append("indication PIE absente")
    if not re.search(r"\bFUNC\s+\S+\s+\S+\s+\d+\s+__stack_chk_fail\s*$", texte, re.M):
        erreurs.append("symbole __stack_chk_fail absent du programme")
    return erreurs


def main(programme):
    try:
        resultat = subprocess.run(["readelf", "-W", "-h", "-l", "-d", "-s", "--", programme],
                                  check=True, stdout=subprocess.PIPE, text=True, errors="replace",
                                  env={**os.environ, "LC_ALL": "C"}, timeout=60)
    except (OSError, subprocess.SubprocessError) as e:
        print("Lecture ELF impossible", e, file=sys.stderr)
        return 2
    erreurs = verifier(resultat.stdout)
    for erreur in erreurs:
        print("ELF", erreur, file=sys.stderr)
    if erreurs:
        return 1
    print("Station statique PIE, GNU_RELRO, NOW, pile RW et contrôle de pile vérifiés.", file=sys.stderr)
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("Usage : verifier_paquet_elf.py <programme Station>")
    sys.exit(main(sys.argv[1]))
