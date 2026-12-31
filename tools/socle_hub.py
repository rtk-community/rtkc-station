#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Fichiers communs avec le hub : le socle GNSS et le levé (c_port/leve).

    python3 -I tools/socle_hub.py verifier
        compare chaque copie à son empreinte du fichier EXPORT ; n'écrit rien.
    python3 -I tools/socle_hub.py copier --hub <dépôt du hub> --commit <identifiant>
        recopie octet pour octet les fichiers de ce commit du hub (jamais ceux du dossier de
        travail), puis réécrit leurs lignes et la ligne « commit » d'EXPORT.
    python3 -I tools/socle_hub.py --essai

Ces fichiers se corrigent au hub, jamais ici. `copier` refuse donc de partir si une copie a été
changée sur place, et ne change rien s'il manque un fichier au hub. Le contrat Station-hub
(docs/contrat-api) est vérifié, mais pas recopié : ses pages sont adaptées pour ce dépôt.
Le motif des copies est aussi écrit dans la tâche « socle » de .github/workflows/station.yml ;
`--essai` refuse un écart entre les deux.
Code 0 : tout est identique, ou la copie est faite ; 1 : défauts, un par ligne ; 2 : usage.
"""
import argparse
import hashlib
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RACINE = Path(__file__).resolve().parent.parent

# Socle : même chemin des deux côtés.
SOCLE = ("c_port/src", "c_port/engine/src", "c_port/include/c_port", "c_port/include/gnss_codec",
         "c_port/include/gnss_engine", "c_port/include/gc_test", "c_port/include/ge_test",
         "c_port/tests/harness.c",
         "deploy/pare-feu/rtkc-pare-feu")  # outil du pare-feu, livré avec la Station
CONTRAT = "docs/contrat-api"
# Fichiers du hub seul : la Station ne décode pas tout RTCM.
HUB_SEUL = frozenset(("c_port/src/gc_rtcm_full.c", "c_port/src/gc_rtcm_tables.h",
                      "c_port/include/gnss_codec/gc_rtcm_full.h"))
# Levé : c/rtkc-hub/src au hub, c_port/leve ici. Liste fermée.
LEVE_HUB, LEVE = "c/rtkc-hub/src", "c_port/leve"
LEVE_FICHIERS = ("compat.h", "mh_common.h", "disque_reserve.h", "leve_controle_raisons.def", *(f"{m}.{x}" for m in (
    "buf", "text", "json", "chrono", "ppp_cli", "ppp_post", "leve_adoption", "leve_adoption_texte",
    "leve_outils", "leve_calcul", "leve_controle") for x in "ch"))

MOTIF = (r"^[0-9a-f]{64}  (c_port/(src|engine/src|leve|include/(c_port|gnss_codec|gnss_engine|gc_test|ge_test))/"
         r"|c_port/tests/harness\.c$|docs/contrat-api/|deploy/pare-feu/)")
COPIE = re.compile(MOTIF)
LIGNE = re.compile(r"[0-9a-f]{64}  \S.*")
COMMIT = re.compile(r"[0-9a-f]{40}")


class Defaut(Exception):
    """Arrêt avec un message ; rien n'est écrit."""


def empreinte(octets):
    return hashlib.sha256(octets).hexdigest()


def lire_export(racine):
    """Lignes d'EXPORT, et {chemin : empreinte} des copies."""
    try:
        lignes = (racine / "EXPORT").read_text(encoding="utf-8").splitlines()
    except (OSError, UnicodeDecodeError) as e:
        raise Defaut(f"EXPORT illisible : {e}") from e
    copies = {}
    for x in lignes:
        if COPIE.match(x):
            if x[66:] in copies:
                raise Defaut(f"EXPORT : {x[66:]} écrit deux fois")
            copies[x[66:]] = x[:64]
    if not copies:
        raise Defaut("EXPORT : aucune copie du hub")
    return lignes, copies


def presents(racine):
    """Chemins des copies sur le disque, liens compris (ils seront refusés)."""
    vus = set()
    for d in (*SOCLE, LEVE, CONTRAT):
        p = racine / d
        if p.is_symlink() or p.is_file():
            vus.add(d)
        for dossier, sous, fichiers in os.walk(p):
            noms = fichiers + [s for s in sous if (Path(dossier) / s).is_symlink()]
            vus.update((Path(dossier) / n).relative_to(racine).as_posix() for n in noms)
    return vus


def verifier(racine):
    """Défauts des copies, un texte par défaut."""
    _, attendus = lire_export(racine)
    vus, defauts = presents(racine), []
    for f, sha in sorted(attendus.items()):
        p = racine / f
        if f not in vus:
            defauts.append(f"{f} : absent")
        elif p.is_symlink() or not p.is_file():
            defauts.append(f"{f} : pas un fichier ordinaire")
        elif empreinte(p.read_bytes()) != sha:
            defauts.append(f"{f} : changé ici ; le corriger au hub, puis le recopier")
    defauts += [f"{f} : absent d'EXPORT" for f in sorted(vus - set(attendus))]
    return defauts


