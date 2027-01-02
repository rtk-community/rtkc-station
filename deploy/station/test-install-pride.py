#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""PRIDE posé par l'installateur (deploy/station/install.sh), sans rien installer : les morceaux du script sont
extraits et joués dans un dossier jetable, avec de fausses commandes. Aucun compte, service ni réseau."""
import os
import re
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
INSTALL = (HERE / "install.sh").read_text()
SERVICE = re.search(r"cat > /usr/local/libexec/rtkc/station-pride\.sh <<'EOF2'\n(.*?)^EOF2$", INSTALL, re.S | re.M).group(1)
NEUVE = re.search(r"# --- PRIDE, installation neuve : début[^\n]*\n(.*?)^# --- PRIDE, installation neuve : fin", INSTALL,
                  re.S | re.M).group(1)


def faux(dossier, nom, corps):
    f = dossier / nom
    f.write_text("#!/bin/sh\n" + corps)
    f.chmod(f.stat().st_mode | stat.S_IXUSR)
    return f


class Service(unittest.TestCase):
    def jouer(self, sortie, lien=False, demande=True, internet=True, attente=False, coupe=False):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            outils = d / "outils"
            outils.mkdir()
            # « runuser -u compte -- commande » : la commande, sous le compte de l'essai.
            faux(outils, "runuser", 'shift 3\nexec "$@"\n')
            faux(outils, "logger", "exit 0\n")
            faux(outils, "curl", "exit 0\n" if internet else "exit 6\n")
            faux(outils, "apt-get", "exit 0\n")
            faux(outils, "gfortran", "exit 0\n")
            if attente:
                (d / "etat").mkdir()
                (d / "etat/attente").write_text("")
            commande = faux(d, "rtkc-pride", f'echo "$DEBIAN_FRONTEND $*" >> {d}/appels\n'
                            + ('kill -9 "$PPID"\n' if coupe else "") + f'exit {sortie}\n')
            (d / "demandes").mkdir()
            gardee = d / "gardee"
            gardee.write_text("à garder\n")
            if lien:
                (d / "demandes/demande").symlink_to(gardee)
            elif demande:
                (d / "demandes/demande").write_text("")
            script = d / "station-pride.sh"
            script.write_text(SERVICE)
            r = subprocess.run(["bash", str(script), str(d / "demandes"), str(d / "etat"), str(commande), "rtkc"],
                               env={"PATH": f"{outils}:/usr/bin:/bin"}, capture_output=True, text=True, timeout=30)
            etat = (d / "etat/etat").read_text() if (d / "etat/etat").exists() else None
            appels = (d / "appels").read_text() if (d / "appels").exists() else ""
            self.attend = (d / "etat/attente").exists()
            return r.returncode, etat, appels, os.path.lexists(d / "demandes/demande"), gardee.read_text()

    def test_reussie(self):
        code, etat, appels, reste, _ = self.jouer(0)
        self.assertEqual((code, etat, appels, reste, self.attend), (0, "fait\n", "noninteractive installer --oui\n", False, False))

    def test_ratee_dite_et_non_reprise(self):
        code, etat, _, reste, _ = self.jouer(1)
        self.assertEqual((code, etat, reste, self.attend), (1, "echec\n", False, False))

    def test_lien_pose_par_le_compte(self):
        code, _, _, reste, gardee = self.jouer(0, lien=True)
        self.assertEqual((code, reste, gardee), (0, False, "à garder\n"))

    def test_sans_internet_puis_nouvel_essai(self):
        code, etat, appels, reste, _ = self.jouer(0, internet=False)
        self.assertEqual((code, etat, appels, reste, self.attend), (0, "attente\n", "", False, True))
        # La minuterie relance sans demande : l'attente suffit.
        code, etat, appels, _, _ = self.jouer(0, demande=False, attente=True)
        self.assertEqual((code, etat, self.attend), (0, "fait\n", False))
        self.assertIn("installer --oui", appels)

    def test_coupe_en_cours_puis_reprise(self):
        # Courant coupé pendant la compilation : le service meurt, la marque d'attente reste.
        code, etat, _, reste, _ = self.jouer(0, coupe=True)
        self.assertEqual((code, etat, reste, self.attend), (-9, "en_cours\n", False, True))
        # Au redémarrage, la minuterie relance sans demande.
        code, etat, appels, _, _ = self.jouer(0, demande=False, attente=True)
        self.assertEqual((code, etat, self.attend), (0, "fait\n", False))
        self.assertIn("installer --oui", appels)

    def test_sans_demande(self):
        code, etat, appels, _, _ = self.jouer(0, demande=False)
        self.assertEqual((code, etat, appels), (0, None, ""))


class InstallationNeuve(unittest.TestCase):
    def jouer(self, neuve=1, sans=0, image=0, machine="x86_64", runuser_echoue=False, commande=True):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            outils = d / "outils"
            outils.mkdir()
            faux(outils, "uname", f"echo {machine}\n")
            faux(outils, "runuser", "exit 1\n" if runuser_echoue else 'shift 3\nexec "$@"\n')
            cmd = faux(d, "rtkc-pride", "exit 0\n") if commande else d / "absente"
            prelude = (f"set -euo pipefail\nsay() {{ echo \"$*\"; }}\nwarn() {{ echo \"$*\"; }}\n"
                       f"NEUVE={neuve}; SANS_PRIDE={sans}; IMAGE={image}; PRIDE_CMD={cmd}; PRIDE_DIR={d}/demandes; PRIDE_ETAT={d}/etat\n")
            r = subprocess.run(["bash", "-c", prelude + NEUVE + "echo fin\n"], env={"PATH": f"{outils}:/usr/bin:/bin"},
                               capture_output=True, text=True, timeout=30)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertTrue(r.stdout.endswith("fin\n"), r.stdout)
            self.attente = (d / "etat/attente").exists()
            return (d / "demandes/demande").exists(), r.stdout

    def test_demande_posee(self):
        for machine in ("x86_64", "aarch64"):
            self.assertTrue(self.jouer(machine=machine)[0], machine)

    def test_image_demande_pour_le_premier_demarrage(self):
        # Rien dans le dossier de la Station (verifier-image.sh) : seulement la marque de l'attente.
        self.assertFalse(self.jouer(image=1, machine="aarch64")[0])
        self.assertTrue(self.attente)

    def test_pas_de_demande(self):
        for cas in ({"neuve": 0}, {"sans": 1}, {"machine": "armv7l"}, {"commande": False}):
            self.assertFalse(self.jouer(**cas)[0], cas)

    def test_echec_sans_arreter_l_installation(self):
        posee, sortie = self.jouer(runuser_echoue=True)
        self.assertFalse(posee)
        self.assertIn("plus tard", sortie)


class Unites(unittest.TestCase):
    def test_memoire_et_priorite(self):
        integree = re.search(r'cat > "\$UNIT" <<EOF\n(.*?)^EOF$', INSTALL, re.S | re.M).group(1)
        textes = [integree]
        if (HERE / "rtkc-station.service").exists():
            textes.append((HERE / "rtkc-station.service").read_text())
        for t in textes:
            self.assertRegex(t, r"(?m)^OOMPolicy=continue$")
            self.assertRegex(t, r"(?m)^Environment=STATION_OOM=continue$")
        unite = re.search(r"poser_unite rtkc-pride-install\.service <<EOF2\n(.*?)^EOF2$", INSTALL, re.S | re.M).group(1)
        for ligne in ("Nice=19", "CPUSchedulingPolicy=idle", "IOSchedulingClass=idle", "Type=oneshot"):
            self.assertIn(ligne, unite)


if __name__ == "__main__":
    unittest.main(verbosity=1)
