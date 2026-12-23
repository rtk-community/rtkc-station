#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Version d'une publication de la Station, d'après la référence Git qui lance le flux
(.github/workflows/publication.yml, tâche « version » ; marche à suivre : docs/publication.md).

    python3 -I tools/version_publication.py refs/tags/v1.0.0-rc1   # une étiquette : contrôles complets
    python3 -I tools/version_publication.py refs/heads/main        # autre chose : essai à blanc
    python3 -I tools/version_publication.py --essai                # essais de ce script

Règles :

- le numéro de la Station reste c_port/station/VERSION (MAJEUR.MINEUR.CORRECTIF, sans suffixe) ;
- une étiquette de publication s'écrit « vX.Y.Z » (version définitive) ou « vX.Y.Z-rcN » (version
  candidate, N de 1 à 9) ; X.Y.Z doit être le numéro de VERSION. C'est la seule forme d'étiquette :
  deploy/station/install.sh télécharge les paquets sous ce nom (essai :
  deploy/station/test-signature-paquet.py) ;
- la version du paquet est l'étiquette sans son « v » : « 1.0.0-rc1 » nomme le paquet et la version
  GitHub, et le programme d'une version candidate annonce lui aussi « 1.0.0-rc1 »
  (c_port/station-paquet/construire.sh). La mise à jour signée classe les versions selon SemVer :
  1.0.0-rc1 < 1.0.0-rc2 < … < 1.0.0-rc9 < 1.0.0. Pas de rc10 : SemVer compare « rc10 » comme un
  texte et le classerait avant « rc2 » ; après rc9, relever le numéro de VERSION ;
- les notes docs/notes-de-version/<version>.md doivent exister, et CHANGELOG.md doit citer la version ;
- toute autre référence (branche, lancement à la main hors étiquette) donne un essai à blanc :
  paquets « X.Y.Z-essai », dont le programme annonce « X.Y.Z » ; rien n'est créé sur GitHub.

