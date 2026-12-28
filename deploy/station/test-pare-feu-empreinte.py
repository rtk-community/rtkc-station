#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""install.sh : l'outil du pare-feu, lancé en root, vient du paquet de la Station et il est vérifié.

L'outil est livré avec la Station : install.sh ne le télécharge jamais à part. Celui d'une version
publiée est couvert par la signature du paquet ; toute autre copie (--binary, --from-source) doit avoir
l'empreinte SHA-256 écrite dans le script. Un outil absent ou différent arrête l'installation avec un
message clair, avant qu'elle ne touche au système et sans rien exécuter.

L'essai rejoue le vrai bloc d'install.sh (entre « outil du pare-feu : début » et « fin »), hors ligne :
`fetch` et `curl` font échouer l'essai, et l'empreinte attendue est celle d'un faux outil (puis une autre,
pour le refuser). Aucune connexion, rien d'exécuté en root. L'installation complète sans réseau est dans
test-install-hors-ligne.py.
Usage : python3 -I deploy/station/test-pare-feu-empreinte.py"""
import hashlib
import pathlib
import re
import subprocess
import tempfile
import unittest

ICI = pathlib.Path(__file__).resolve().parent
TEXTE = (ICI / "install.sh").read_text(encoding="utf-8")
DEPOT = ICI.parents[1]
LIEUX = {"station": "paquet/station", "depot": "paquet/pare-feu", "programme": "programme",
         "sources": "tmp/src/deploy/pare-feu", "signe": "tmp/signe"}
# Faux outil : s'il était exécuté, il laisserait une trace.
TRACE = "#!/bin/sh\ntouch \"$0.execute\"\n"
DEBUT, FIN = "# --- outil du pare-feu : début", "# --- outil du pare-feu : fin ---\n"


COMMANDES = re.search(r"^commandes_version\(\) \{\n.*?^\}\n", TEXTE, re.S | re.M)


def bloc():
    i = TEXTE.index(DEBUT)
    return TEXTE[i:TEXTE.index(FIN, i) + len(FIN)]


class PareFeu(unittest.TestCase):
    def test_livre_avec_son_empreinte(self):
        b = bloc()
        shas = re.findall(r"^FW_SHA256=([0-9a-f]{64})$", b, re.M)
        self.assertEqual(len(shas), 1, "empreinte SHA-256 : 64 chiffres hexadécimaux, une seule fois")
        outil = DEPOT / "deploy" / "pare-feu" / "rtkc-pare-feu"
        self.assertEqual(hashlib.sha256(outil.read_bytes()).hexdigest(), shas[0], "empreinte d'install.sh")
        # Copie du dépôt du hub : même empreinte dans EXPORT, contrôlée aussi par la tâche « socle ».
        self.assertIn(f"{shas[0]}  deploy/pare-feu/rtkc-pare-feu", (DEPOT / "EXPORT").read_text().splitlines())
        self.assertTrue(outil.stat().st_mode & 0o100, "outil exécutable")
        # Aucun téléchargement de l'outil, nulle part dans le script : ni depuis main, ni à une révision.
        self.assertNotRegex(b, r"\b(fetch|curl|wget|git) |https?://")
        self.assertNotRegex(TEXTE, r"rtkc-hub/raw/")
        # Le bloc est placé avant la pose du programme (rien n'est touché si l'outil est refusé).
        self.assertLess(TEXTE.index(DEBUT), TEXTE.index('install -m 0755 "$TMP/$BIN" "/usr/local/bin/$BIN"'))

    def jouer(self, contenu, ou="station", attendu=None, signe=False, en_place=False, no_fw=0, version="1.0.0-rc.2"):
        """contenu : faux outil, posé dans le dossier `ou` (None : nulle part)."""
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        r = pathlib.Path(d.name)
        for s in ("tmp/src/deploy/pare-feu", "tmp/signe", "paquet/station", "paquet/pare-feu", "programme", "sbin"):
            (r / s).mkdir(parents=True)
        if ou:
            (r / LIEUX[ou] / "rtkc-pare-feu").write_text(contenu)
        if en_place:
            (r / "sbin/rtkc-pare-feu").write_text("#!/bin/sh\n")
            (r / "sbin/rtkc-pare-feu").chmod(0o755)
        b, n = re.subn(r"^FW_SHA256=[0-9a-f]+$", "FW_SHA256=" + (attendu or hashlib.sha256(contenu.encode()).hexdigest()),
                       bloc(), flags=re.M)
        self.assertEqual(n, 1)
        for avant, apres in (('dirname "${BASH_SOURCE[0]}"', 'echo "$R/paquet/station"'), ("/usr/local/sbin", '"$R/sbin"')):
            self.assertEqual(b.count(avant), 1, avant)
            b = b.replace(avant, apres)
        script = ('set -euo pipefail\nR="$1"\nTMP="$R/tmp"\nNO_FW="$2"\nACTION=install\nBINARY="$3"\nPAQUET_VERIFIE="$4"\n'
                  'say() { echo "SAY $*"; }\nwarn() { echo "WARN $*"; }\ndie() { echo "DIE $*" >&2; exit 1; }\n'
                  'fetch() { echo "RÉSEAU $*" >&2; exit 9; }\ncurl() { fetch "$@"; }\nVERSION=' + version + '\n'
                  + (COMMANDES.group(0) if COMMANDES else "") + b + 'echo "OUTIL=$FW_TOOL"\n')
        p = subprocess.run(["bash", "-c", script, "essai", str(r), str(no_fw), str(r / "programme/rtkc-station") if ou == "programme" else "",
                            str(r / "tmp/signe") if signe else ""], capture_output=True, text=True, timeout=30)
        self.assertNotIn("RÉSEAU", p.stderr)
        self.assertFalse(list(r.rglob("*.execute")), "outil jamais exécuté à cette étape")
        return p, r

    def test_empreinte_juste(self):
        for ou in ("station", "programme", "depot", "sources"):
            with self.subTest(ou):
                p, r = self.jouer(TRACE, ou)
                self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                # Copie privée : ce qui est contrôlé est ce qui sera lancé.
                self.assertIn(f"OUTIL={r}/tmp/rtkc-pare-feu", p.stdout)
                self.assertEqual((r / "tmp/rtkc-pare-feu").read_text(), TRACE)

    def test_empreinte_fausse_refusee(self):
        for ou in ("station", "programme", "depot", "sources"):
            with self.subTest(ou):
                p, r = self.jouer(TRACE, ou, attendu="0" * 64, en_place=True)
                self.assertNotEqual(p.returncode, 0)
                self.assertRegex(p.stderr, r"outil du pare-feu refusé \(.*\) : empreinte SHA-256 différente")
                self.assertNotIn("OUTIL=", p.stdout)
                self.assertFalse((r / "tmp/rtkc-pare-feu").exists(), "outil refusé effacé")

    def test_version_publiee(self):
        """En ligne : l'outil du paquet signé, et lui seul, même si une autre copie est à côté du script."""
        p, r = self.jouer(TRACE, "signe", signe=True)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn(f"OUTIL={r}/tmp/signe/rtkc-pare-feu", p.stdout)
        p, r = self.jouer(TRACE, "station", signe=True)
        self.assertNotEqual(p.returncode, 0, p.stdout)
        self.assertIn("outil du pare-feu introuvable", p.stderr)

    def test_outil_absent(self):
        for signe in (False, True):
            p, _ = self.jouer("x", None, signe=signe)
            self.assertNotEqual(p.returncode, 0)
            self.assertIn("outil du pare-feu introuvable : rien n'est installé", p.stderr)
            self.assertIn("--sans-pare-feu", p.stderr)
            # La commande complète à copier, avec le script de la version demandée.
            for ligne in (("curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/v1.0.0-rc.2/deploy/station/install.sh",
                           "sudo bash install.sh --version 1.0.0-rc.2") if signe else ("sudo bash install.sh --binary ./rtkc-station",)):
                self.assertIn(ligne, p.stderr)
            # Retour à une version d'avant : le pare-feu déjà posé reste comme il est.
            p, _ = self.jouer("x", None, signe=signe, en_place=True)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertIn("WARN ce paquet ne contient pas l'outil du pare-feu", p.stdout)
            self.assertIn("OUTIL=\n", p.stdout)

    def test_commande_de_chaque_version(self):
        for demandee, donnee in (("1.0.0-rc.1", "1.0.0-rc.2"), ("1.0.0-rc.2", "1.0.0-rc.2"), ("0.9.9", "0.9.9")):
            p, _ = self.jouer("x", None, signe=True, version=demandee)
            self.assertIn(f"/raw/v{donnee}/deploy/station/install.sh\n  sudo bash install.sh --version {donnee}\n", p.stderr)

    def test_sans_pare_feu(self):
        for ou in ("station", None):
            p, _ = self.jouer(TRACE, ou, attendu="0" * 64, no_fw=1)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertIn("OUTIL=\n", p.stdout)

    def poser(self, garde, yes=0, nft=True, apt=True):
        """Vrai bloc 5 bis, faux outil et faux systemctl, terminal présent : appels faits à l'outil.
        nft : nftables présent ; apt : apt-get présent."""
        i = TEXTE.index("# --- 5 bis. Pare-feu de la machine")
        b = TEXTE[i:TEXTE.index('if [ "${IMAGE:-0}" = 1 ]; then\n  say "Image système', i)]
        self.assertIn("/dev/tty", b)
        b = b.replace("/dev/tty", "/dev/null")   # lisible partout, comme un terminal
        script = ('set -euo pipefail\nACTION=install\nETC=/etc/x\nFW_TOOL="$3"\nYES="$2"\n'
                  'say() { :; }\nwarn() { echo "WARN $*"; }\n'
                  'systemctl() { [ "$1" = is-enabled ] && [ "$GARDE" = 1 ]; }\n'
                  'python3() { shift 3; echo "OUTIL $*" >&2; }\nGARDE="$1"\nNFT="$4"\nAPT="$5"\n'
                  'command() { case "$*" in "-v nft") [ "$NFT" = 1 ] ;; "-v apt-get") [ "$APT" = 1 ] ;; *) builtin command "$@" ;; esac; }\n' + b)
        p = subprocess.run(["bash", "-c", script, "essai", str(int(garde)), str(yes), __file__,
                            str(int(nft)), str(int(apt))],
                           capture_output=True, text=True, timeout=30)
        self.assertEqual(p.returncode, 0, p.stderr)
        if nft:
            self.assertNotIn("WARN", p.stdout)
        else:
            self.assertRegex(p.stdout, r"WARN pare-feu non posé, car nftables manque : installez nftables.*, puis ")
        return p.stderr.splitlines()

    def test_mise_a_jour_garde_le_pare_feu(self):
        """Défaut corrigé : une question sans réponse retirait un pare-feu déjà gardé."""
        for yes in (0, 1):
            self.assertEqual(self.poser(garde=True, yes=yes),
                             ["OUTIL installer --sans-appliquer", "OUTIL appliquer --automatique"])

    def test_premiere_pose_demande_confirmation(self):
        self.assertEqual(self.poser(garde=False), ["OUTIL installer"])
        self.assertEqual(self.poser(garde=False, yes=1), ["OUTIL installer --sans-appliquer"])

    def test_sans_nftables(self):
        """nftables absent : outil posé si possible, aucune règle demandée, la suite à faire est dite."""
        for garde in (True, False):
            for yes in (0, 1):
                self.assertEqual(self.poser(garde, yes, nft=False), ["OUTIL installer --sans-appliquer"])
                self.assertEqual(self.poser(garde, yes, nft=False, apt=False), [])


if __name__ == "__main__":
    unittest.main()
