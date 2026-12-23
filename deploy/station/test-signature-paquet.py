#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Signature de publication : un paquet publié n'est accepté que si SHA256SUMS est signé.

Défaut corrigé : install.sh et mettre-a-jour.sh ne contrôlaient un paquet que par un SHA256SUMS pris
au même endroit que lui. Cela prouve que le fichier n'est pas abîmé, pas qu'il vient du projet. Ils
vérifient désormais la signature Ed25519 de SHA256SUMS (SHA256SUMS.sig) avec la clé de publication
écrite dans le script, avant de lire SHA256SUMS ; signature absente ou fausse : arrêt, rien
d'installé.

L'essai joue les vrais scripts, sans root, sans réseau et sans systemd :
  - install.sh --verifier, en entier ;
  - le bloc de téléchargement d'install.sh (entre « paquet publié : début » et « fin »), où
    `fetch` est remplacé par la copie d'un fichier local ;
  - deploy/station/mettre-a-jour.sh et c_port/station-paquet/mettre-a-jour.sh, en entier, avec un
    faux systemctl dont le service n'a pas d'ExecStart : un paquet accepté va jusqu'à l'étape 2,
    qui s'arrête là ; un paquet refusé n'y arrive pas.

Les clés sont jetables : créées par openssl dans un dossier temporaire au début de l'essai,
effacées à la fin. Le dépôt ne porte aucune clé privée. La clé publique jetable est mise dans une
COPIE de chaque script (ligne CLE_PUBLICATION="…"), comme le sera la vraie clé. Les signatures
viennent de tools/signature_publication.py : l'outil qui signe (Python) et le bloc qui vérifie
(bash) sont deux écritures distinctes du même format.

