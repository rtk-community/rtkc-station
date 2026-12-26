# SPDX-License-Identifier: AGPL-3.0-or-later
"""Vérification locale du texte des notes. Aucune publication."""
from pathlib import Path
import tempfile
import runpy
import sys

here = Path(__file__).parent
workflow = Path(sys.argv[1]) if len(sys.argv) > 1 else here.parent / ".github/workflows/publication.yml"
source = workflow.read_text(encoding="utf-8")
assert source.count("python3 -I tools/notes_publication.py ") == 2, "Contrôle des liens absent"
convertir = runpy.run_path(str(here / "notes_publication.py"))["convertir"]
with tempfile.TemporaryDirectory() as d:
    root = Path(d)
    folder = root / "docs/notes-de-version"
    folder.mkdir(parents=True)
    (folder / "1.0.0-rc.1.md").touch()
    (root / "README.md").touch()
    (root / "docs/guide.md").touch()
    notes = folder / "1.0.0-rc.2.md"
    url = "https://example.invalid/depot"
    def rendu(texte):
        notes.write_text(texte, encoding="utf-8")
        return convertir(root, url, "v1.0.0-rc.2")
    for lien, chemin in [
        ("1.0.0-rc.1.md", "docs/notes-de-version/1.0.0-rc.1.md"),
        ("./1.0.0-rc.1.md#etat", "docs/notes-de-version/1.0.0-rc.1.md#etat"),
        ("../../README.md", "README.md"), ("../guide.md", "docs/guide.md")
    ]:
        assert rendu(f"[lire]({lien})") == f"[lire]({url}/blob/v1.0.0-rc.2/{chemin})"
    for lien in ["#etat", "https://example.invalid/info"]:
        assert rendu(f"[lire]({lien})") == f"[lire]({lien})"
    for lien in ["inconnu.md", "../../../absent.md"]:
        try:
            rendu(f"[lire]({lien})")
        except ValueError:
            continue
        raise AssertionError(lien)
print("8 contrôles des notes de version OK")
