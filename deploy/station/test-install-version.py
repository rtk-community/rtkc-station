#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""install.sh : la lecture du nom du système ne touche pas au numéro demandé par --version.

Défaut : le script chargeait /etc/os-release dans son propre shell. Ce fichier définit VERSION sur
Debian et Ubuntu : le numéro demandé par --version était remplacé, et sans --version la « dernière
version » n'était jamais cherchée. Toute installation en ligne échouait au téléchargement.

Prend le vrai morceau du script et l'exécute sur un faux os-release. Sans root ni réseau.

Documentation : chaque version s'installe avec le script de son étiquette.

Usage : python3 -I deploy/station/test-install-version.py"""
import pathlib
import re
import subprocess
import tempfile
import unittest

TEXTE = (pathlib.Path(__file__).resolve().parent / "install.sh").read_text(encoding="utf-8")
MORCEAU = re.search(r"^# --- nom du système : début.*?^# --- nom du système : fin ---\n", TEXTE, re.S | re.M).group(0)
DEBIAN = 'PRETTY_NAME="Debian GNU/Linux 13 (trixie)"\nNAME="Debian GNU/Linux"\nVERSION_ID="13"\nVERSION="13 (trixie)"\nID=debian\n'


def systeme(contenu, version):
    with tempfile.TemporaryDirectory() as d:
        f = pathlib.Path(d) / "os-release"
        if contenu is not None:
            f.write_text(contenu, encoding="utf-8")
        code = MORCEAU.replace("/etc/os-release", str(f))
        return subprocess.run(["bash", "-c", 'set -euo pipefail\nsay() { echo "$*"; }\nVERSION="$1"; ID=script\n' + code
                               + 'echo "VERSION=[$VERSION] ID=[$ID]"\n', "essai", version],
                              capture_output=True, text=True, timeout=20)


class NumeroDemande(unittest.TestCase):
    def test_numero_garde(self):
        self.assertIn("/etc/os-release", MORCEAU)
        for version in ("1.0.0-rc.2", ""):
            with self.subTest(version=version):
                p = systeme(DEBIAN, version)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertIn("Système : Debian GNU/Linux 13 (trixie), ", p.stdout)
                self.assertIn(f"VERSION=[{version}] ID=[script]\n", p.stdout)

    def test_sans_nom(self):
        for contenu in (None, "", "ID=essai\n"):
            with self.subTest(contenu=contenu):
                p = systeme(contenu, "1.0.0")
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertIn("Système : Linux, ", p.stdout)
                self.assertIn("VERSION=[1.0.0]", p.stdout)

    def test_une_seule_lecture(self):
        lignes = [l for l in TEXTE.splitlines() if "/etc/os-release" in l and not l.lstrip().startswith("#")]
        self.assertEqual(len(lignes), 1, "os-release lu ailleurs, hors du morceau essayé")


class CommandesDeLaDocumentation(unittest.TestCase):
    def test_script_de_la_version(self):
        depot, vus = pathlib.Path(__file__).resolve().parents[2], set()
        for page in [*depot.glob("*.md"), *(depot / "docs").rglob("*.md")]:
            nom = str(page.relative_to(depot))
            for commandes in re.findall(r"```\w*\n(.*?)```", page.read_text(encoding="utf-8"), re.S):
                script = re.search(r"/raw/([^/\s]+)/deploy/station/install\.sh", commandes)
                version = re.search(r"install\.sh --version (\S+)", commandes)
                if script and version:
                    vus.add(nom)
                    with self.subTest(nom):
                        self.assertEqual(script.group(1), "v" + version.group(1))
        self.assertLessEqual({"README.md", "README.en.md", "INSTALL.md", "docs/station/INSTALLATION.md",
                              "docs/guides/installer-station.md"}, vus)


if __name__ == "__main__":
    unittest.main()
