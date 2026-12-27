#!/usr/bin/python3 -I
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Reproduit la protection locale de la version de référence dans le banc de maintenance."""
import os
from pathlib import Path
import shutil
import sys

chemin = Path(os.environ["STATION_CONFIG"]).resolve()
d = Path.cwd()
if (chemin != d / "station.toml" or d.parent.parent != Path("/tmp/essai-0")
        or not d.parent.name.startswith("sm-banc-") or len(sys.argv) < 2):
    sys.exit("dossier du banc de maintenance attendu")
with (d / "acces-local.json").open("x", encoding="utf-8") as f:
    f.write('{"required":true}\n')
args = sys.argv[1:]
# Au rejeu du gel, le programme C occupe également la première place, sans préfixe.
if args[0] == "--config":
    args.insert(0, os.environ["SM_PROGRAMME"])
if not os.path.isabs(args[0]):
    # Les scénarios système réduisent PATH au faux gestionnaire de paquets.
    args[0] = shutil.which(args[0], path=os.environ.get("SM_CHEMIN", os.defpath)) or args[0]
os.execvp(args[0], args)
