#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Essais sans réseau de la veille des bibliothèques liées à la Station."""
import contextlib
import io
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

DEPOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(DEPOT / "tools"))
import licences_paquet as licences  # noqa: E402


class Calendrier(unittest.TestCase):
    def test_hebdomadaire(self):
        plan = [p.read_text(encoding="utf-8") for p in (DEPOT / ".github/workflows").glob("*.yml")]
        veilles = [v for v in plan if "schedule:" in v and "tools/veille_paquet.py" in v]
        self.assertEqual(len(veilles), 1, "une veille hebdomadaire des bibliothèques statiques")
        self.assertRegex(veilles[0], r"cron: '\d+ \d+ \* \* [0-6]'")
        self.assertIn("contents: read", veilles[0])
        self.assertNotIn(": write", veilles[0])


class Versions(unittest.TestCase):
    def setUp(self):
        import veille_paquet
        self.v = veille_paquet
        self.lignes = licences.table()
        self.paquets = {p: v for _, _, p, v, _, _ in self.lignes if p != licences.SANS_PAQUET}

    def index(self, arch, paquets=None):
        return "\n".join(f"{p}-{v}-r1 {arch} {{source}} (MIT)" for p, v in (paquets or self.paquets).items())

    def test_source_et_lecture(self):
        image, depot = self.v.sources()
        self.assertIn("@sha256:", image)
        self.assertTrue(depot.startswith("https://"))
        with patch.object(self.v.subprocess, "run") as client:
            client.return_value.stdout = self.index("armv7")
            self.assertEqual(self.v.index_apk("armv7", sorted(self.paquets)), self.index("armv7"))
        commande = client.call_args.args[0]
        self.assertIn(image, commande)
        script = commande[commande.index("-ec") + 1]
        self.assertIn("--initdb --no-network --no-scripts add", script)
        self.assertNotIn("--initdb", commande)
        self.assertIn("list", commande)
        self.assertIn("--available", commande)
        self.assertIn(depot, commande)
        self.assertIn("/usr/share/apk/keys/armv7", commande)
        self.assertNotIn("--allow-untrusted", commande)
        self.assertTrue(client.call_args.kwargs["check"])

    def test_traverser_toutes_les_architectures(self):
        appels = []

        def donne(arch, noms):
            self.assertEqual(set(noms), set(self.paquets))
            appels.append(arch)
            return self.index(arch)

        with patch.object(self.v, "index_apk", side_effect=donne):
            self.assertEqual(self.v.main(), 0)
        self.assertCountEqual(appels, ["x86_64", "aarch64", "armv7"])

    def test_table_ancienne(self):
        ancienne = [(f, nom, p, "1.0.0" if nom == "OpenSSL" else v, licence, sha)
                    for f, nom, p, v, licence, sha in self.lignes]
        erreur = io.StringIO()
        with patch.object(licences, "table", return_value=ancienne), \
             patch.object(self.v, "index_apk", side_effect=lambda arch, noms: self.index(arch)), \
             contextlib.redirect_stderr(erreur):
            self.assertEqual(self.v.main(), 1)
        self.assertIn("OpenSSL", erreur.getvalue())
        self.assertIn("1.0.0", erreur.getvalue())
        self.assertIn(self.paquets["openssl-libs-static"], erreur.getvalue())

    def test_index_incomplet(self):
        x86 = self.index("x86_64")
        for cas in ["", "erreur réseau", self.index("armv7"), "\n".join(x86.splitlines()[1:]), x86 + "\n" + x86]:
            with self.subTest(cas=cas[:32]):
                self.assertTrue(self.v.comparer(cas, "x86_64", self.lignes))

    def test_index_injoignable(self):
        # apk rend 0 quand le dépôt ne répond pas : seule la ligne « fetch » sort.
        vide = "fetch https://exemple/APKINDEX.tar.gz\n"
        erreur = io.StringIO()
        with patch.object(self.v, "index_apk", return_value=vide), patch.object(self.v.time, "sleep"), \
             contextlib.redirect_stderr(erreur):
            self.assertEqual(self.v.main(), 2)
        self.assertIn("index indisponible", erreur.getvalue())
        self.assertNotIn("introuvable", erreur.getvalue())

    def test_coupure_passagere(self):
        coupes = set()

        def donne(arch, noms):
            if arch not in coupes:
                coupes.add(arch)
                return ""
            return self.index(arch)

        with patch.object(self.v, "index_apk", side_effect=donne), patch.object(self.v.time, "sleep"), \
             contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(self.v.main(), 0)

    def test_indisponible(self):
        with patch.object(self.v, "index_apk", side_effect=OSError("hors ligne")), patch.object(self.v.time, "sleep"), \
             contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(self.v.main(), 2)


if __name__ == "__main__":
    unittest.main()
