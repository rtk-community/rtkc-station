"""Unités systemd de la Station sous leur nom rtkc (deploy/station/install.sh, renommage rtkc).

    python3 -m pytest deploy/station/test_unites_station.py

Passe tel quel dans le dépôt ET dans la copie publiée (rtkc-station, tools/marque), où la marque
réécrit ce fichier comme install.sh. L'ancien nom n'y est donc jamais écrit en entier : il se lit
dans install.sh (RTKC_ANCIEN_PREFIXE, nom protégé de la marque), comme le fait install.sh lui-même.
Dans la copie, la ligne Alias= de l'ancien nom devient le nom de l'unité elle-même : poser_unite la
retire (une unité ne peut pas être son propre alias), et c'est voulu (docs/renommage-rtkc.md : copie
publiée sans alias de l'ancien nom ; avec --sans-reprise, l'ancien fichier gardé l'empêcherait).
Défaut corrigé le 21/12/2026 : l'essai écrivait les anciens noms en entier, la marque les rendait
égaux aux nouveaux et l'essai échouait dans la copie exportée (3 échecs, 1 erreur).
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
INSTALL = (HERE / "install.sh").read_text()
FONCTION = re.search(r"^poser_unite\(\) \{.*?^\}", INSTALL, re.S | re.M).group(0)
# Ancien préfixe, tel qu'install.sh le garde (nom protégé de la marque).
ANCIEN = re.search(r"^RTKC_ANCIEN_PREFIXE=(\S+)$", INSTALL, re.M).group(1)
# Copie publiée : l'unité principale ne porte plus l'ancien préfixe (ancienne et nouvelle Station
# ont alors des noms différents, comme dans ancienne_station_presente d'install.sh).
COPIE = not (HERE / f"{ANCIEN}-station.service").exists()


def bloc(nom):
    """Texte de l'unité rtkc-station-<nom> tel qu'install.sh le donne à poser_unite."""
    m = re.search(rf"^poser_unite rtkc-station-{re.escape(nom)} <<EOF2\n(.*?)^EOF2$", INSTALL, re.S | re.M)
    return m.group(1) if m else None


class PoserUnite(unittest.TestCase):
    def lancer(self, unites, sans_reprise=0, nom="os.path"):
        bin_ = unites.parent / "bin"
        bin_.mkdir(exist_ok=True)
        journal = unites.parent / "systemctl.log"
        (bin_ / "systemctl").write_text(f'#!/bin/sh\necho "$@" >> "{journal}"\n')
        (bin_ / "systemctl").chmod(0o755)
        f = FONCTION.replace("/etc/systemd/system", str(unites))
        script = (f"RTKC_ANCIEN_PREFIXE={ANCIEN}\nSANS_REPRISE={sans_reprise}\n" + f
                  + f"\nposer_unite rtkc-station-{nom}")
        r = subprocess.run(["bash", "-euc", script], input=bloc(nom), capture_output=True, text=True,
                           env={**os.environ, "PATH": f"{bin_}:{os.environ['PATH']}"}, timeout=20)
        self.assertEqual(r.returncode, 0, r.stderr)
        return journal.read_text().splitlines() if journal.exists() else []

    def verifier_alias(self, unite, nom):
        texte = unite.read_text()
        self.assertNotIn(f"Alias={unite.name}\n", texte, "unité alias d'elle-même")
        if COPIE:
            # Aucun alias de l'ancien nom : avec --sans-reprise (voie A), l'ancien fichier gardé
            # ferait échouer « systemctl enable » de la nouvelle unité.
            self.assertNotIn("Alias=", texte)
        else:
            self.assertIn(f"Alias={ANCIEN}-station-{nom}\n", texte)

    def test_pose_neuve_puis_reprise(self):
        for nom in ("power.path", "power.service", "os.path", "os.service"):
            with tempfile.TemporaryDirectory() as d:
                u = Path(d) / "unites"
                u.mkdir()
                self.assertEqual(self.lancer(u, nom=nom), [])
                self.assertEqual([p.name for p in u.iterdir()], [f"rtkc-station-{nom}"])
                self.verifier_alias(u / f"rtkc-station-{nom}", nom)
            with tempfile.TemporaryDirectory() as d:
                u = Path(d) / "unites"
                u.mkdir()
                (u / f"{ANCIEN}-station-{nom}").write_text("ancienne")
                self.assertEqual(self.lancer(u, nom=nom), [f"disable --now {ANCIEN}-station-{nom}"])
                self.assertEqual([p.name for p in u.iterdir()], [f"rtkc-station-{nom}"])
                self.verifier_alias(u / f"rtkc-station-{nom}", nom)

    def test_sans_reprise_ancienne_unite_gardee(self):
        """--sans-reprise (voie A) : l'unité de l'ancienne Station reste octet pour octet, ni
        arrêtée ni retirée ; la nouvelle est posée à côté."""
        with tempfile.TemporaryDirectory() as d:
            u = Path(d) / "unites"
            u.mkdir()
            (u / f"{ANCIEN}-station-os.path").write_text("ancienne\n")
            self.assertEqual(self.lancer(u, sans_reprise=1), [])
            self.assertEqual(sorted(p.name for p in u.iterdir()),
                             sorted([f"{ANCIEN}-station-os.path", "rtkc-station-os.path"]))
            self.assertEqual((u / f"{ANCIEN}-station-os.path").read_text(), "ancienne\n")
            self.verifier_alias(u / "rtkc-station-os.path", "os.path")

    def test_contre_epreuve_lien_garde(self):
        with tempfile.TemporaryDirectory() as d:
            u = Path(d) / "unites"
            u.mkdir()
            (u / "rtkc-station-os.path").write_text("nouvelle")
            (u / f"{ANCIEN}-station-os.path").symlink_to("rtkc-station-os.path")
            self.assertEqual(self.lancer(u), [])
            self.assertTrue((u / f"{ANCIEN}-station-os.path").is_symlink())


class Textes(unittest.TestCase):
    def test_ancien_prefixe(self):
        self.assertNotEqual(ANCIEN, "rtkc")
        # Dépôt : l'unité principale garde l'ancien nom (docs/renommage-rtkc.md) ; copie : le nouveau.
        self.assertEqual((HERE / "rtkc-station.service").exists(), COPIE)

    def test_unites_posees_sous_le_nouveau_nom_avec_alias(self):
        for nom in ("power.path", "power.service", "os.path", "os.service"):
            b = bloc(nom)
            self.assertIsNotNone(b, nom)
            alias = re.findall(r"(?m)^Alias=(\S+)$", b)
            # Dépôt : alias de l'ancien nom ; copie : la marque l'a rendu égal au nouveau nom, que
            # poser_unite retire (PoserUnite).
            self.assertEqual(alias, [f"rtkc-station-{nom}" if COPIE else f"{ANCIEN}-station-{nom}"], nom)
        self.assertIsNone(re.search(rf"cat > /etc/systemd/system/{ANCIEN}-station-(power|os)", INSTALL))
        self.assertIsNone(re.search(rf"enable --now {ANCIEN}-station-(power|os)", INSTALL))

    def test_inscription(self):
        unite = (HERE / "rtkc-station-enrollment.service").read_text()
        alias = re.findall(r"(?m)^Alias=(\S+)$", unite)
        # Copie : jamais alias d'elle-même (retiré par la marque, tools/marque/substitutions.tsv).
        self.assertEqual(alias, [] if COPIE else [f"{ANCIEN}-station-enrollment.service"])
        self.assertFalse((HERE / f"{ANCIEN}-station-enrollment.service").exists())
        conf = (HERE / "enrollment-required.conf").read_text()
        self.assertIn("Requires=rtkc-station-enrollment.service", conf)


if __name__ == "__main__":
    unittest.main()