def git(hub, *args):
    p = subprocess.run(["git", "-C", str(hub), *args], capture_output=True, check=False)
    if p.returncode != 0:
        raise Defaut(f"hub : git {args[0]} : {p.stderr.decode('utf-8', 'replace').strip() or p.returncode}")
    return p.stdout


def du_hub(hub, commit):
    """{chemin ici : contenu} des fichiers à copier, lus dans le commit."""
    entrees = {}
    for x in git(hub, "ls-tree", "-r", "-z", commit, "--", *SOCLE, LEVE_HUB).split(b"\0"):
        if x:
            infos, chemin = x.split(b"\t", 1)
            mode, _, objet = infos.decode("ascii").split()
            entrees[chemin.decode("utf-8")] = (mode, objet)
    voulus = {f: f for f in entrees if not f.startswith(f"{LEVE_HUB}/") and f not in HUB_SEUL}
    voulus |= {f"{LEVE}/{f}": f"{LEVE_HUB}/{f}" for f in LEVE_FICHIERS}
    absents = [d for d in SOCLE if not any(f == d or f.startswith(f"{d}/") for f in entrees)]
    absents += [f for f in voulus.values() if f not in entrees]
    if absents:
        raise Defaut("absents de ce commit du hub : " + ", ".join(absents))
    speciaux = [f for f in voulus.values() if entrees[f][0] not in ("100644", "100755")]
    if speciaux:
        raise Defaut("pas des fichiers ordinaires au hub : " + ", ".join(speciaux))
    return {ici: git(hub, "cat-file", "blob", entrees[f][1]) for ici, f in voulus.items()}


def ecrire(p, octets):
    p.parent.mkdir(parents=True, exist_ok=True)
    tmp = p.with_name(p.name + ".tmp")
    tmp.write_bytes(octets)
    if p.is_file():
        os.chmod(tmp, p.stat().st_mode & 0o777)  # un programme copié reste exécutable
    os.replace(tmp, p)


def nouvel_export(lignes, copies, commit):
    """EXPORT avec les empreintes de `copies` et le nouveau commit ; le reste est gardé."""
    ancien = [x[7:] for x in lignes if x.startswith("commit ")]
    if len(ancien) != 1:
        raise Defaut("EXPORT : une ligne « commit » attendue")
    # Le contrat garde son origine : elle est dite une fois, au premier changement de commit.
    note = f"# Contrat Station-hub ({CONTRAT}) : resté à l'export de "
    tete = [f"commit {commit}" if x.startswith("commit ") else x for x in lignes if not LIGNE.fullmatch(x)]
    if ancien[0] != commit and not any(x.startswith(note) for x in tete):
        tete.insert(tete.index(f"commit {commit}") + 1, note + ancien[0])
    corps = [x for x in lignes if LIGNE.fullmatch(x) and (not COPIE.match(x) or x[66:].startswith(f"{CONTRAT}/"))]
    corps += [f"{empreinte(o)}  {f}" for f, o in copies.items()]
    return "\n".join([*tete, *sorted(corps, key=lambda x: x[66:].encode())]) + "\n"


def copier(racine, hub, commit):
    """Recopie le socle et le levé ; rend le nombre de fichiers."""
    if not COMMIT.fullmatch(commit):
        raise Defaut("identifiant de commit complet attendu (40 caractères)")
    defauts = verifier(racine)
    if defauts:
        raise Defaut("copies déjà différentes d'EXPORT, rien n'est copié :\n" + "\n".join(defauts))
    git(hub, "cat-file", "-e", f"{commit}^{{commit}}")
    lignes, avant = lire_export(racine)
    copies = du_hub(hub, commit)
    texte = nouvel_export(lignes, copies, commit)
    for f, octets in copies.items():
        ecrire(racine / f, octets)
    for f in avant:
        if f not in copies and not f.startswith(f"{CONTRAT}/"):
            (racine / f).unlink()
    ecrire(racine / "EXPORT", texte.encode("utf-8"))
    return len(copies)


