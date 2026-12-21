# SPDX-License-Identifier: AGPL-3.0-or-later
"""Contre-épreuves des bancs figés de la Station (sortie du Rust, étape 4 ; tools/banc_gel.py).

Sur le banc de l'API (le plus court), sans Rust :
  1. référence intacte : 0 écart, code 0 ;
  2. un point changé dans la référence, LISEZ-MOI.md laissé : référence refusée (« abîmée ») ;
  3. même changement, LISEZ-MOI.md réécrit : écart signalé sur ce point ;
  4. un point retiré de la référence, LISEZ-MOI.md réécrit : défaut (point absent de la référence) ;
  5. Station C changée (message d'une réponse 404) : écart ;
  6. même Station C changée, qui garde l'ancien nom dans la description SNMP (sysDescr) : l'écart
     voulu « description SNMP », jugé au rejeu contre le relevé du Rust, est refusé (écart) ;
  7. référence dont le relevé du Rust dit déjà le nouveau nom (edition_name de /api/status),
     LISEZ-MOI.md réécrit : l'écart voulu « nom servi » est refusé (écart).
  8. masquage des ports tirés par le banc (sans Station) : un port qui tombe sur la partie décimale
     d'une mesure du fichier RINEX servi par le banc de l'API n'est pas masqué (avant : écart de
     hasard au rejeu) ; un port dans une adresse ou en fin de phrase l'est toujours.

Usage : python3 -I station/essai_gel_bancs.py <références figées> <rtkc-station C> <C changée>"""
import gzip
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile

ICI = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REF, CBIN, MUTANT = (os.path.abspath(x) for x in sys.argv[1:4])
FICHIER = 'reseau-api.json.gz'


def banc(dossier, binaire):
    env = dict(os.environ, BANC_GEL='gel', BANC_GEL_REF=os.path.join(dossier, FICHIER),
               ST_RUST_RACINE=os.path.dirname(ICI))
    p = subprocess.run(['python3', '-I', os.path.join(ICI, 'station-reseau/banc/api.py'), binaire, binaire],
                       env=env, cwd=ICI, capture_output=True, text=True, timeout=900)
    return p.returncode, p.stdout + p.stderr


def copie():
    d = tempfile.mkdtemp(prefix='gel-bancs-', dir=os.environ.get('TMPDIR', '/tmp'))
    for f in (FICHIER, 'LISEZ-MOI.md'):
        shutil.copy(os.path.join(REF, f), d)
    return d


def changer(d, f, relire):
    chemin = os.path.join(d, FICHIER)
    with open(chemin, 'rb') as fh:
        v = json.loads(gzip.decompress(fh.read()))
    cle = f(v['points'])
    with open(chemin, 'wb') as fh:
        fh.write(gzip.compress(json.dumps(v, ensure_ascii=False, sort_keys=True, separators=(',', ':')).encode(),
                               mtime=0))
    if relire:
        lis = os.path.join(d, 'LISEZ-MOI.md')
        with open(chemin, 'rb') as fh:
            h = hashlib.sha256(fh.read()).hexdigest()
        t = open(lis, encoding='utf-8').read().split('\n')
        t = [f'{h}  {FICHIER}' if x.endswith(f'  {FICHIER}') and len(x.split()[0]) == 64 else x for x in t]
        open(lis, 'w', encoding='utf-8').write('\n'.join(t))
    return cle


def statut_change(p):
    cle = next(k for k in sorted(p) if k.endswith(': statut #0') and p[k]['a'] == 200 and p[k]['b'] == 200)
    p[cle] = {'a': 299, 'b': 299}
    return cle


def rust_nouveau_nom(p):
    """Le relevé du Rust (place Rust) de « status : corps » dit le nouveau nom : l'outil nom_servi,
    appliqué au rejeu à ce relevé, doit refuser l'écart (le Rust doit dire l'ancien nom)."""
    cle = 'status : corps #0'
    t = json.dumps(p[cle]['a'], ensure_ascii=False)
    assert 'Station de RTK Community' in t, t[:300]
    p[cle]['a'] = json.loads(t.replace('Station de RTK Community', 'RTKC Station'))
    return cle


