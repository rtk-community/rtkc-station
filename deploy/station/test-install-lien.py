#!/usr/bin/env python3
"""install.sh : la commande rtkc-station quand le programme porte déjà ce nom.

Défaut trouvé par le banc de la voie A : install.sh pose le programme sous /usr/local/bin/$BIN, puis
le lien de commande `ln -sfn "$BIN" /usr/local/bin/rtkc-station`. Dans le paquet renommé (marque,
export rtkc-station), le programme s'appelle déjà rtkc-station : le lien remplaçait le programme
par un lien vers lui-même (« Too many levels of symbolic links »), et le service ne démarrait plus.

L'essai rejoue les vraies lignes d'install.sh (pose du programme et lien), chemins déplacés sous un
dossier temporaire, avec le programme à l'ancien nom et au nouveau, sur install.sh tel quel et
renommé par la marque (tools/marque/marque.py), puis lance la commande rtkc-station.
Usage : python3 -I deploy/station/test-install-lien.py"""
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ICI = pathlib.Path(__file__).resolve().parent
RACINE = ICI.parents[1]
DEBUT = 'install -m 0755 "$TMP/$BIN" "/usr/local/bin/$BIN"\n'


def bloc(texte):
    i = texte.index(DEBUT)
    j = texte.index("\n\n", i)
    return texte[i:j + 1].replace("/usr/local/bin", "$R/usr/local/bin")


def install_renomme(d):
    p = pathlib.Path(d) / "paquet"
    p.mkdir()
    shutil.copy(ICI / "install.sh", p / "install.sh")
    marque = RACINE / "tools/marque/marque.py"
    if marque.exists():
        subprocess.run(["python3", "-I", str(marque), "appliquer", str(p)], check=True, capture_output=True)
    elif not (ICI / "rtkc-station.service").exists():
        # Copie publiée (rtkc-station) : l'export a déjà appliqué la marque et n'emporte pas l'outil ;
        # install.sh copié est donc déjà celui du paquet renommé (même contrôle que PaquetRenomme).
        raise AssertionError("ni outil de marque, ni paquet déjà renommé : arbre inattendu")
    return (p / "install.sh").read_text(encoding="utf-8")


class LienDeCommande(unittest.TestCase):
    def poser(self, texte, nom):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        r = pathlib.Path(d.name)
        (r / "usr/local/bin").mkdir(parents=True)
        (r / "tmp").mkdir()
        prog = r / "tmp" / nom
        prog.write_text("#!/bin/sh\necho programme-ok\n")
        prog.chmod(0o755)
        script = f'set -euo pipefail\nR="$1"\nTMP="$R/tmp"\nBIN={nom}\n' + bloc(texte)
        # Deux passages : une réinstallation (mise à jour, voie A) ne doit rien casser non plus.
        for _ in range(2):
            p = subprocess.run(["bash", "-c", script, "essai", str(r)], cwd=r, capture_output=True, text=True,
                               timeout=30)
            self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        return r

    def verifier(self, r, nom, quoi):
        for c in {nom, "rtkc-station"}:
            p = r / "usr/local/bin" / c
            self.assertTrue(p.exists(), f"{quoi} : {c} absent ou lien sans fin")
            q = subprocess.run([str(p)], capture_output=True, text=True, timeout=10)
            self.assertEqual(q.stdout.strip(), "programme-ok", f"{quoi} : {c} ne lance pas le programme ({q.stderr})")
        self.assertFalse((r / "usr/local/bin" / nom).is_symlink(), f"{quoi} : le programme {nom} reste un fichier")

    def test_ancien_nom(self):
        t = (ICI / "install.sh").read_text(encoding="utf-8")
        self.verifier(self.poser(t, "rtkc-station"), "rtkc-station", "install.sh, rtkc-station")
        self.verifier(self.poser(t, "rtkc-station-master"), "rtkc-station-master",
                      "install.sh, rtkc-station-master")

    def test_nom_rtkc_station(self):
        t = (ICI / "install.sh").read_text(encoding="utf-8")
        self.verifier(self.poser(t, "rtkc-station"), "rtkc-station", "install.sh, rtkc-station")

    def test_paquet_renomme(self):
        with tempfile.TemporaryDirectory() as d:
            t = install_renomme(d)
        self.verifier(self.poser(t, "rtkc-station"), "rtkc-station", "install.sh renommé, rtkc-station")


if __name__ == "__main__":
    unittest.main()
