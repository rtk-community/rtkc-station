#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Licences des bibliothèques liées dans le paquet de la Station : le contrôle est essayé.

    python3 -I c_port/station-paquet/banc/essai-licences.py

Le vrai construire.sh fabrique un paquet, et l'étape « Contrôle du paquet » de publication.yml,
extraite du flux, le relit. Seuls les outils lourds sont faux (docker, clang, make, file, strip) :
rien n'est téléchargé ni compilé, le programme est un petit script. Dossier jetable.
Les constructions pour une autre machine (statiques, musl) sont relues aussi : elles nomment le
compilateur de celle qui construit, pour les outils compilés puis lancés en route.
"""
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

DEPOT = Path(__file__).resolve().parents[3]
CIBLE = "x86_64-unknown-linux-musl"
APROPOS = '[["OpenSSL","3","Apache-2.0"],["libevent","2","BSD-3-Clause"],["musl","1","MIT"],["zlib","1","Zlib"]]'
ENTETES = """  Type: DYN (Position-Independent Executable file)
  GNU_STACK 0x0 0x0 0x0 0x0 0x0 RW 0
  GNU_RELRO 0x0 0x0 0x0 0x1 0x1 R 0
 0x000000006ffffffb (FLAGS_1) Flags: NOW PIE
 77: 0040180a 10 FUNC GLOBAL DEFAULT 6 __stack_chk_fail
"""
FAUX = {
    "docker": "exit 9",
    "clang-18": 'echo "faux clang 18"',
    "ld.lld": "exit 9",
    # strip : une copie ; make : écrit le faux programme à l'endroit demandé (dernier argument).
    "llvm-strip-18": 'if [[ $1 = --keep-symbol=__stack_chk_fail ]]; then shift; fi; cp -- "$3" "$2"',
    "readelf": "cat <<'ELF'\n" + ENTETES + "ELF\n",
    "make": 'for d; do :; done; mkdir -p "$(dirname "$d")"; cp -- "$FAUX_PROGRAMME" "$d"',
    "file": 'echo "ELF 64-bit LSB executable, x86-64, statically linked"',
}


def etape(nom):
    """Script d'une étape de publication.yml, tel que GitHub le joue."""
    flux = (DEPOT / ".github/workflows/publication.yml").read_text(encoding="utf-8")
    m = re.search(rf"(?m)^      - name: {re.escape(nom)}\n        run: \|\n((?:          .*\n|\n)+)", flux)
    if m is None:
        raise AssertionError(f"étape « {nom} » introuvable dans publication.yml")
    return re.sub(r"(?m)^          ", "", m.group(1))