Usage : python3 -I deploy/station/test-signature-paquet.py"""
import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest

ICI = pathlib.Path(__file__).resolve().parent
DEPOT = ICI.parent.parent
OUTIL = DEPOT / "tools" / "signature_publication.py"
INSTALL = ICI / "install.sh"
MAJ = {"deploy": ICI / "mettre-a-jour.sh", "paquet C": DEPOT / "c_port" / "station-paquet" / "mettre-a-jour.sh"}
# Ligne de la clé dans un script : vide tant que la clé de publication n'existe pas, puis la vraie
# clé. L'essai la remplace dans une copie, quelle que soit sa valeur.
LIGNE_CLE = re.compile(r'(?m)^CLE_PUBLICATION="[^"\n]*"$')
LIGNE_MINIMALE = re.compile(r'(?m)^VERSION_MINIMALE="[^"\n]*"$')
BLOC = ("# --- signature de publication : début", "# --- signature de publication : fin ---\n")
PUBLIE = ("  # --- paquet publié : début", "  # --- paquet publié : fin ---\n")
NOM = "rtkc-station-c-9.9.9-x86_64-unknown-linux-musl"
PROGRAMME = "#!/bin/sh\necho 'rtkc-station 9.9.9'\n"


def extrait(texte, bornes):
    i = texte.index(bornes[0])
    return texte[i:texte.index(bornes[1], i) + len(bornes[1])]


def outil(*args):
    return subprocess.run([sys.executable, "-I", str(OUTIL), *args], capture_output=True, text=True, timeout=120)


class Signature(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._d = tempfile.TemporaryDirectory(prefix="essai-signature-paquet-")
        cls.d = pathlib.Path(cls._d.name)
        cls.rang = 0
        ancien = os.umask(0o077)
        try:
            cls.cles = {}
            for nom in ("a", "b"):
                prive = cls.d / f"{nom}.pem"
                subprocess.run(["openssl", "genpkey", "-algorithm", "ed25519", "-out", str(prive)], check=True, capture_output=True)
                p = outil("cle-publique", "--cle-privee", str(prive))
                assert p.returncode == 0, p.stderr
                cls.cles[nom] = (prive, p.stdout.strip())
        finally:
            os.umask(ancien)
        # Paquet publié de référence : archive, SHA256SUMS, signature par la clé A.
        cls.ref = cls.d / "reference"
        cls.fabriquer(cls.ref, PROGRAMME, "a")

    @classmethod
    def tearDownClass(cls):
        cls._d.cleanup()

    @classmethod
    def fabriquer(cls, dossier, programme, cle, nom=NOM):
        """Dossier d'une version : <nom>.tar.gz, SHA256SUMS, SHA256SUMS.sig (signé par `cle`)."""
        src = dossier / "src" / nom
        src.mkdir(parents=True)
        (src / "rtkc-station").write_text(programme)
        (src / "rtkc-station").chmod(0o755)
        (src / "station-launcher.sh").write_text("#!/bin/sh\n# lanceur du paquet\n")
        with tarfile.open(dossier / f"{nom}.tar.gz", "w:gz") as t:
            t.add(src, arcname=nom)
        shutil.rmtree(dossier / "src")
        sha = hashlib.sha256((dossier / f"{nom}.tar.gz").read_bytes()).hexdigest()
        (dossier / "SHA256SUMS").write_text(f"{'0' * 64}  autre-paquet.tar.gz\n{sha}  {nom}.tar.gz\n")
        cls.signer(dossier, cle)

    @classmethod
    def signer(cls, dossier, cle):
        p = outil("signer", "--cle-privee", str(cls.cles[cle][0]), "--fichier", str(dossier / "SHA256SUMS"),
                  "--sortie", str(dossier / "SHA256SUMS.sig"))
        assert p.returncode == 0, p.stderr

    def version(self, nom):
        """Copie de la version de référence, à abîmer."""
        d = self.neuf(nom)
        shutil.copytree(self.ref, d)
        return d

    def neuf(self, nom):
        """Chemin libre dans le dossier temporaire de l'essai."""
        type(self).rang += 1
        return self.d / f"{self.rang:03d}-{nom.replace(' ', '-').replace(',', '')[:40]}"

    def avec_cle(self, script, cle="a", texte=None, minimale=None):
        """Copie du script où la clé publique jetable remplace la ligne vide du dépôt ; `minimale` :
        version minimale écrite dans la copie (None : celle du dépôt, laissée telle quelle)."""
        source = script.read_text(encoding="utf-8")
        self.assertEqual(len(LIGNE_CLE.findall(source)), 1, f"{script.name} : une seule ligne de clé")
        self.assertEqual(len(LIGNE_MINIMALE.findall(source)), 1, f"{script.name} : une seule ligne de version minimale")
        valeur = texte if texte is not None else self.cles[cle][1]
        copie = self.neuf(script.name)
        source = LIGNE_CLE.sub(f'CLE_PUBLICATION="{valeur}"', source)
        if minimale is not None:
            source = LIGNE_MINIMALE.sub(f'VERSION_MINIMALE="{minimale}"', source)
        copie.write_text(source, encoding="utf-8")
        return copie

    # ---- cas communs : (nom, ce qu'on abîme, message attendu ; None = accepté) -----------------
    def abimer(self, cas):
        d = self.version(cas)
        sums, sig, paquet = d / "SHA256SUMS", d / "SHA256SUMS.sig", d / f"{NOM}.tar.gz"
        if cas == "signature absente":
            sig.unlink()
        elif cas == "signature d'une autre clé":
            self.signer(d, "b")
        elif cas == "paquet remplacé, SHA256SUMS refait, ancienne signature":
            # Ce que ferait quelqu'un qui tient le lieu de téléchargement sans la clé privée.
            autre = self.neuf("autre")
            self.fabriquer(autre, "#!/bin/sh\necho 'programme remplacé'\n", "b")
            shutil.copy(autre / f"{NOM}.tar.gz", paquet)
            shutil.copy(autre / "SHA256SUMS", sums)
        elif cas == "paquet modifié, SHA256SUMS intact":
            paquet.write_bytes(paquet.read_bytes() + b"\0")
        elif cas == "signature tronquée":
            sig.write_text(sig.read_text().strip()[:-9] + "\n")
        elif cas == "signature d'un autre fichier":
            autre = self.neuf("autre")
            self.fabriquer(autre, "#!/bin/sh\n", "a", nom="rtkc-station-c-9.9.8-x86_64-unknown-linux-musl")
            shutil.copy(autre / "SHA256SUMS.sig", sig)
        elif cas == "signature suivie d'une autre ligne":
            sig.write_text(sig.read_text() + "x\n")
        elif cas == "paquet absent de SHA256SUMS":
            sums.write_text(f"{'0' * 64}  autre-paquet.tar.gz\n")
            self.signer(d, "a")
        elif cas == "paquet inscrit deux fois":
            sums.write_text(sums.read_text() + f"{'1' * 64}  {NOM}.tar.gz\n")
            self.signer(d, "a")
        elif cas != "bonne signature":
            raise AssertionError(cas)
        return d

    CAS = [
        ("bonne signature", None),
        ("signature absente", "signature absente (SHA256SUMS.sig) : paquet non signé"),
        ("signature d'une autre clé", "signature fausse"),
        ("paquet remplacé, SHA256SUMS refait, ancienne signature", "signature fausse"),
        ("paquet modifié, SHA256SUMS intact", "empreinte SHA-256 fausse"),
        ("signature tronquée", "signature mal formée"),
        ("signature d'un autre fichier", "signature fausse"),
        ("signature suivie d'une autre ligne", "signature mal formée"),
        ("paquet absent de SHA256SUMS", "absent de SHA256SUMS"),
        ("paquet inscrit deux fois", "absent de SHA256SUMS, ou inscrit plusieurs fois"),
    ]

    # ---- install.sh --verifier ------------------------------------------------------------------
    def verifier(self, script, dossier, env=None):
        return subprocess.run(["bash", str(script), "--verifier", str(dossier / f"{NOM}.tar.gz")],
                              capture_output=True, text=True, timeout=60, env=env)

    def test_verifier(self):
        script = self.avec_cle(INSTALL)
        for cas, attendu in self.CAS:
            with self.subTest(cas=cas):
                p = self.verifier(script, self.abimer(cas))
                if attendu is None:
                    self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                    self.assertIn(f"signature de publication vérifiée (clé {self.cles['a'][1]}), empreinte de {NOM}.tar.gz vérifiée", p.stdout)
                else:
                    self.assertNotEqual(p.returncode, 0, p.stdout)
                    self.assertIn(attendu, p.stderr)
                    self.assertIn("paquet refusé : ne pas l'installer", p.stderr)
                    self.assertNotIn("vérifiée", p.stdout)
                print(f"  install.sh --verifier, {cas} : " + ("accepté" if attendu is None else f"refusé ({attendu})"))

    def test_verifier_sans_cle_dans_le_script(self):
        """Le script tel qu'il est tant que la clé n'existe pas : tout paquet est refusé."""
        p = self.verifier(self.avec_cle(INSTALL, texte=""), self.ref)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("ce script ne porte pas de clé de publication", p.stderr)

    def test_verifier_cle_du_script_mal_formee(self):
        for texte in ("ed25519:AAAA", self.cles["a"][1][len("ed25519:"):], self.cles["a"][1] + "A"):
            p = self.verifier(self.avec_cle(INSTALL, texte=texte), self.ref)
            self.assertNotEqual(p.returncode, 0)
            self.assertIn("clé de publication du script mal formée", p.stderr)

    # ---- version minimale (plancher) ------------------------------------------------------------
    PLANCHERS = [
        # (version minimale du script, version du paquet, message attendu ; None = accepté)
        ("9.9.9", "9.9.9", None),
        ("9.9.8", "9.9.9", None),
        ("9.9.9-rc.1", "9.9.9", None),
        ("9.9.9-rc.9", "9.9.9-rc.10", None),
        ("9.9.9-rc.2", "9.9.9-rc.2", None),
        ("9.9.10", "9.9.9", "version 9.9.9 antérieure à la version minimale acceptée par ce script (9.9.10)"),
        ("9.10.0", "9.9.9", "antérieure à la version minimale"),
        ("10.0.0", "9.9.9", "antérieure à la version minimale"),
        ("9.9.9", "9.9.9-rc.2", "version 9.9.9-rc.2 antérieure à la version minimale acceptée par ce script (9.9.9)"),
        ("9.9.9-rc.10", "9.9.9-rc.9", "antérieure à la version minimale"),
        ("9.9.9-rc.10", "9.9.9-rc.2", "antérieure à la version minimale"),
        ("9.9.9", "9.9.9-essai", "version illisible dans le nom du paquet"),
        ("9.9.9", "9.9.9-rc2", "version illisible dans le nom du paquet"),
        ("9.9", "9.9.9", "version minimale du script mal formée"),
        ("9.9.9-rc1", "9.9.9", "version minimale du script mal formée"),
        ("v9.9.9", "9.9.9", "version minimale du script mal formée"),
    ]

    def paquet_de_version(self, version):
        d = self.neuf("version " + version)
        nom = f"rtkc-station-c-{version}-x86_64-unknown-linux-musl"
        self.fabriquer(d, PROGRAMME, "a", nom=nom)
        return d, nom

    def test_version_minimale(self):
        """Une ancienne version reste correctement signée : seule la version minimale écrite dans le
        script la refuse. Sans elle, celui qui tient la page des versions sans la clé privée pouvait
        faire installer une ancienne version signée."""
        for minimale, version, attendu in self.PLANCHERS:
            with self.subTest(minimale=minimale, version=version):
                d, nom = self.paquet_de_version(version)
                script = self.avec_cle(INSTALL, minimale=minimale)
                p = subprocess.run(["bash", str(script), "--verifier", str(d / f"{nom}.tar.gz")], capture_output=True, text=True, timeout=60)
                if attendu is None:
                    self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                    self.assertIn("signature de publication vérifiée", p.stdout)
                else:
                    self.assertNotEqual(p.returncode, 0, p.stdout)
                    self.assertIn(attendu, p.stderr)
                    self.assertNotIn("vérifiée", p.stdout)
                # Sans version minimale, le même paquet, bien signé, est accepté : c'est bien elle qui refuse.
                p = subprocess.run(["bash", str(self.avec_cle(INSTALL, minimale="")), "--verifier", str(d / f"{nom}.tar.gz")],
                                   capture_output=True, text=True, timeout=60)
                self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                print(f"  install.sh --verifier, version minimale {minimale}, paquet {version} : " + ("accepté" if attendu is None else f"refusé ({attendu})"))

    def test_version_minimale_partout(self):
        """La version minimale vaut aussi pour le téléchargement et pour les deux mettre-a-jour.sh."""
        p, r = self.telecharger(self.ref, minimale="9.9.10")
        self.assertNotEqual(p.returncode, 0, p.stdout)
        self.assertIn("antérieure à la version minimale acceptée par ce script (9.9.10)", p.stderr)
        self.assertIn("paquet refusé : rien n'est installé", p.stderr)
        self.assertFalse((r / "tmp" / NOM).exists(), "paquet périmé : jamais décompressé")
        p, _ = self.telecharger(self.ref, minimale="9.9.9")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        for quel, source in MAJ.items():
            with self.subTest(script=quel):
                d = self.version(quel)
                p = self.mettre_a_jour(self.avec_cle(source, minimale="9.9.10"), d)
                self.assertNotEqual(p.returncode, 0)
                self.assertIn("antérieure à la version minimale acceptée par ce script (9.9.10)", p.stderr)
                self.assertIn("ÉCHEC : paquet refusé, rien n'est changé", p.stderr)
                self.assertNotIn("== 2.", p.stdout)
                d = self.version(quel)
                p = self.mettre_a_jour(self.avec_cle(source, minimale="9.9.9"), d)
                self.assertIn("== 2. Édition en service", p.stdout)
        print("  version minimale : appliquée au téléchargement et aux deux mettre-a-jour.sh")

    def test_comparaison_des_versions(self):
        """version_anterieure du bloc commun : même ordre que la mise à jour signée du programme
        (c_port/station-majour/tests/c_mj.c), nombres comparés comme des nombres."""
        ordre = ["0.9.9", "1.0.0-rc.1", "1.0.0-rc.2", "1.0.0-rc.9", "1.0.0-rc.10", "1.0.0-rc.11", "1.0.0", "1.0.1-rc.1",
                 "1.0.1", "1.0.10", "1.1.0", "1.10.0", "2.0.0", "10.0.0"]
        illisibles = ["", "1.0", "1.0.0-rc1", "1.0.0-rc.0", "1.0.0-rc.01", "01.0.0", "1.0.0-beta.1", "v1.0.0", "1.0.0 ", "1.0.0-rc.1.1",
                      "1.0.0+x", "1234567890.0.0"]
        bloc = extrait(INSTALL.read_text(encoding="utf-8"), BLOC)
        lignes = [f"{a}|{b}" for a in ordre + illisibles for b in ordre + illisibles]
        script = bloc + 'while IFS="|" read -r a b; do rc=0; version_anterieure "$a" "$b" || rc=$?; echo "$a|$b|$rc"; done\n'
        p = subprocess.run(["bash", "-c", script], input="\n".join(lignes) + "\n", capture_output=True, text=True, timeout=120)
        self.assertEqual(p.returncode, 0, p.stderr)
        vus = {tuple(x.split("|")[:2]): int(x.split("|")[2]) for x in p.stdout.splitlines()}
        self.assertEqual(len(vus), len(lignes))
        for a in ordre + illisibles:
            for b in ordre + illisibles:
                if a in illisibles or b in illisibles:
                    attendu = 2
                else:
                    attendu = 0 if ordre.index(a) < ordre.index(b) else 1
                self.assertEqual(vus[(a, b)], attendu, f"version_anterieure « {a} » « {b} »")
        print(f"  comparaison des versions : {len(lignes)} paires, rc.9 avant rc.10, formes inconnues signalées")

    # ---- pas de retour à une version antérieure sans le demander ---------------------------------
    def test_install_ne_recule_pas(self):
        """Sans --version, la « dernière version » (donnée non signée) ne fait jamais reculer une
        Station déjà installée ; avec --version, la demande est explicite."""
        base = "https://exemple.invalid/releases"
        cas = [
            # (ce qu'annonce le programme installé, version demandée, accepté, avertissement)
            ("RTKC Station 9.9.10", None, False, False),
            ("RTKC Station 10.0.0", None, False, False),
            ("RTKC Station 9.10.0-rc.1", None, False, False),
            ("RTKC Station 9.9.9", None, True, False),
            ("RTKC Station 9.9.9-rc.12", None, True, False),
            ("rtkc-station 0.1.0", None, True, False),
            ("RTKC Station 9.9.10", "9.9.9", True, False),
            ("programme sans numéro", None, True, True),
            (None, None, True, False),
        ]
        for installe, demandee, accepte, averti in cas:
            with self.subTest(installe=installe, demandee=demandee):
                p, r = self.telecharger(self.ref, derniere=None if demandee else base + "/tag/v9.9.9", installe=installe)
                if accepte:
                    self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                    self.assertIn("INSTALLABLE=rtkc-station 9.9.9", p.stdout)
                    self.assertEqual("non comparable" in p.stderr, averti, p.stderr)
                else:
                    self.assertNotEqual(p.returncode, 0, p.stdout)
                    self.assertIn("la dernière version publiée (9.9.9) est antérieure à la version installée", p.stderr)
                    self.assertIn("--version 9.9.9", p.stderr)
                    self.assertNotIn("FETCH", p.stdout, "rien n'est téléchargé")
                    self.assertEqual(list((r / "tmp").iterdir()), [])
                print(f"  install.sh, installée « {installe} », " + ("--version 9.9.9" if demandee else "dernière version 9.9.9")
                      + " : " + ("acceptée" if accepte else "refusée, rien de téléchargé"))

    def test_mettre_a_jour_ne_recule_pas(self):
        """Un paquet publié antérieur à la version en service est refusé à l'étape 2, avant tout
        changement, sauf --version-anterieure ; un paquet construit sur place n'est pas concerné."""
        cas = [
            # (programme en service, options, accepté)
            ("RTKC Station 9.9.10", (), False),
            ("RTKC Station 9.10.0", (), False),
            ("RTKC Station 9.9.10", ("--version-anterieure",), True),
            ("RTKC Station 9.9.9", (), True),
            ("RTKC Station 9.9.9-rc.10", (), True),
            ("rtkc-station 0.1.0", (), True),
            ("RTKC Station 9.9.10", ("--paquet-non-publie",), True),
        ]
        for quel, source in MAJ.items():
            script = self.avec_cle(source)
            for en_service, options, accepte in cas:
                with self.subTest(script=quel, en_service=en_service, options=options):
                    d = self.version(quel)
                    p = self.mettre_a_jour(script, d, *options, service=True, en_service=en_service)
                    self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
                    self.assertIn("== 2. Édition en service", p.stdout)
                    if accepte:
                        self.assertIn("station.toml introuvable", p.stderr, p.stdout)
                        self.assertNotIn("antérieur à la version en service", p.stderr)
                    else:
                        self.assertIn(f"ce paquet (9.9.9) est antérieur à la version en service ({en_service.split()[-1]}) : rien n'est changé", p.stderr)
                        self.assertIn("--version-anterieure", p.stderr)
                        self.assertNotIn("introuvable", p.stderr, "arrêt avant la suite")
                    print(f"  mettre-a-jour.sh ({quel}), en service « {en_service} », options {list(options)} : "
                          + ("accepté" if accepte else "refusé à l'étape 2"))

    def chemin_sans_openssl(self, faux=None):
        """PATH réduit aux outils du contrôle, sans openssl (ou avec un faux)."""
        b = self.neuf("bin")
        b.mkdir()
        for o in ("bash", "dirname", "basename", "awk", "sha256sum", "cut", "base64", "mktemp", "wc", "rm", "sed", "cat"):
            (b / o).symlink_to(shutil.which(o))
        if faux is not None:
            (b / "openssl").write_text(faux)
            (b / "openssl").chmod(0o755)
        return {"PATH": str(b), "LC_ALL": "C.UTF-8"}

    def test_openssl_absent(self):
        p = self.verifier(self.avec_cle(INSTALL), self.ref, env=self.chemin_sans_openssl())
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("commande openssl absente", p.stderr)
        self.assertIn("apt install openssl", p.stderr)

    def test_openssl_trop_ancien(self):
        faux = "#!/bin/sh\n[ \"$1\" = version ] && { echo 'OpenSSL 1.1.1w  11 Sep 2023'; exit 0; }\nexit 0\n"
        p = self.verifier(self.avec_cle(INSTALL), self.ref, env=self.chemin_sans_openssl(faux))
        self.assertNotEqual(p.returncode, 0, "un openssl qui répond toujours oui ne doit pas suffire")
        self.assertIn("OpenSSL 3 ou plus récent requis", p.stderr)

    # ---- install.sh : téléchargement d'une version publiée ---------------------------------------
    def telecharger(self, serveur, cle="a", sans_cle=False, derniere=None, installe=None, minimale=None, version="9.9.9"):
        """`derniere` : aucune version demandée ; faux curl dont la redirection de « latest » mène là.
        `installe` : ce qu'annonce le programme déjà installé (None : aucun). `minimale` : version
        minimale écrite dans le bloc (None : celle du dépôt)."""
        texte = INSTALL.read_text(encoding="utf-8")
        bloc = extrait(texte, BLOC)
        self.assertEqual(len(LIGNE_CLE.findall(bloc)), 1)
        bloc = LIGNE_CLE.sub('CLE_PUBLICATION="' + ("" if sans_cle else self.cles[cle][1]) + '"', bloc)
        if minimale is not None:
            bloc = LIGNE_MINIMALE.sub(f'VERSION_MINIMALE="{minimale}"', bloc)
        r = self.neuf("telechargement")
        (r / "tmp").mkdir(parents=True)
        if installe is not None:
            (r / "installe").write_text(f"#!/bin/sh\necho '{installe}'\n")
            (r / "installe").chmod(0o755)
        version = f"VERSION={version}\n" if derniere is None else (
            'VERSION=""\ncurl() { echo "CURL $*" >&2; printf %s "$DERNIERE"; }\n')
        script = ('set -euo pipefail\nR="$1"\nS="$2"\nTMP="$R/tmp"\n' + version + 'TARGET=x86_64-unknown-linux-musl\n'
                  'BIN=rtkc-station\nREPO_URL=https://exemple.invalid/releases\n'
                  'say() { echo "SAY $*"; }\ndie() { echo "DIE $*" >&2; exit 1; }\nwarn() { echo "WARN $*" >&2; }\n'
                  'BIN_INSTALLE="$R/installe"\n'
                  'fetch() { echo "FETCH $1"; [ -f "$S/${1##*/}" ] && cp "$S/${1##*/}" "$2"; }\n'
                  'PAQUET_VERIFIE=""\n'
                  + bloc + extrait(texte, PUBLIE) + 'echo "INSTALLABLE=$("$TMP/$BIN" --version)"\n'
                  'echo "LANCEUR=$(tail -n 1 "$PAQUET_VERIFIE/station-launcher.sh")"\n')
        p = subprocess.run(["bash", "-c", script, "essai", str(r), str(serveur)], capture_output=True, text=True, timeout=60,
                           env={**os.environ, "DERNIERE": derniere or ""})
        return p, r

    def test_telechargement(self):
        for cas, attendu in self.CAS:
            with self.subTest(cas=cas):
                p, r = self.telecharger(self.abimer(cas))
                if attendu is None:
                    self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                    self.assertIn("INSTALLABLE=rtkc-station 9.9.9", p.stdout)
                    self.assertIn("LANCEUR=# lanceur du paquet", p.stdout)
                    self.assertIn("FETCH https://exemple.invalid/releases/download/v9.9.9/SHA256SUMS.sig", p.stdout)
                else:
                    self.assertNotEqual(p.returncode, 0, p.stdout)
                    if cas == "signature absente":
                        self.assertIn("SHA256SUMS.sig introuvable : version non signée, refusée", p.stderr)
                    else:
                        self.assertIn(attendu, p.stderr)
                        self.assertIn("paquet refusé : rien n'est installé", p.stderr)
                    self.assertNotIn("INSTALLABLE", p.stdout)
                    self.assertFalse((r / "tmp" / NOM).exists(), "paquet refusé : jamais décompressé")
                    self.assertFalse((r / "tmp" / "rtkc-station").exists(), "paquet refusé : aucun programme posé")
                print(f"  install.sh (téléchargement), {cas} : " + ("accepté" if attendu is None else "refusé, rien de décompressé"))

    def test_telechargement_d_une_candidate(self):
        """« --version X.Y.Z-rc.N » : étiquette « vX.Y.Z-rc.N », paquet au même numéro, signature
        vérifiée. Ce qui est simulé : « fetch » et « curl » sont remplacés par des fonctions qui lisent
        un dossier local. Aucune requête HTTP, aucun serveur, aucune redirection réelle."""
        nom = "rtkc-station-c-9.9.9-rc.1-x86_64-unknown-linux-musl"
        d = self.neuf("candidate")
        self.fabriquer(d, "#!/bin/sh\necho 'rtkc-station 9.9.9-rc.1'\n", "a", nom=nom)
        base = "https://exemple.invalid/releases/download/v9.9.9-rc.1"
        p, _ = self.telecharger(d, version="9.9.9-rc.1")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        for f in (nom + ".tar.gz", "SHA256SUMS", "SHA256SUMS.sig"):
            self.assertIn(f"FETCH {base}/{f}", p.stdout)
        self.assertIn("INSTALLABLE=rtkc-station 9.9.9-rc.1", p.stdout)
        # Forme collée « rc1 » : aucun paquet sous ce nom, rien n'est installé.
        p, r = self.telecharger(d, version="9.9.9-rc1")
        self.assertNotEqual(p.returncode, 0, p.stdout)
        self.assertNotIn("INSTALLABLE", p.stdout)
        self.assertFalse((r / "tmp" / "rtkc-station").exists())
        # Candidate signée par une autre clé : refusée.
        autre = self.neuf("candidate-autre-cle")
        self.fabriquer(autre, "#!/bin/sh\necho 'rtkc-station 9.9.9-rc.1'\n", "b", nom=nom)
        p, r = self.telecharger(autre, version="9.9.9-rc.1")
        self.assertNotEqual(p.returncode, 0, p.stdout)
        self.assertIn("paquet refusé : rien n'est installé", p.stderr)
        self.assertFalse((r / "tmp" / "rtkc-station").exists())
        print("  install.sh (téléchargement simulé) : candidate 9.9.9-rc.1 acceptée sous v9.9.9-rc.1, « rc1 » et autre clé refusées")

    def test_flux_de_publication(self):
        """Le flux de publication, lu comme un texte (il n'est pas exécuté ici) : la tâche qui signe ne
        reprend rien par le cache d'Actions, reprend les paquets avant d'extraire le dépôt, relit les
        règles de l'environnement avant de toucher à la clé, et ne nomme le secret qu'à l'étape de
        signature. Toute action est fixée par l'empreinte de son commit."""
        flux = (DEPOT / ".github" / "workflows" / "publication.yml").read_text(encoding="utf-8")
        code = "\n".join(l for l in flux.splitlines() if not l.lstrip().startswith("#"))
        self.assertNotIn("actions/cache", code, "le cache d'Actions ne passe plus les paquets")
        actions = re.findall(r"(?m)^\s*(?:- )?uses:\s*(\S+)", code)
        self.assertTrue(actions)
        for a in actions:
            self.assertRegex(a, r"^actions/(checkout|upload-artifact|download-artifact)@[0-9a-f]{40}$")
        self.assertEqual(code.count("environment: publication"), 1)
        i = code.index("\n  brouillon:")
        avant, brouillon = code[:i], code[i:]
        self.assertNotIn("secrets.", avant, "aucune autre tâche ne nomme un secret")
        self.assertNotIn("contents: write", avant)
        self.assertNotIn("environment:", avant)
        self.assertIn("environment: publication", brouillon)
        ordre = ["actions/download-artifact@", "- name: SHA256SUMS", "actions/checkout@",
                 "- name: L'environnement « publication » est toujours protégé", "- name: Signature de SHA256SUMS",
                 "- name: Vérification de la signature"]
        places = [brouillon.index(x) for x in ordre]
        self.assertEqual(places, sorted(places), "ordre des étapes de la tâche qui signe")
        self.assertEqual(brouillon.count("actions/download-artifact@"), 3)
        self.assertEqual(brouillon.count("actions/checkout@"), 1)
        self.assertEqual(brouillon.count("secrets."), 1)
        etapes = re.split(r"(?m)^      - ", brouillon)
        signature = [e for e in etapes if "secrets.CLE_PUBLICATION_STATION" in e]
        self.assertEqual(len(signature), 1)
        self.assertTrue(signature[0].startswith("name: Signature de SHA256SUMS"))
        self.assertIn("export PATH=/usr/bin:/bin", signature[0])
        self.assertNotIn("set -x", signature[0])
        self.assertNotRegex(signature[0], r"(?m)^\s*(if ! )?python3 ", "python3 appelé par son chemin complet")
        for e in etapes:
            if "download-artifact" in e:
                self.assertIn("path: ${{ runner.temp }}/recu/", e, "paquets repris hors de l'espace de travail")
        controle = [e for e in etapes if e.startswith("name: L'environnement")]
        self.assertIn("tools/environnement_publication.py", controle[0])
        self.assertNotIn("secrets.", controle[0])
        # Tâche « version » : le même contrôle, avant toute construction.
        self.assertIn("tools/environnement_publication.py \"$RUNNER_TEMP/environnement.json\"", avant)
        self.assertIn("if: needs.version.outputs.publier == 'true'\n        uses: actions/upload-artifact@", avant)
        print("  flux de publication : pas de cache, paquets repris avant le dépôt, environnement relu avant la clé, "
              f"{len(actions)} actions fixées par empreinte")

    def test_etiquette_de_publication(self):
        """Une seule forme d'étiquette, « vX.Y.Z », celle du flux de publication : install.sh télécharge
        sous ce nom, et lit la dernière version dans la redirection de « latest »."""
        base = "https://exemple.invalid/releases"
        p, _ = self.telecharger(self.ref)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        for f in (NOM + ".tar.gz", "SHA256SUMS", "SHA256SUMS.sig"):
            self.assertIn(f"FETCH {base}/download/v9.9.9/{f}", p.stdout)
        self.assertNotIn("station-v", p.stdout + p.stderr)
        p, _ = self.telecharger(self.ref, derniere=base + "/tag/v9.9.9")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn(f"CURL -fsSLI -o /dev/null -w %{{url_effective}} {base}/latest", p.stderr)
        self.assertIn(f"FETCH {base}/download/v9.9.9/SHA256SUMS.sig", p.stdout)
        self.assertIn("INSTALLABLE=rtkc-station 9.9.9", p.stdout)
        # Aucune version publiée (la redirection reste sur la page), ou étiquette d'une autre forme :
        # arrêt avant tout téléchargement.
        for ailleurs in (base, base + "/tag/station-v9.9.9", base + "/tag/9.9.9", ""):
            with self.subTest(derniere=ailleurs):
                p, r = self.telecharger(self.ref, derniere=ailleurs)
                self.assertNotEqual(p.returncode, 0, p.stdout)
                self.assertIn("dernière version introuvable", p.stderr)
                self.assertNotIn("FETCH", p.stdout)
                self.assertEqual(list((r / "tmp").iterdir()), [])
        # Le flux de publication et son contrôle d'étiquette disent la même forme.
        flux = (DEPOT / ".github" / "workflows" / "publication.yml").read_text(encoding="utf-8")
        self.assertIn("tags: ['v*']", flux)
        regles = (DEPOT / "tools" / "version_publication.py").read_text(encoding="utf-8")
        self.assertIn('ETIQUETTE = re.compile(r"v(', regles)
        print("  install.sh : étiquette « vX.Y.Z » (téléchargement, dernière version), autres formes refusées")

    def test_telechargement_sans_cle_dans_le_script(self):
        p, r = self.telecharger(self.ref, sans_cle=True)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("ce script ne porte pas encore de clé de publication", p.stderr)
        self.assertIn("--from-source", p.stderr)
        self.assertNotIn("FETCH", p.stdout, "sans clé, rien n'est téléchargé")
        self.assertEqual(list((r / "tmp").iterdir()), [])

    def test_lanceur_du_paquet_verifie(self):
        """Version publiée : le lanceur installé est celui du paquet vérifié, pas un téléchargement."""
        t = INSTALL.read_text(encoding="utf-8")
        i = t.index('install -m 0755 "$PAQUET_VERIFIE/station-launcher.sh" "$LAUNCHER"')
        self.assertLess(i, t.index("raw/main/deploy/station/station-launcher.sh\" -o"))
        self.assertLess(t.index('PAQUET_VERIFIE=""'), t.index(PUBLIE[0]))
        b = extrait(t, PUBLIE)
        self.assertLess(b.index("paquet_publie"), b.index('PAQUET_VERIFIE="$TMP/$nom"'))

    def test_ordre_dans_install(self):
        b = extrait(INSTALL.read_text(encoding="utf-8"), PUBLIE)
        self.assertLess(b.index("paquet_publie"), b.index("tar -xzf"), "signature et empreinte avant de décompresser")
        self.assertNotIn("sha256sum", b, "SHA256SUMS n'est lu que par paquet_publie, après sa signature")
        f = extrait(INSTALL.read_text(encoding="utf-8"), BLOC)
        g = f[f.index("paquet_publie() {"):]
        self.assertLess(g.index("signature_publiee"), g.index("awk"), "signature avant toute lecture de SHA256SUMS")

    # ---- mettre-a-jour.sh (les deux) -------------------------------------------------------------
    def mettre_a_jour(self, script, dossier, *options, source=None, avant=None, service=False, plus=None, en_service=None):
        """Le paquet décompressé à côté de son archive ; faux systemctl sans ExecStart.

        `source` : dossier de la version d'où vient le dossier décompressé (défaut : la référence).
        `avant` : fonction appelée avec le dossier décompressé, juste avant de lancer le script.
        `service` : le faux service a un ExecStart (l'étape 2 va jusqu'à la configuration, que le
        faux service dit dans un fichier absent : arrêt là, avant tout changement)."""
        # Le dossier décompressé vient de l'archive de référence : une archive abîmée ou remplacée
        # pour le cas essayé reste à côté, telle quelle.
        with tarfile.open((source or self.ref) / f"{NOM}.tar.gz") as t:
            t.extractall(dossier, filter="data")
        shutil.copy(script, dossier / NOM / "mettre-a-jour.sh")
        if avant is not None:
            avant(dossier / NOM)
        faux = dossier / "faux"
        faux.mkdir()
        montre = ('case "$*" in *ExecStart*) echo /usr/local/bin/rtkc-station ;; '
                  '*Environment*) echo "STATION_CONFIG=$ESSAI_ABSENT" ;; esac; ') if service else ""
        (faux / "systemctl").write_text('#!/bin/sh\ncase "$1" in cat) exit 0 ;; show) ' + montre + 'exit 0 ;; *) echo "faux systemctl : $*" >&2; exit 1 ;; esac\n')
        (faux / "systemctl").chmod(0o755)
        (faux / "sudo").write_text('#!/bin/sh\nexec "$@"\n')
        (faux / "sudo").chmod(0o755)
        racine = dossier / "racine"
        racine.mkdir()
        tmp = dossier / "tmp"
        tmp.mkdir()
        env = {"PATH": f"{faux}:{os.environ['PATH']}", "HOME": str(dossier), "LC_ALL": "C.UTF-8", "MAJ_RACINE": str(racine),
               "TMPDIR": str(tmp), "ESSAI_ABSENT": str(dossier / "absent" / "station.toml")}
        env.update(plus or {})
        if en_service is not None:
            (racine / "usr/local/bin").mkdir(parents=True)
            (racine / "usr/local/bin/rtkc-station").write_text(f"#!/bin/sh\necho '{en_service}'\n")
            (racine / "usr/local/bin/rtkc-station").chmod(0o755)
        p = subprocess.run(["bash", "mettre-a-jour.sh", *options], cwd=dossier / NOM, capture_output=True, text=True, timeout=60, env=env)
        self.assertEqual(list(tmp.iterdir()), [], "dossier privé de la vérification effacé à la sortie")
        return p

    def test_mettre_a_jour(self):
        for quel, source in MAJ.items():
            script = self.avec_cle(source)
            for cas, attendu in self.CAS:
                with self.subTest(script=quel, cas=cas):
                    d = self.abimer(cas)
                    p = self.mettre_a_jour(script, d)
                    self.assertNotEqual(p.returncode, 0)
                    if attendu is None:
                        # Accepté : l'étape 2 est atteinte (et s'arrête : le faux service est vide).
                        self.assertIn("signature de publication vérifiée", p.stdout)
                        self.assertIn("== 2. Édition en service", p.stdout)
                        self.assertIn("édition introuvable dans le service", p.stderr)
                    else:
                        self.assertIn(attendu, p.stderr)
                        self.assertIn("ÉCHEC : paquet refusé, rien n'est changé", p.stderr)
                        self.assertIn("--paquet-non-publie", p.stderr)
                        self.assertNotIn("== 2.", p.stdout, "un paquet refusé ne passe pas l'étape 1")
                    self.assertEqual(list((d / "racine").iterdir()), [], "rien d'écrit")
                    print(f"  mettre-a-jour.sh ({quel}), {cas} : " + ("accepté, étape 2 atteinte" if attendu is None else "refusé à l'étape 1"))

    def test_mettre_a_jour_dossier_modifie(self):
        """Archive, SHA256SUMS et signature authentiques, mais le dossier décompressé n'est pas celui
        de l'archive (programme falsifié, dossier resté d'une autre archive du même nom) : refusé à
        l'étape 1, avant toute lecture du programme. Sans ce contrôle, le script annonçait
        « signature vérifiée » puis installait le programme du dossier."""
        def falsifier(d):
            (d / "rtkc-station").write_text("#!/bin/sh\necho 'rtkc-station 9.9.9'\n: > \"$TEMOIN\"\n")

        def lanceur_change(d):
            (d / "station-launcher.sh").write_text("#!/bin/sh\n# autre lanceur\n")

        def fichier_absent(d):
            (d / "station-launcher.sh").unlink()

        def lien(d):
            vrai = d.parent / "copie-du-programme"
            shutil.copy(d / "rtkc-station", vrai)
            (d / "rtkc-station").unlink()
            (d / "rtkc-station").symlink_to(vrai)

        cas = [("programme falsifié", falsifier, "rtkc-station"), ("lanceur d'une autre version", lanceur_change, "station-launcher.sh"),
               ("fichier absent du dossier", fichier_absent, "station-launcher.sh"), ("programme remplacé par un lien", lien, "rtkc-station")]
        for quel, source in MAJ.items():
            script = self.avec_cle(source)
            for nom, avant, fichier in cas:
                with self.subTest(script=quel, cas=nom):
                    d = self.version(nom)
                    temoin = d / "temoin"
                    p = self.mettre_a_jour(script, d, avant=avant, service=True, plus={"TEMOIN": str(temoin)})
                    self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
                    self.assertIn("signature de publication vérifiée", p.stdout)
                    self.assertIn(f"ÉCHEC : {fichier} : le fichier de ce dossier n'est pas celui de l'archive vérifiée", p.stderr)
                    self.assertIn("Rien n'est changé", p.stderr)
                    self.assertNotIn("== 2.", p.stdout, "un dossier modifié ne passe pas l'étape 1")
                    self.assertNotIn("dossier décompressé : identique", p.stdout)
                    self.assertFalse(temoin.exists(), "le programme du dossier n'a jamais été lancé")
                    self.assertEqual(list((d / "racine").iterdir()), [], "rien d'écrit")
                    print(f"  mettre-a-jour.sh ({quel}), dossier modifié ({nom}), archive et signature intactes : refusé à l'étape 1")

    def test_mettre_a_jour_prend_l_archive_verifiee(self):
        """Paquet accepté : le programme contrôlé à l'étape 2 est celui de l'archive vérifiée,
        décompressée dans un dossier privé, pas celui du dossier où le script se trouve ; un fichier
        en plus dans ce dossier n'est jamais repris."""
        ou = self.neuf("paquet qui dit où il est")
        self.fabriquer(ou, '#!/bin/sh\necho "rtkc-station 9.9.9 lancé depuis $(cd "$(dirname "$0")" && pwd)"\n', "a")
        for quel, source in MAJ.items():
            with self.subTest(script=quel):
                d = self.neuf("archive")
                shutil.copytree(ou, d)
                p = self.mettre_a_jour(self.avec_cle(source), d, source=ou, service=True,
                                       avant=lambda x: (x / "EN-PLUS").write_text("fichier ajouté au dossier\n"))
                self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
                self.assertIn("dossier décompressé : identique à l'archive vérifiée", p.stdout)
                self.assertIn("== 2. Édition en service", p.stdout)
                m = re.search(r"(?m)^nouvelle   : rtkc-station 9\.9\.9 lancé depuis (\S+)", p.stdout)
                self.assertIsNotNone(m, p.stdout + p.stderr)
                lieu = pathlib.Path(m.group(1))
                self.assertEqual(lieu.name, NOM)
                self.assertNotEqual(lieu, d / NOM, "le programme lancé n'est pas celui du dossier du script")
                self.assertTrue(str(lieu).startswith(str(d / "tmp") + "/"), "il vient du dossier privé")
                self.assertFalse(lieu.exists(), "dossier privé effacé à la sortie")
                self.assertIn("station.toml introuvable", p.stderr)
                self.assertEqual(list((d / "racine").iterdir()), [], "rien d'écrit")
                print(f"  mettre-a-jour.sh ({quel}) : programme pris dans l'archive vérifiée (dossier privé), pas dans le dossier du script")

    def test_mettre_a_jour_sans_cle_dans_le_script(self):
        for quel, source in MAJ.items():
            with self.subTest(script=quel):
                p = self.mettre_a_jour(self.avec_cle(source, texte=""), self.version(quel))
                self.assertNotEqual(p.returncode, 0)
                self.assertIn("ce script ne porte pas de clé de publication", p.stderr)
                self.assertNotIn("== 2.", p.stdout)

    def test_paquet_non_publie(self):
        """Seule dérogation : --paquet-non-publie garde le comportement d'avant la signature."""
        for quel, source in MAJ.items():
            with self.subTest(script=quel, cas="sans signature"):
                d = self.abimer("signature absente")
                p = self.mettre_a_jour(source, d, "--paquet-non-publie")
                self.assertIn("la signature de publication n'est PAS vérifiée", p.stdout)
                self.assertIn(f"{NOM}.tar.gz: OK", p.stdout)
                self.assertIn("== 2. Édition en service", p.stdout)
            with self.subTest(script=quel, cas="sans SHA256SUMS"):
                d = self.abimer("signature absente")
                (d / "SHA256SUMS").unlink()
                p = self.mettre_a_jour(source, d, "--paquet-non-publie")
                self.assertIn("empreinte non vérifiée", p.stdout)
                self.assertIn("== 2. Édition en service", p.stdout)
            with self.subTest(script=quel, cas="empreinte fausse"):
                d = self.abimer("paquet modifié, SHA256SUMS intact")
                p = self.mettre_a_jour(source, d, "--paquet-non-publie")
                self.assertNotEqual(p.returncode, 0)
                self.assertIn("empreinte fausse : archive abîmée, ne pas installer", p.stderr)
                self.assertNotIn("== 2.", p.stdout)

    # ---- cohérence du dépôt ----------------------------------------------------------------------
    def test_depot(self):
        p = outil("depot", str(DEPOT))
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        blocs = {extrait(s.read_text(encoding="utf-8"), BLOC) for s in (INSTALL, *MAJ.values())}
        self.assertEqual(len(blocs), 1, "même bloc de vérification dans les trois scripts")

    def test_aucun_autre_script_ne_lit_sha256sums(self):
        """Un script d'installation qui lit SHA256SUMS porte le bloc de vérification."""
        connus = {INSTALL, *MAJ.values()}
        for dossier in (ICI, DEPOT / "c_port" / "station-paquet"):
            for s in sorted(dossier.glob("*.sh")):
                if s.name.startswith("test-") or "SHA256SUMS" not in s.read_text(encoding="utf-8", errors="replace"):
                    continue
                self.assertIn(s, connus, f"{s.name} lit SHA256SUMS sans le bloc de signature")

    def test_aucune_cle_dans_le_depot(self):
        for s in (INSTALL, *MAJ.values()):
            self.assertEqual(re.findall(r'(?m)^CLE_PUBLICATION="([^"]*)"$', s.read_text(encoding="utf-8")),
                             [""] if not (ICI / "cle-publication.pub").exists() else [(ICI / "cle-publication.pub").read_text().strip()])


if __name__ == "__main__":
    unittest.main(verbosity=2)
