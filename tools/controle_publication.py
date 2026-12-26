#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Contrôles de publication du dépôt Station.

    python3 tools/controle_publication.py [racine]   # le dépôt (défaut : le dossier parent)
    python3 tools/controle_publication.py --essai    # le contrôleur lui-même, sur un faux dépôt

Quatre contrôles, sur tous les fichiers texte du dépôt (hors .git, target/ et dossiers build*/) :

1. noms : aucun des noms que ce dépôt ne doit pas porter (motif NOMS), ni dans un contenu ni dans
   un chemin ;
2. salle blanche : aucun chemin ni aucune mention des zones que les règles de travail interdisent
   de lire (motif SALLE) ; seul leur nombre est affiché, jamais le texte trouvé ;
3. liens : aucun lien interne mort dans les pages .md (fichier ou ancre absents, lien qui sort du
   dépôt). Les adresses http(s), mailto et les blocs de code ne comptent pas ;
4. notes internes : aucun numéro de mission de travail, aucun nom de fichier de mission, aucun
   nom d'agent de développement (motif NOTES), et dans les pages .md aucun nom de lot de travail
   du dépôt du hub (« lot A » à « lot H », motif LOTS) : ces repères n'ont pas de sens ici.

Code 0 seulement si les quatre sont bons. La recherche des secrets est faite par gitleaks
(tâche « secrets » de la CI, réglages dans .gitleaks.toml).
"""
import re
import sys
import tempfile
from pathlib import Path

# Motifs écrits en morceaux : ce fichier ne porte lui-même aucun des noms qu'il cherche.
# Noms coupés en morceaux : ni ce contrôleur ni la marque de l'export ne les voient entiers.
NOMS = re.compile("|".join(["milli" + "pede-" + "caster", "bey" + "ssac", "pbey" + "ssac"]), re.I)
SALLE = re.compile("|".join([
    "c_port/" + "caster", "ref-" + "caster", "docs/" + "gem" + "ini", "docs/" + "vbs",
    "patches/" + "vb" + "sd", r"\b" + "vb" + r"sd\b", "mission-" + "gem" + "ini", "mission-" + "cur" + "sor",
    r"(?<![\w.-])" + "cur" + "sor/"]))
# Notes de travail du dépôt du hub (missions, agents, lots) : écrites en morceaux, comme NOMS.
NOTES = re.compile("|".join([
    r"\b" + "mis" + r"sions? \d+", r"(?<![\w/-])" + "mis" + r"sion-[\w*-]+\.md",
    r"\b(?:" + "Co" + "dex|" + "Gr" + r"ok)\b", r"\b" + "Clau" + r"de (?:B|2|\((?:cloud|terminal)\))(?!\w)"]), re.I)
LOTS = re.compile(r"\b[Ll]" + r"ots? [A-H]\b")
IGNORES = {".git", "target"}

LIEN = re.compile(r"!?\[[^\[\]]*\]\(([^)\s]+)(?:\s+[^)]*)?\)")
IMAGE_LIEE = re.compile(r"\[\s*!\[[^\[\]]*\]\([^)]+\)\s*\]\(([^)\s]+)(?:\s+[^)]*)?\)")
DEF = re.compile(r"(?m)^[ ]{0,3}\[([^\]]+)\]:[ \t]*(\S+)")
HTML = re.compile(r"""(?:href|src)\s*=\s*["']([^"']+)["']""", re.I)
TITRE = re.compile(r"(?m)^(#{1,6})[ \t]+(.+?)[ \t]*$")
ANCRE = re.compile(r"""(?:id|name)\s*=\s*["']([^"']+)["']""", re.I)
BLOC = re.compile(r"(?ms)^(`{3,}|~{3,}).*?\n\1[ \t]*$")


def fichiers(racine):
    for p in sorted(racine.rglob("*")):
        rel = p.relative_to(racine)
        if any(x in IGNORES or x.startswith("build") for x in rel.parts[:-1]) or rel.parts[0] in IGNORES:
            continue
        if p.is_file() and not p.is_symlink():
            yield p, rel.as_posix()


def texte(p):
    try:
        b = p.read_bytes()
    except OSError:
        return None
    if b"\0" in b[:8192]:
        return None  # binaire
    return b.decode("utf-8", errors="replace").replace("\r\n", "\n")


def ancre_de(titre):
    titre = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", titre)
    titre = re.sub(r"`([^`]*)`", r"\1", titre)
    titre = re.sub(r"<[^>]+>", "", titre).lower()
    garde = "".join(c if (c.isalnum() or c in " _-") else (" " if c.isspace() else "") for c in titre)
    return garde.strip().replace(" ", "-")


def ancres(t):
    vues, out = {}, set(ANCRE.findall(t))
    for m in TITRE.finditer(BLOC.sub("", t)):
        a = ancre_de(m.group(2))
        if a:
            n = vues.get(a, 0)
            vues[a] = n + 1
            out.add(a if n == 0 else f"{a}-{n}")
    return out


def liens_morts(racine, pages):
    morts = []
    for src, rel in pages:
        t = texte(src) or ""
        ici = ancres(t)
        brut = BLOC.sub("", t)
        cibles = [m.group(1) for m in LIEN.finditer(brut)] + [m.group(2) for m in DEF.finditer(brut)]
        cibles += IMAGE_LIEE.findall(brut)
        cibles += HTML.findall(brut)
        for url in cibles:
            u = url.strip().strip("<>")
            if not u or re.match(r"^[a-z][a-z0-9+.-]*:", u.split("?", 1)[0], re.I):
                continue
            chemin, _, ancre = u.partition("#")
            chemin = chemin.split("?", 1)[0]
            if not chemin:
                if ancre not in ici:
                    morts.append(f"{rel} : ancre #{ancre} absente")
                continue
            dest = (racine / chemin[1:]) if chemin.startswith("/") else (src.parent / chemin)
            dest = dest.resolve()
            try:
                dest.relative_to(racine)
            except ValueError:
                morts.append(f"{rel} : {url} sort du dépôt")
                continue
            if not dest.exists():
                morts.append(f"{rel} : {url} introuvable")
            elif ancre and dest.is_file() and dest.suffix.lower() == ".md":
                if ancre not in ancres(dest.read_text(encoding="utf-8", errors="replace")):
                    morts.append(f"{rel} : {url} ancre absente")
    return morts


def controler(racine):
    racine = racine.resolve()
    noms, salle, notes, pages = [], 0, [], []
    for p, rel in fichiers(racine):
        if NOMS.search(rel):
            noms.append(f"{rel} (chemin)")
        if SALLE.search(rel):
            salle += 1
        t = texte(p)
        if t is None:
            continue
        for i, ligne in enumerate(t.split("\n"), 1):
            if NOMS.search(ligne):
                noms.append(f"{rel}:{i}")
            if SALLE.search(ligne):
                salle += 1
            if NOTES.search(ligne) or (rel.lower().endswith(".md") and LOTS.search(ligne)):
                notes.append(f"{rel}:{i}")
        if rel.lower().endswith(".md"):
            pages.append((p, rel))
    return noms, salle, liens_morts(racine, pages), notes, len(pages)


def rapport(racine):
    noms, salle, morts, notes, n = controler(racine)
    bon = True
    if noms:
        bon = False
        print(f"ÉCHEC noms : {len(noms)} occurrence(s)")
        for x in noms[:30]:
            print("  " + x)
    else:
        print("ok    noms : aucune occurrence")
    if salle:
        bon = False
        print(f"ÉCHEC salle blanche : {salle} mention(s) ou chemin(s) (texte non affiché)")
    else:
        print("ok    salle blanche : aucune mention")
    if morts:
        bon = False
        print(f"ÉCHEC liens : {len(morts)} lien(s) mort(s)")
        for x in morts:
            print("  " + x)
    else:
        print(f"ok    liens : {n} pages .md, aucun lien mort")
    if notes:
        bon = False
        print(f"ÉCHEC notes internes : {len(notes)} ligne(s)")
        for x in notes[:30]:
            print("  " + x)
    else:
        print("ok    notes internes : aucune")
    return bon


def essai():
    """Un faux dépôt propre passe ; chaque faute plantée est trouvée, seule."""
    nom_interdit = "pbeys" + "sac"  # écrit en deux morceaux : ce fichier reste propre
    zone = "docs/gem" + "ini"
    cas = {
        "propre": {},
        "image liée": {"img.md": "[![miniature](README.md)](absent.md)\n"},
        "image absente": {"img.md": "[![miniature](absente.png)](README.md)\n"},
        "espaces": {"titre.md": "# A : B\n\n[ok](#a--b)\n"},
        "ancre proche": {"titre.md": "# A : B\n\n[erreur](#a-b)\n"},
        "souligné": {"titre.md": "# A_B\n\n[ok](#a_b)\n"},
        "noms": {"a.txt": f"voir {nom_interdit}\n"},
        "salle": {"b.md": f"# B\n\nNe pas lire `{zone}/`.\n"},
        "chemin": {f"{zone}/c.txt": "x\n"},
        "lien": {"d.md": "# D\n\n[mort](absent.md)\n"},
        "ancre": {"e.md": "# E\n\n[mort](README.md#absente)\n"},
        "mission": {"f.c": "/* Port (" + "mis" + "sion 52). */\n"},
        "fichier de mission": {"g.md": "# G\n\nVoir `" + "mis" + "sion-hub.md`.\n"},
        "agent": {"h.txt": "relu par " + "Co" + "dex\n"},
        "lot": {"i.md": "# I (" + "lot" + " G)\n"},
        # Mots ordinaires : un lot répété, « lot » d'un code C, un nom de fichier qui contient le mot.
        "ordinaire": {"j.md": "# J\n\nUn lot répété ; l'audit-" + "mis" + "sion-39.md reste.\n",
                      "k.c": "/* " + "lot" + " A dans un commentaire de code */\n"},
    }
    attendu = {"propre": (0, 0, 0, 0), "noms": (1, 0, 0, 0), "salle": (0, 1, 0, 0), "chemin": (0, 1, 0, 0),
               "lien": (0, 0, 1, 0), "ancre": (0, 0, 1, 0), "mission": (0, 0, 0, 1),
               "fichier de mission": (0, 0, 0, 1), "agent": (0, 0, 0, 1), "lot": (0, 0, 0, 1),
               "image liée": (0, 0, 1, 0), "image absente": (0, 0, 1, 0),
               "espaces": (0, 0, 0, 0), "ancre proche": (0, 0, 1, 0), "souligné": (0, 0, 0, 0),
               "ordinaire": (0, 0, 0, 0)}
    fautes = 0
    for nom, ajouts in cas.items():
        with tempfile.TemporaryDirectory() as tmp:
            r = Path(tmp)
            (r / "README.md").write_text("# Accueil\n\n[ok](docs/guide.md#poser)\n", encoding="utf-8")
            (r / "docs").mkdir()
            (r / "docs/guide.md").write_text("# Guide\n\n## Poser\n\n```\n[pas un lien](nulle-part.md)\n```\n",
                                              encoding="utf-8")
            for f, t in ajouts.items():
                (r / f).parent.mkdir(parents=True, exist_ok=True)
                (r / f).write_text(t, encoding="utf-8")
            noms, salle, morts, notes, _ = controler(r)
            vu = (len(noms), min(salle, 1), len(morts), len(notes))
            if vu != attendu[nom]:
                print(f"essai {nom} : attendu {attendu[nom]}, obtenu {vu}")
                fautes += 1
    print("essai du contrôleur : " + ("ok" if not fautes else f"{fautes} cas faux"))
    return 0 if not fautes else 1


def main():
    if "--essai" in sys.argv[1:]:
        return essai()
    args = [a for a in sys.argv[1:] if not a.startswith("-")]
    racine = Path(args[0]) if args else Path(__file__).resolve().parents[1]
    return 0 if rapport(racine) else 1


if __name__ == "__main__":
    sys.exit(main())
