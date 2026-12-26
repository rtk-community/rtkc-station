#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Version d'une publication de la Station, d'après la référence Git qui lance le flux
(.github/workflows/publication.yml, tâche « version » ; marche à suivre : docs/publication.md).

    python3 -I tools/version_publication.py refs/tags/v1.0.0-rc.1   # une étiquette : contrôles complets
    python3 -I tools/version_publication.py refs/heads/main        # autre chose : essai à blanc
    python3 -I tools/version_publication.py --essai                # essais de ce script

Règles :

- le numéro de la Station reste c_port/station/VERSION (MAJEUR.MINEUR.CORRECTIF, sans suffixe) ;
- une étiquette de publication s'écrit « vX.Y.Z » (version définitive) ou « vX.Y.Z-rc.N » (version
  candidate, N entier à partir de 1, sans zéro devant) ; X.Y.Z doit être le numéro de VERSION. C'est la seule forme d'étiquette :
  deploy/station/install.sh télécharge les paquets sous ce nom (essai :
  deploy/station/test-signature-paquet.py) ;
- la version du paquet est l'étiquette sans son « v » : « 1.0.0-rc.1 » nomme le paquet et la version
  GitHub, et le programme d'une version candidate annonce lui aussi « 1.0.0-rc.1 »
  (c_port/station-paquet/construire.sh). La mise à jour signée classe les versions selon SemVer :
  1.0.0-rc.1 < 1.0.0-rc.2 < … < 1.0.0-rc.9 < 1.0.0-rc.10 < 1.0.0. Le point compte : SemVer compare
  comme un nombre un identifiant fait de chiffres (« 10 » après « 9 »), mais comme un texte
  « rc10 », qu'il classerait avant « rc2 ». La forme collée « rcN » est donc refusée ;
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

ETIQUETTE = re.compile(r"v((?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*))(-rc\.[1-9]\d*)?")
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


import json


