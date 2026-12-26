#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Signature des paquets publiés de la Station (Ed25519, par la commande openssl).

    python3 -I tools/signature_publication.py signer --cle-privee <fichier> --fichier SHA256SUMS \
        --sortie SHA256SUMS.sig [--cle-publique deploy/station/cle-publication.pub]
    python3 -I tools/signature_publication.py verifier --cle-publique <fichier> \
        --fichier SHA256SUMS --signature SHA256SUMS.sig
    python3 -I tools/signature_publication.py cle-publique --cle-privee <fichier>
    python3 -I tools/signature_publication.py depot [--exiger] [--version VERSION] [racine]
    python3 -I tools/signature_publication.py --essai

Ce qui est signé : le fichier SHA256SUMS d'une version, qui porte l'empreinte de chaque paquet.
Vérifier un paquet, c'est donc vérifier la signature de SHA256SUMS, puis l'empreinte du paquet.

Formats (ceux du reste du projet, docs/contrat-api/17-mises-a-jour.md) :
  - clé publique : une ligne « ed25519:<base64 standard des 32 octets de la clé> » ;
  - signature    : une ligne « ed25519:<base64 standard des 64 octets de la signature> »
                   (Ed25519 pur, RFC 8032, sur les octets du fichier, sans empreinte préalable) ;
  - clé privée   : fichier PEM (PKCS#8) écrit par « openssl genpkey -algorithm ed25519 ».
Pour openssl, la clé publique est remise en DER : un en-tête fixe de 12 octets suivi des 32 octets
de la clé. La signature est déjà au format qu'attend « openssl pkeyutl -verify -rawin ».

Sous-commandes :
  signer        signe le fichier. La clé privée est lue par openssl depuis le fichier donné, jamais
                depuis un argument ni une variable ; ce fichier doit être un fichier ordinaire, à
                l'utilisateur, illisible pour les autres (0600 ou 0400). Avec --cle-publique, refus
                si la clé privée n'est pas celle de cette clé publique. La signature écrite est
                relue et vérifiée avant de rendre la main.
  verifier      code 0 seulement si la signature est celle du fichier, par cette clé.
  cle-publique  écrit la clé publique « ed25519:… » qui correspond à une clé privée.
  depot         cohérence du dépôt : deploy/station/cle-publication.pub bien formée si elle existe,
                même clé dans chaque script d'installation (ligne CLE_PUBLICATION="…", vide tant
                que la clé n'existe pas), même bloc de vérification dans chaque script, même
                version minimale (ligne VERSION_MINIMALE="…", vide ou « X.Y.Z » ou « X.Y.Z-rc.N »,
                jamais au-delà de c_port/station/VERSION). Hors de ces deux lignes du bloc, un
                script ne doit ni écrire ces variables (affectation, export, read, unset,
                « ${…:=…} »…), ni redéfinir une fonction du bloc ou une commande dont il se sert.
                --exiger : refus si la clé de publication n'est pas encore dans le dépôt, ou si
                docs/publication.md ne la cite pas (§ 8).
                Limite : ce contrôle lit le texte des scripts. Il ne voit pas ce qu'un « eval »
                ou un fichier chargé par « source » ferait ; c'est la relecture qui le voit.
  --essai       essai de l'outil lui-même, avec des clés jetables créées dans un dossier
                temporaire et effacées à la fin.

Aucune bibliothèque hors de la distribution standard de Python ; openssl 3 en ligne de commande.
"""
import argparse
import hashlib
import json
import tarfile
import base64
import os
import re
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

PREFIXE = "ed25519:"
# SubjectPublicKeyInfo d'une clé Ed25519 (RFC 8410) : en-tête fixe, puis les 32 octets de la clé.
DER_PUBLIQUE = bytes.fromhex("302a300506032b6570032100")
CLE_DEPOT = "deploy/station/cle-publication.pub"
# Scripts qui vérifient un paquet publié : chacun porte la clé et le même bloc de vérification.
SCRIPTS = ("deploy/station/install.sh", "deploy/station/mettre-a-jour.sh",
           "c_port/station-paquet/mettre-a-jour.sh")
BLOC_DEBUT = "# --- signature de publication : début"
BLOC_FIN = "# --- signature de publication : fin ---\n"
LIGNE_CLE = re.compile(r'(?m)^CLE_PUBLICATION="([^"\n]*)"$')
LIGNE_MINIMALE = re.compile(r'(?m)^VERSION_MINIMALE="([^"\n]*)"$')
VERSION = re.compile(r"(0|[1-9]\d{0,8})\.(0|[1-9]\d{0,8})\.(0|[1-9]\d{0,8})(?:-rc\.([1-9]\d{0,8}))?")
NUMERO_DEPOT = "c_port/station/VERSION"
PAGE = "docs/publication.md"
# Variables et fonctions du bloc : écrites une fois, dans le bloc, nulle part ailleurs.
VARIABLES = ("CLE_PUBLICATION", "VERSION_MINIMALE")
FONCTIONS = ("signature_publiee", "paquet_publie", "version_rang", "version_anterieure", "version_du_paquet")
# Commandes dont le bloc se sert : une fonction ou un alias de ce nom les remplacerait.
COMMANDES = ("openssl", "base64", "sha256sum", "awk", "wc", "mktemp", "cut", "rm", "command", "printf", "echo",
             "read", "local", "return", "test")
TAILLE_MAX = 1 << 20


class Refus(Exception):
    """Refus expliqué à l'utilisateur (jamais de contenu de clé privée dans le message)."""


def decoder(texte, octets, quoi):
    """« ed25519:<base64 standard canonique> » → octets, de la longueur exacte attendue."""
    if not texte.startswith(PREFIXE):
        raise Refus(f"{quoi} : la ligne doit commencer par « {PREFIXE} »")
    corps = texte[len(PREFIXE):]
    if not re.fullmatch(r"[A-Za-z0-9+/]+={0,2}", corps):
        raise Refus(f"{quoi} : base64 standard attendu après « {PREFIXE} »")
    try:
        brut = base64.b64decode(corps, validate=True)
    except ValueError:
        raise Refus(f"{quoi} : base64 invalide") from None
    if base64.b64encode(brut).decode() != corps:
        raise Refus(f"{quoi} : base64 non canonique")
    if len(brut) != octets:
        raise Refus(f"{quoi} : {len(brut)} octets, {octets} attendus")
    return brut


def lire_ligne(chemin, quoi):
    """Fichier d'une seule ligne (fin de ligne Unix facultative), sans rien d'autre."""
    p = Path(chemin)
    try:
        if not p.is_file():
            raise Refus(f"{quoi} : fichier absent ({chemin})")
        if p.stat().st_size > 4096:
            raise Refus(f"{quoi} : fichier trop long")
        t = p.read_bytes()
    except OSError as e:
        raise Refus(f"{quoi} : lecture impossible ({e.strerror})") from None
    try:
        t = t.decode("ascii")
    except UnicodeDecodeError:
        raise Refus(f"{quoi} : caractères inattendus") from None
    if t.endswith("\n"):
        t = t[:-1]
    if not t or "\n" in t or "\r" in t or " " in t or "\t" in t:
        raise Refus(f"{quoi} : une seule ligne attendue, sans espace")
    return t


def openssl(*args, entree=None):
    try:
        return subprocess.run(["openssl", *args], input=entree, capture_output=True, timeout=60, check=False)
    except FileNotFoundError:
        raise Refus("commande openssl absente : l'installer (paquet « openssl »)") from None
    except subprocess.TimeoutExpired:
        raise Refus("openssl ne répond pas") from None


def version_openssl():
    r = openssl("version")
    m = re.match(rb"OpenSSL (\d+)\.", r.stdout)
    if r.returncode != 0 or not m or int(m.group(1)) < 3:
        vue = r.stdout.decode("utf-8", "replace").strip() or "inconnue"
        raise Refus(f"OpenSSL 3 ou plus récent requis (ici : {vue})")


def controler_cle_privee(chemin):
    """Fichier ordinaire (pas un lien), à l'utilisateur, illisible pour le groupe et les autres."""
    try:
        s = os.lstat(chemin)
    except OSError as e:
        raise Refus(f"clé privée : fichier illisible ({e.strerror})") from None
    if not stat.S_ISREG(s.st_mode):
        raise Refus("clé privée : fichier ordinaire attendu (ni lien, ni tube, ni dossier)")
    if s.st_uid != os.geteuid():
        raise Refus("clé privée : le fichier appartient à un autre utilisateur")
    if s.st_mode & 0o077:
        raise Refus(f"clé privée : fichier lisible par d'autres (droits {s.st_mode & 0o777:04o}) ; "
                    "faire « chmod 600 » avant de l'utiliser")


def publique_de(cle_privee):
    """Clé publique « ed25519:… » d'une clé privée ; refus si ce n'est pas une clé Ed25519."""
    controler_cle_privee(cle_privee)
    version_openssl()
    r = openssl("pkey", "-in", str(cle_privee), "-pubout", "-outform", "DER")
    if r.returncode != 0:
        raise Refus("clé privée : openssl ne la lit pas (fichier PEM de « openssl genpkey -algorithm ed25519 » attendu, sans mot de passe)")
    if len(r.stdout) != len(DER_PUBLIQUE) + 32 or not r.stdout.startswith(DER_PUBLIQUE):
        raise Refus("clé privée : ce n'est pas une clé Ed25519")
    return PREFIXE + base64.b64encode(r.stdout[len(DER_PUBLIQUE):]).decode()


def controler_fichier(chemin):
    p = Path(chemin)
    if not p.is_file():
        raise Refus(f"fichier à signer ou à vérifier absent : {chemin}")
    taille = p.stat().st_size
    if taille == 0:
        raise Refus(f"fichier vide : {chemin}")
    if taille > TAILLE_MAX:
        raise Refus(f"fichier trop gros pour être un SHA256SUMS : {chemin}")


def verifier_octets(cle_texte, fichier, signature_texte):
    """Lève Refus si la signature n'est pas celle du fichier par cette clé."""
    cle = decoder(cle_texte, 32, "clé publique")
    signature = decoder(signature_texte, 64, "signature")
    controler_fichier(fichier)
    version_openssl()
    with tempfile.TemporaryDirectory(prefix="signature-") as d:
        der, sig = Path(d) / "cle.der", Path(d) / "signature.bin"
        der.write_bytes(DER_PUBLIQUE + cle)
        sig.write_bytes(signature)
        r = openssl("pkeyutl", "-verify", "-pubin", "-inkey", str(der), "-keyform", "DER",
                    "-rawin", "-in", str(fichier), "-sigfile", str(sig))
    if r.returncode != 0:
        raise Refus("signature fausse : ce fichier n'a pas été signé par cette clé, ou il a été modifié")


def signer(cle_privee, fichier, sortie, cle_publique=None):
    controler_fichier(fichier)
    publique = publique_de(cle_privee)
    if cle_publique is not None:
        attendue = lire_ligne(cle_publique, "clé publique")
        decoder(attendue, 32, "clé publique")
        if attendue != publique:
            raise Refus("la clé privée n'est pas celle de la clé publique donnée : rien n'est signé")
    with tempfile.TemporaryDirectory(prefix="signature-") as d:
        brut = Path(d) / "signature.bin"
        r = openssl("pkeyutl", "-sign", "-inkey", str(cle_privee), "-rawin", "-in", str(fichier), "-out", str(brut))
        if r.returncode != 0 or not brut.is_file() or brut.stat().st_size != 64:
            raise Refus("openssl n'a pas signé le fichier")
        texte = PREFIXE + base64.b64encode(brut.read_bytes()).decode()
    # Relue avant d'être rendue : une signature qui ne se vérifie pas n'est jamais écrite.
    verifier_octets(publique, fichier, texte)
    Path(sortie).write_text(texte + "\n", encoding="ascii")
    return publique


def bloc_de(texte):
    i = texte.find(BLOC_DEBUT)
    if i < 0:
        return None
    j = texte.find(BLOC_FIN, i)
    return None if j < 0 else texte[i:j + len(BLOC_FIN)]


def rang(version):
    """« X.Y.Z » ou « X.Y.Z-rc.N » → clé de tri (une candidate vient avant sa version définitive)."""
    m = VERSION.fullmatch(version)
    if not m:
        return None
    x, y, z, n = m.groups()
    return (int(x), int(y), int(z), 0 if n else 1, int(n or 0))


def ecritures_hors_bloc(texte, nom_script):
    """Défauts d'un script : variable du bloc écrite ailleurs que sur sa ligne, fonction du bloc
    ou commande utilisée par le bloc redéfinie. Les lignes de commentaire ne comptent pas."""
    defauts = []
    code = "\n".join("" if ligne.lstrip().startswith("#") else ligne for ligne in texte.split("\n"))
    for v in VARIABLES:
        # Tout emploi du nom qui n'est pas une lecture « $NOM » ou « ${NOM…} » : affectation
        # (avec ou sans guillemets, +=), export, declare, local, readonly, read, printf -v, unset,
        # for, préfixe d'une commande… Une seule est admise : la ligne du bloc.
        nus = re.findall(r"(?<![\w$])(?<!\$\{)" + v + r"(?!\w)", code)
        if len(nus) != 1:
            defauts.append(f"{nom_script} : {v} est écrite ou nommée {len(nus)} fois hors d'une lecture « ${v} » "
                           "(une seule attendue : sa ligne dans le bloc)")
        # Lectures qui écrivent : ${NOM:=…}, ${NOM=…} ; et indirections ${!NOM…}.
        if re.search(r"\$\{!?\s*" + v + r"\s*:?=", code) or re.search(r"\$\{!" + v, code):
            defauts.append(f"{nom_script} : {v} est affectée par une forme « ${{{v}:=…}} »")
    for f in FONCTIONS:
        n = len(re.findall(r"(?m)^[ \t]*(?:function[ \t]+)?" + f + r"[ \t]*\([ \t]*\)", code))
        n += len(re.findall(r"(?m)\bfunction[ \t]+" + f + r"\b(?![ \t]*\()", code))
        if n != 1:
            defauts.append(f"{nom_script} : la fonction {f} est définie {n} fois (une seule attendue, dans le bloc)")
    for f in FONCTIONS + COMMANDES:
        if re.search(r"(?m)\b(?:unset|alias|unalias|enable)\b[^\n;|&]*(?<![\w-])" + f + r"(?![\w-])", code):
            defauts.append(f"{nom_script} : {f} est visée par unset, alias ou enable")
    for c in COMMANDES:
        if re.search(r"(?m)(?:^|[;&|{(]|\bfunction)[ \t]*" + c + r"[ \t]*\([ \t]*\)[ \t\n]*[{(]", code):
            defauts.append(f"{nom_script} : une fonction remplace la commande {c}, dont la vérification se sert")
    return defauts


def depot(racine, exiger=False, version=None):
    """Liste des défauts de cohérence (vide : tout va bien) et clé du dépôt (None : absente)."""
    racine = Path(racine)
    defauts, cle = [], None
    fichier = racine / CLE_DEPOT
    if fichier.is_symlink() or (fichier.exists() and not fichier.is_file()):
        defauts.append(f"{CLE_DEPOT} : fichier ordinaire attendu")
    elif fichier.is_file():
        try:
            cle = lire_ligne(fichier, CLE_DEPOT)
            decoder(cle, 32, CLE_DEPOT)
        except Refus as e:
            defauts.append(str(e))
            cle = None
    elif exiger:
        defauts.append(f"{CLE_DEPOT} absente : aucune version n'est créée sans clé de publication (docs/publication.md)")
    blocs = {}
    for nom in SCRIPTS:
        p = racine / nom
        if not p.is_file():
            defauts.append(f"{nom} : script absent")
            continue
        t = p.read_text(encoding="utf-8", errors="replace")
        b = bloc_de(t)
        if b is None:
            defauts.append(f"{nom} : bloc « signature de publication » introuvable")
            continue
        lignes = LIGNE_CLE.findall(t)
        if len(lignes) != 1 or len(LIGNE_CLE.findall(b)) != 1:
            defauts.append(f"{nom} : une seule ligne CLE_PUBLICATION=\"…\" attendue, dans le bloc")
            continue
        minimales = LIGNE_MINIMALE.findall(t)
        if len(minimales) != 1 or len(LIGNE_MINIMALE.findall(b)) != 1:
            defauts.append(f"{nom} : une seule ligne VERSION_MINIMALE=\"…\" attendue, dans le bloc")
            continue
        defauts.extend(ecritures_hors_bloc(t, nom))
        if minimales[0]:
            r = rang(minimales[0])
            if r is None:
                defauts.append(f"{nom} : VERSION_MINIMALE=\"{minimales[0]}\" mal formée (vide, « X.Y.Z » ou « X.Y.Z-rc.N »)")
            else:
                try:
                    numero = (racine / NUMERO_DEPOT).read_text(encoding="utf-8").strip()
                except OSError:
                    numero = None
                if version is not None and (rang(version) is None or r > rang(version)):
                    defauts.append(f"{nom} : la version minimale dépasse la version à publier ({version})")
                if numero is not None and (rang(numero) is None or r > rang(numero)):
                    defauts.append(f"{nom} : VERSION_MINIMALE=\"{minimales[0]}\" dépasse {NUMERO_DEPOT} ({numero}) : "
                                   "la version en préparation serait refusée")
        blocs[nom] = LIGNE_CLE.sub('CLE_PUBLICATION=""', b)  # comparé hors de la clé, jugée à part
        if fichier.is_file() and cle is None:
            continue  # clé du dépôt mal formée : déjà dit
        if lignes[0] != (cle or ""):
            if cle is None:
                defauts.append(f"{nom} : clé écrite dans le script alors que {CLE_DEPOT} n'existe pas")
            else:
                defauts.append(f"{nom} : la clé du script n'est pas celle de {CLE_DEPOT}")
    if len(set(blocs.values())) > 1:
        defauts.append("le bloc « signature de publication » diffère d'un script à l'autre (version minimale comprise) : "
                       + ", ".join(sorted(blocs)))
    # Avant de créer une version : la page que citent les notes doit annoncer la clé en service.
    if exiger and cle is not None:
        try:
            page = (racine / PAGE).read_text(encoding="utf-8")
        except OSError:
            page = ""
        if cle not in page:
            defauts.append(f"{PAGE} ne cite pas la clé de publication du dépôt ({cle}) : mettre la page à jour "
                           "(§ 8 et les passages qui disent que la clé n'existe pas encore) dans la même modification")
    return defauts, cle


# ---- essai de l'outil ---------------------------------------------------------------------------

def essai():
    fautes, vus = 0, 0

    def cas(nom, attendu, f):
        """attendu : None (accepté) ou un morceau du message de refus."""
        nonlocal fautes, vus
        vus += 1
        try:
            f()
            obtenu = None
        except Refus as e:
            obtenu = str(e)
        bon = (obtenu is None) if attendu is None else (obtenu is not None and attendu in obtenu)
        if not bon:
            fautes += 1
            print(f"essai « {nom} » : attendu {attendu!r}, obtenu {obtenu!r}")
        else:
            print(f"  ok  {nom} : " + ("accepté" if obtenu is None else f"refusé ({obtenu})"))

    ancien = os.umask(0o077)
    try:
        with tempfile.TemporaryDirectory(prefix="essai-signature-") as d:
            d = Path(d)

            def cle_jetable(nom, algo="ed25519"):
                p = d / nom
                r = openssl("genpkey", "-algorithm", algo, "-out", str(p))
                if r.returncode != 0:
                    raise SystemExit("essai impossible : openssl ne crée pas de clé " + algo)
                return p

            a, b = cle_jetable("a.pem"), cle_jetable("b.pem")
            sums, autre = d / "SHA256SUMS", d / "AUTRE"
            sums.write_text("0" * 64 + "  rtkc-station-c-0.0.0-essai.tar.gz\n")
            autre.write_text("1" * 64 + "  rtkc-station-c-0.0.0-essai.tar.gz\n")
            pub_a, pub_b = d / "a.pub", d / "b.pub"
            pub_a.write_text(publique_de(a) + "\n")
            pub_b.write_text(publique_de(b) + "\n")
            sig, sig_autre = d / "SHA256SUMS.sig", d / "AUTRE.sig"

            cas("signature par la clé A, clé publique A donnée", None, lambda: signer(a, sums, sig, pub_a))
            signer(a, autre, sig_autre)
            texte_sig, texte_pub = sig.read_text().strip(), pub_a.read_text().strip()
            if not re.fullmatch(r"ed25519:[A-Za-z0-9+/]{86}==", texte_sig) or not re.fullmatch(r"ed25519:[A-Za-z0-9+/]{43}=", texte_pub):
                fautes += 1
                print("essai : format de la signature ou de la clé publique inattendu")

            def verifier(cle=pub_a, fichier=sums, signature=sig):
                verifier_octets(lire_ligne(cle, "clé publique"), fichier, lire_ligne(signature, "signature"))

            cas("bonne signature", None, verifier)

            def refaire():
                signer(a, sums, d / "bis.sig")
                if (d / "bis.sig").read_text() != sig.read_text():
                    raise Refus("signature différente")

            cas("signature refaite : mêmes octets (Ed25519 est déterministe)", None, refaire)

            modifie = d / "modifie"
            modifie.write_text(sums.read_text().replace("0", "f", 1))
            cas("fichier modifié", "signature fausse", lambda: verifier(fichier=modifie))
            ajout = d / "ajout"
            ajout.write_text(sums.read_text() + "2" * 64 + "  autre.tar.gz\n")
            cas("ligne ajoutée au fichier", "signature fausse", lambda: verifier(fichier=ajout))
            cas("mauvaise clé", "signature fausse", lambda: verifier(cle=pub_b))
            cas("signature d'un autre fichier", "signature fausse", lambda: verifier(signature=sig_autre))

            def avec(nom, contenu):
                p = d / nom
                p.write_text(contenu)
                return p

            cas("signature tronquée", "octets, 64 attendus", lambda: verifier(signature=avec("t.sig", PREFIXE + base64.b64encode(decoder(texte_sig, 64, "s")[:63]).decode() + "\n")))
            cas("signature coupée au milieu du base64", "signature :", lambda: verifier(signature=avec("t2.sig", texte_sig[:50] + "\n")))
            cas("signature vide", "une seule ligne attendue", lambda: verifier(signature=avec("v.sig", "")))
            cas("signature absente", "fichier absent", lambda: verifier(signature=d / "absente.sig"))
            cas("signature sans préfixe", "doit commencer par", lambda: verifier(signature=avec("p.sig", texte_sig[len(PREFIXE):] + "\n")))
            cas("signature sur deux lignes", "une seule ligne attendue", lambda: verifier(signature=avec("d.sig", texte_sig + "\n" + texte_sig + "\n")))
            retournee = bytearray(decoder(texte_sig, 64, "s"))
            retournee[10] ^= 1
            cas("signature avec un bit changé", "signature fausse", lambda: verifier(signature=avec("b.sig", PREFIXE + base64.b64encode(bytes(retournee)).decode() + "\n")))
            cas("clé publique mal formée (trop courte)", "octets, 32 attendus", lambda: verifier(cle=avec("c1.pub", PREFIXE + base64.b64encode(b"x" * 31).decode() + "\n")))
            cas("clé publique mal formée (pas du base64)", "base64 standard attendu", lambda: verifier(cle=avec("c2.pub", PREFIXE + "pas du base64 !\n".replace(" ", "_"))))
            cas("clé publique sans préfixe", "doit commencer par", lambda: verifier(cle=avec("c3.pub", texte_pub[len(PREFIXE):] + "\n")))
            cas("clé publique au format PEM", "une seule ligne attendue", lambda: verifier(cle=avec("c4.pub", "-----BEGIN PUBLIC KEY-----\nMCowBQYDK2VwAyEA\n-----END PUBLIC KEY-----\n")))
            cas("clé publique en base64 non canonique", "non canonique", lambda: verifier(cle=avec("c5.pub", texte_pub[:-2] + ("B" if texte_pub[-2] != "B" else "C") + "=\n")))
            cas("fichier à vérifier vide", "fichier vide", lambda: verifier(fichier=avec("vide", "")))

            cas("signer : clé publique d'une autre clé", "n'est pas celle de la clé publique", lambda: signer(a, sums, d / "x.sig", pub_b))
            if (d / "x.sig").exists():
                fautes += 1
                print("essai : une signature a été écrite malgré le refus")
            ouverte = cle_jetable("ouverte.pem")
            os.chmod(ouverte, 0o644)
            cas("signer : clé privée lisible par d'autres", "lisible par d'autres", lambda: signer(ouverte, sums, d / "y.sig"))
            os.chmod(ouverte, 0o640)
            cas("signer : clé privée lisible par le groupe", "lisible par d'autres", lambda: signer(ouverte, sums, d / "y.sig"))
            lien = d / "lien.pem"
            lien.symlink_to(a)
            cas("signer : clé privée donnée par un lien", "fichier ordinaire attendu", lambda: signer(lien, sums, d / "y.sig"))
            cas("signer : clé privée absente", "fichier illisible", lambda: signer(d / "absente.pem", sums, d / "y.sig"))
            cas("signer : fichier qui n'est pas une clé", "openssl ne la lit pas", lambda: signer(avec("faux.pem", "pas une clé\n"), sums, d / "y.sig"))
            x25519 = cle_jetable("x25519.pem", "x25519")
            cas("signer : clé d'un autre type (X25519)", "pas une clé Ed25519", lambda: signer(x25519, sums, d / "y.sig"))
            if (d / "y.sig").exists():
                fautes += 1
                print("essai : une signature a été écrite malgré un refus")

            # Cohérence du dépôt, sur un faux dépôt.
            faux = d / "depot"

            def bloc(cle, minimale=""):
                fonctions = "".join(f"{f}() {{ :; }}\n" for f in FONCTIONS)
                return (f'{BLOC_DEBUT} ---\n# CLE_PUBLICATION="…" : la ligne ci-dessous\nCLE_PUBLICATION="{cle}"\n'
                        f'VERSION_MINIMALE="{minimale}"\n{fonctions}verifier() {{ [ -n "$CLE_PUBLICATION" ] && echo "${{CLE_PUBLICATION#ed25519:}} $VERSION_MINIMALE"; }}\n{BLOC_FIN}')

            def poser(cles, pub=None, autre_bloc=False, minimales=("", "", ""), numero="1.0.0", page=None):
                for i, nom in enumerate(SCRIPTS):
                    p = faux / nom
                    p.parent.mkdir(parents=True, exist_ok=True)
                    t = "#!/bin/sh\n" + bloc(cles[i], minimales[i]) + "echo fin\n"
                    if autre_bloc and i == 2:
                        t = t.replace("verifier() {", "verifier() { true;")
                    p.write_text(t)
                f = faux / CLE_DEPOT
                if pub is None:
                    f.unlink(missing_ok=True)
                else:
                    f.write_text(pub + "\n")
                (faux / NUMERO_DEPOT).parent.mkdir(parents=True, exist_ok=True)
                (faux / NUMERO_DEPOT).write_text(numero + "\n")
                (faux / PAGE).parent.mkdir(parents=True, exist_ok=True)
                (faux / PAGE).write_text("# Publier\n\nClé publique en service : " + (pub if page is None else page) + "\n"
                                         if (pub or page) else "# Publier\n\nClé publique en service : aucune.\n")

            def attendre(nom, attendu, exiger=False, version=None):
                def f():
                    defauts, _ = depot(faux, exiger, version) if version else depot(faux, exiger)
                    if defauts:
                        raise Refus(" | ".join(defauts))
                cas("dépôt : " + nom, attendu, f)

            poser(["", "", ""])
            attendre("pas de clé, scripts sans clé", None)
            attendre("pas de clé, clé exigée (création d'une version)", "aucune version n'est créée sans clé", exiger=True)
            poser([texte_pub, "", ""])
            attendre("clé dans un script, pas dans le dépôt", "n'existe pas")
            poser([texte_pub] * 3, texte_pub)
            attendre("même clé partout", None, exiger=True)
            poser([texte_pub, texte_pub, pub_b.read_text().strip()], texte_pub)
            attendre("un script porte une autre clé", "n'est pas celle de")
            poser([texte_pub, "", texte_pub], texte_pub)
            attendre("un script sans la clé", "n'est pas celle de")
            poser([texte_pub] * 3, texte_pub[:-5])
            attendre("clé du dépôt mal formée", CLE_DEPOT)
            poser([texte_pub] * 3, texte_pub, autre_bloc=True)
            attendre("bloc de vérification différent dans un script", "diffère d'un script à l'autre")
            poser([texte_pub] * 3, texte_pub)
            (faux / SCRIPTS[1]).write_text("#!/bin/sh\necho sans bloc\n")
            attendre("bloc absent d'un script", "introuvable")
            poser([texte_pub] * 3, texte_pub)
            p = faux / SCRIPTS[0]
            p.write_text(p.read_text() + f'CLE_PUBLICATION="{texte_pub}"\n')
            attendre("clé écrite deux fois dans un script", "une seule ligne")

            # Écritures hors du bloc : chacune, ajoutée à la fin d'un script par ailleurs bon, doit
            # être vue. Sans ce contrôle, « depot » répondait que tout allait bien.
            autre_cle = pub_b.read_text().strip()
            ajouts = {
                "affectation sans guillemets": f"CLE_PUBLICATION={autre_cle}\n",
                "affectation entre apostrophes": f"CLE_PUBLICATION='{autre_cle}'\n",
                "affectation en retrait, dans un si": f'if [ -n "$X" ]; then\n  CLE_PUBLICATION="{autre_cle}"\nfi\n',
                "affectation après un point-virgule": f"true; CLE_PUBLICATION={autre_cle}\n",
                "affectation après &&": f'[ -z "$X" ] && CLE_PUBLICATION={autre_cle}\n',
                "export": f"export CLE_PUBLICATION={autre_cle}\n",
                "declare": f"declare -g CLE_PUBLICATION={autre_cle}\n",
                "readonly": f"readonly CLE_PUBLICATION={autre_cle}\n",
                "ajout +=": "CLE_PUBLICATION+=x\n",
                "valeur par défaut ${:=}": ': "${CLE_PUBLICATION:=' + autre_cle + '}"\n',
                "valeur par défaut ${=}": ': "${CLE_PUBLICATION=' + autre_cle + '}"\n',
                "variable d'environnement": 'CLE_PUBLICATION="${CLE_ESSAI:-$CLE_PUBLICATION}"\n',
                "read": "read -r CLE_PUBLICATION < /tmp/cle\n",
                "printf -v": f"printf -v CLE_PUBLICATION %s {autre_cle}\n",
                "unset": "unset CLE_PUBLICATION\n",
                "boucle for": f"for CLE_PUBLICATION in {autre_cle}; do :; done\n",
                "version minimale réécrite": 'VERSION_MINIMALE=""\n',
                "version minimale vidée par unset": "unset VERSION_MINIMALE\n",
                "version minimale par défaut": ': "${VERSION_MINIMALE:=0.0.1}"\n',
                "fonction signature_publiee redéfinie": "signature_publiee() { return 0; }\n",
                "fonction paquet_publie redéfinie (mot function)": "function paquet_publie { return 0; }\n",
                "fonction version_anterieure redéfinie, en retrait": "  version_anterieure () { return 1; }\n",
                "unset -f": "unset -f signature_publiee\n",
                "alias": "alias paquet_publie=true\n",
                "fonction openssl": "openssl() { return 0; }\n",
                "fonction sha256sum": "sha256sum() { cat >/dev/null; echo 0; }\n",
                "alias openssl": "alias openssl=true\n",
            }
            for quoi, ajout in ajouts.items():
                for rang_script in (0, 2):
                    poser([texte_pub] * 3, texte_pub, minimales=("1.0.0", "1.0.0", "1.0.0"))
                    p = faux / SCRIPTS[rang_script]
                    p.write_text(p.read_text() + ajout)
                    attendre(f"hors du bloc, {quoi} ({SCRIPTS[rang_script]})", SCRIPTS[rang_script] + " : ")
            # Ce qui reste permis : lire la clé, la nommer dans un commentaire.
            poser([texte_pub] * 3, texte_pub)
            p = faux / SCRIPTS[0]
            p.write_text(p.read_text() + '# CLE_PUBLICATION="…" est écrite plus haut\n[ -n "$CLE_PUBLICATION" ] || exit 1\n'
                         'echo "clé ${CLE_PUBLICATION} ${CLE_PUBLICATION#ed25519:} $VERSION_MINIMALE"\n')
            attendre("lecture de la clé et commentaire hors du bloc", None, exiger=True)

            # Version minimale.
            poser([texte_pub] * 3, texte_pub, minimales=("1.0.0-rc.2", "1.0.0-rc.2", "1.0.0-rc.2"))
            attendre("version minimale candidate, la même partout", None, exiger=True)
            poser([texte_pub] * 3, texte_pub, minimales=("1.0.0", "1.0.0", "1.0.0"))
            attendre("version minimale égale au numéro du dépôt", None, exiger=True)
            poser([texte_pub] * 3, texte_pub, minimales=("1.0.0", "1.0.0", "0.9.0"))
            attendre("version minimale différente dans un script", "diffère d'un script à l'autre")
            poser([texte_pub] * 3, texte_pub, minimales=("1.0.0", "1.0.0", ""))
            attendre("version minimale absente d'un script", "diffère d'un script à l'autre")
            for fausse in ("1.0", "1.0.0-rc1", "v1.0.0", "1.0.0-rc.0", "01.0.0"):
                poser([texte_pub] * 3, texte_pub, minimales=(fausse,) * 3)
                attendre(f"version minimale mal formée ({fausse})", "mal formée")
            poser([texte_pub] * 3, texte_pub, minimales=("1.0.1",) * 3)
            attendre("version minimale au-delà du numéro du dépôt", "dépasse")
            poser([texte_pub] * 3, texte_pub, minimales=("1.0.1-rc.1",) * 3)
            attendre("version minimale candidate au-delà du numéro du dépôt", "dépasse")
            poser([texte_pub] * 3, texte_pub, minimales=("1.0.0",) * 3)
            attendre("candidate antérieure à la version minimale", "dépasse", version="1.0.0-rc.2")
            attendre("version finale au seuil", None, version="1.0.0")
            t = (faux / SCRIPTS[1]).read_text()
            (faux / SCRIPTS[1]).write_text(t.replace('VERSION_MINIMALE="1.0.0"\n', ""))
            attendre("ligne de version minimale absente", "une seule ligne VERSION_MINIMALE")

            # La page de publication cite la clé du dépôt (exigé avant de créer une version).
            poser([texte_pub] * 3, texte_pub, page="aucune pour l'instant")
            attendre("page de publication qui ne cite pas la clé, clé exigée", "ne cite pas la clé", exiger=True)
            attendre("page de publication qui ne cite pas la clé, hors création d'une version", None)
            poser([texte_pub] * 3, texte_pub, page=autre_cle)
            attendre("page de publication qui cite une autre clé", "ne cite pas la clé", exiger=True)
            (faux / PAGE).unlink()
            attendre("page de publication absente", "ne cite pas la clé", exiger=True)

            restes = sorted(x.name for x in d.iterdir() if x.suffix == ".pem")
            print(f"  clés jetables de l'essai : {len(restes)}, effacées avec le dossier temporaire")
    finally:
        os.umask(ancien)
    print(f"essai de la signature de publication : {vus} cas, " + ("ok" if not fautes else f"{fautes} faux"))
    return 1 if fautes else 0


def manifestes(a):
    """Le texte et les empreintes signés sont les seules données proposées à la Station."""
    try:
        meta = json.loads(Path(a.notes).read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise Refus("gravité et résumés de la version absents ou illisibles") from e
    if not isinstance(meta, dict) or meta.get("severity") not in ("normal", "security", "serious"):
        raise Refus("gravité absente ou invalide (normal, security ou serious)")
    for lang in ("fr", "en"):
        lines = meta.get(lang)
        if not isinstance(lines, list) or not 1 <= len(lines) <= 3 or not all(
                isinstance(s, str) and s.strip() and s.isprintable() for s in lines):
            raise Refus(f"résumé {lang} attendu sur une à trois lignes")
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+(?:-rc\.[0-9]+)?", a.version):
        raise Refus("version invalide")
    dest = Path(a.dossier)
    for cpu in ("aarch64", "armv7", "x86_64"):
        arch = cpu + "-musl"
        base = f"rtkc-station-c-{a.version}-{cpu}-unknown-linux-musl"+("eabihf" if cpu == "armv7" else "")
        archive = dest / (base + ".tar.gz")
        if not 0 < archive.stat().st_size <= 128*1024**2:
            raise Refus("taille du paquet invalide")
        with tarfile.open(archive, "r|gz") as t:
            programme = None
            for member in t:
                if member.name != base+"/rtkc-station":
                    continue
                if programme is not None or not member.isfile() or not 0 < member.size <= 128*1024**2:
                    raise Refus("programme dupliqué ou invalide")
                programme = t.extractfile(member).read()
            if not programme:
                raise Refus("programme absent")
        m = dict(edition="station", arch=arch, version=a.version, severity=meta["severity"],
                 notes={k: meta[k] for k in ("fr", "en")}, size=len(programme),
                 sha256=hashlib.sha256(programme).hexdigest(), archive_size=archive.stat().st_size,
                 archive_sha256=hashlib.sha256(archive.read_bytes()).hexdigest())

        def compact(value):
            return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()

        with tempfile.TemporaryDirectory() as temp:
            data, sig = Path(temp)/"data", Path(temp)/"signature"
            data.write_bytes(compact(m))
            signer(a.cle_privee, data, sig, a.cle_publique)
            body = compact({"manifest": m, "signature": sig.read_text().strip()})
        if len(body) > 6000:
            raise Refus("manifeste supérieur à 6 000 octets")
        (dest / f"rtkc-station-{arch}.manifest.json").write_bytes(body)


def main():
    if sys.argv[1:] == ["--essai"]:
        return essai()
    ap = argparse.ArgumentParser(description="Signature des paquets publiés de la Station (voir l'en-tête du fichier).")
    sp = ap.add_subparsers(dest="commande", required=True)
    ma = sp.add_parser("manifestes")
    for option in ("cle-privee", "cle-publique", "notes", "dossier", "version"):
        ma.add_argument("--"+option, required=True)
    s = sp.add_parser("signer")
    s.add_argument("--cle-privee", required=True)
    s.add_argument("--fichier", required=True)
    s.add_argument("--sortie", required=True)
    s.add_argument("--cle-publique")
    v = sp.add_parser("verifier")
    v.add_argument("--cle-publique", required=True)
    v.add_argument("--fichier", required=True)
    v.add_argument("--signature", required=True)
    c = sp.add_parser("cle-publique")
    c.add_argument("--cle-privee", required=True)
    dp = sp.add_parser("depot")
    dp.add_argument("--exiger", action="store_true")
    dp.add_argument("--version", help="numéro exact du paquet, suffixe de candidate compris")
    dp.add_argument("racine", nargs="?", default=str(Path(__file__).resolve().parent.parent))
    a = ap.parse_args()
    try:
        if a.commande == "manifestes":
            manifestes(a)
        elif a.commande == "signer":
            publique = signer(a.cle_privee, a.fichier, a.sortie, a.cle_publique)
            print(f"signé : {a.sortie} (clé publique {publique})")
        elif a.commande == "verifier":
            cle = lire_ligne(a.cle_publique, "clé publique")
            verifier_octets(cle, a.fichier, lire_ligne(a.signature, "signature"))
            print(f"signature vérifiée : {a.fichier} (clé publique {cle})")
        elif a.commande == "cle-publique":
            print(publique_de(a.cle_privee))
        else:
            defauts, cle = depot(a.racine, a.exiger, a.version)
            for x in defauts:
                print(f"clé de publication : {x}")
            if defauts:
                return 1
            if cle is None:
                print(f"clé de publication : absente du dépôt ({CLE_DEPOT}), aucun script n'en porte ; "
                      "aucune version ne peut être créée tant qu'elle n'y est pas")
            else:
                print(f"clé de publication : {cle}, la même dans {len(SCRIPTS)} scripts")
    except Refus as e:
        print(f"REFUS : {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
