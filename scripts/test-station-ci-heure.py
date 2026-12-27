# SPDX-License-Identifier: AGPL-3.0-or-later
from pathlib import Path
import re
import sys
workflow = Path(sys.argv[1]) if len(sys.argv)>1 else Path(__file__).resolve().parents[1]/".github/workflows/station.yml"
text = workflow.read_text(encoding="utf-8")
if not re.search(r'^ +ST_BINAIRE="\$C/rtkc-station" python3 deploy/station/test-heure-unite\.py$',text,re.M):
    raise SystemExit("Programme C manquant pour le contrôle de l’heure")
print("Programme C fourni au contrôle de l’heure")
