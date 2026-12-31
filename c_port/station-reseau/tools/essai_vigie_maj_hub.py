#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Accord de la Station aux mises à jour proposées par le hub (page Vigie Système › Mises à jour),
de bout en bout, sur 127.0.0.1 seulement : la vraie Station C, un faux hub local (même forme que le
banc station-majour/banc/majour.py) et un faux paquet signé par une clé Ed25519 tirée pour l'essai
(jamais écrite dans le dépôt). Rien n'est téléchargé d'Internet ; aucune vraie machine n'est touchée :
la « mise à jour » s'installe dans le dossier jetable de l'essai (STATION_BASE_DIR), par le mécanisme
existant du contrat 17 (vérification de la signature, de l'empreinte et de la taille, installation
A/B à côté de la version en service, arrêt avec le code 75 pour que le service relance la nouvelle,
retour arrière si elle ne se confirme pas).

1. « jamais » : l'offre du hub attend l'accord (état « waiting »), rien n'est téléchargé ni
   rapporté au hub ; refus de POST /api/vigie/maj sans connexion (401), depuis une autre origine
   (403), pour une autre offre (409), mal formé (422).
2. Dans Chromium (scripts/test-station-vigie-systeme-maj-hub.cjs) : offre et notes du hub, réglages,
   « Programmer », « Retirer l'accord », « Installer » ; chaque action relue par l'API.
3. Après « Installer » : la Station télécharge le paquet, le vérifie, l'installe en A/B et s'arrête
   avec le code 75 ; le faux hub a reçu le téléchargement et les rapports ; l'accord est noté au
   journal des états et au journal des réglages.
4. Canal Stable : une version d'essai (9.9.9-rc.1) attend ; canal Essai : elle s'installe.
5. Défauts (aucun vigie.json) : écart voulu au Rust (nouveauté du C désactivée par défaut, REGLES.md
   § 7), l'offre du hub attend l'accord, rien n'est téléchargé ; puis, quand l'administrateur choisit
   « toutes les versions » (maj_auto = « toutes »), la même offre s'installe d'elle-même (contrat 17)
   : l'installation automatique reste possible, elle est seulement un choix.

