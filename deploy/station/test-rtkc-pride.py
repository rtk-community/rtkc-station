#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""Essais de rtkc-pride : installation, contrôle et retrait dans une racine d'essai, avec un faux dépôt local.
Aucun fichier de PRIDE, aucun accès à Internet, ni systemd ni compte de la machine touchés.

Usage (administrateur : la construction se fait sous un compte sans droit) :
  sudo python3 -I deploy/station/test-rtkc-pride.py"""
import fcntl
import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ICI = pathlib.Path(__file__).resolve().parent
SCRIPT = (ICI / "rtkc-pride").read_text(encoding="utf-8")
PROGRAMMES = {"arsig": ["arsig"], "lsq": ["lsq"], "tedit": ["tedit"], "redig": ["redig"], "orbit": ["sp3orb"], "spp": ["spp"],
              "mhm": ["mhm"], "utils": ["get_ctrl", "pbopos", "xyz2enu"], "lib": ["libcom.a"]}
TABLES = ("config_template", "file_name", "gpt3_1.grd", "oceanload", "orography_ell", "orography_ell_1x1", "sat_parameters")
PIECES = ["LICENSE.txt", "scripts/pdp3.sh", *(f"table/{t}" for t in TABLES)]


def git(dossier, *a):
    env = {"PATH": "/usr/bin:/bin", "HOME": str(dossier), "GIT_CONFIG_NOSYSTEM": "1"}
    proprietaire = dossier.stat().st_uid  # git refuse un dépôt d'un autre compte
    return subprocess.run(["git", "-C", str(dossier), "-c", "user.name=essai", "-c", "user.email=essai@localhost", *a],
                          check=True, capture_output=True, text=True, env=env, user=proprietaire,
                          group=proprietaire, extra_groups=[]).stdout.strip()


class Essai(unittest.TestCase):
    def setUp(self):
        self.base = pathlib.Path(tempfile.mkdtemp(prefix="rtkc-pride-", dir="/var/tmp"))
        self.addCleanup(shutil.rmtree, self.base)
        self.base.chmod(0o755)
        self.racine = self.base / "racine"
        (self.racine / "usr/local/bin").mkdir(parents=True)
        (self.racine / "etc/rtkc-station").mkdir(parents=True)
        (self.racine / "etc/rtkc-station/station.toml").write_text("garde = 1\n", encoding="utf-8")
        self.station("echo 'usage : rtkc-station --second-calcul calculer'")
        self.outils = self.base / "outils"
        self.outils.mkdir()
        for o in ("gfortran", "bc"):
            if not shutil.which(o):
                self.faux(o, "echo faux")
        self.memoire(4000)
        self.depot = self.base / "depot"
        self.commit = self.faire_depot()
        self.sommes = self.empreinte()

    def station(self, corps):
        p = self.racine / "usr/local/bin/rtkc-station"
        p.write_text(f"#!/bin/sh\n{corps}\n", encoding="utf-8")
        p.chmod(0o755)

    def faux(self, nom, corps):
        p = self.outils / nom
        p.write_text(f"#!/bin/sh\n{corps}\n", encoding="utf-8")
        p.chmod(0o755)

    def memoire(self, mio):
        (self.base / "meminfo").write_text(f"MemTotal: 9 kB\nMemAvailable: {mio * 1024} kB\n", encoding="utf-8")

    def faire_depot(self, casse=False):
        shutil.rmtree(self.depot, ignore_errors=True)
        for d, noms in PROGRAMMES.items():
            p = self.depot / "src" / d
            p.mkdir(parents=True)
            regle = "\tfalse\n" if casse and d == "lsq" else "".join(f"\tprintf '#!/bin/sh\\n' > {n} && chmod 755 {n}\n" for n in noms)
            # La construction écrit qui elle est : jamais l'administrateur, jamais son environnement.
            (p / "Makefile").write_text(f"all:\n\t@test $$(id -u) != 0 && test -z \"$$SECRET_ESSAI\"\n{regle}", encoding="utf-8")
        (self.depot / "src/header").mkdir()
        (self.depot / "src/header/a.h").write_text("x\n", encoding="utf-8")
        (self.depot / "src/otl").mkdir()
        (self.depot / "src/otl/interdit.f").write_text("C copie interdite\n", encoding="utf-8")
        (self.depot / "src/Makefile").write_text("all:\n\tfalse\n", encoding="utf-8")
        for f in PIECES:
            (self.depot / f).parent.mkdir(exist_ok=True)
            (self.depot / f).write_text(f"{f}\n", encoding="utf-8")
        git(self.depot, "init", "-q")
        git(self.depot, "config", "uploadpack.allowFilter", "true")
        git(self.depot, "config", "uploadpack.allowAnySHA1InWant", "true")
        git(self.depot, "add", "-A")
        git(self.depot, "commit", "-q", "-m", "essai")
        commit = git(self.depot, "rev-parse", "HEAD")
        for p in (self.depot, *self.depot.rglob("*")):
            os.chown(p, 64123, 64123)
        return commit

    def empreinte(self):
        fichiers = [f for f in git(self.depot, "ls-files").splitlines() if not f.startswith("src/otl/") and f != "src/Makefile"]
        lignes = "".join(f"{hashlib.sha256((self.depot / f).read_bytes()).hexdigest()}  ./{f}\n" for f in sorted(fichiers, key=lambda f: f"./{f}".encode()))
        return hashlib.sha256(lignes.encode()).hexdigest()

    def lancer(self, *a, sommes=None):
        s = re.sub(r"(?m)^COMMIT=\S+", f"COMMIT={self.commit}", SCRIPT)
        s = re.sub(r"(?m)^SOURCES_SHA256=\S+", f"SOURCES_SHA256={sommes or self.sommes}", s)
        p = self.base / "rtkc-pride"
        p.write_text(s, encoding="utf-8")
        env = {"PATH": f"{self.outils}:/usr/sbin:/usr/bin:/sbin:/bin", "RTKC_PRIDE_RACINE": str(self.racine), "SECRET_ESSAI": "x",
               "RTKC_PRIDE_DEPOT": f"file://{self.depot}", "RTKC_PRIDE_MEMINFO": str(self.base / "meminfo"),
               "HOME": str(self.base)}
        r = subprocess.run(["bash", str(p), *a], capture_output=True, text=True, env=env, stdin=subprocess.DEVNULL,
                           start_new_session=True, timeout=300, check=False)
        return r.returncode, r.stdout + r.stderr

    def arbre(self):
        return sorted(str(p.relative_to(self.racine)) for p in self.racine.rglob("*"))

    def refuse(self, motif, *a, **k):
        code, texte = self.lancer(*a, **k)
        self.assertNotEqual(code, 0, texte)
        self.assertRegex(texte, motif)

    def installe(self):
        code, texte = self.lancer("installer", "--oui")
        self.assertEqual(code, 0, texte)
        return self.racine / "opt/pride-pppar"

    def rien(self):
        self.assertEqual(list((self.racine / "opt").iterdir()) if (self.racine / "opt").is_dir() else [], [])
        self.assertFalse((self.racine / "etc/systemd").exists())

    def test_installer_verifier_retirer(self):
        avant = self.arbre()
        d = self.installe()
        self.assertEqual(sorted(p.name for p in d.iterdir()), ["EMPREINTES", "LICENSE.txt", "ORIGINE", "bin", "outils", "table"])
        self.assertEqual(sorted(p.name for p in (d / "bin").iterdir()),
                         ["arsig", "get_ctrl", "lsq", "mhm", "pbopos", "pdp3", "redig", "sp3orb", "spp", "tedit", "xyz2enu"])
        self.assertIn(f"commit {self.commit}", (d / "ORIGINE").read_text(encoding="utf-8"))
        self.assertFalse([p for p in d.rglob("*") if b"copie interdite" in (p.read_bytes() if p.is_file() else b"")])
        self.assertTrue(all(p.stat().st_uid == 0 and not p.stat().st_mode & 0o022 for p in d.rglob("*")))
        self.assertEqual(self.lancer("verifier")[0], 0)
        self.assertEqual(self.lancer("installer", "--oui")[0], 0, "seconde installation")
        self.assertEqual([p.name for p in (self.racine / "opt").iterdir()], ["pride-pppar"])
        self.assertEqual(self.lancer("retirer", "--oui")[0], 0)
        restes = [p for p in self.arbre() if p not in avant]
        self.assertTrue(all((self.racine / p).is_dir() and not list((self.racine / p).glob("*[!/]*.*")) for p in restes), restes)
        self.assertFalse([p for p in restes if "pride" in p], restes)
        self.assertEqual((self.racine / "etc/rtkc-station/station.toml").read_text(encoding="utf-8"), "garde = 1\n")

    def test_32_bits(self):
        self.faux("uname", "echo armv7l")
        self.refuse("64 bits", "installer", "--oui")
        self.rien()

    def test_telechargement_interrompu(self):
        d = self.installe()
        avant = (d / "EMPREINTES").read_bytes()
        self.depot.rename(self.base / "depot-interrompu")
        self.refuse("téléchargement impossible", "installer", "--oui")
        self.assertEqual((d / "EMPREINTES").read_bytes(), avant)
        self.assertEqual([p.name for p in (self.racine / "opt").iterdir()], ["pride-pppar"])

    def test_sans_accord(self):
        self.refuse("abandon", "installer")
        self.rien()

    def test_place(self):
        self.memoire(499)
        self.refuse("mémoire libre insuffisante", "installer", "--oui")
        self.rien()
        self.memoire(4000)
        self.faux("df", "printf 'F B U A C M\\nx 9 9 409600 9 /\\n'")
        self.refuse("place libre insuffisante", "installer", "--oui")
        self.rien()

    def test_station_ancienne(self):
        self.station("echo autre")
        self.refuse("trop ancienne", "installer", "--oui")
        self.rien()

    def test_fichiers_interdits(self):
        # Un serveur qui ignore le filtre enverrait tout : l'installation s'arrête.
        git(self.depot, "config", "uploadpack.allowFilter", "false")
        self.refuse("filtre indisponible.*src/otl", "installer", "--oui")
        self.rien()

    def test_sources_changees(self):
        self.refuse("empreinte des sources différente", "installer", "--oui", sommes="0" * 64)
        self.rien()
        self.commit = "0" * 40
        self.refuse("téléchargement impossible", "installer", "--oui")
        self.rien()

    def test_construction_ratee_garde_l_ancienne(self):
        d = self.installe()
        avant = (d / "EMPREINTES").read_bytes()
        self.commit = self.faire_depot(casse=True)
        self.sommes = self.empreinte()
        self.refuse("construction impossible .lsq.", "installer", "--oui")
        self.assertEqual((d / "EMPREINTES").read_bytes(), avant)
        self.assertEqual([p.name for p in (self.racine / "opt").iterdir()], ["pride-pppar"])

    def test_restes_d_une_coupure(self):
        opt = self.racine / "opt"
        autre = self.base / "autre"
        autre.mkdir()
        (autre / "garde").write_text("garde", encoding="utf-8")
        # Reste d'une installation coupée : dossier de l'administrateur, avec des fichiers du compte à part.
        reste = opt / ".pride-pppar.Ab3dE9"
        (reste / "source").mkdir(parents=True)
        (reste / "source/a").write_text("x", encoding="utf-8")
        (reste / "source/lien").symlink_to(autre)
        os.chown(reste / "source", 64123, 64123)
        # Ce qui ne doit pas bouger : autre propriétaire, lien, autre nom.
        for n in (".pride-pppar.compte", ".pride-pppar.abc", ".pride-pppar.tropLong", "autre-chose"):
            (opt / n).mkdir()
        os.chown(opt / ".pride-pppar.compte", 64123, 64123)
        (opt / ".pride-pppar.unLien").symlink_to(autre)
        gardes = [".pride-pppar.abc", ".pride-pppar.compte", ".pride-pppar.tropLong", ".pride-pppar.unLien", "autre-chose"]
        self.installe()
        self.assertEqual(sorted(p.name for p in opt.iterdir()), [*gardes, "pride-pppar"])
        self.assertEqual((autre / "garde").read_text(encoding="utf-8"), "garde")

    def test_une_seule_installation_a_la_fois(self):
        opt = self.racine / "opt"
        en_cours = opt / ".pride-pppar.Ab3dE9"
        en_cours.mkdir(parents=True)
        verrou = os.open(opt, os.O_RDONLY)
        self.addCleanup(os.close, verrou)
        fcntl.flock(verrou, fcntl.LOCK_EX)
        self.refuse("déjà en cours", "installer", "--oui")
        self.assertTrue(en_cours.is_dir())

    def test_dossier_d_un_autre(self):
        d = self.racine / "opt/pride-pppar"
        d.mkdir(parents=True)
        (d / "a").write_text("garde", encoding="utf-8")
        self.refuse("ne vient pas de cette commande", "installer", "--oui")
        self.refuse("ne vient pas de cette commande", "retirer", "--oui")
        self.assertEqual((d / "a").read_text(encoding="utf-8"), "garde")
        shutil.rmtree(d)
        autre = self.base / "autre"
        autre.mkdir()
        (autre / "ORIGINE").write_text("installe_par rtkc-pride\n", encoding="utf-8")
        d.symlink_to(autre)
        self.refuse("ne vient pas de cette commande", "retirer", "--oui")
        self.assertTrue((autre / "ORIGINE").exists())

    def test_verifier_voit_les_changements(self):
        self.refuse("pas installé", "verifier")
        d = self.installe()
        (d / "bin/lsq").write_text("autre", encoding="utf-8")
        self.refuse("a changé", "verifier")
        self.installe()
        (d / "bin/plus").write_text("x", encoding="utf-8")
        self.refuse("ajouté ou retiré", "verifier")
        self.installe()
        (d / "table/oceanload").chmod(0o666)
        self.refuse("modifiable", "verifier")

    def test_service(self):
        self.installe()
        u = self.racine / "etc/systemd/system"
        s = (u / "rtkc-pride.service").read_text(encoding="utf-8")
        for l in ("User=rtkc-pride", "PrivateNetwork=yes", "MemoryMax=600M", "CPUQuota=100%", "Nice=19", "KillMode=control-group",
                  "NoNewPrivileges=yes", "ProtectSystem=strict", "InaccessiblePaths=-/etc/rtkc-station", "CapabilityBoundingSet="):
            self.assertIn(f"\n{l}\n", s)
        self.assertNotIn("SupplementaryGroups", s)
        if shutil.which("systemd-analyze"):
            faux = self.base / "unites"
            faux.mkdir()
            for f in u.iterdir():
                (faux / f.name).write_text(f.read_text(encoding="utf-8").replace("/usr/local/bin/rtkc-station", "/bin/true"), encoding="utf-8")
            r = subprocess.run(["systemd-analyze", "verify", str(faux / "rtkc-pride.service"), str(faux / "rtkc-pride.path")],
                               capture_output=True, text=True, check=False)
            self.assertEqual([l for l in r.stderr.splitlines() if "rtkc-pride" in l], [], r.stderr)


if __name__ == "__main__":
    if os.getuid() != 0:
        sys.exit("à lancer avec sudo")
    unittest.main()
