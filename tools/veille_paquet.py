#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Comparer les bibliothèques liées à la Station aux index signés d’Alpine."""
from pathlib import Path
import re
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import licences_paquet as licences  # noqa: E402

CONSTRUCTION = Path(__file__).resolve().parents[1] / "c_port/station-paquet/construire.sh"
ARCHS = ("x86_64", "aarch64", "armv7")
ESSAIS = 3


def sources():
    """Lire les valeurs par défaut de la construction sans exécuter son script."""
    script = CONSTRUCTION.read_text(encoding="utf-8")
    image = re.search(r'^IMAGE="\$\{ALPINE_IMAGE:-(alpine:[0-9.]+@sha256:[0-9a-f]{64})\}"$', script, re.M)
    depot = re.search(r'^MIROIR="\$\{ALPINE_MIROIR:-(https://dl-cdn\.alpinelinux\.org/alpine/v[0-9.]+/main)\}"$', script, re.M)
    if not (image and depot):
        raise ValueError("image ou dépôt Alpine à vérifier dans construire.sh")
    return image[1], depot[1]


def index_apk(arch, noms):
    image, depot = sources()
    # Lire l'index depuis une racine vide. Les paquets de l'image du lecteur
    # pourraient sinon donner une seconde version, voire une autre architecture.
    # Avec apk 2.14, list ne sait pas créer sa base. L'initialiser hors ligne,
    # sans ajouter le moindre paquet. Le dépôt et les noms restent des arguments.
    lire = ('apk --arch "$1" --root /racine --initdb --no-network --no-scripts add >/dev/null\n'
            'shift\nexec apk "$@"')
    commande = ["docker", "run", "--rm", "--read-only", "--tmpfs", "/racine:rw,nosuid,nodev",
                "--tmpfs", "/tmp:rw,nosuid,nodev", image, "sh", "-ec", lire, "veille", arch,
                "--arch", arch, "--root", "/racine",
                "--keys-dir", "/usr/share/apk/keys/" + arch, "-X", depot,
                "--no-cache", "list", "--available", *noms]
    return subprocess.run(commande, text=True, capture_output=True, check=True, timeout=50).stdout


def comparer(index, arch, lignes):
    # Le même vérificateur de versions sert déjà à relire la racine de construction.
    paquets = []
    for ligne in index.splitlines():
        champs = ligne.split()
        if len(champs) >= 2 and champs[1] == arch:
            paquets.append(champs[0])
    return licences.versions("\n".join(paquets), lignes)


def lire(arch, noms):
    """L'index d'une architecture. `apk` rend 0 même quand le dépôt ne répond pas : une liste sans un
    seul paquet n'est pas un écart de version, c'est un index indisponible, redemandé ESSAIS fois."""
    for essai in range(1, ESSAIS + 1):
        try:
            index = index_apk(arch, noms)
            if any(ligne.split()[1:2] == [arch] for ligne in index.splitlines()):
                return index
            raise ValueError("aucun paquet reçu")
        except (ValueError, OSError, subprocess.SubprocessError):
            if essai == ESSAIS:
                raise
            time.sleep(10)


def main():
    try:
        lignes = licences.table()
        noms = sorted({p for _, _, p, _, _, _ in lignes if p != licences.SANS_PAQUET})
        if not noms:
            raise ValueError("aucun paquet à contrôler")
    except (OSError, ValueError) as e:
        print(e, file=sys.stderr)
        return 2
    code = 0
    for arch in ARCHS:
        try:
            ecarts = comparer(lire(arch, noms), arch, lignes)
        except (ValueError, OSError, subprocess.SubprocessError) as e:
            print(f"{arch} : index indisponible ({e})", file=sys.stderr)
            code = 2
            continue
        if ecarts:
            for ecart in ecarts:
                print(f"{arch} : {ecart}", file=sys.stderr)
            code = max(code, 1)
        else:
            print(f"{arch} : {len(noms)} paquets conformes")
    return code


if __name__ == "__main__":
    sys.exit(main())