Écrit cinq lignes « clé=valeur » (etiquette, version, programme, candidate, publier), au format des
sorties d'une tâche GitHub ; « programme » est ce que le programme du paquet doit annoncer. Code 1 et un message sur la sortie d'erreur si une règle n'est pas tenue.
"""
import re
import sys
import tempfile
from pathlib import Path

ETIQUETTE = re.compile(r"v((?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*))(-rc[1-9])?")
NUMERO = re.compile(r"(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)")
PREFIXE = "refs/tags/"


class Refus(Exception):
    pass


def numero(racine):
    try:
        n = (racine / "c_port/station/VERSION").read_text(encoding="utf-8").strip()
    except OSError as e:
        raise Refus(f"c_port/station/VERSION illisible : {e}") from e
    if not NUMERO.fullmatch(n):
        raise Refus(f"c_port/station/VERSION invalide : « {n} » (MAJEUR.MINEUR.CORRECTIF attendu)")
    return n


def decider(racine, ref):
    """Rend (etiquette, version, programme, candidate, publier) ou lève Refus."""
    n = numero(racine)
    if not ref.startswith(PREFIXE):
        return "", f"{n}-essai", n, False, False
    etiquette = ref[len(PREFIXE):]
    m = ETIQUETTE.fullmatch(etiquette)
    if not m:
        raise Refus(f"étiquette « {etiquette} » refusée : « vX.Y.Z » ou « vX.Y.Z-rcN » (N de 1 à 9) attendu")
    if m.group(1) != n:
        raise Refus(f"étiquette « {etiquette} » : c_port/station/VERSION vaut {n}, pas {m.group(1)} "
                    "(relever VERSION par une modification relue, voir docs/publication.md)")
    version = etiquette[1:]
    notes = racine / "docs/notes-de-version" / f"{version}.md"
    if not notes.is_file() or not notes.read_text(encoding="utf-8").strip():
        raise Refus(f"notes de version absentes ou vides : docs/notes-de-version/{version}.md")
    try:
        journal = (racine / "CHANGELOG.md").read_text(encoding="utf-8")
    except OSError as e:
        raise Refus(f"CHANGELOG.md illisible : {e}") from e
    if not re.search(r"(?<![\w.-])" + re.escape(version) + r"(?![\w.-])", journal):
        raise Refus(f"CHANGELOG.md ne cite pas la version {version}")
    return etiquette, version, version, m.group(2) is not None, True


def essai():
    """Chaque règle sur un faux dépôt : ce qui doit passer passe, chaque faute est refusée."""
    fautes = 0

    def depot(tmp, numero_="1.0.0", notes=("1.0.0-rc1", "1.0.0"), journal="## 1.0.0-rc1\n\n## 1.0.0\n"):
        r = Path(tmp)
        (r / "c_port/station").mkdir(parents=True)
        (r / "c_port/station/VERSION").write_text(numero_ + "\n", encoding="utf-8")
        (r / "docs/notes-de-version").mkdir(parents=True)
        for v in notes:
            (r / "docs/notes-de-version" / f"{v}.md").write_text("# Notes\n", encoding="utf-8")
        (r / "CHANGELOG.md").write_text(journal, encoding="utf-8")
        return r

    bons = {
        "refs/tags/v1.0.0-rc1": ("v1.0.0-rc1", "1.0.0-rc1", "1.0.0-rc1", True, True),
        "refs/tags/v1.0.0-rc9": ("v1.0.0-rc9", "1.0.0-rc9", "1.0.0-rc9", True, True),
        "refs/tags/v1.0.0": ("v1.0.0", "1.0.0", "1.0.0", False, True),
        "refs/heads/main": ("", "1.0.0-essai", "1.0.0", False, False),
        "refs/heads/v1.0.0-rc1": ("", "1.0.0-essai", "1.0.0", False, False),
        "refs/heads/station-v1.0.0": ("", "1.0.0-essai", "1.0.0", False, False),
        "refs/pull/3/merge": ("", "1.0.0-essai", "1.0.0", False, False),
    }
    for ref, attendu in bons.items():
        with tempfile.TemporaryDirectory() as tmp:
            try:
                vu = decider(depot(tmp, notes=("1.0.0-rc1", "1.0.0-rc9", "1.0.0"),
                                   journal="## 1.0.0-rc1\n\n## 1.0.0-rc9\n\n## 1.0.0\n"), ref)
            except Refus as e:
                vu = f"refus : {e}"
            if vu != attendu:
                print(f"essai {ref} : attendu {attendu}, obtenu {vu}")
                fautes += 1
    refus = {
        "autre numéro": ("refs/tags/v1.0.1-rc1", {}),
        "ancienne forme": ("refs/tags/station-v1.0.0", {}),
        "ancienne forme candidate": ("refs/tags/station-v1.0.0-rc1", {}),
        "V majuscule": ("refs/tags/V1.0.0", {}),
        "sans v": ("refs/tags/1.0.0", {}),
        "rc0": ("refs/tags/v1.0.0-rc0", {}),
        "rc01": ("refs/tags/v1.0.0-rc01", {}),
        "rc10": ("refs/tags/v1.0.0-rc10", {"notes": ("1.0.0-rc10", "1.0.0"), "journal": "## 1.0.0-rc10\n\n## 1.0.0\n"}),
        "rc.1": ("refs/tags/v1.0.0-rc.1", {}),
        "rc sans numéro": ("refs/tags/v1.0.0-rc", {}),
        "autre suffixe": ("refs/tags/v1.0.0-beta1", {}),
        "suite": ("refs/tags/v1.0.0-rc1 ; echo", {}),
        "ligne en plus": ("refs/tags/v1.0.0\n", {}),
        "deux nombres": ("refs/tags/v1.0", {}),
        "zéro devant": ("refs/tags/v01.0.0", {}),
        "notes absentes": ("refs/tags/v1.0.0-rc1", {"notes": ("1.0.0",)}),
        "journal muet": ("refs/tags/v1.0.0-rc1", {"journal": "## 1.0.0-rc10\n\n## 1.0.0\n"}),
        "VERSION candidate": ("refs/tags/v1.0.0-rc1", {"numero_": "1.0.0-rc1"}),
        "VERSION vide": ("refs/heads/main", {"numero_": ""}),
    }
    for nom, (ref, reglages) in refus.items():
        with tempfile.TemporaryDirectory() as tmp:
            try:
                vu = decider(depot(tmp, **reglages), ref)
            except Refus:
                continue
            print(f"essai {nom} : refus attendu, obtenu {vu}")
            fautes += 1
    print("essai de version_publication : " + ("ok" if not fautes else f"{fautes} cas faux"))
    return 0 if not fautes else 1


def main():
    args = sys.argv[1:]
    if "--essai" in args:
        return essai()
    if len(args) != 1:
        print("usage : version_publication.py <référence Git> | --essai", file=sys.stderr)
        return 2
    try:
        etiquette, version, programme, candidate, publier = decider(Path(__file__).resolve().parents[1], args[0])
    except Refus as e:
        print(f"REFUS : {e}", file=sys.stderr)
        return 1
    print(f"etiquette={etiquette}")
    print(f"version={version}")
    print(f"programme={programme}")
    print(f"candidate={'true' if candidate else 'false'}")
    print(f"publier={'true' if publier else 'false'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
