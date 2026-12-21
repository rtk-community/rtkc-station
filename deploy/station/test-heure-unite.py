"""Unité systemd de la Station : l'heure d'abord (correction de sécurité).

Sur un Raspberry Pi sans pile d'horloge, l'heure repart après une coupure de courant de la dernière
heure sauvegardée, puis chrony la remet à l'heure d'un coup. Le service doit démarrer après la
synchronisation de l'heure, sans jamais attendre sans fin. Vérifie l'unité livrée
(deploy/station/rtkc-station.service, copiée telle quelle dans le paquet C par
c_port/station-paquet/construire.sh), l'unité produite par install.sh (modèle passé au sed
d'install.sh, et unité intégrée du script lancé seul), et, si systemd-analyze est là, que systemd
l'accepte. ST_BINAIRE=<rtkc-station C> : essaie aussi --attendre-heure.

Usage : python3 -I deploy/station/test-heure-unite.py"""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import time
import unittest

ICI = pathlib.Path(__file__).resolve().parent
RACINE = ICI.parents[1]
MODELE = (ICI / "rtkc-station.service").read_text(encoding="utf-8")
INSTALL = (ICI / "install.sh").read_text(encoding="utf-8")


def directives(unite, nom):
    return re.findall(rf"^{nom}=(.*)$", unite, re.M)


LANCEUR = "/usr/local/libexec/rtkc/station-launcher.sh /usr/local/bin/rtkc-station"


def produite(binaire="rtkc-station", exec_start=LANCEUR):
    """L'unité qu'écrit install.sh à partir du modèle (même sed, ligne par ligne)."""
    out = []
    for ligne in MODELE.splitlines():
        ligne = ligne.replace("@BIN@", binaire, 1)
        if re.match(r"^ExecStart=", ligne):
            ligne = "ExecStart=" + exec_start
        out.append(ligne)
    return "\n".join(out) + "\n"


def integree():
    """Unité intégrée d'install.sh (script lancé seul, sans le modèle à côté)."""
    m = re.search(r'cat > "\$UNIT" <<EOF\n(.*?)\nEOF\n', INSTALL, re.S)
    assert m, "unité intégrée introuvable dans install.sh"
    return m.group(1).replace("$BIN", "rtkc-station").replace("$EXEC", "/usr/local/bin/rtkc-station")


class HeureDabord(unittest.TestCase):
    def verifier(self, unite, quoi):
        after = " ".join(directives(unite, "After")).split()
        wants = " ".join(directives(unite, "Wants")).split()
        self.assertIn("time-sync.target", after, f"{quoi} : After=time-sync.target")
        self.assertIn("time-sync.target", wants, f"{quoi} : Wants=time-sync.target (sinon la cible peut ne pas être tirée)")
        for d in ("Wants", "Requires", "After", "BindsTo"):
            self.assertNotIn("systemd-time-wait-sync.service", " ".join(directives(unite, d)),
                             f"{quoi} : pas de systemd-time-wait-sync (attente sans délai)")
        pre = directives(unite, "ExecStartPre")
        attente = [p for p in pre if "--attendre-heure" in p]
        self.assertEqual(len(attente), 1, f"{quoi} : une attente de l'heure dans ExecStartPre ({pre})")
        m = re.fullmatch(r"-(/usr/local/bin/rtkc-station(?:-master)?) --attendre-heure (\d+)", attente[0])
        self.assertTrue(m, f"{quoi} : ExecStartPre=-<programme> --attendre-heure N, échec ignoré ({attente[0]})")
        n = int(m.group(2))
        self.assertTrue(0 < n <= 600, f"{quoi} : attente bornée ({n} s)")
        t = directives(unite, "TimeoutStartSec")
        self.assertEqual(len(t), 1, f"{quoi} : TimeoutStartSec explicite")
        self.assertTrue(t[0].isdigit() and int(t[0]) >= n + 30,
                        f"{quoi} : TimeoutStartSec ({t[0]}) laisse finir l'attente ({n} s) et démarrer")
        self.assertTrue(re.search(r"^ExecStart=.*rtkc-station", unite, re.M), f"{quoi} : ExecStart gardé")
        # Le chien de garde et le reste du service ne changent pas.
        self.assertEqual(directives(unite, "WatchdogSec"), ["120"], quoi)
        self.assertEqual(directives(unite, "Restart"), ["always"], quoi)

    def test_modele(self):
        self.verifier(MODELE.replace("@BIN@", "rtkc-station"), "modèle")

    def test_unite_produite_par_install(self):
        u = produite()
        self.verifier(u, "unité produite (modèle + sed d'install.sh)")
        self.assertIn("ExecStartPre=-/usr/local/bin/rtkc-station --attendre-heure", u,
                      "le sed de ExecStart ne touche pas ExecStartPre")
        # Lanceur absent (hors ligne) : ExecStart = le programme, l'attente reste.
        self.verifier(produite(exec_start="/usr/local/bin/rtkc-station"), "unité produite sans lanceur")

    def test_unite_integree_identique(self):
        u = integree()
        self.verifier(u, "unité intégrée d'install.sh")
        for d in ("After", "Wants", "ExecStartPre", "TimeoutStartSec"):
            self.assertEqual(directives(u, d), directives(produite(), d), f"{d} : intégrée = modèle")

    def test_paquet_c_livre_l_unite(self):
        c = (RACINE / "c_port/station-paquet/construire.sh").read_text(encoding="utf-8")
        self.assertIn('"$DEPOT/deploy/station/rtkc-station.service"', c, "le paquet C livre cette unité")

    @unittest.skipUnless(shutil.which("systemd-analyze"), "systemd-analyze absent")
    def test_systemd_accepte(self):
        with tempfile.TemporaryDirectory() as d:
            u = produite(exec_start="/bin/true").replace("-/usr/local/bin/rtkc-station --attendre-heure",
                                                         "-/bin/true --attendre-heure")
            p = pathlib.Path(d) / "rtkc-station.service"
            p.write_text(u, encoding="utf-8")
            r = subprocess.run(["systemd-analyze", "verify", str(p)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertNotIn("Unknown", r.stdout + r.stderr)

    @unittest.skipUnless(os.environ.get("ST_BINAIRE"), "ST_BINAIRE non donné")
    def test_attente_bornee_du_programme(self):
        b = os.environ["ST_BINAIRE"]
        for etat, borne in (("synchro", 1.0), ("non", 4.0), ("inconnu", 1.0)):
            t = time.monotonic()
            r = subprocess.run([b, "--attendre-heure", "2"], env=dict(os.environ, ST_HORLOGE_ETAT=etat),
                               capture_output=True, text=True, timeout=30)
            self.assertEqual(r.returncode, 0, f"{etat} : {r.stderr}")
            self.assertLess(time.monotonic() - t, borne, f"{etat} : attente bornée")
        r = subprocess.run([b, "--attendre-heure", "x"], capture_output=True, text=True, timeout=10)
        self.assertEqual(r.returncode, 2)


if __name__ == "__main__":
    unittest.main()
