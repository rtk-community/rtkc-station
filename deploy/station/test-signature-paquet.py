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

    def avec_cle(self, script, cle="a", texte=None):
        """Copie du script où la clé publique jetable remplace la ligne vide du dépôt."""
        source = script.read_text(encoding="utf-8")
        self.assertEqual(len(LIGNE_CLE.findall(source)), 1, f"{script.name} : une seule ligne de clé")
        valeur = texte if texte is not None else self.cles[cle][1]
        copie = self.neuf(script.name)
        copie.write_text(LIGNE_CLE.sub(f'CLE_PUBLICATION="{valeur}"', source), encoding="utf-8")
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
    def telecharger(self, serveur, cle="a", sans_cle=False, derniere=None):
        """`derniere` : aucune version demandée ; faux curl dont la redirection de « latest » mène là."""
        texte = INSTALL.read_text(encoding="utf-8")
        bloc = extrait(texte, BLOC)
        self.assertEqual(len(LIGNE_CLE.findall(bloc)), 1)
        bloc = LIGNE_CLE.sub('CLE_PUBLICATION="' + ("" if sans_cle else self.cles[cle][1]) + '"', bloc)
        r = self.neuf("telechargement")
        (r / "tmp").mkdir(parents=True)
        version = "VERSION=9.9.9\n" if derniere is None else (
            'VERSION=""\ncurl() { echo "CURL $*" >&2; printf %s "$DERNIERE"; }\n')
        script = ('set -euo pipefail\nR="$1"\nS="$2"\nTMP="$R/tmp"\n' + version + 'TARGET=x86_64-unknown-linux-musl\n'
                  'BIN=rtkc-station\nREPO_URL=https://exemple.invalid/releases\n'
                  'say() { echo "SAY $*"; }\ndie() { echo "DIE $*" >&2; exit 1; }\n'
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
    def mettre_a_jour(self, script, dossier, *options):
        """Le paquet décompressé à côté de son archive ; faux systemctl sans ExecStart."""
        # Le dossier décompressé vient de l'archive de référence : une archive abîmée ou remplacée
        # pour le cas essayé reste à côté, telle quelle.
        with tarfile.open(self.ref / f"{NOM}.tar.gz") as t:
            t.extractall(dossier, filter="data")
        shutil.copy(script, dossier / NOM / "mettre-a-jour.sh")
        faux = dossier / "faux"
        faux.mkdir()
        (faux / "systemctl").write_text('#!/bin/sh\ncase "$1" in cat) exit 0 ;; show) exit 0 ;; *) echo "faux systemctl : $*" >&2; exit 1 ;; esac\n')
        (faux / "systemctl").chmod(0o755)
        racine = dossier / "racine"
        racine.mkdir()
        env = {"PATH": f"{faux}:{os.environ['PATH']}", "HOME": str(dossier), "LC_ALL": "C.UTF-8", "MAJ_RACINE": str(racine)}
        return subprocess.run(["bash", "mettre-a-jour.sh", *options], cwd=dossier / NOM, capture_output=True, text=True, timeout=60, env=env)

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