Usage : essai_vigie_maj_hub.py --station BIN
"""
import argparse
import base64
import hashlib
import runpy
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

ICI = Path(__file__).resolve().parent.parent          # c_port/station-reseau
RACINE = ICI.parent.parent
MOT_DE_PASSE = 'essai-maj-hub-5678'
ECHECS = []
CLE = Ed25519PrivateKey.generate()
PUB = 'ed25519:' + base64.b64encode(CLE.public_key().public_bytes(serialization.Encoding.Raw,
                                                                    serialization.PublicFormat.Raw)).decode()
PAQUET = b'\x7fELF' + bytes(range(256)) * 40          # faux programme : jamais exécuté


def ok(cond, quoi):
    print(('ok    ' if cond else 'ÉCHEC ') + quoi, flush=True)
    if not cond:
        ECHECS.append(quoi)


def port_libre():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


def canonique(v):
    return json.dumps(v, sort_keys=True, separators=(',', ':'), ensure_ascii=False).encode()


def arch():
    m = os.uname().machine
    return {'arm': 'armv7'}.get(m, m) + '-gnu'


PROJET = runpy.run_path(str(Path(__file__).resolve().parents[2] / 'station-majour/banc/publication.py'))


def plan(version, ident=7):
    m = {'edition': 'station', 'arch': arch(), 'version': version, 'size': len(PAQUET),
         'sha256': hashlib.sha256(PAQUET).hexdigest(), 'published_at_utc': '2026-12-01T12:00:00Z',
         'hub_instance_id': 'hub-essai'}
    m['project'] = PROJET['publication'](m)
    sig = 'ed25519:' + base64.b64encode(CLE.sign(canonique(m))).decode()
    t = lambda d: time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime(time.time() + d))
    rel = dict(m, url=f'/api/v1/station/update/{ident}/binary', manifest=m, signature=sig,
               notes='Reprise plus rapide après une coupure. Paquet de l\'essai local.')
    del rel['published_at_utc'], rel['hub_instance_id'], rel['project']
    return {'update_id': ident, 'release': rel, 'not_before_utc': t(-3600), 'not_after_utc': t(7200),
            'confirm_within_s': 300}


def rep(code, corps, brut=False):
    b = corps if brut else json.dumps(corps, ensure_ascii=False).encode()
    ct = b'application/octet-stream' if brut else b'application/json'
    return (b'HTTP/1.1 %d X\r\ncontent-type: %s\r\ncontent-length: %d\r\nconnection: close\r\n\r\n'
            % (code, ct, len(b))) + b


class FauxHub:
    """Hub d'essai sur 127.0.0.1 : méta, statut, plan de mise à jour, paquet, rapports (notés)."""

    def __init__(self, version):
        self.routes = {
            '/api/v1/meta': rep(200, {'api_version': '1.0', 'hub_instance_id': 'hub-essai', 'station_features': [],
                                      'name': 'Hub de l\'essai'}),
            '/api/v1/station/status': rep(200, {'mountpoint': 'ESSAI0', 'state': 'ok', 'features': []}),
            '/api/v1/station/generations': rep(200, {'source_generation': 1}),
            '/api/v1/station/position-check': rep(200, {'verdict': 'ok'}),
            '/api/v1/station/stream-advice': rep(200, {'advice': []}),
            '/api/v1/station/metadata': rep(200, {'antenna': None}),
            '/api/v1/station/fleet-context': rep(200, {}),
            '/api/v1/station/update': rep(200, plan(version)),
            '/api/v1/station/update/7/binary': rep(200, PAQUET, brut=True),
            'POST /api/v1/station/update/7/report': rep(202, {'accepted': True}),
        }
        self.recu = []
        self.l = socket.socket()
        self.l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.l.bind(('127.0.0.1', 0))
        self.l.listen(16)
        self.port = self.l.getsockname()[1]
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            try:
                c, _ = self.l.accept()
            except OSError:
                return
            threading.Thread(target=self.client, args=(c,), daemon=True).start()

    def client(self, c):
        try:
            c.settimeout(30)
            data = b''
            while b'\r\n\r\n' not in data:
                x = c.recv(65536)
                if not x:
                    return
                data += x
            tete, _, corps = data.partition(b'\r\n\r\n')
            n = 0
            for li in tete.split(b'\r\n')[1:]:
                k, _, v = li.partition(b':')
                if k.strip().lower() == b'content-length':
                    n = int(v)
            while len(corps) < n:
                x = c.recv(65536)
                if not x:
                    break
                corps += x
            methode, cible = tete.split(b'\r\n')[0].decode().split(' ')[:2]
            chemin = cible.split('?')[0]
            cle = chemin if methode == 'GET' else f'{methode} {chemin}'
            self.recu.append((cle, corps))
            reponse = self.routes.get(cle, rep(404, {'code': 'not_found', 'error': 'inconnu du faux hub'}))
            c.sendall(reponse(tete) if callable(reponse) else reponse)
        except OSError:
            pass
        finally:
            c.close()

    def fermer(self):
        self.l.close()

    def demandes(self, cle):
        return [b for k, b in self.recu if k == cle]


BASE = '''[station]
name = "Essai mises à jour"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"
enabled = false

[[pipeline.input]]
kind = "file"
path = "/dev/null"

[[hub]]
url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
telemetry = false
events = false
reports = false
update = true
update_min_uptime_s = 0
update_signing_key = "{cle}"
'''


class Station:
    def __init__(self, binaire, hub, vigie):
        self.dir = Path(tempfile.mkdtemp(prefix='essai-vigie-maj-'))
        (self.dir / 'secrets').mkdir(mode=0o700)
        (self.dir / 'secrets' / 'hub').write_text('st1.essai.local\n')
        os.chmod(self.dir / 'secrets' / 'hub', 0o600)
        self.port = port_libre()
        self.url = f'http://127.0.0.1:{self.port}'
        (self.dir / 'station.toml').write_text(BASE.format(port=self.port, h=hub.port, cle=PUB))
        if vigie is not None:
            (self.dir / 'vigie.json').write_text(json.dumps(vigie))
        env = dict(os.environ, ESSAI_PUBLICATION=PROJET["PUBLIQUE"], STATION_BASE_DIR=str(self.dir), RUST_LOG='warn')
        for cle, nom in [('STATION_DEV_DIR', 'dev'), ('STATION_SYS_DIR', 'sys'), ('STATION_SERIAL_BY_ID', 'dev/serial/by-id'),
                         ('STATION_SERIAL_BY_PATH', 'dev/serial/by-path')]:
            (self.dir / nom).mkdir(parents=True, exist_ok=True)
            env[cle] = str(self.dir / nom)
        # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
        env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
        self.log = open(self.dir / 'station.log', 'wb')
        self.proc = subprocess.Popen([binaire, '--config', str(self.dir / 'station.toml')], cwd=self.dir, env=env,
                                     stdout=self.log, stderr=subprocess.STDOUT)
        for _ in range(150):
            try:
                if requete(self.url + '/api/status')[0] == 200:
                    break
            except OSError:
                pass
            time.sleep(0.2)
        else:
            raise SystemExit('la Station ne répond pas : ' + (self.dir / 'station.log').read_text()[-2000:])

    def attendre_fin(self, s):
        try:
            return self.proc.wait(s)
        except subprocess.TimeoutExpired:
            return None

    def arreter(self):
        if self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(15)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.log.close()
        shutil.rmtree(self.dir, ignore_errors=True)


