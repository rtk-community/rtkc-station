#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Licences des bibliothèques liées dans le paquet de la Station (c_port/station-paquet/licences).

    python3 -I tools/licences_paquet.py depot              textes du dépôt conformes à versions.tsv
    python3 -I tools/licences_paquet.py racine <.paquets>  versions Alpine posées = versions des textes
    python3 -I tools/licences_paquet.py paquet <dossier>   paquet décompressé : textes complets et
                                                           identiques au dépôt, versions liées de
                                                           CONSTRUCTION, aucune bibliothèque sans texte

`racine` et `paquet` sont joués par c_port/station-paquet/construire.sh, `paquet` de nouveau par
.github/workflows/publication.yml. Code 0 : conforme ; 1 : défauts, un par ligne ; 2 : usage.
Essai : c_port/station-paquet/banc/essai-licences.py.
"""
import hashlib
import json
import re
import sys
from pathlib import Path

TEXTES = Path(__file__).resolve().parent.parent / "c_port" / "station-paquet" / "licences"
TABLE = "versions.tsv"
SANS_PAQUET = "-"  # colonne « paquet Alpine » d'un code réécrit d'après un autre projet
LIEES = "bibliothèques liées (page « À propos ») : "
AIDE = "relever la version et son texte : docs/publication.md § 4"


def table():
    """Lignes de versions.tsv : (fichier, bibliothèque, paquet Alpine, version, licence, sha256)."""
    lignes = []
    for n, ligne in enumerate((TEXTES / TABLE).read_text(encoding="utf-8").splitlines(), 1):
        if not ligne or ligne.startswith("#"):
            continue
        c = ligne.split("\t")
        if len(c) != 7 or not all(c) or "/" in c[0]:
            raise ValueError(f"{TABLE}, ligne {n} : sept colonnes remplies attendues")
        lignes.append(tuple(c[:6]))
    if not lignes:
        raise ValueError(f"{TABLE} : aucune bibliothèque")
    return lignes


def textes(dossier, lignes):
    """Le dossier contient exactement les textes de la table, aux empreintes attendues."""
    if dossier.is_symlink() or not dossier.is_dir():
        return [f"{dossier.name}/ absent : textes de licence manquants"]
    defauts = []
    attendus = {f: sha for f, _, _, _, _, sha in lignes}
    presents = {p.name for p in dossier.iterdir()}
    for f, sha in sorted(attendus.items()):
        p = dossier / f
        if p.is_symlink() or not p.is_file():
            defauts.append(f"{dossier.name}/{f} absent")
        elif hashlib.sha256(p.read_bytes()).hexdigest() != sha:
            defauts.append(f"{dossier.name}/{f} : texte différent de celui de {TABLE}")
    if TABLE not in presents:
        defauts.append(f"{dossier.name}/{TABLE} absent")
    defauts += [f"{dossier.name}/{f} : absent de {TABLE}" for f in sorted(presents - set(attendus) - {TABLE})]
    return defauts


def versions(liste, lignes):
    """La liste (sortie de `apk info -v`) porte chaque bibliothèque, à la version de son texte."""
    defauts, vus = [], set()
    for _, nom, paquet, version, _, _ in lignes:
        if paquet == SANS_PAQUET or (paquet, version) in vus:
            continue
        vus.add((paquet, version))
        motif = re.compile(rf"\s*{re.escape(paquet)}-([0-9][^-\s]*)-r[0-9]+\s*")
        posees = [m.group(1) for m in map(motif.fullmatch, liste.splitlines()) if m]
        if posees != [version]:
            defauts.append(f"{nom} : texte de la version {version}, paquet Alpine {paquet} en version "
                           f"{', '.join(posees) or 'introuvable'} ({AIDE})")
    return defauts


def liees(construction, lignes):
    """Chaque bibliothèque annoncée par le programme (page « À propos ») a son texte."""
    suite = [x[len(LIEES):] for x in construction.splitlines() if x.startswith(LIEES)]
    try:
        noms = [e[0] for e in json.loads(suite[0])]
    except (IndexError, KeyError, TypeError, ValueError):
        noms = []
    if not noms:
        return ["CONSTRUCTION : liste des bibliothèques liées introuvable"]
    connus = {nom for _, nom, paquet, _, _, _ in lignes if paquet != SANS_PAQUET}
    return [f"{n} : bibliothèque liée sans texte de licence ({AIDE})" for n in noms if n not in connus]


def paquet(dossier, lignes):
    defauts = textes(dossier / "licences", lignes)
    copie = dossier / "licences" / TABLE
    if copie.is_file() and copie.read_bytes() != (TEXTES / TABLE).read_bytes():
        defauts.append(f"licences/{TABLE} : différent de celui du dépôt")
    try:
        construction = (dossier / "CONSTRUCTION").read_text(encoding="utf-8")
    except (OSError, ValueError):
        return [*defauts, "CONSTRUCTION absent ou illisible"]
    return defauts + versions(construction, lignes) + liees(construction, lignes)


def main(args):
    if args != ["depot"] and not (len(args) == 2 and args[0] in ("racine", "paquet")):
        print("usage : licences_paquet.py depot | racine <.paquets> | paquet <dossier>", file=sys.stderr)
        return 2
    try:
        lignes = table()
        defauts = textes(TEXTES, lignes)
        if args[0] == "racine":
            defauts += versions(Path(args[1]).read_text(encoding="utf-8"), lignes)
        elif args[0] == "paquet":
            defauts += paquet(Path(args[1]), lignes)
    except (OSError, ValueError) as e:
        defauts = [str(e)]
    for d in defauts:
        print(f"licences : {d}", file=sys.stderr)
    if not defauts:
        noms = dict.fromkeys(x[1] if x[2] == SANS_PAQUET else f"{x[1]} {x[3]}" for x in lignes)
        print(f"licences : {', '.join(noms)} : conformes")
    return 1 if defauts else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
