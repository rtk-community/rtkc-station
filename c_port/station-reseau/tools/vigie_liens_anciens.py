#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Contrôle : aucune page Vigie de la Station ne mène plus à l'ancienne page (`/`, `/#…`).

Lit tous les fichiers servis sous /vigie/ (station-reseau/vigie/*.html, *.js, *.css) et vérifie :
1. aucun lien, aucune redirection ni ouverture de page vers l'ancienne page (`href="/…"`,
   `location.assign("/…")`, `location.replace`, `location.href =`, `window.open`, adresse de repli
   `|| "/"`) ;
2. aucune adresse de l'ancienne page écrite dans une chaîne, quel que soit son usage (`"/#reglages"`,
   `'/ui/…'`, `"/index.html"`) : une adresse de repli du genre `faite(p) ? p : "/#…"` est un lien
   mort servi ;
3. plus de table de correspondance `ANCIENNES` dans coquille.js (toutes les pages sont faites) ;
4. chaque onglet et chaque sous-onglet des gabarits (gabarits.js) mène à une page faite ou à une
   page en attente.
Avant de lire les fichiers, l'outil s'essaie lui-même (contre-épreuve) : des lignes piégées doivent
être relevées, des lignes propres ne doivent pas l'être ; sinon il échoue.

Usage : python3 -I tools/vigie_liens_anciens.py   (code de sortie 1 au premier défaut, tous listés)
"""
import json
import re
import sys
from pathlib import Path

VIGIE = Path(__file__).resolve().parent.parent / 'vigie'

GROUPES = (('etat', 'état'), ('reglages', 'réglages'), ('enregistrements', 'enregistrements'), ('flux', 'flux'),
           ('diagnostics', 'diagnostics'), ('systeme', 'système'))
# Toutes les pages des six groupes sont faites : plus aucune page en attente. Une page ajoutée plus
# tard sans sa page Vigie s'inscrit ici (son onglet est alors relevé tant qu'elle manque).
EN_ATTENTE: set[str] = set()

# Adresse de l'ancienne page : la racine, ses ancres et ses requêtes, ses fichiers.
ANCIENNE = r'/(?:[#?][^"\'\\]*)?|/ui/[^"\'\\]*|/index\.html[^"\'\\]*'
NAVIGATION = re.compile(
    r'(?:href\s*=\s*\\?["\']|(?:assign|replace|open)\(\s*["\']|location(?:\.href)?\s*=\s*["\']|\|\|\s*["\'])(' + ANCIENNE +
    r')(?=\\?["\'])')
# Toute chaîne qui est une adresse de l'ancienne page (hors racine seule « / », trop commune dans le
# code : split("/"), join("/") ; la racine est relevée par NAVIGATION quand elle sert de lien).
CHAINE = re.compile(r'(?<![\w\\])(["\'`])(/[#?][^"\'`\\\s]*|/ui/[^"\'`\\\s]*|/index\.html[^"\'`\\\s]*)\1')
DEFAUTS = []


def releve(ligne):
    """Adresses de l'ancienne page trouvées dans une ligne (navigation, puis chaînes)."""
    return [u for u in NAVIGATION.findall(ligne)] + [m.group(2) for m in CHAINE.finditer(ligne)]


def auto_essai():
    """Contre-épreuve de l'outil : lignes piégées relevées, lignes propres laissées."""
    pieges = [
        'href: Vigie.faite("reglages.html") ? "reglages.html" : "/#reglages" }',
        'va(Vigie.faite("reglages-avance.html") ? "reglages-avance.html" : "/#reglages/config", "sliders")',
        '"accueil.html": "/#etat", "etat-ciel.html": "/#etat",',
        "var x = '/#flux/detail';",
        '<a href="/#agents/bilan">',
        'location.assign("/")',
        'fetch("/ui/common.js")',
        'var u = `/#systeme/maj`;',
    ]
    propres = [
        'var parts = chemin.split("/");',
        'location.assign("accueil.html");',
        'fetch("/api/status", { cache: "no-store" })',
        '<a href="/vigie/accueil.html">',
        'var ancre = "#reglages";',
        "return a + '/' + b;",
        'el.querySelector("#" + CSS.escape(id))',
    ]
    rate = [l for l in pieges if not releve(l)] + [l for l in propres if releve(l)]
    for l in rate:
        defaut(f'contre-épreuve de l\'outil : ligne mal jugée : {l}')
    return not rate


def defaut(quoi):
    print('ÉCHEC ' + quoi)
    DEFAUTS.append(quoi)


def groupe(page):
    for prefixe, nom in GROUPES:
        if page.startswith(prefixe):
            return nom
    return '?'


def main():
    if not auto_essai():
        sys.exit(1)
    servis = sorted(f for f in VIGIE.iterdir() if f.suffix in ('.html', '.js', '.css'))
    faites = {f.name for f in servis if f.suffix == '.html'}
    for f in servis:
        t = f.read_text(encoding='utf-8')
        if f.name == 'coquille.js' and re.search(r'\bANCIENNES\b', t):
            defaut('coquille.js : table ANCIENNES encore servie (correspondance vers l\'ancienne page)')
        for n, ligne in enumerate(t.splitlines(), 1):
            for u in releve(ligne):
                defaut(f'{f.name}:{n} : mène à l\'ancienne page ({u})')
    for page in sorted(EN_ATTENTE):
        if page in faites:
            defaut(f'{page} existe : la retirer de la liste d\'attente (groupe {groupe(page)})')
        else:
            print(f'en attente du groupe {groupe(page)} : {page}')
    g = (VIGIE / 'gabarits.js').read_text(encoding='utf-8')
    gab = json.loads(g[g.index('var VIGIE_GABARITS = ') + len('var VIGIE_GABARITS = '):g.rindex(';')])
    for lg in ('fr', 'en'):
        liens = [o[0] for o in gab[lg]['onglets']] + [l[0] for s in gab[lg]['sous'].values() for l in s['liens']]
        liens += ['reglages-r4.html', 'enregistrements-r4.html']  # quatrième récepteur
        for h in sorted(set(liens)):
            if h not in faites and h not in EN_ATTENTE:
                defaut(f'gabarits ({lg}) : {h} n\'est ni une page faite ni une page en attente')
    print(f'{len(servis)} fichiers servis, {len(faites)} pages faites, '
          f'{sum(1 for p in EN_ATTENTE if p not in faites)} pages en attente, {len(DEFAUTS)} défaut(s)')
    sys.exit(1 if DEFAUTS else 0)


if __name__ == '__main__':
    main()
