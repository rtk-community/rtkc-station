"""Lecture des écarts du programme d'essai (option -v) : premier jeton différent de chaque cas,
décodé (jetons `x…` en texte). Usage : test_station_rinex -v corpus 2> e.txt ; python3 -I ecarts.py e.txt"""
import sys


def texte(t):
    if t.startswith("x"):
        try:
            return repr(bytes.fromhex(t[1:]).decode("utf-8", "replace")[:400])
        except ValueError:
            return t
    return t


lignes = open(sys.argv[1], encoding="utf-8", errors="replace").read().split("\n")
for i, l in enumerate(lignes):
    if not l.startswith("ÉCART"):
        continue
    a = lignes[i + 1].split("\t", 1)[1].split(" ")
    b = lignes[i + 2].split("\t", 1)[1].split(" ")
    print(l, len(a), len(b))
    for k, (x, y) in enumerate(zip(a, b)):
        if x != y:
            print(" ", k, "attendu", texte(x))
            print(" ", k, "obtenu ", texte(y))
            break
