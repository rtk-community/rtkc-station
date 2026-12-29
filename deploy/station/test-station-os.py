#!/usr/bin/env python3
"""Mise à jour du système demandée depuis la page (station-os.sh, posé par install.sh) : place contrôlée avant de commencer,
archives d'apt effacées avant et après. Le vrai script est joué avec de faux apt-get et df, sans root.
Usage : python3 -I deploy/station/test-station-os.py"""
import os
import pathlib
import subprocess
import tempfile
import unittest

INSTALL = (pathlib.Path(__file__).resolve().parent / "install.sh").read_text(encoding="utf-8")
DEBUT, FIN = "station-os.sh <<'EOF2'\n", "\nEOF2\n"

FAUX = {
    "apt-get": """echo "$*" >> "$T/appels"
case " $* " in *" --assume-no "*) printf '%b' "$ANNONCE" ;; esac""",
    "df": 'echo Avail; echo "$LIBRE"',
    "runuser": 'echo "$DEMANDE"',
    "stat": "echo 0",
    "logger": 'echo "$*" >> "$T/journal"',
    "uname": "echo 6.1-essai",
}


def script():
    i = INSTALL.index(DEBUT) + len(DEBUT)
    return INSTALL[i:INSTALL.index(FIN, i) + 1]


class StationOs(unittest.TestCase):
    def jouer(self, demande, libre, annonce=""):
        with tempfile.TemporaryDirectory() as d:
            t = pathlib.Path(d)
            for nom, corps in FAUX.items():
                f = t / "bin" / nom
                f.parent.mkdir(exist_ok=True)
                f.write_text("#!/bin/bash\n" + corps + "\n", encoding="utf-8")
                f.chmod(0o755)
            (t / "os").mkdir()
            (t / "s.sh").write_text(script(), encoding="utf-8")
            env = dict(os.environ, PATH=f"{t}/bin:{os.environ['PATH']}", T=d, LIBRE=str(libre), ANNONCE=annonce, DEMANDE=demande)
            r = subprocess.run(["bash", str(t / "s.sh"), str(t), str(t / "os")], env=env, capture_output=True, text=True, timeout=60)
            appels = (t / "appels").read_text(encoding="utf-8").splitlines()
            return r.returncode, (t / "os/state").read_text(encoding="utf-8").split(), appels

    def test_place_suffisante(self):
        code, etat, appels = self.jouer("upgrade", 2_000_000_000, "Need to get 26.5 MB/1,040 MB of archives.\\nAfter this operation, 18.2 MB of additional disk space will be used.\\n")
        self.assertEqual((code, etat[0], etat[1]), (0, "done", "upgrade"))
        reels = [x for x in appels if "--assume-no" not in x]
        self.assertEqual(reels[0], "clean")
        self.assertIn(" update", reels[1])
        self.assertIn(" upgrade --with-new-pkgs", reels[2])
        self.assertEqual(reels[3], "clean")

    def test_place_insuffisante(self):
        for libre, annonce in ((900_000_000, "Need to get 200 MB of archives.\\nAfter this operation, 450 MB of additional disk space will be used.\\n"),
                               (1_300_000_000, "Need to get 100 kB of archives.\\nAfter this operation, 1.1 GB of additional disk space will be used.\\n")):
            code, etat, appels = self.jouer("upgrade", libre, annonce)
            self.assertEqual((code, etat[0], etat[3]), (1, "failed", "place"))
            self.assertFalse([x for x in appels if " upgrade " in f" {x} " and "--assume-no" not in x], "rien n'est commencé")

    def test_place_rendue_par_la_mise_a_jour(self):
        code, etat, _ = self.jouer("upgrade", 400_000_000, "Need to get 0 B/3,012 kB of archives.\\nAfter this operation, 900 MB disk space will be freed.\\n")
        self.assertEqual((code, etat[0]), (0, "done"))

    def test_disque_presque_plein(self):
        code, etat, appels = self.jouer("refresh", 250_000_000)
        self.assertEqual((code, etat[0], etat[3], appels), (1, "failed", "place", ["clean"]))


if __name__ == "__main__":
    unittest.main()