def requete(url, methode='GET', corps=None, entetes=None):
    assert url.startswith('http://127.0.0.1:')
    h = {'content-type': 'application/json'} if corps is not None else {}
    h.update(entetes or {})
    r = urllib.request.Request(url, method=methode, data=corps, headers=h)
    try:
        with urllib.request.urlopen(r, timeout=20) as x:
            return x.status, dict(x.headers), x.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def jrequete(url, methode='GET', corps=None, entetes=None):
    s, h, b = requete(url, methode, None if corps is None else json.dumps(corps).encode(), entetes)
    try:
        return s, h, json.loads(b)
    except ValueError:
        return s, h, None


def attendre_etat(st, cond, delai=70):
    fin = time.time() + delai
    m = None
    while time.time() < fin:
        m = jrequete(st.url + '/api/vigie/maj')[2]
        if m and cond(m):
            return m
        time.sleep(1)
    return m


def connexion(st):
    # Le jeton du hub existe déjà : le premier mot de passe demande un secret de la Station.
    s, h, _ = jrequete(st.url + '/api/login/setup', 'POST', {'password': MOT_DE_PASSE})
    ok(s == 403, 'mot de passe d\'essai refusé sans secret retapé')
    s, h, _ = jrequete(st.url + '/api/login/setup', 'POST', {'password': MOT_DE_PASSE, 'proof': 'st1.essai.local'})
    ok(s == 200, 'mot de passe d\'essai choisi')
    s, h, _ = jrequete(st.url + '/api/login', 'POST', {'password': MOT_DE_PASSE})
    biscuit = (h.get('Set-Cookie') or h.get('set-cookie') or '').split(';')[0]
    ok(s == 200 and biscuit, 'connexion : biscuit de session reçu')
    return {'cookie': biscuit}


def scenario_accord(binaire):
    hub = FauxHub('9.9.9')
    st = Station(binaire, hub, {'maj_auto': 'jamais'})
    try:
        m = attendre_etat(st, lambda m: (m.get('offer') or {}).get('update_id') == 7 and (m.get('state') or {}).get('state') == 'waiting')
        ok(m and m['offer']['version'] == '9.9.9' and 'Reprise plus rapide' in (m['offer']['notes'] or ''),
           'offre du hub lue par /api/vigie/maj (version 9.9.9, notes)')
        ok(m and 'attend votre accord' in (m['state'].get('reason') or ''), '« jamais » : l\'offre attend l\'accord (état waiting)')
        time.sleep(32)  # un passage de plus : toujours rien
        ok(not hub.demandes('/api/v1/station/update/7/binary') and not hub.demandes('POST /api/v1/station/update/7/report'),
           '« jamais » : rien téléchargé, rien rapporté au hub')
        biscuit = connexion(st)
        s, _, _ = jrequete(st.url + '/api/login/local', 'POST', {'required': True}, biscuit)
        ok(s == 200, 'mot de passe local requis')
        s, _, j = jrequete(st.url + '/api/vigie/maj', 'POST', {'action': 'installer', 'update_id': 7})
        ok(s == 401 and j and j.get('code') == 'login_required', 'POST /api/vigie/maj sans session : refusé (401)')
        s, _, j = jrequete(st.url + '/api/vigie/maj', 'POST', {'action': 'installer', 'update_id': 7},
                           dict(biscuit, origin='http://127.0.0.2:9'))
        ok(s == 403 and j and j.get('code') == 'origin_refused', 'POST /api/vigie/maj depuis une autre origine : refusé (403)')
        s, _, j = jrequete(st.url + '/api/vigie/maj', 'POST', {'action': 'installer', 'update_id': 8}, biscuit)
        ok(s == 409 and j and j.get('code') == 'offer_changed', 'POST /api/vigie/maj pour une autre offre : refusé (409)')
        for corps in ({'action': 'tout'}, {'action': 'installer'}, {'action': 'installer', 'update_id': -1}, []):
            s, _, j = jrequete(st.url + '/api/vigie/maj', 'POST', corps, biscuit)
            ok(s == 422 and j and j.get('code') == 'update_refused', f'POST /api/vigie/maj {json.dumps(corps)} : refusé (422)')
        ok(not hub.demandes('/api/v1/station/update/7/binary'), 'refus : toujours rien téléchargé')
        r = subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-systeme-maj-hub.cjs'), '--station', st.url,
                            '--mot-de-passe', MOT_DE_PASSE], cwd=RACINE)
        ok(r.returncode == 0, 'page Mises à jour avec un hub, dans Chromium (offre, réglages, Programmer, Installer)')
        code = st.attendre_fin(75)
        ok(code == 75, f'« Installer » : la Station installe puis s\'arrête pour la relance (code {code})')
        ok(len(hub.demandes('/api/v1/station/update/7/binary')) >= 1, 'faux hub : paquet téléchargé')
        rapports = [json.loads(b).get('state') for b in hub.demandes('POST /api/v1/station/update/7/report')]
        ok('downloading' in rapports and 'applied' in rapports, f'faux hub : rapports {rapports}')
        bin_ = st.dir / 'bin'
        noms = sorted(p.name for p in bin_.rglob('*')) if bin_.exists() else []
        ok(any('9.9.9' in x for x in noms), 'installation A/B : la 9.9.9 est à côté de la version en service (bin/)')
        etats = (st.dir / 'journal-etats.jsonl').read_text() if (st.dir / 'journal-etats.jsonl').exists() else ''
        regl = (st.dir / 'reglages.jsonl').read_text() if (st.dir / 'reglages.jsonl').exists() else ''
        ok('installation de la 9.9.9 (offre 7) demandée' in etats, 'accord noté au journal des états')
        ok('installation de la 9.9.9 (offre 7) demandée' in regl and 'programmée à' in regl,
           'accord et programmation notés au journal des réglages')
    finally:
        st.arreter()
        hub.fermer()