def masquage_ports():
    """Cas 8 : rend la liste des contrôles en échec (vide si bon)."""
    import importlib.util
    import re
    os.environ['BANC_GEL'] = 'geler'
    sp = importlib.util.spec_from_file_location('banc_gel_essai', os.path.join(ICI, 'tools/banc_gel.py'))
    m = importlib.util.module_from_spec(sp)
    sp.loader.exec_module(m)
    del os.environ['BANC_GEL']
    rinex = os.path.join(os.path.dirname(ICI), 'crates/gnss-engine/tests/data/tlsg-galileo-extrait.rnx')
    with open(rinex, 'rb') as f:
        obs = f.read()
    # parties décimales de la plage des ports éphémères de Linux (32768-60999)
    dec = sorted({g.group(1).decode() for g in re.finditer(rb'[0-9]\.([0-9]{5})(?![0-9])', obs)
                  if 32768 <= int(g.group(1)) <= 60999})
    faux = []
    if not dec:
        faux.append('aucune partie décimale candidate dans le RINEX (essai sans objet)')
    for k, v in enumerate(dec):
        j = m.Juge('essai-masquage', '/dev/null')
        j.noter(f'PORT{k}', int(v))
        if j.masquer_texte(obs) != obs:
            faux.append(f'RINEX changé par le port {v}')
        for texte, attendu in ((f'127.0.0.1:{v}', f'127.0.0.1:${{PORT{k}}}'), (f'port {v}.', f'port ${{PORT{k}}}.'),
                               (f'"port":{v},', f'"port":${{PORT{k}}},'), (f'1.{v} {v}.5', f'1.{v} {v}.5')):
            if j.masquer_texte(texte) != attendu:
                faux.append(f'{texte!r} -> {j.masquer_texte(texte)!r}, attendu {attendu!r}')
    print(f'   masquage des ports : {len(dec)} parties décimales du RINEX essayées comme ports')
    return faux


def point_retire(p):
    cle = next(k for k in sorted(p) if k.endswith(': statut #0'))
    del p[cle]
    return cle


ECHECS = []


def cas(n, titre, code, sortie, attendu_code, motif):
    bon = (code == 0) == (attendu_code == 0) and motif in sortie
    print(f'{n}. {titre} : code {code}, « {motif} » {"trouvé" if motif in sortie else "ABSENT"} : '
          f'{"bon" if bon else "ÉCHEC"}')
    if not bon:
        ECHECS.append(n)
        print(sortie[-3000:])


def main():
    code, s = banc(REF, CBIN)
    cas(1, 'référence intacte', code, s, 0, ', 0 écarts')
    d = copie()
    try:
        cle = changer(d, statut_change, False)
        code, s = banc(d, CBIN)
        cas(2, f'point « {cle} » changé, LISEZ-MOI laissé', code, s, 1, 'référence figée abîmée')
    finally:
        shutil.rmtree(d)
    d = copie()
    try:
        cle = changer(d, statut_change, True)
        code, s = banc(d, CBIN)
        cas(3, f'point « {cle} » changé, LISEZ-MOI réécrit', code, s, 1, f'ÉCART {cle.rsplit(" #", 1)[0]}')
    finally:
        shutil.rmtree(d)
    d = copie()
    try:
        cle = changer(d, point_retire, True)
        code, s = banc(d, CBIN)
        cas(4, f'point « {cle} » retiré, LISEZ-MOI réécrit', code, s, 1, 'points absents de la référence')
    finally:
        shutil.rmtree(d)
    code, s = banc(REF, MUTANT)
    cas(5, 'Station C changée (message des 404)', code, s, 1, 'route inconnue (changée)')
    cas(6, 'Station C changée (ancien nom dans sysDescr)', code, s, 1,
        ': description (Rust, ancien nom ; C, nouveau ; même suite)')
    d = copie()
    try:
        cle = changer(d, rust_nouveau_nom, True)
        code, s = banc(d, CBIN)
        cas(7, f'relevé du Rust « {cle} » au nouveau nom, LISEZ-MOI réécrit', code, s, 1,
            'ÉCART status : nom servi (edition_name)')
    finally:
        shutil.rmtree(d)
    faux = masquage_ports()
    cas(8, 'port tiré égal à la partie décimale d\'une mesure du RINEX', 0 if not faux else 1, '\n'.join(faux) or 'aucun',
        0, 'aucun')
    print(f'contre-épreuves des bancs figés : 8 cas, {len(ECHECS)} échec(s)')
    sys.exit(1 if ECHECS else 0)


main()
