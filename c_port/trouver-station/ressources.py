# SPDX-License-Identifier: AGPL-3.0-or-later
"""La page et les licences en tableaux C : python3 -I ressources.py <version> sortie.h"""
import sys
from pathlib import Path

ICI = Path(__file__).resolve().parent
PARTIES = (
    ("Trouver ma Station (AGPL-3.0-or-later)", ICI / "../../LICENSE"),
    ("Zig 0.14.1, compiler-rt", ICI / "licences/zig.txt"),
    ("musl 1.2.5 (Linux)", ICI / "../station-paquet/licences/musl.txt"),
    ("mingw-w64 13.0 (Windows)", ICI / "licences/mingw-w64.txt"),
)


def tableau(nom, octets):
    return f"static const unsigned char {nom}[] = {{{','.join(map(str, octets))}}};\nenum {{ {nom}_N = {len(octets)} }};\n"


tete = (f"Trouver ma Station / Find my Station — version {sys.argv[1]}\n"
        "Logiciel libre, code source / free software, source code: https://github.com/rtk-community/rtkc-station "
        "(c_port/trouver-station)\n")
licences = tete + "".join(f"\n{'=' * 78}\n{t}\n{'=' * 78}\n\n{f.read_text('utf-8')}" for t, f in PARTIES)
Path(sys.argv[2]).write_text(tableau("TS_PAGE", (ICI / "src/page.html").read_bytes()) +
                             tableau("TS_LICENCES", licences.encode()), "ascii")
