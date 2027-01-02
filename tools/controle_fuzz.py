#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""Toutes les cibles de fuzz s'éditent : liées sans optimisation ni détecteurs, et jamais jouées.

Les commandes sont lues dans « make -n fuzz-station » ; les cibles d'une même règle qui ne diffèrent que par
leur numéro ou leur nom ne sont liées qu'une fois.

    python3 -I tools/controle_fuzz.py"""
import concurrent.futures
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile

PORT = pathlib.Path(__file__).resolve().parent.parent / "c_port"


def make(*a):
    return subprocess.run(["make", "-C", str(PORT), *a], capture_output=True, text=True, check=False)


def commandes():
    r = make("-s", "-n", "fuzz-station")
    if r.returncode:
        sys.exit(r.stderr[-2000:])
    texte = r.stdout.replace("\\\n", " ")
    vues = {}
    for ligne in texte.split("\n"):
        boucles = {v: valeurs.split() for v, valeurs in re.findall(r"\bfor (\w+) in ([^;]*);", ligne)}
        for m in re.finditer(r"\bclang (-std=[^;]*?) -o (\S+?)(?:;|\s|$)", ligne):
            cas = [(m[1], m[2])]
            # Une source nommée par la variable d'une boucle : une commande par valeur.
            for v, valeurs in boucles.items():
                if re.search(rf"\${v}\b[^ ]*\.c\b", m[1]):
                    cas = [(re.sub(rf"\${v}\b", x, c), re.sub(rf"\${v}\b", x, n)) for c, n in cas for x in valeurs]
            for commande, nom in cas:
                arguments = [a for a in shlex.split(commande) if a.startswith("-Wl,")
                             or not a.startswith(("-DFZ_CIBLE=", "-fsanitize", "-O", "-W", "-fno-sanitize", "-g"))]
                vues.setdefault(" ".join(arguments), (arguments, nom))
    return list(vues.values())


def lier(c, dossier, numero):
    arguments, nom = c
    r = subprocess.run(["clang", *arguments, "-O0", "-w", "-fsanitize=fuzzer", "-DFZ_CIBLE=0",
                        "-o", os.path.join(dossier, f"f{numero}")], cwd=PORT, capture_output=True, text=True, check=False)
    return nom, r.returncode, r.stderr


def main():
    liste = commandes()
    if len(liste) < 10:
        sys.exit(f"commandes de fuzz introuvables ({len(liste)})")
    # Les sources engendrées (pages) et les bibliothèques et objets que la construction fait sont faits d'abord.
    manquantes = sorted({a for arguments, _ in liste for a in arguments
                         if a.endswith((".c", ".o", ".a")) and not a.startswith("-") and not (PORT / a).exists()})
    if manquantes:
        r = make("-s", *manquantes)
        if r.returncode:
            sys.exit(r.stderr[-2000:])
    with tempfile.TemporaryDirectory() as dossier, concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as fils:
        resultats = list(fils.map(lambda k: lier(k[1], dossier, k[0]), enumerate(liste)))
    rates = [(n, e) for n, code, e in resultats if code]
    for nom, erreur in rates:
        print(f"ÉCHEC : {nom} ne s'édite pas\n{erreur[-1500:]}")
    print(f"fuzz : {len(liste)} éditions de liens, {len(rates)} échec(s)")
    sys.exit(1 if rates else 0)


if __name__ == "__main__":
    main()