def scenario_canal(binaire):
    hub = FauxHub('9.9.9-rc.1')
    st = Station(binaire, hub, {'maj_canal': 'stable', 'maj_auto': 'toutes'})
    try:
        m = attendre_etat(st, lambda m: (m.get('state') or {}).get('state') == 'waiting')
        ok(m and "version d'essai" in (m['state'].get('reason') or ''), 'canal Stable : la 9.9.9-rc.1 attend (version d\'essai)')
        ok(not hub.demandes('/api/v1/station/update/7/binary'), 'canal Stable : rien téléchargé')
        biscuit = connexion(st)
        s, _, j = jrequete(st.url + '/api/vigie/settings', 'POST', {'maj_canal': 'essai'}, biscuit)
        ok(s == 200 and j and j.get('maj_canal') == 'essai', 'canal Essai choisi')
        code = st.attendre_fin(75)
        ok(code == 75 and hub.demandes('/api/v1/station/update/7/binary'), f'canal Essai : la version d\'essai s\'installe (code {code})')
    finally:
        st.arreter()
        hub.fermer()


def scenario_defauts(binaire):
    hub = FauxHub('9.9.9')
    st = Station(binaire, hub, None)
    try:
        m = attendre_etat(st, lambda m: (m.get('offer') or {}).get('update_id') == 7 and (m.get('state') or {}).get('state') == 'waiting')
        ok(m and m['prefs'].get('maj_auto') == 'jamais', 'défauts (aucun vigie.json) : installation automatique = jamais')
        ok(m and 'attend votre accord' in (m['state'].get('reason') or ''),
           'défauts : l\'offre attend l\'accord de l\'administrateur (état waiting)')
        time.sleep(32)  # un passage de plus : toujours rien
        ok(not hub.demandes('/api/v1/station/update/7/binary') and not hub.demandes('POST /api/v1/station/update/7/report'),
           'défauts : rien téléchargé, rien rapporté au hub')
    finally:
        st.arreter()
        hub.fermer()


def scenario_toutes(binaire):
    """L'installation automatique reste possible : choisie, elle s'installe d'elle-même (contrat 17)."""
    hub = FauxHub('9.9.9')
    st = Station(binaire, hub, {'maj_auto': 'toutes'})
    try:
        code = st.attendre_fin(75)
        ok(code == 75 and hub.demandes('/api/v1/station/update/7/binary'),
           f'« toutes » choisi : l\'offre s\'installe d\'elle-même, sans accord (code {code})')
    finally:
        st.arreter()
        hub.fermer()


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    o = a.parse_args()
    b = os.path.abspath(o.station)
    scenario_accord(b)
    scenario_canal(b)
    scenario_defauts(b)
    scenario_toutes(b)
    if ECHECS:
        print(f'{len(ECHECS)} échec(s)')
        sys.exit(1)
    print('essai des mises à jour avec un hub : tout est bon')


if __name__ == '__main__':
    main()
