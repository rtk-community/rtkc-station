#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""install.sh : l'outil du pare-feu, lancé en root, est pris à une révision figée et vérifié.

Défaut corrigé : install.sh téléchargeait l'outil du pare-feu depuis la branche main du dépôt du hub,
sans version ni empreinte, puis l'exécutait en root. Il est désormais pris à une révision figée (40
chiffres hexadécimaux, jamais « main »), son empreinte SHA-256 écrite dans le script est vérifiée avant
toute exécution, et une empreinte fausse ou un téléchargement impossible arrêtent l'installation avec
un message clair, avant qu'elle ne touche au système.

L'essai rejoue le vrai bloc d'install.sh (entre « outil du pare-feu : début » et « fin »), hors ligne :
`fetch` est remplacé par une copie d'un fichier local, et l'empreinte attendue par celle d'un faux
outil (puis par une autre, pour la refuser). Aucune connexion, rien d'exécuté en root.
Usage : python3 -I deploy/station/test-pare-feu-empreinte.py"""
import hashlib
import pathlib
import re
import subprocess
import tempfile
import unittest

ICI = pathlib.Path(__file__).resolve().parent
TEXTE = (ICI / "install.sh").read_text(encoding="utf-8")
DEBUT, FIN = "# --- outil du pare-feu : début", "# --- outil du pare-feu : fin ---\n"


def bloc():
    i = TEXTE.index(DEBUT)
    return TEXTE[i:TEXTE.index(FIN, i) + len(FIN)]


class PareFeu(unittest.TestCase):
    def test_revision_figee_et_empreinte(self):
        b = bloc()
        rev = re.search(r"^FW_REV=([0-9a-f]+)$", b, re.M)
        sha = re.search(r"^FW_SHA256=([0-9a-f]+)$", b, re.M)
        self.assertTrue(rev and len(rev.group(1)) == 40, "révision : 40 chiffres hexadécimaux")
        self.assertTrue(sha and len(sha.group(1)) == 64, "empreinte SHA-256 : 64 chiffres hexadécimaux")
        self.assertIn('raw/$FW_REV/deploy/pare-feu/rtkc-pare-feu', b)
        # Plus aucun téléchargement de l'outil depuis main, nulle part dans le script.
        self.assertNotRegex(TEXTE, r"rtkc-hub/raw/main/")
        # Le bloc est placé avant la pose du programme (rien n'est touché si l'outil est refusé).
        self.assertLess(TEXTE.index(DEBUT), TEXTE.index('install -m 0755 "$TMP/$BIN" "/usr/local/bin/$BIN"'))

    def jouer(self, contenu, attendu=None, fetch_ok=True, local=False):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        r = pathlib.Path(d.name)
        (r / "tmp").mkdir()
        (r / "paquet" / "station").mkdir(parents=True)
        source = r / "source"
        # Faux outil : s'il était exécuté, il laisserait une trace.
        source.write_text(contenu)
        if local:
            (r / "paquet" / "pare-feu").mkdir()
            (r / "paquet" / "pare-feu" / "rtkc-pare-feu").write_text(contenu)
        sha = attendu or hashlib.sha256(contenu.encode()).hexdigest()
        b = re.sub(r"^FW_SHA256=[0-9a-f]+$", f"FW_SHA256={sha}", bloc(), flags=re.M)
        b = b.replace('"$(cd "$(dirname "${BASH_SOURCE[0]}")" 2>/dev/null && pwd || echo .)', '"$R/paquet/station')
        script = ('set -euo pipefail\nR="$1"\nTMP="$R/tmp"\nNO_FW=0\nACTION=install\n'
                  'say() { echo "SAY $*"; }\ndie() { echo "DIE $*" >&2; exit 1; }\n'
                  + ('fetch() { echo "FETCH $1"; cp "$R/source" "$2"; }\n' if fetch_ok else 'fetch() { return 22; }\n')
                  + b + 'echo "OUTIL=$FW_TOOL"\n')
        p = subprocess.run(["bash", "-c", script, "essai", str(r)], capture_output=True, text=True, timeout=30)
        return p, r

    def test_empreinte_juste(self):
        p, r = self.jouer("#!/bin/sh\ntouch \"$0.execute\"\n")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn(f"OUTIL={r}/tmp/rtkc-pare-feu", p.stdout)
        self.assertRegex(p.stdout, r"FETCH https://github\.com/rtk-community/rtkc-hub/raw/[0-9a-f]{40}/deploy/pare-feu/rtkc-pare-feu")
        self.assertFalse((r / "tmp" / "rtkc-pare-feu.execute").exists())

    def test_empreinte_fausse_refusee(self):
        p, r = self.jouer("#!/bin/sh\ntouch \"$0.execute\"\n", attendu="0" * 64)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("outil du pare-feu refusé : empreinte SHA-256 différente", p.stderr)
        self.assertNotIn("OUTIL=", p.stdout)
        self.assertFalse((r / "tmp" / "rtkc-pare-feu").exists(), "outil refusé effacé")
        self.assertFalse((r / "tmp" / "rtkc-pare-feu.execute").exists(), "outil refusé jamais exécuté")

    def test_telechargement_impossible(self):
        p, _ = self.jouer("x", fetch_ok=False)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("outil du pare-feu introuvable", p.stderr)
        self.assertIn("--sans-pare-feu", p.stderr)

    def test_sans_pare_feu(self):
        b = bloc()
        script = ('set -euo pipefail\nTMP=/nonexistent\nNO_FW=1\nACTION=install\n'
                  'die() { echo "DIE $*" >&2; exit 1; }\nfetch() { echo FETCH; }\n' + b + 'echo "OUTIL=[$FW_TOOL]"\n')
        p = subprocess.run(["bash", "-c", script], capture_output=True, text=True, timeout=30)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertNotIn("FETCH", p.stdout)
        self.assertIn("OUTIL=[]", p.stdout)

    def test_copie_locale(self):
        p, r = self.jouer("local\n", attendu="0" * 64, local=True, fetch_ok=False)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn(f"OUTIL={r}/paquet/station/../pare-feu/rtkc-pare-feu", p.stdout)

    def poser(self, garde, yes=0):
        """Vrai bloc 5 bis, faux outil et faux systemctl, terminal présent : appels faits à l'outil."""
        i = TEXTE.index("# --- 5 bis. Pare-feu de la machine")
        b = TEXTE[i:TEXTE.index('if [ "${IMAGE:-0}" = 1 ]; then\n  say "Image système', i)]
        self.assertIn("/dev/tty", b)
        b = b.replace("/dev/tty", "/dev/null")   # lisible partout, comme un terminal
        script = ('set -euo pipefail\nACTION=install\nETC=/etc/x\nFW_TOOL="$3"\nYES="$2"\n'
                  'say() { :; }\nwarn() { echo "WARN $*"; }\n'
                  'systemctl() { [ "$1" = is-enabled ] && [ "$GARDE" = 1 ]; }\n'
                  'python3() { shift 3; echo "OUTIL $*" >&2; }\nGARDE="$1"\n' + b)
        p = subprocess.run(["bash", "-c", script, "essai", str(int(garde)), str(yes), __file__],
                           capture_output=True, text=True, timeout=30)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertNotIn("WARN", p.stdout)
        return p.stderr.splitlines()

    def test_mise_a_jour_garde_le_pare_feu(self):
        """Défaut corrigé : une question sans réponse retirait un pare-feu déjà gardé."""
        for yes in (0, 1):
            self.assertEqual(self.poser(garde=True, yes=yes),
                             ["OUTIL installer --sans-appliquer", "OUTIL appliquer --automatique"])

    def test_premiere_pose_demande_confirmation(self):
        self.assertEqual(self.poser(garde=False), ["OUTIL installer"])
        self.assertEqual(self.poser(garde=False, yes=1), ["OUTIL installer --sans-appliquer"])


if __name__ == "__main__":
    unittest.main()