class Licences(unittest.TestCase):
    def setUp(self):
        self.t = Path(tempfile.mkdtemp(prefix="essai-licences-"))
        self.addCleanup(shutil.rmtree, self.t)
        self.numero = (DEPOT / "c_port/station/VERSION").read_text(encoding="utf-8").strip()
        self.nom = f"rtkc-station-c-{self.numero}-{CIBLE}"
        # Copie des seuls fichiers lus : l'essai peut y retirer un texte sans toucher au dépôt.
        self.depot = self.t / "depot"
        for f in ("c_port/station-paquet", "deploy/station", "deploy/pare-feu", "tools"):
            shutil.copytree(DEPOT / f, self.depot / f)
        (self.depot / "c_port/station").mkdir()
        shutil.copy(DEPOT / "c_port/station/VERSION", self.depot / "c_port/station/VERSION")
        shutil.copy(DEPOT / "LICENSE", self.depot / "LICENSE")
        self.textes = self.depot / "c_port/station-paquet/licences"
        table = self.textes / "versions.tsv"
        lignes = table.read_text(encoding="utf-8").splitlines() if table.exists() else []
        self.lignes = [x.split("\t") for x in lignes if x and not x.startswith("#")]
        bin_ = self.t / "bin"
        bin_.mkdir()
        for nom, corps in FAUX.items():
            (bin_ / nom).write_text(f"#!/bin/bash\n{corps}\n", encoding="utf-8")
            (bin_ / nom).chmod(0o755)
        self.programme = self.t / "programme"
        self.ecrire_programme(APROPOS)
        self.racine = self.t / "racine"
        (self.racine / "usr/lib").mkdir(parents=True)
        (self.racine / "usr/lib/libevent_core.a").touch()
        poses = {f"{x[2]}-{x[3]}-r4\n" for x in self.lignes if x[2] != "-"}
        self.paquets = "".join(sorted(poses)) + "libgcc-14.2.0-r6\n"
        (self.racine / ".paquets").write_text(self.paquets, encoding="utf-8")
        self.env = {"PATH": f"{bin_}:/usr/bin:/bin", "HOME": str(self.t), "LC_ALL": "C.UTF-8",
                    "RACINE": str(self.racine), "FAUX_PROGRAMME": str(self.programme),
                    "RUNNER_TEMP": str(self.t), "GITHUB_WORKSPACE": str(self.depot), "ARCH": "x86_64",
                    "CIBLE": CIBLE, "ELF": "ELF 64-bit LSB .*x86-64", "QEMU": "",
                    "VERSION": self.numero, "PROGRAMME": self.numero, "GITHUB_SHA": "inconnu"}

    def ecrire_programme(self, apropos):
        self.programme.write_text(f'#!/bin/sh\necho "Station {self.numero}"\nexit 0\n{apropos}\n', encoding="utf-8")
        self.programme.chmod(0o755)

    def lancer(self, *args, **k):
        return subprocess.run(args, env=self.env, stdin=subprocess.DEVNULL, text=True, capture_output=True,
                              check=False, timeout=120, **k)

    def construire(self):
        return self.lancer("bash", str(self.depot / "c_port/station-paquet/construire.sh"), "x86_64",
                           str(self.t / "sortie"))

    def archive(self):
        return self.t / "sortie" / f"{self.nom}.tar.gz"

    def controle(self, changer=None):
        """L'étape du flux, sur l'archive construite, changée ou non avant d'être relue."""
        d = self.t / "flux"
        for x in (d, self.t / "relu"):
            shutil.rmtree(x, ignore_errors=True)
        (d / "paquets/x86_64").mkdir(parents=True)
        with tarfile.open(self.archive()) as a:
            a.extractall(d, filter="data")
        if changer:
            changer(d / self.nom)
        with tarfile.open(d / "paquets/x86_64" / self.archive().name, "w:gz") as a:
            a.add(d / self.nom, arcname=self.nom)
        return self.lancer("bash", "-c", etape("Contrôle du paquet"), cwd=d)

    def test_controle_du_programme_livre(self):
        # Un fichier déclaré statique par file ne suffit pas. Rejouer la vraie étape,
        # en ne changeant à chaque tour qu'une propriété de la copie livrée.
        p = self.construire()
        self.assertEqual(p.returncode, 0, p.stderr)
        lecteur = self.t / "bin/readelf"
        for ancien, nouveau, attendu in [
            ("DYN", "EXEC", "DYN"), ("GNU_RELRO", "NOTE", "GNU_RELRO"),
            (" RW ", " RWE ", "GNU_STACK"), ("GNU_STACK", "NOTE", "GNU_STACK"),
            (" NOW ", " ", "immédiate"), (" PIE", "", "PIE"),
            ("DEFAULT 6", "DEFAULT UND", "__stack_chk_fail"),
            ("__stack_chk_fail", "__autre", "__stack_chk_fail"),
            ("  Type:", "  INTERP 0x1\n  Type:", "interpréteur"),
            ("  Type:", "  0x01 (NEEDED) libc\n  Type:", "bibliothèque"),
        ]:
            with self.subTest(attendu=attendu):
                texte = ENTETES.replace(ancien, nouveau)
                lecteur.write_text("#!/bin/sh\ncat <<'ELF'\n" + texte + "ELF\n", encoding="utf-8")
                r = self.controle()
                self.assertNotEqual(r.returncode, 0)
                self.assertIn(attendu, r.stderr)

    def test_paquet_complet(self):
        p = self.construire()
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout, f"{self.archive()}\n")
        with tarfile.open(self.archive()) as a:
            noms = {n.split("/", 1)[1] for n in a.getnames() if "/licences/" in n}
        self.assertEqual({x[1] for x in self.lignes},
                         {"musl", "libevent", "OpenSSL", "zlib", "Jansson", "libgcc", "Decipede", "RTKLIB", "serde_json", "toml-rs",
                          "rust-url", "chrono", "lettre", "email-encoding", "email_address", "tables Unicode",
                          "nalgebra", "matrixmultiply"})
        self.assertEqual(noms, {f"licences/{x[0]}" for x in self.lignes} | {"licences/versions.tsv"})
        p = self.controle()
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)

    def test_jansson(self):
        """Jansson, lié avec les sources du levé : posé, écrit dans CONSTRUCTION, avec ses deux licences."""
        self.ecrire_programme(APROPOS.replace('[["', '[["Jansson","2","MIT"],["', 1))
        p = self.construire()
        self.assertEqual(p.returncode, 0, p.stderr)
        p = self.controle()
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        construction = (self.t / "flux" / self.nom / "CONSTRUCTION").read_text(encoding="utf-8")
        self.assertRegex(construction, r"(?m)^  jansson-static-[0-9.]+-r[0-9]+$")
        script = (DEPOT / "c_port/station-paquet/construire.sh").read_text(encoding="utf-8")
        poses = re.search(r'(?m)^PAQUETS="(.*)"$', script).group(1).split()
        self.assertLessEqual({x[2] for x in self.lignes if x[2] != "-"} | {"jansson-dev"}, set(poses))
        texte = (self.textes / "jansson.txt").read_text(encoding="utf-8")
        for droits in ("Copyright (c) 2009-2024 Petri Lehtinen", "1991, 2000, 2001 by Lucent Technologies"):
            self.assertIn(droits, texte)

    def test_flux_refuse_un_paquet_incomplet(self):
        self.assertEqual(self.construire().returncode, 0)
        cas = [("sans le dossier", lambda d: shutil.rmtree(d / "licences"), "licences")]
        for x in self.lignes:
            cas.append((f"sans {x[0]}", lambda d, f=x[0]: (d / "licences" / f).unlink(), f"{x[0]} absent"))
        cas += [
            ("texte tronqué", lambda d: (d / "licences/musl.txt").write_text("MIT\n"), "musl.txt : texte différent"),
            ("table retirée", lambda d: (d / "licences/versions.tsv").unlink(), "versions.tsv absent"),
            ("table changée", lambda d: (d / "licences/versions.tsv").write_text("x\n"), "différent de celui du dépôt"),
            ("fichier en trop", lambda d: (d / "licences/autre.txt").touch(), "autre.txt : absent de versions.tsv"),
            ("autre version liée", lambda d: (d / "CONSTRUCTION").write_text(re.sub(
                r"zlib-static-\S+-r", "zlib-static-0.9-r", (d / "CONSTRUCTION").read_text())), "en version 0.9"),
        ]
        for quoi, changer, message in cas:
            with self.subTest(quoi):
                p = self.controle(changer)
                self.assertNotEqual(p.returncode, 0, p.stdout)
                self.assertIn(message, p.stdout + p.stderr)

    def test_construction_refusee(self):
        def absent():
            (self.textes / "openssl.txt").unlink()

        def version():
            t = re.sub(r"(?m)^(openssl-libs-static)-\S+-r", r"\1-3.9.9-r", self.paquets)
            (self.racine / ".paquets").write_text(t, encoding="utf-8")

        def introuvable():
            (self.racine / ".paquets").write_text("", encoding="utf-8")

        def nouvelle():
            self.ecrire_programme(APROPOS.replace('[["', '[["Autre","1.0","MIT"],["', 1))

        def sans_paquet():
            # « Decipede » n'est pas une bibliothèque : son texte n'en couvre aucune.
            self.ecrire_programme(APROPOS.replace('[["', '[["Decipede","1","BSD-3-Clause"],["', 1))

        def sans_entetes():
            # zlib1g-dev ou libssl-dev absent de la machine qui construit : l'outil des pages en a besoin.
            (self.t / "bin/clang-18").write_text("#!/bin/bash\nexit 1\n", encoding="utf-8")

        # Un texte ou une version en défaut arrête avant de compiler (make jamais lancé) ; une
        # bibliothèque sans texte ne se voit que dans le programme construit.
        for quoi, message, compile_ in ((sans_entetes, "installer zlib1g-dev et libssl-dev", False),
                                        (absent, "openssl.txt absent", False),
                                        (version, "en version 3.9.9", False),
                                        (introuvable, "introuvable", False),
                                        (nouvelle, "Autre : bibliothèque liée sans texte", True),
                                        (sans_paquet, "Decipede : bibliothèque liée sans texte", True)):
            with self.subTest(quoi.__name__):
                self.doCleanups()
                self.setUp()
                quoi()
                p = self.construire()
                self.assertNotEqual(p.returncode, 0)
                self.assertIn(message, p.stderr)
                self.assertFalse(self.archive().exists(), "aucune archive produite")
                construit = self.t / "sortie/.construction-x86_64/build/rtkc-station"
                self.assertEqual(construit.exists(), compile_, "programme compilé ou non")

    def test_compilateur_de_la_machine(self):
        """CC vise une autre machine : sans CC_HOTE, les outils lancés ici (tables, pages) ne se lient pas."""
        vus = set()
        for f in sorted((DEPOT / "c_port").glob("station*/**/*")):
            if f.suffix not in (".mk", ".sh"):
                continue
            for appel in re.sub(r"\\\n\s*", " ", f.read_text(encoding="utf-8")).splitlines():
                if re.match(r"\s*(\$\(MAKE\)|make) ", appel) and 'LDFLAGS="-static' in appel:
                    vus.add(f.name)
                    with self.subTest(f.name):
                        self.assertIn(" CC_HOTE=clang-18 ", appel)
        self.assertEqual(vus, {"construire.sh", "parite_musl.sh", "sans-rust.mk"})

    def test_textes_du_depot(self):
        p = self.lancer(sys.executable, "-I", str(DEPOT / "tools/licences_paquet.py"), "depot")
        self.assertEqual(p.returncode, 0, p.stderr)

    def test_code_repris(self):
        """Mentions que COPYRIGHT de musl ne donne pas, et celles du code réécrit d'après d'autres projets."""
        def mots(t):
            return " ".join(re.sub(r"(?m)^\s*(/\*|\*/|\*)?", " ", t).replace("*/", " ").split())

        bsd = "Redistributions in binary form must reproduce the above copyright notice"
        mit = "The above copyright notice and this permission notice"
        unicode = "this copyright and permission notice appear with all copies of the Data Files or Software"
        for f, droits, avis in (("musl-memcpy-arm.txt", "Copyright (C) 2008 The Android Open Source Project", bsd),
                                ("decipede.txt", "Copyright (c) 2026, the decipede authors", bsd),
                                ("rtklib.txt", "Copyright (c) 2007-2020, T. Takasu", bsd),
                                ("nalgebra.txt", "Copyright 2020 Sébastien Crozet", "Apache License Version 2.0"),
                                ("matrixmultiply.txt", "Copyright (c) 2016 - 2023 Ulrik Sverdrup", mit),
                                ("serde_json.txt", "Permission is hereby granted", mit),
                                ("toml.txt", "Copyright (c) Individual contributors", mit),
                                ("url.txt", "Copyright (c) 2013-2025 The rust-url developers", mit),
                                ("chrono.txt", "Copyright (c) 2014, Kang Seonghoon.", mit),
                                ("lettre.txt", "Copyright (c) 2019-2025 Paolo Barbolini", mit),
                                ("email-encoding.txt", "Copyright (c) 2021-2026 Paolo Barbolini", mit),
                                ("email_address.txt", "Copyright (c) 2019 Simon Johnston", mit),
                                ("unicode.txt", "Copyright © 2020-2024 Unicode, Inc.", unicode)):
            with self.subTest(f):
                self.assertIn(f, {x[0] for x in self.lignes})
                t = mots((self.textes / f).read_text(encoding="utf-8"))
                self.assertIn(droits, t)
                self.assertIn(avis, t)
        c = (DEPOT / "c_port/station-majour/src/st_firmware_unicore.c").read_text(encoding="utf-8")
        with self.subTest("st_firmware_unicore.c"):
            self.assertIn("the decipede authors", c)
            licence = (self.textes / "decipede.txt").read_text(encoding="utf-8")
            self.assertIn(mots(licence.split("\nThird-party components")[0]), mots(c))


if __name__ == "__main__":
    os.umask(0o022)
    unittest.main(verbosity=2)
