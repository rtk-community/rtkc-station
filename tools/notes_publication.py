# SPDX-License-Identifier: AGPL-3.0-or-later
"""Résoudre les liens Markdown des notes dans l’arbre de la version."""
from pathlib import Path
import re
import sys
from urllib.parse import quote, unquote, urlsplit

def convertir(racine, depot, etiquette):
    if not re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+(?:-rc\.[0-9]+)?", etiquette):
        raise ValueError("étiquette de version attendue")
    racine = racine.resolve()
    notes = racine / "docs/notes-de-version" / (etiquette[1:] + ".md")

    def remplacer(m):
        lien = m.group(1)
        u = urlsplit(lien)
        if u.scheme or lien.startswith("#"):
            return m[0]
        if u.netloc or u.path.startswith("/") or not u.path:
            raise ValueError(f"lien relatif attendu dans {notes.name} : {lien}")
        cible = (notes.parent / unquote(u.path)).resolve()
        if not cible.is_relative_to(racine) or not cible.exists():
            raise ValueError(f"lien introuvable dans {notes.name} : {lien}")
        chemin = quote(cible.relative_to(racine).as_posix())
        vue = "tree" if cible.is_dir() else "blob"
        return f"]({depot}/{vue}/{etiquette}/{chemin}" + lien[len(u.path):]

    return re.sub(r"\]\(([^)\s]+)", remplacer, notes.read_text(encoding="utf-8"))

if __name__ == "__main__":
    try:
        sys.stdout.write(convertir(Path(__file__).resolve().parents[1], sys.argv[1], sys.argv[2]))
    except (OSError, ValueError) as e:
        sys.exit(f"Notes de version refusées : {e}")