def decider(racine, ref):
    """Rend (etiquette, version, programme, candidate, publier) ou lève Refus."""
    n = numero(racine)
    if not ref.startswith(PREFIXE):
        return "", f"{n}-essai", n, False, False
    etiquette = ref[len(PREFIXE):]
    m = ETIQUETTE.fullmatch(etiquette)
    if not m:
        raise Refus(f"étiquette « {etiquette} » refusée : « vX.Y.Z » ou « vX.Y.Z-rc.N » (N à partir de 1) attendu")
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
    try:
        meta = json.loads(notes.with_suffix(".json").read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise Refus(f"gravité et résumés absents ou illisibles dans {notes.with_suffix('.json').name}") from e
    if not isinstance(meta, dict) or meta.get("severity") not in ("normal", "security", "serious"):
        raise Refus("gravité absente ou invalide (normal, security ou serious)")
    for lang in ("fr", "en"):
        lines = meta.get(lang)
        if not isinstance(lines, list) or not 1 <= len(lines) <= 3 or not all(
                isinstance(s, str) and s.strip() and s.isprintable() for s in lines):
            raise Refus(f"résumé {lang} attendu sur une à trois lignes")
    return etiquette, version, version, m.group(2) is not None, True


def essai():
    """Chaque règle sur un faux dépôt : ce qui doit passer passe, chaque faute est refusée."""
    fautes = 0

    def depot(tmp, numero_="1.0.0", notes=("1.0.0-rc.1", "1.0.0"), journal="## 1.0.0-rc.1\n\n## 1.0.0\n"):
        r = Path(tmp)
        (r / "c_port/station").mkdir(parents=True)
        (r / "c_port/station/VERSION").write_text(numero_ + "\n", encoding="utf-8")
        (r / "docs/notes-de-version").mkdir(parents=True)
        for v in notes:
            (r / "docs/notes-de-version" / f"{v}.json").write_text(json.dumps({"severity": "normal", "fr": ["Note"], "en": ["Note"]}))
            (r / "docs/notes-de-version" / f"{v}.md").write_text("# Notes\n", encoding="utf-8")
        (r / "CHANGELOG.md").write_text(journal, encoding="utf-8")
        return r

    for lang in ("fr", "en"):
        for bad in (None, [], [""], [1], ["a"] * 4, ["a\nb"]):
            with tempfile.TemporaryDirectory() as tmp:
                r = depot(tmp)
                meta = dict(severity="normal", fr=["Note"], en=["Note"])
                meta[lang] = bad
                (r / "docs/notes-de-version/1.0.0.json").write_text(json.dumps(meta))
                try:
                    decider(r, "refs/tags/v1.0.0")
                except Refus as exc:
                    assert lang in str(exc)
                else:
                    raise AssertionError((lang, bad))
    bons = {
        "refs/tags/v1.0.0-rc.1": ("v1.0.0-rc.1", "1.0.0-rc.1", "1.0.0-rc.1", True, True),
        "refs/tags/v1.0.0-rc.9": ("v1.0.0-rc.9", "1.0.0-rc.9", "1.0.0-rc.9", True, True),
        "refs/tags/v1.0.0-rc.10": ("v1.0.0-rc.10", "1.0.0-rc.10", "1.0.0-rc.10", True, True),
        "refs/tags/v1.0.0": ("v1.0.0", "1.0.0", "1.0.0", False, True),
        "refs/heads/main": ("", "1.0.0-essai", "1.0.0", False, False),
        "refs/heads/v1.0.0-rc.1": ("", "1.0.0-essai", "1.0.0", False, False),
        "refs/heads/station-v1.0.0": ("", "1.0.0-essai", "1.0.0", False, False),
        "refs/pull/3/merge": ("", "1.0.0-essai", "1.0.0", False, False),
    }
    toutes = ("1.0.0-rc.1", "1.0.0-rc.9", "1.0.0-rc.10", "1.0.0")
    for ref, attendu in bons.items():
        with tempfile.TemporaryDirectory() as tmp:
            try:
                vu = decider(depot(tmp, notes=toutes, journal="".join(f"## {v}\n\n" for v in toutes)), ref)
            except Refus as e:
                vu = f"refus : {e}"
            if vu != attendu:
                print(f"essai {ref} : attendu {attendu}, obtenu {vu}")
                fautes += 1
    # Formes refusées même quand les notes et le journal les citent : seule la forme compte.
    cite = {"notes": ("1.0.0-rc1", "1.0.0-rc10", "1.0.0-rc.0", "1.0.0-rc.01", "1.0.0-rc.1.1", "1.0.0"),
            "journal": "## 1.0.0-rc1\n\n## 1.0.0-rc10\n\n## 1.0.0-rc.0\n\n## 1.0.0-rc.01\n\n## 1.0.0-rc.1.1\n\n## 1.0.0\n"}
    refus = {
        "autre numéro": ("refs/tags/v1.0.1-rc.1", {}),
        "ancienne forme": ("refs/tags/station-v1.0.0", {}),
        "ancienne forme candidate": ("refs/tags/station-v1.0.0-rc.1", {}),
        "V majuscule": ("refs/tags/V1.0.0", {}),
        "sans v": ("refs/tags/1.0.0", {}),
        "rc collé (rc1)": ("refs/tags/v1.0.0-rc1", cite),
        "rc collé (rc10)": ("refs/tags/v1.0.0-rc10", cite),
        "rc.0": ("refs/tags/v1.0.0-rc.0", cite),
        "rc.01": ("refs/tags/v1.0.0-rc.01", cite),
        "rc.1.1": ("refs/tags/v1.0.0-rc.1.1", cite),
        "rc sans numéro": ("refs/tags/v1.0.0-rc", {}),
        "rc. sans numéro": ("refs/tags/v1.0.0-rc.", {}),
        "RC majuscule": ("refs/tags/v1.0.0-RC.1", {}),
        "autre suffixe": ("refs/tags/v1.0.0-beta.1", {}),
        "suite": ("refs/tags/v1.0.0-rc.1 ; echo", {}),
        "ligne en plus": ("refs/tags/v1.0.0\n", {}),
        "deux nombres": ("refs/tags/v1.0", {}),
        "zéro devant": ("refs/tags/v01.0.0", {}),
        "notes absentes": ("refs/tags/v1.0.0-rc.1", {"notes": ("1.0.0",)}),
        "journal muet": ("refs/tags/v1.0.0-rc.1", {"journal": "## 1.0.0-rc.10\n\n## 1.0.0\n"}),
        "VERSION candidate": ("refs/tags/v1.0.0-rc.1", {"numero_": "1.0.0-rc.1"}),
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
    fautes += essai_construire()
    print("essai de version_publication : " + ("ok" if not fautes else f"{fautes} cas faux"))
    return 0 if not fautes else 1


def essai_construire():
    """c_port/station-paquet/construire.sh applique la même règle que ce script (contrôle seul,
    rien n'est construit) : ce que le programme annoncerait, ou le refus."""
    import os
    import subprocess
    racine = Path(__file__).resolve().parents[1]
    script = racine / "c_port/station-paquet/construire.sh"
    n = numero(racine)
    autre = "9" + n
    attendus = {
        n: n, f"{n}-rc.1": f"{n}-rc.1", f"{n}-rc.9": f"{n}-rc.9", f"{n}-rc.10": f"{n}-rc.10",
        f"{n}-essai": n, "dev": n,
        f"{n}-rc1": None, f"{n}-rc10": None, f"{n}-rc.0": None, f"{n}-rc.01": None, f"{n}-rc": None,
        f"{n}-rc.": None, f"{n}-rc.1.1": None, autre: None, f"{autre}-rc.1": None,
    }
    fautes = 0
    for version, annonce in attendus.items():
        p = subprocess.run(["bash", str(script), "x86_64", os.devnull, version], capture_output=True, text=True,
                           timeout=60, env={**os.environ, "CONSTRUIRE_CONTROLE_SEUL": "1"}, check=False)
        vu = p.stdout.strip() if p.returncode == 0 else None
        if vu != (None if annonce is None else f"annonce={annonce}") or (annonce is None and p.returncode != 2):
            print(f"essai construire.sh {version} : attendu {annonce}, obtenu {vu!r} (code {p.returncode})")
            fautes += 1
        # Les deux contrôles disent la même chose d'une forme « X.Y.Z » ou « X.Y.Z-rc… » de ce numéro.
        if version.startswith(n) and version not in (f"{n}-essai",):
            if (ETIQUETTE.fullmatch("v" + version) is not None) != (annonce is not None):
                print(f"essai construire.sh {version} : désaccord avec la règle des étiquettes")
                fautes += 1
    return fautes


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
