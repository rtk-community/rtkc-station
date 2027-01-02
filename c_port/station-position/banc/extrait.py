#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""L'extrait à 30 s d'une journée (rtkc-station --extraire-journee) : époques gardées, pertes de verrouillage
reportées, marque « base voisine », fichiers abîmés ; puis le même calcul de position sur une journée simulée à 30 s
et sur l'extrait de la même journée enrichie d'époques intermédiaires.

Usage : python3 -I station-position/banc/extrait.py <rtkc-station> <leve-seul> <crx-essai>"""
import gzip
import json
import os
import random
import subprocess
import sys
import tempfile

echecs = []


def verifie(ok, quoi):
    if not ok:
        echecs.append(quoi)
        print(f"ÉCHEC : {quoi}", file=sys.stderr)


def etiq(v, e):
    return f"{v:<60}{e}\n"


def obs(sat, valeurs):
    return sat + "".join(f"{v:14.3f}{l}{s}" if v is not None else " " * 16 for v, l, s in valeurs).rstrip() + "\n"


def epoque(t, n, drapeau=0):
    return f"> 2026 12 06 {t // 3600:02d} {t // 60 % 60:02d}{t % 60:11.7f}  {drapeau}{n:3d}\n"


def extraire(station, de, vers):
    return subprocess.run([station, "--extraire-journee", de, vers], env={}, capture_output=True, timeout=600).returncode


def contenu(station, d):
    t = etiq(f"{3.04:9.2f}{'':11}{'OBSERVATION DATA':<20}M", "RINEX VERSION / TYPE") + etiq("G    2 C1C L1C", "SYS / # / OBS TYPES")
    t += etiq(f"{1:10.3f}", "INTERVAL") + etiq("", "END OF HEADER")
    for s in range(0, 91):
        # Saut de cycle signalé à 00:00:07 sur la phase de G01, à 00:00:45 sur G02 : ni l'une ni l'autre gardée.
        l1 = "1" if s == 7 else " "
        l2 = "1" if s == 45 else " "
        t += epoque(s, 2) + obs("G01", [(2.1e7 + s, " ", "7"), (1.1e8 + s, l1, "7")])
        t += obs("G02", [(2.2e7 + s, " ", "7"), (1.2e8 + s, l2, "7")])
    source = os.path.join(d, "jour.rnx.gz")
    with gzip.open(source, "wt") as f:
        f.write(t)
    vers = os.path.join(d, "extrait.rnx.gz")
    verifie(extraire(station, source, vers) == 0, "extraction")
    lignes = gzip.open(vers, "rt").read().split("\n")
    dates = [l for l in lignes if l.startswith(">")]
    verifie([l[19:29].strip() for l in dates] == ["0.0000000", "30.0000000", "0.0000000", "30.0000000"], f"époques : {dates}")
    verifie(any(l.startswith(f"{30:10.3f}") and l.endswith("INTERVAL") for l in lignes), "pas annoncé")
    g = {nom: [l for l in lignes if l.startswith(nom) and len(l) > 20] for nom in ("G01", "G02")}
    lli = {nom: [l[33] for l in g[nom]] for nom in g}
    verifie(lli == {"G01": [" ", "1", " ", " "], "G02": [" ", " ", "1", " "]}, f"pertes reportées : {lli}")
    # Marque « base voisine ».
    try:
        os.setxattr(source, "user.rtkc.voisine", b"1")
    except OSError:
        print("attributs étendus absents : marque non essayée ici", file=sys.stderr)
    else:
        verifie(extraire(station, source, vers) == 0 and os.getxattr(vers, "user.rtkc.voisine") == b"1", "marque gardée")
    # Fichiers abîmés : rien n'est écrit.
    for nom, corps in (("sans_fin", t.split("END OF HEADER")[0]), ("tronque", t[:len(t) - 20].rsplit("\n", 1)[0] + "\n>"),
                       ("vide", "")):
        source = os.path.join(d, nom + ".rnx")
        open(source, "w").write(corps)
        vers = os.path.join(d, nom + ".extrait.gz")
        verifie(extraire(station, source, vers) == 1 and not os.path.exists(vers) and not os.path.exists(vers + ".tmp"),
                f"fichier {nom} refusé")


def calculer(station, d):
    r = subprocess.run([station, "--calculer-position", d], env={}, capture_output=True, text=True, timeout=1800)
    verifie(r.returncode == 0, f"calcul : {r.returncode} {r.stderr}")
    return json.load(open(os.path.join(d, "resultat.json"))) if r.returncode == 0 else None


def meme_resultat(station, leve, d):
    """Une journée simulée à 30 s ; entre ses époques, d'autres mesures (faussées) toutes les secondes. L'extrait doit
    redonner la journée à 30 s, ligne pour ligne, et la même position au bit près."""
    j = os.path.join(d, "trente")
    os.mkdir(j)
    subprocess.run([leve, "journee", j, "30"], check=True, capture_output=True, timeout=1800)
    q = json.load(open(os.path.join(j, "demande.json")))
    mesures = os.path.join(j, q["fichiers"]["mesures"])
    tete, corps = open(mesures).read().split("END OF HEADER\n")
    blocs = ["> " + x for x in corps.split("> ")[1:]]
    fin = os.path.join(d, "fin.rnx")
    with open(fin, "w") as f:
        f.write(tete + "END OF HEADER\n")
        for bloc in blocs:
            lignes = bloc.split("\n")
            mo, h, mi = lignes[0][7:12], int(lignes[0][13:15]), int(lignes[0][16:18])
            sec = int(float(lignes[0][18:29]))
            # Les époques intermédiaires qui précèdent celle-ci.
            avant = h * 3600 + mi * 60 + sec
            for t in range(max(avant - 29, 0), avant):
                f.write(f"{lignes[0][:13]}{t // 3600:02d} {t // 60 % 60:02d}{t % 60:11.7f}{lignes[0][29:]}\n")
                f.write("".join(x[:3] + f"{float(x[3:17] or 0) + 1234.5:14.3f}" + x[17:] + "\n" for x in lignes[1:] if x))
            f.write(bloc if bloc.endswith("\n") else bloc + "\n")
    extrait = os.path.join(j, "extrait.rnx.gz")
    premier = calculer(station, j)
    verifie(extraire(station, fin, extrait) == 0, "extraction de la journée à 1 s")
    print(f"journée à 1 s : {os.path.getsize(fin) / 1e6:.0f} Mo ; extrait à 30 s compressé : {os.path.getsize(extrait) / 1e6:.1f} Mo")
    rendu = gzip.open(extrait, "rt").read().split("END OF HEADER\n")[1]
    verifie([x.rstrip() for x in rendu.split("\n") if x] == [x.rstrip() for x in corps.split("\n") if x],
            "l'extrait redonne la journée à 30 s, ligne pour ligne")
    q["fichiers"]["mesures"] = "extrait.rnx.gz"
    json.dump(q, open(os.path.join(j, "demande.json"), "w"))
    second = calculer(station, j)
    if premier and second:
        for r in (premier, second):
            r.pop("elapsed_s", None)
        verifie(premier == second, "même résultat au bit près sur l'extrait")


def crx(outil, mode, de, vers):
    with open(de, "rb") as e, open(vers, "wb") as s:
        subprocess.run([outil, mode], stdin=e, stdout=s, check=True, timeout=1800)


TYPES = {"G": 12, "E": 12, "R": 8, "C": 8}
ENTETE = (etiq(f"{3.04:9.2f}{'':11}{'OBSERVATION DATA':<20}M", "RINEX VERSION / TYPE")
          + "".join(etiq(f"{s}  {n:3d} " + " ".join(f"C{k}C" for k in range(min(n, 13))), "SYS / # / OBS TYPES") for s, n in TYPES.items())
          + etiq(f"{1:10.3f}", "INTERVAL") + etiq("", "END OF HEADER"))


def varie(chemin, n, hasard):
    """Des satellites qui vont et viennent, des trous, des indicateurs, des événements, l'horloge parfois."""
    sats = [f"{s}{k:02d}" for s in TYPES for k in range(1, 13)]
    with open(chemin, "w") as f:
        f.write(ENTETE)
        for t in range(n):
            if hasard.random() < 0.01:
                f.write(f"> {'':29}4  1\n" + etiq("essai", "COMMENT"))
            vus = [x for x in sats if hasard.random() < 0.7]
            horloge = f"{'':6}{hasard.uniform(-1e-3, 1e-3):15.12f}" if hasard.random() < 0.3 else ""
            f.write(epoque(t, len(vus))[:-1] + horloge + "\n")
            for x in vus:
                f.write(obs(x, [(None, " ", " ") if hasard.random() < 0.1 else
                                (hasard.uniform(-1e8, 3e8), hasard.choice("    1"), hasard.choice(" 5679"))
                                for _ in range(TYPES[x[0]])]))


