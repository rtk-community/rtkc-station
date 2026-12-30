#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""mettre-a-jour.sh (les deux) : une base déjà muette avant la mise à jour n'est pas prise pour un échec ;
une base qui se tait depuis la mise à jour en est un. La version posée depuis la page est reconnue comme
celle en service, et gardée pour le retour arrière.

Vrais scripts, sur la fausse racine et avec les faux outils de test-reprise-ancienne.py. Le faux curl
répond comme la page : 200 (tout va bien, ou un manque est signalé), 503 (la Station répond et signale une
panne) ou rien.
Usage : python3 deploy/station/test-maj-base-muette.py"""
import importlib.util
import pathlib
import subprocess
import unittest

ICI = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("ancienne", ICI / "test-reprise-ancienne.py")
A = importlib.util.module_from_spec(spec)
spec.loader.exec_module(A)

CURL = """#!/bin/sh
f="$MAJ_RACINE/../avant"; [ ! -e "$MAJ_RACINE/install-args" ] || f="$MAJ_RACINE/../apres"
case "$(cat "$f")" in
  bonne) echo '{"ok":true,"health":"ok","reason":"tout fonctionne"}' ;;
  muette) case " $1 " in *f*) exit 22 ;; esac
          echo '{"ok":false,"health":"error","reason":"base : aucune donnée du récepteur"}' ;;
  debranchee) echo '{"ok":true,"health":"warn","reason":"aucun récepteur branché (base en attente) : branchez-en un, il est reconnu tout seul"}' ;;
  sortie) echo '{"ok":true,"health":"warn","reason":"base : caster pas encore relié"}' ;;
  *) exit 7 ;;
esac
"""


class PaquetC(unittest.TestCase):
    SOURCE = A.PaquetACote

    @classmethod
    def setUpClass(cls):
        # Mêmes réglages que l'essai d'origine, sans rejouer ses essais.
        cls.source = type("Source", (cls.SOURCE,), {})
        cls.source.setUpClass()

    def lancer(self, avant, apres, posee=None):
        s = self.source("test_sans_l_option_arret_avant_l_etape_1")
        s.setUp()
        self.addCleanup(s.doCleanups)
        s.ecrire(s.d / "faux/curl", CURL, 0o755)
        s.ecrire(s.d / "avant", avant)
        s.ecrire(s.d / "apres", apres)
        if posee:
            v = s.r / "var/lib/rtkc-station/bin/posee"
            s.ecrire(v / "rtkc-station", f"#!/bin/sh\ncase \" $* \" in *\" --version \"*) echo 'RTKC Station {posee}' ;; esac\n", 0o755)
            (v.parent / "current").symlink_to("posee")
        self.s = s
        return s.lancer("--sans-pare-feu")

    def retour(self):
        (sauvegarde,) = (self.s.d / "home").glob("station-avant-maj-*")
        return sauvegarde, sauvegarde / "retour-arriere.sh"

    def test_verdict(self):
        for avant, apres, reussie, dit in (
                ("bonne", "bonne", True, ""),
                ("muette", "bonne", True, "avant la mise à jour, la Station répond mais ne diffuse pas"),
                ("muette", "muette", True, "comme avant la mise à jour : base : aucune donnée du récepteur"),
                ("absente", "muette", True, "la page de la Station ne répond pas"),
                ("bonne", "muette", False, "la base ne diffuse plus comme avant : base : aucune donnée du récepteur"),
                ("bonne", "debranchee", False, "la base ne diffuse plus comme avant : aucun récepteur branché"),
                ("sortie", "debranchee", False, "la base ne diffuse plus comme avant : aucun récepteur branché"),
                ("sortie", "muette", False, "la base ne diffuse plus comme avant : base : aucune donnée du récepteur"),
                ("bonne", "sortie", True, "La Station signale : base : caster pas encore relié"),
                ("sortie", "sortie", True, "La Station signale, comme avant la mise à jour : base : caster pas encore relié"),
                ("debranchee", "debranchee", True, "La Station signale, comme avant la mise à jour : aucun récepteur branché"),
                ("debranchee", "muette", True, "La Station répond mais ne diffuse pas : base : aucune donnée du récepteur"),
                ("bonne", "absente", False, "le service ne répond pas"),
                ("muette", "absente", False, "le service ne répond pas")):
            with self.subTest(avant=avant, apres=apres):
                p = self.lancer(avant, apres)
                self.assertEqual(p.returncode == 0, reussie, p.stdout + p.stderr)
                self.assertIn(dit, p.stdout + p.stderr)
                self.assertEqual("Mise à jour faite" in p.stdout, reussie)
                self.assertIn("retour-arriere.sh", p.stdout + p.stderr)

    def test_version_posee_depuis_la_page(self):
        p = self.lancer("bonne", "bonne", posee="9.9.9-rc.4")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn("en service : RTKC Station 9.9.9-rc.4", p.stdout)
        sauvegarde, _ = self.retour()
        self.assertIn("9.9.9-rc.4", (sauvegarde / "rtkc-station").read_text())

    def test_retour_arriere_base_muette(self):
        """Le retour arrière d'une base muette est fait, et dit comme tel."""
        for apres, code in (("muette", 0), ("absente", 1)):
            with self.subTest(apres=apres):
                p = self.lancer("bonne", "bonne")
                self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                self.s.ecrire(self.s.d / "apres", apres)
                sauvegarde, script = self.retour()
                r = subprocess.run(["bash", str(script)], capture_output=True, text=True, timeout=60, env=self.s.env)
                self.assertEqual(r.returncode, code, r.stdout + r.stderr)
                self.assertEqual("Retour fait" in r.stdout, code == 0)
                self.assertEqual("ne diffuse pas" in r.stdout, code == 0)
                self.assertEqual((self.s.r / "usr/local/bin/rtkc-station").read_text(), (sauvegarde / "rtkc-station").read_text())


class PaquetDeploy(PaquetC):
    SOURCE = A.PaquetRustACote
    test_retour_arriere_base_muette = None  # ce retour-arriere.sh agit sur les vrais chemins ; son contrôle est le même


if __name__ == "__main__":
    unittest.main()
