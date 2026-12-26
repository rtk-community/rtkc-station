#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Contrôles du premier démarrage sur réponses fictives, sans image, connexion ni émulation.

python3 -I deploy/station/image/test-essai-demarrage.py
"""
import pathlib
import subprocess
import tempfile
import unittest

TEXTE = pathlib.Path(__file__).with_name("essai-demarrage.sh").read_text(encoding="utf-8")
DEBUT = "# --- contrôles de la Station neuve : début ---"
FIN = "# --- contrôles de la Station neuve : fin ---"

FAUX = r"""
set -uo pipefail
T=$1; J=$1; M=$1; STATUT=$2
curl() {
  local sortie="" url=""
  while [ "$#" -gt 0 ]; do
    case "$1" in
      -o) sortie=$2; shift ;;
      -d|--data*|-u|-b|-H|--cookie*) return 99 ;;
      http://127.0.0.1:18080/*) url=$1 ;;
    esac
    shift
  done
  case "$url" in
    http://127.0.0.1:18080/) cat "$T/page" > "$sortie" ;;
    http://127.0.0.1:18080/api/status|http://127.0.0.1:18080/api/settings|http://127.0.0.1:18080/api/vigie)
      echo "$url" >> "$T/api" ;;
    *) return 99 ;;
  esac
  printf '%s' "$STATUT"
}
journal() { cat "$T/extrait"; }
"""


class Image(unittest.TestCase):
    def lancer(self, commande, code=200, page='<script src="accueil.js" defer></script>',
               ecran="Page web : http://rtkc-station.local:8080 ou http://10.0.2.15:8080",
               journal="interface sur http://0.0.0.0:8080", demarrage='{"masque":false}'):
        self.assertIn(DEBUT, TEXTE)
        self.assertIn(FIN, TEXTE)
        controles = TEXTE.split(DEBUT)[1].split(FIN)[0]
        with tempfile.TemporaryDirectory() as d:
            rep = pathlib.Path(d)
            (rep / "etc/rtkc-station").mkdir(parents=True)
            for fichier, contenu in (("page", page), ("ecran.txt", ecran), ("extrait", journal),
                                      ("etc/rtkc-station/demarrage.json", demarrage)):
                (rep / fichier).write_text(contenu + "\n", encoding="utf-8")
            (rep / "api").touch()
            p = subprocess.run(["bash", "-c", FAUX + controles + "\n" + commande, "essai", d, str(code)],
                               capture_output=True, text=True, timeout=15)
            self.assertIn(p.returncode, (0, 1), p.stderr)
            return p.returncode, (rep / "api").read_text().splitlines()

    def test_accueil_sans_connexion(self):
        self.assertEqual(self.lancer("accueil_local")[0], 0)
        self.assertEqual(self.lancer("accueil_local", page="<title>Station</title>")[0], 1)
        self.assertEqual(self.lancer("accueil_local", code=403)[0], 1)
        for route in ("status", "vigie", "settings"):
            for code in (200, 302, 401):
                rc, api = self.lancer("lecture_locale " + route, code=code)
                self.assertEqual(rc == 0, code == 200)
                self.assertEqual(api, ["http://127.0.0.1:18080/api/" + route])
        self.assertIn("for route in status vigie settings", TEXTE)
        self.assertNotIn("/api/login", TEXTE)

    def test_premier_demarrage(self):
        for controle in ("liste_visible", "adresse_ecran", "interface_prete"):
            self.assertEqual(self.lancer(controle)[0], 0)
        self.assertEqual(self.lancer("liste_visible", demarrage='{"masque":true}')[0], 1)
        self.assertEqual(self.lancer("adresse_ecran", ecran="Page web : aucune adresse")[0], 1)
        self.assertEqual(self.lancer("interface_prete", journal="assistant sur http://127.0.0.1:8080")[0], 1)
        self.assertIn("SSH : root refusé", TEXTE)
        self.assertIn("SSH : mauvais mot de passe refusé", TEXTE)


if __name__ == "__main__":
    unittest.main()