def grosse(chemin):
    """Une journée entière à 1 s, 40 satellites : plus de 500 Mo en clair."""
    sats = [f"{s}{k:02d}" for s in TYPES for k in range(1, 11)]
    with open(chemin, "w") as f:
        f.write(ENTETE)
        fixes = {x: [2.1e7 + 977 * i + 13 * k for k in range(TYPES[x[0]])] for i, x in enumerate(sats)}
        lignes = ["".join(x + "".join(f"{v + d:14.3f} 7" for v in fixes[x]) + "\n" for x in sats) for d in range(61)]
        for t in range(86400):
            f.write(epoque(t, len(sats)))
            f.write(lignes[t % 61])


def hatanaka(station, outil, d):
    hasard = random.Random(1)
    clair, comprime = os.path.join(d, "varie.rnx"), os.path.join(d, "varie.crx")
    varie(clair, 1500, hasard)
    crx(outil, "compresser", clair, comprime)
    crx(outil, "decompresser", comprime, os.path.join(d, "bloc.rnx"))
    a, b = os.path.join(d, "a.gz"), os.path.join(d, "b.gz")
    verifie(extraire(station, os.path.join(d, "bloc.rnx"), a) == 0 and extraire(station, comprime, b) == 0, "extraction variée")
    verifie(gzip.open(a, "rb").read() == gzip.open(b, "rb").read(), "Hatanaka ligne à ligne : même extrait que le moteur d'un bloc")
    # Plus de 500 Mo en clair : mémoire bornée et mesurée.
    clair, comprime = os.path.join(d, "grosse.rnx"), os.path.join(d, "grosse.crx.gz")
    grosse(clair)
    taille = os.path.getsize(clair)
    with open(clair, "rb") as e, open(comprime, "wb") as s:
        p = subprocess.Popen([outil, "compresser"], stdin=e, stdout=subprocess.PIPE)
        q = subprocess.Popen(["gzip", "-1"], stdin=p.stdout, stdout=s)
        verifie(p.wait(1800) == 0 and q.wait(1800) == 0, "compression de la grosse journée")
    os.unlink(clair)
    sortie = os.path.join(d, "grosse.extrait.gz")
    r = subprocess.run([sys.executable, "-I", "-c",
                        "import resource,subprocess,sys;c=subprocess.run(sys.argv[1:],env={}).returncode;"
                        "print(c,resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)",
                        station, "--extraire-journee", comprime, sortie], capture_output=True, text=True, timeout=1800)
    code, memoire = (int(x) for x in r.stdout.split())
    print(f"Hatanaka : {taille / 1e6:.0f} Mo en clair ; mémoire au plus {memoire / 1024:.0f} Mo")
    verifie(taille > 500e6 and code == 0, f"grosse journée lue : {code}")
    verifie(memoire < 64 * 1024, f"mémoire bornée : {memoire} Kio")
    verifie(sum(1 for l in gzip.open(sortie, "rt") if l.startswith(">")) == 2880, "2880 époques à 30 s")
    # Au-delà du plafond : écarté, avec son code, rien n'est écrit.
    r = subprocess.run([station, "--extraire-journee", comprime, sortie + ".non", "50"], env={}, capture_output=True, timeout=1800)
    verifie(r.returncode == 3 and not os.path.exists(sortie + ".non"), f"trop grosse : {r.returncode}")
    # Fichiers abîmés.
    for nom, corps in (("coupe", open(os.path.join(d, "varie.crx"), "rb").read()[:5000] + b"x&y\n"),
                       ("charabia", ENTETE.encode())):
        x = os.path.join(d, nom + ".crx")
        open(x, "wb").write(corps if nom == "coupe" else open(os.path.join(d, "varie.crx"), "rb").read().split(b"END OF HEADER\n")[0]
                            + b"END OF HEADER\nn'importe quoi\n")
        verifie(extraire(station, x, x + ".gz") == 1 and not os.path.exists(x + ".gz"), f"Hatanaka {nom} refusé")


def main():
    station, leve = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    outil = os.path.abspath(sys.argv[3])
    with tempfile.TemporaryDirectory() as d:
        contenu(station, d)
        hatanaka(station, outil, d)
        meme_resultat(station, leve, d)
    if echecs:
        sys.exit(f"extrait à 30 s : {len(echecs)} échec(s)")
    print("extrait à 30 s : 0 échec")


if __name__ == "__main__":
    main()
