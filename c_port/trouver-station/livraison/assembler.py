# SPDX-License-Identifier: AGPL-3.0-or-later
"""Fichiers à donner aux gens, depuis les six programmes : python3 -I assembler.py <programmes> <sortie>

Mêmes programmes, mêmes octets : dates, droits et ordre sont fixes. Le paquet macOS sort « non-signe » :
livraison/macos.sh le signe sur un Mac (signature locale, sans compte Apple)."""
import gzip, hashlib, io, struct, sys, tarfile, zipfile
from pathlib import Path

ICI = Path(__file__).resolve().parent
ENTREE, SORTIE = Path(sys.argv[1]), Path(sys.argv[2])
NOM = "trouver-ma-station"


def universel(x86, arm):
    """Un seul fichier Mach-O pour les Mac Intel et Apple (format « fat », tranches alignées sur 16 Kio)."""
    blocs, table, place = b"", b"", 1 << 14
    for cpu, sous, octets in ((0x01000007, 3, x86), (0x0100000C, 0, arm)):
        table += struct.pack(">5I", cpu, sous, place, len(octets), 14)
        blocs += octets + b"\0" * (-len(octets) % (1 << 14))
        place += len(octets) + -len(octets) % (1 << 14)
    tete = struct.pack(">2I", 0xCAFEBABE, 2) + table
    return tete + b"\0" * ((1 << 14) - len(tete)) + blocs


def archive_linux(prog):
    brut = io.BytesIO()
    with tarfile.open(fileobj=brut, mode="w", format=tarfile.USTAR_FORMAT) as t:
        for nom, octets, droits in ((NOM, prog, 0o755), ("LISEZMOI.txt", (ICI / "LISEZMOI.txt").read_bytes(), 0o644)):
            i = tarfile.TarInfo(f"{NOM}/{nom}")
            i.size, i.mode = len(octets), droits
            t.addfile(i, io.BytesIO(octets))
    return gzip.compress(brut.getvalue(), 9, mtime=0)


def archive_macos(prog):
    brut = io.BytesIO()
    with zipfile.ZipFile(brut, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for nom, octets, droits in (("Info.plist", (ICI / "Info.plist").read_bytes(), 0o644), (f"MacOS/{NOM}", prog, 0o755)):
            i = zipfile.ZipInfo(f"Trouver ma Station.app/Contents/{nom}", (2026, 1, 1, 0, 0, 0))
            i.create_system, i.external_attr, i.compress_type = 3, (0o100000 | droits) << 16, zipfile.ZIP_DEFLATED
            z.writestr(i, octets)
    return brut.getvalue()


def lu(nom): return (ENTREE / nom).read_bytes()


SORTIE.mkdir(parents=True, exist_ok=True)
faits = {
    f"{NOM}-windows-x64.exe": lu("windows-x86_64.exe"),
    f"{NOM}-windows-arm64.exe": lu("windows-aarch64.exe"),
    f"{NOM}-linux-x64.tar.gz": archive_linux(lu("linux-x86_64")),
    f"{NOM}-linux-arm64.tar.gz": archive_linux(lu("linux-aarch64")),
    f"{NOM}-macos-non-signe.zip": archive_macos(universel(lu("macos-x86_64"), lu("macos-aarch64"))),
}
for nom, octets in faits.items(): (SORTIE / nom).write_bytes(octets)
sommes = "".join(f"{hashlib.sha256(o).hexdigest()}  {n}\n" for n, o in sorted(faits.items()))
(SORTIE / "SHA256SUMS").write_text(sommes)
print(sommes, end="")
