#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""install.sh : une seule Station, aucune question « Station ou Master ».

Prend la vraie fonction choose_edition du script et l'exécute sur une unité systemd factice, avec
une entrée où toute lecture se verrait. Sans root ni systemd.

Usage : python3 -I deploy/station/test-install-sans-edition.py"""
import pathlib
import re
import subprocess
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "install.sh"
TEXTE = SCRIPT.read_text(encoding="utf-8")


def choisir(edition="", unite=None):
    fonction = re.search(r"^choose_edition\(\) \{\n.*?^\}\n", TEXTE, re.S | re.M).group(0)
    with tempfile.TemporaryDirectory() as d:
        u = pathlib.Path(d) / "rtkc-station.service"
        if unite is not None:
            u.write_text(unite, encoding="utf-8")
        p = subprocess.run(
            ["bash", "-c", 'set -euo pipefail\nsay() { echo "$*"; }\nUNIT="$1"; EDITION="$2"; YES=0; TTY=/dev/stdin\n'
             + fonction + '\nchoose_edition\nread -r reste\necho "EDITION=$EDITION reste=$reste"', "essai", str(u), edition],
            input="temoin\n", capture_output=True, text=True, timeout=20, check=True)
        return p.stdout


class SansEdition(unittest.TestCase):
    def test_installation_neuve_sans_question(self):
        self.assertEqual(choisir(), "EDITION=station reste=temoin\n")

    def test_reinstallation(self):
        self.assertEqual(choisir(unite="ExecStart=/usr/local/bin/rtkc-station\n"), "EDITION=station reste=temoin\n")

    def test_ancienne_master_gardee(self):
        s = choisir(unite="ExecStart=/usr/local/bin/rtkc-station-master\n")
        self.assertIn("EDITION=master reste=temoin\n", s)
        self.assertIn("nom du programme gardé", s)

    def test_ancienne_option_acceptee(self):
        for e in ("station", "master"):
            self.assertEqual(choisir(edition=e), f"EDITION={e} reste=temoin\n")

    def test_plus_de_menu(self):
        for texte in ("Quelle édition", "Votre choix", "mode simple"):
            self.assertNotIn(texte, TEXTE)


if __name__ == "__main__":
    unittest.main()
