#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""install.sh : fin d'une installation neuve, première connexion à la page.

Une Station neuve s'ouvre avec le mot de passe « admin ». La 1.0.0-rc.2 et les versions d'avant, que
le script installe aussi, demandent un code écrit dans le journal, sur la ligne de l'assistant.

Défaut d'avant : l'assistant écrit sa ligne juste après le démarrage du service. Au premier essai, le
journal ne l'avait pas encore : grep ne trouvait rien et, sous « set -e » et « pipefail », le script
s'arrêtait avec le code 1, sans dire quoi ouvrir, alors que la Station était installée. Le code du
premier des deux démarrages, déjà remplacé, pouvait aussi être annoncé.

Prend le vrai morceau du script et l'exécute avec de faux journalctl, systemctl et sleep. Sans root
ni systemd.

Usage : python3 -I deploy/station/test-install-code.py"""
import pathlib
import re
import subprocess
import tempfile
import unittest

TEXTE = (pathlib.Path(__file__).resolve().parent / "install.sh").read_text(encoding="utf-8")
MORCEAU = re.search(r"^  # --- première connexion : début.*?^  # --- première connexion : fin ---\n", TEXTE, re.S | re.M).group(0)
AVEC_CODE = "assistant sur http://0.0.0.0:8080 — code ABCDE-FGHJK"
SANS_CODE = "assistant sur http://0.0.0.0:8080"
# Le faux journal rend l'ancien code (premier démarrage) à qui ne demande pas le démarrage en cours.
FAUX = r"""set -euo pipefail
journalctl() {
  echo x >> "$D/appels"
  case " $* " in *" _SYSTEMD_INVOCATION_ID=en-cours "*) ;; *) echo "assistant sur http://0.0.0.0:8080 — code VVVVV-22222" ;; esac
  if [ "$(wc -l < "$D/appels")" -gt "$VIDES" ]; then echo "$LIGNE"; fi
}
systemctl() { [ "$INVOCATION" != panne ] || return 1; echo "$INVOCATION"; }
sleep() { :; }
"""


def fin(vides, invocation="en-cours", ligne=AVEC_CODE):
    with tempfile.TemporaryDirectory() as d:
        return subprocess.run(["bash", "-c", 'D="$1"; VIDES="$2"; INVOCATION="$3"; LIGNE="$4"\n' + FAUX + MORCEAU + "echo FIN\n",
                               "essai", d, str(vides), invocation, ligne], capture_output=True, text=True, timeout=30)


class PremiereConnexion(unittest.TestCase):
    def test_code_attendu(self):
        for vides in (0, 1, 9):
            with self.subTest(vides=vides):
                p = fin(vides)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertIn("ouvrez cette adresse", p.stdout)
                self.assertIn("code de l'assistant : ABCDE-FGHJK\n", p.stdout)
                self.assertNotIn("VVVVV", p.stdout, "code d'un démarrage remplacé")
                self.assertNotIn("admin", p.stdout, "la 1.0.0-rc.2 n'a pas ce mot de passe")
                self.assertTrue(p.stdout.endswith("FIN\n"))

    def test_mot_de_passe_origine(self):
        for vides in (0, 1, 9):
            with self.subTest(vides=vides):
                p = fin(vides, ligne=SANS_CODE)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertIn("ouvrez cette adresse", p.stdout)
                self.assertIn("Mot de passe d'une Station neuve : admin\n", p.stdout)
                self.assertNotIn("code", p.stdout)
                self.assertTrue(p.stdout.endswith("FIN\n"))

    def test_ligne_jamais_ecrite(self):
        p = fin(99)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn("Mot de passe d'une Station neuve : admin\n", p.stdout)
        self.assertIn("journalctl -u rtkc-station | grep code", p.stdout)
        self.assertTrue(p.stdout.endswith("FIN\n"))

    def test_systemd_sans_identifiant(self):
        for invocation in ("", "panne"):
            p = fin(0, invocation)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertIn("code de l'assistant : ABCDE-FGHJK\n", p.stdout)


if __name__ == "__main__":
    unittest.main()