# ---- Essais ------------------------------------------------------------------------------------
def essai():
    flux = (RACINE / ".github/workflows/station.yml").read_text(encoding="utf-8")
    assert re.findall(r"(?m)^ +motif='(.*)'$", flux) == [MOTIF], "motif de station.yml différent de celui-ci"

    def refuse(mot, f, *args):
        try:
            f(*args)
        except Defaut as e:
            assert mot in str(e), f"« {mot} » attendu, reçu : {e}"
        else:
            raise AssertionError(f"refus attendu : {mot}")

    with tempfile.TemporaryDirectory(prefix="essai-socle-") as t:
        hub, ici = Path(t, "hub"), Path(t, "station")
        base = {f"{d}/a.c" if "." not in Path(d).name else d: f"{d} 1\n".encode() for d in SOCLE}
        for f, o in base.items():
            ecrire(hub / f, o)
            ecrire(ici / f, o)
        for f in HUB_SEUL:
            ecrire(hub / f, b"hub seul\n")
        ecrire(ici / CONTRAT / "01.md", b"contrat adapte\n")
        ecrire(ici / "c_port/src/retire.c", b"retire au hub\n")
        autre = "0" * 64 + "  LICENSE"
        copies = {f: (ici / f).read_bytes() for f in presents(ici)}
        corps = sorted([autre, *(f"{empreinte(o)}  {f}" for f, o in copies.items())], key=lambda x: x[66:])
        ecrire(ici / "EXPORT", "\n".join(["# titre", "commit " + "1" * 40, *corps, ""]).encode())

        def commit(message):
            git(hub, "add", "-A")
            git(hub, "-c", "user.name=essai", "-c", "user.email=essai@example.org", "-c", "commit.gpgsign=false",
                "commit", "-q", "--no-verify", "-m", message)
            return git(hub, "rev-parse", "HEAD").decode().strip()

        git(hub, "init", "-q")
        sans_leve = commit("sans levé")
        for f in LEVE_FICHIERS:
            ecrire(hub / LEVE_HUB / f, f"{f}\r\n\xff".encode("latin-1"))
        ecrire(hub / LEVE_HUB / "survey.c", b"reste au hub\n")
        ecrire(hub / "c_port/src/nouveau.c", b"nouveau\n")
        ecrire(hub / "c_port/engine/src/a.c", b"corrige au hub\n")
        avec = commit("levé partagé")
        ecrire(hub / "c_port/engine/src/a.c", b"pas encore commit\n")

        def etat():
            return {p.relative_to(ici): p.read_bytes() for p in ici.rglob("*") if p.is_file()}

        # verifier : conforme, puis chaque défaut.
        assert verifier(ici) == []
        f = ici / "c_port/engine/src/a.c"
        f.write_bytes(b"change ici\n")
        assert verifier(ici) == ["c_port/engine/src/a.c : changé ici ; le corriger au hub, puis le recopier"]
        avant = etat()
        refuse("rien n'est copié", copier, ici, hub, avec)
        assert etat() == avant
        f.unlink()
        assert verifier(ici) == ["c_port/engine/src/a.c : absent"]
        f.symlink_to(hub / "c_port/engine/src/a.c")
        assert verifier(ici) == ["c_port/engine/src/a.c : pas un fichier ordinaire"]
        f.unlink()
        f.write_bytes(base["c_port/engine/src/a.c"])
        ecrire(ici / LEVE / "en_trop.c", b"x\n")
        assert verifier(ici) == [f"{LEVE}/en_trop.c : absent d'EXPORT"]
        (ici / LEVE / "en_trop.c").unlink()

        # copier : refus sans rien changer.
        avant = etat()
        refuse("leve_controle.c", copier, ici, hub, sans_leve)
        refuse("commit complet", copier, ici, hub, "HEAD")
        refuse("git cat-file", copier, ici, hub, "2" * 40)
        assert etat() == avant

        # copier : fichiers du commit, octet pour octet ; le reste est gardé.
        n = copier(ici, hub, avec)
        assert n == len(base) + 1 + len(LEVE_FICHIERS)
        assert verifier(ici) == []
        assert f.read_bytes() == b"corrige au hub\n"
        assert (ici / LEVE / "ppp_post.c").read_bytes() == b"ppp_post.c\r\n\xff"
        assert {p.name for p in (ici / LEVE).iterdir()} == set(LEVE_FICHIERS)
        assert (ici / "c_port/src/nouveau.c").is_file() and not (ici / "c_port/src/retire.c").exists()
        assert not any((ici / x).exists() for x in HUB_SEUL)
        assert (ici / CONTRAT / "01.md").read_bytes() == b"contrat adapte\n"
        export = (ici / "EXPORT").read_text(encoding="utf-8").splitlines()
        assert export[:3] == ["# titre", f"commit {avec}",
                              f"# Contrat Station-hub ({CONTRAT}) : resté à l'export de {'1' * 40}"]
        assert autre in export
        # Une seconde copie du même commit ne change rien.
        avant = etat()
        copier(ici, hub, avec)
        assert etat() == avant
    print("socle : essais réussis")
    return 0


def main(args):
    if args == ["--essai"]:
        return essai()
    a = argparse.ArgumentParser(prog="socle_hub.py", description="Copies du hub : socle GNSS et levé.")
    c = a.add_subparsers(dest="action", required=True)
    c.add_parser("verifier", help="compare aux empreintes d'EXPORT")
    p = c.add_parser("copier", help="recopie depuis un commit du hub")
    p.add_argument("--hub", required=True, type=Path)
    p.add_argument("--commit", required=True)
    o = a.parse_args(args)
    try:
        if o.action == "copier":
            print(f"socle : {copier(RACINE, o.hub, o.commit)} fichiers recopiés, EXPORT réécrit")
            return 0
        defauts = verifier(RACINE)
    except (Defaut, OSError) as e:
        print(f"socle : {e}", file=sys.stderr)
        return 1
    for d in defauts:
        print(f"socle : {d}", file=sys.stderr)
    if not defauts:
        print("socle : copies identiques à EXPORT")
    return 1 if defauts else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
