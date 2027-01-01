# SPDX-License-Identifier: AGPL-3.0-or-later
"""Contrat 17. Uniquement sur la boucle locale, avec le programme et un hub simulé."""
import base64
import json
from pathlib import Path
import runpy
import sys
import time

src = Path(__file__).resolve().parents[2]
v = runpy.run_path(str(src / 'station-reseau/tools/essai_vigie_maj_hub.py'))
essai = v['PROJET']
publication = essai['publication']
programme = str(Path(sys.argv[1]).resolve())


def verifier(nom, champs, etat, raison):
    hub = v['FauxHub']('9.9.9')
    offre = v['plan']('0.0.1' if nom == 'ancienne' else '9.9.9')
    r = offre['release']
    m = r['manifest']
    m.pop('project', None)
    if champs is not None:
        m['project'] = publication(m, **champs)
        if nom == 'autre clé':
            m['project']['signature'] = 'ed25519:' + base64.b64encode(
                v['CLE'].sign(v['canonique'](m['project']['manifest']))).decode()
    r['signature'] = 'ed25519:' + base64.b64encode(v['CLE'].sign(v['canonique'](m))).decode()
    hub.routes['/api/v1/station/update'] = v['rep'](200, offre)
    st = v['Station'](programme, hub, {'maj_auto': 'toutes'})
    try:
        fin = time.monotonic() + 55
        while time.monotonic() < fin:
            rapports = hub.demandes('POST /api/v1/station/update/7/report')
            if rapports or hub.demandes('/api/v1/station/update/7/binary') or st.proc.poll() is not None:
                break
            time.sleep(.1)
        if hub.demandes('/api/v1/station/update/7/binary'):
            raise AssertionError(nom + ' : téléchargement inattendu')
        dernier = json.loads(rapports[-1]) if rapports else {}
        if dernier.get('state') != etat or raison not in dernier.get('reason', ''):
            raise AssertionError((nom, dernier))
        print(nom, etat, raison, flush=True)
    finally:
        st.arreter()
        hub.fermer()


def coupure():
    hub = v['FauxHub']('9.9.9')
    paquet = v['PAQUET']
    n = len(paquet) // 2
    recus = []

    def livrer(tete):
        recus.append([ligne for ligne in tete.lower().split(b'\r\n') if ligne.startswith(b'range:')])
        if len(recus) == 1:
            # La connexion se ferme avant Content-Length. Aucun octet de ce corps ne vaut une reprise.
            return v['rep'](200, paquet, brut=True)[:-n]
        if len(recus) == 2:
            return v['rep'](200, paquet[:n], brut=True)
        plage = f'Content-Range: bytes {n}-{len(paquet)-1}/{len(paquet)}\r\n'.encode()
        return v['rep'](206, paquet[n:], brut=True).replace(b'content-type:', plage + b'content-type:')

    hub.routes['/api/v1/station/update/7/binary'] = livrer
    st = v['Station'](programme, hub, {'maj_auto': 'toutes'})
    try:
        assert st.attendre_fin(80) == 75
        assert recus == [[], [], [f'range: bytes={n}-'.encode()]], recus
        assert any(p.is_file() and p.read_bytes() == paquet for p in (st.dir / 'bin').rglob('rtkc-station'))
        print('coupure, nouvelle tentative, reprise HTTP et contenu intégral vérifiés')
    finally:
        st.arreter()
        hub.fermer()


# Le programme livré refuse aussi une signature faite avec la clé que le banc passe
# à sa copie d'essai. Même binaire, même annonce et même environnement.
copie = programme
programme = str(Path(sys.argv[2]).resolve())
verifier('programme livré', {}, 'failed', 'signature officielle')
programme = copie
verifier('hub seul', None, 'failed', 'signature officielle')
verifier('autre clé', {}, 'failed', 'signature officielle')
verifier('version', {'version': '9.9.8'}, 'failed', 'signature officielle')
verifier('architecture', {'arch': 'inconnue'}, 'failed', 'signature officielle')
verifier('empreinte', {'sha256': '0' * 64}, 'failed', 'signature officielle')
verifier('taille', {'size': 1}, 'failed', 'signature officielle')
verifier('ancienne', {}, 'skipped', 'antérieure')
coupure()
v['scenario_toutes'](programme)
if v['ECHECS']:
    raise SystemExit(1)
