#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""install.sh : fin d'une installation neuve, code de l'assistant repris du journal.

Défaut : l'assistant écrit son code juste après le démarrage du service. Au premier essai, le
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
MORCEAU = re.search(r"^  # --- code de l'assistant : début.*?^  # --- code de l'assistant : fin ---\n", TEXTE, re.S | re.M).group(0)
# Le faux journal rend l'ancien code (premier démarrage) à qui ne demande pas le démarrage en cours.
FAUX = r"""set -euo pipefail
journalctl() {
  echo x >> "$D/appels"
  case " $* " in *" _SYSTEMD_INVOCATION_ID=en-cours "*) ;; *) echo "assistant : code VVVVV-22222" ;; esac
  if [ "$(wc -l < "$D/appels")" -gt "$VIDES" ]; then echo "assistant sur http://0.0.0.0:8080 — code ABCDE-FGHJK"; fi
}
systemctl() { [ "$INVOCATION" != panne ] || return 1; echo "$INVOCATION"; }
sleep() { :; }
"""


def fin(vides, invocation="en-cours"):
    with tempfile.TemporaryDirectory() as d:
        return subprocess.run(["bash", "-c", 'D="$1"; VIDES="$2"; INVOCATION="$3"\n' + FAUX + MORCEAU + "echo FIN\n",
                               "essai", d, str(vides), invocation], capture_output=True, text=True, timeout=30)


class CodeAssistant(unittest.TestCase):
    def test_code_attendu(self):
        for vides in (0, 1, 9):
            with self.subTest(vides=vides):
                p = fin(vides)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertIn("ouvrez cette adresse", p.stdout)
                self.assertIn("code de l'assistant : ABCDE-FGHJK\n", p.stdout)
                self.assertNotIn("VVVVV", p.stdout, "code d'un démarrage remplacé")
                self.assertTrue(p.stdout.endswith("FIN\n"))

    def test_code_jamais_ecrit(self):
        p = fin(99)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn("journalctl -u rtkc-station | grep code", p.stdout)
        self.assertTrue(p.stdout.endswith("FIN\n"))

    def test_systemd_sans_identifiant(self):
        for invocation in ("", "panne"):
            p = fin(0, invocation)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertIn("code de l'assistant : ABCDE-FGHJK\n", p.stdout)


if __name__ == "__main__":
    unittest.main()
