#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Fonctions de l'ancienne page (Rust) liées au hub, remises dans la Vigie de la Station C, et petits
défauts des réglages ; de bout en bout, sur 127.0.0.1 seulement : la vraie Station C (relancée comme
le fait systemd après chaque réglage enregistré), deux faux récepteurs (station-paquet/banc/
faux_recepteur.c) et un faux hub local (même forme que tools/essai_vigie_maj_hub.py). Rien ne sort de
la machine ; aucune commande n'est envoyée à un récepteur.

Dans Chromium (scripts/test-station-vigie-hub.cjs), chaque geste relu par l'API de la Station et par
ce que le faux hub a reçu :
1. État › Position : la correction suggérée par le hub (POST /api/correction/apply), bouton
   « Appliquer la correction », même confirmation que l'ancienne page ; le récepteur sans hub mène à
   Réglages › Appairage (plus de renvoi vers « Réglages › Station › Hub », où il n'y avait rien).
2. État › Liaisons : conseils du hub sur le flux (POST /api/advice/apply), bouton par conseil, lié
   par identifiant (chaîne + code), jamais par position ; volet « Échanges avec le hub »
   (GET /api/hub/exchanges), lignes dépliables, export JSON.
3. Réglages › Avancé : panneau « SSR régional » (GET /api/settings/ssr-check, POST
   /api/settings/ssr-state) ; interrupteur « Secours et complément des constellations » coupé : il
   bascule et ouvre le choix des récepteurs.
4. Réglages d'un récepteur : rechoisir la valeur réelle n'est pas un changement ; « Enregistrer » du
   formulaire « chaînes » sans changement n'envoie rien et ne redémarre pas la station.
Avant ces pages, par l'API seule : la demande de nouvelle moyenne au hub (GET et POST
/api/vigie/hub/moyenne), relue au plus toutes les 20 s et dont le refus d'envoi reste connu.

Après chaque écriture, ce script vérifie station.toml, les journaux de la Station et le faux hub.
Usage : essai_vigie_hub.py --station BIN --faux-recepteur BIN [--valgrind]
"""
import argparse
import json
import os
import re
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

ICI = Path(__file__).resolve().parent.parent          # c_port/station-reseau
RACINE = ICI.parent.parent
MOT_DE_PASSE = 'essai-vigie-hub-2468'
ECHECS = []
DELTA = [0.012, -0.004, 0.021]


def ok(cond, quoi):
    print(('ok    ' if cond else 'ÉCHEC ') + quoi, flush=True)
    if not cond:
        ECHECS.append(quoi)


def port_libre():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


def maintenant():
    return time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())


def rep(code, corps):
    b = json.dumps(corps, ensure_ascii=False).encode()
    return (b'HTTP/1.1 %d X\r\ncontent-type: application/json\r\ncontent-length: %d\r\nconnection: close\r\n\r\n'
            % (code, len(b))) + b


CONSEILS = {'mountpoint': 'ESSAI0', 'findings': [
    {'code': 'msm_doublon', 'severity': 'warning', 'effect': 'Deux familles MSM pour la même constellation : les rovers reçoivent deux fois GPS.',
     'rtkbase_action': 'Ne garder que les MSM7.', 'station_patch': {'op': 'drop_types', 'types': [1077, 1087]}},
    {'code': 'glo', 'severity': 'info', 'effect': 'Biais GLONASS non annoncés (message 1230 absent).',
     'station_patch': {'op': 'glonass_biases', 'value': 'aligned'}},
    {'code': 'sans_reglage', 'severity': 'info', 'effect': 'Cadence des éphémérides lente (conseil sans réglage proposé).'}]}


class FauxHub:
    """Hub d'essai sur 127.0.0.1 : méta, statut, contrôle de position, conseils, déclarations (notées)."""

    def __init__(self):
        self.recu = []
        self.moyenne = {'GET': None, 'POST': None}  # réponses à survey-request ; None : route inconnue du hub
        self.l = socket.socket()
        self.l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.l.bind(('127.0.0.1', 0))
        self.l.listen(16)
        self.port = self.l.getsockname()[1]
        threading.Thread(target=self.boucle, daemon=True).start()

    def route(self, cle):
        if cle == '/api/v1/meta':
            return rep(200, {'api_version': '1.0', 'hub_instance_id': 'hub-essai', 'station_features': ['ssr_mode'], 'name': 'Hub de l\'essai'})
        if cle == '/api/v1/station/status':
            return rep(200, {'mountpoint': 'ESSAI0', 'state': 'ok', 'features': []})
        if cle == '/api/v1/station/generations':
            return rep(200, {'source_generation': 4, 'ginan': {'running': True, 'base_enabled': True}})
        if cle == '/api/v1/station/position-check':
            return rep(200, {'hub_instance_id': 'hub-essai', 'mountpoint': 'ESSAI0', 'verdict': 'drift', 'suggested_delta_enu_m': DELTA,
                             'suggested_delta_basis': 'network', 'time_scale': 'UTC', 'observed_at_utc': maintenant(), 'stale_after_s': 600,
                             'reference': {'reference_generation': 3, 'source_generation': 4}})
        if cle == '/api/v1/station/stream-advice':
            return rep(200, CONSEILS)
        if cle == 'POST /api/v1/station/reference-change':
            return rep(202, {'accepted': True, 'applied': False, 'kind': 'reference_change', 'mountpoint': 'ESSAI0',
                             'declaration_id': 17, 'reference_generation': 3})
        methode = 'POST' if cle.startswith('POST ') else 'GET'
        if cle.endswith('/api/v1/station/survey-request') and self.moyenne[methode]:
            return rep(*self.moyenne[methode])
        if cle in ('/api/v1/station/metadata', '/api/v1/station/fleet-context'):
            return rep(200, {})
        return rep(404, {'code': 'not_found', 'error': 'inconnu du faux hub'})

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
            c.sendall(self.route(cle))
        except OSError:
            pass
        finally:
            c.close()

    def fermer(self):
        self.l.close()

    def demandes(self, cle):
        return [b for k, b in self.recu if k == cle]


CONFIG = '''[station]
name = "Essai hub Vigie"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "mosaic-x5"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{r1}"
[pipeline.station]
station_id = 0
llh = [45.123456700, 5.765432100, 312.4000]
antenna = "TRM59800.00     NONE"
receiver = "Septentrio mosaic-X5"
[[pipeline.output]]
kind = "ntrip"
enabled = false
name = "Hub de RTK Community"
host = "127.0.0.1"
port = {h}
mountpoint = "ESSAI0"
version = 1
password_file = "secrets/ntrip"

[[pipeline]]
id = "um982"
[[pipeline.input]]
kind = "serial"
device = "/dev/ttyESSAI-ABSENT"
baud = 115200
[pipeline.station]
station_id = 1
llh = [45.123456700, 5.765432100, 312.4000]
antenna = "ADVNULLANTENNA"
receiver = "UM982"

[[hub]]
url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
pipeline = "mosaic-x5"
telemetry = false
events = false
reports = false
metadata = false
'''


class Station:
    """La Station C dans un dossier jetable, relancée après chaque arrêt (comme systemd, Restart=always)."""

    def __init__(self, binaire, faux, hub, valgrind):
        self.dir = Path(tempfile.mkdtemp(prefix='essai-vigie-hub-'))
        (self.dir / 'secrets').mkdir(mode=0o700)
        for nom, v in (('hub', 'st1.essai.local'), ('ntrip', 'essai-ntrip')):
            (self.dir / 'secrets' / nom).write_text(v + '\n')
            os.chmod(self.dir / 'secrets' / nom, 0o600)
        self.port = port_libre()
        self.url = f'http://127.0.0.1:{self.port}'
        r1 = port_libre()
        self.faux = [subprocess.Popen([faux, 'rtcm', '12481', str(r1)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)]
        (self.dir / 'station.toml').write_text(CONFIG.format(port=self.port, h=hub.port, r1=r1))
        os.chmod(self.dir / 'station.toml', 0o600)
        # Le mode SSR a déjà servi : chaque changement d'état du panneau est noté au journal (ssr-state).
        (self.dir / 'ssr-etat.json').write_text('{"in_service":true,"at_utc":"2026-12-01T00:00:00Z"}')
        self.env = dict(os.environ, STATION_BASE_DIR=str(self.dir), RUST_LOG='warn')
        for cle, nom in [('STATION_DEV_DIR', 'dev'), ('STATION_SYS_DIR', 'sys'), ('STATION_SERIAL_BY_ID', 'dev/serial/by-id'),
                         ('STATION_SERIAL_BY_PATH', 'dev/serial/by-path')]:
            (self.dir / nom).mkdir(parents=True, exist_ok=True)
            self.env[cle] = str(self.dir / nom)
        # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
        self.env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
        self.cmd = (['valgrind', '--error-exitcode=99', '--leak-check=full', '--errors-for-leak-kinds=definite',
                     f'--suppressions={ICI}/banc/valgrind.supp', '-q'] if valgrind else []) + [binaire, '--config', str(self.dir / 'station.toml')]
        self.codes = []
        self.fin = False
        self.log = open(self.dir / 'station.log', 'ab')
        self.proc = None
        self.t = threading.Thread(target=self.surveiller, daemon=True)
        self.t.start()
        self.attendre()

    def surveiller(self):
        while not self.fin:
            self.proc = subprocess.Popen(self.cmd, cwd=self.dir, env=self.env, stdout=self.log, stderr=subprocess.STDOUT)
            c = self.proc.wait()
            if self.fin:
                self.codes.append(c)
                return
            self.codes.append(c)
            time.sleep(1)

    def attendre(self, delai=60):
        fin = time.time() + delai
        while time.time() < fin:
            try:
                if requete(self.url + '/api/status')[0] == 200:
                    return True
            except OSError:
                pass
            time.sleep(0.2)
        raise SystemExit('la Station ne répond pas : ' + (self.dir / 'station.log').read_text()[-2000:])

    def toml(self):
        return (self.dir / 'station.toml').read_text()

    def arreter(self):
        self.fin = True
        if self.proc and self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(30)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.t.join(35)
        for p in self.faux:
            if p.poll() is None:
                p.terminate()
                p.wait(10)
        self.log.close()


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


def jlire(st, chemin):
    s, _, b = requete(st.url + chemin)
    return json.loads(b) if s == 200 else None


def attendre(cond, delai=40):
    fin = time.time() + delai
    while time.time() < fin:
        try:
            if cond():
                return True
        except (OSError, ValueError, KeyError, TypeError):
            pass
        time.sleep(0.5)
    return False


def moyenne(st, hub):
    """Demande de nouvelle moyenne (contrat 23) : cadence des lectures, refus d'envoi gardé, envoi réussi."""
    chemin, route = '/api/vigie/hub/moyenne', '/api/v1/station/survey-request'

    def lien():
        return next(x for x in json.loads(requete(st.url + chemin, entetes=biscuit)[2])['links'] if x['pipeline'] == 'mosaic-x5')

    def envoyer():
        s, _, b = requete(st.url + chemin, 'POST', json.dumps({'pipeline': 'mosaic-x5', 'reason': 'other'}).encode(), biscuit)
        return s == 202 or print('envoi refusé par la Station :', s, b[:200])

    # Modifier demande une connexion : la demande se fait avec la session de la personne.
    s, h, _ = requete(st.url + '/api/login', 'POST', json.dumps({'password': MOT_DE_PASSE}).encode())
    biscuit = {'cookie': (h.get('Set-Cookie') or h.get('set-cookie') or '').split(';')[0]}
    ok(s == 200 and biscuit['cookie'], 'moyenne : connexion')

    lien()
    ok(attendre(lambda: hub.demandes(route) and not lien()['busy']), 'moyenne : première lecture du hub')
    ok(lien()['http'] == 404, 'moyenne : hub sans cette fonction, réponse 404 connue')
    for _ in range(12):
        lien()
        time.sleep(0.5)
    n = len(hub.demandes(route))
    ok(n == 1, f'moyenne : hub sans cette fonction, une seule lecture en 20 s ({n})')
    enveloppe = {'api_version': '1.0', 'mountpoint': 'ESSAI0', 'hub_instance_id': 'hub-essai', 'time_scale': 'UTC'}
    hub.moyenne['GET'] = (200, {**enveloppe, 'request': None})
    ok(attendre(lambda: lien()['known'] and lien()['http'] is None), 'moyenne : le hub connaît maintenant la demande')
    hub.moyenne['POST'] = (403, {'code': 'scope_missing', 'error': 'portée absente', 'retryable': False})
    ok(attendre(envoyer) and attendre(lambda: lien()['http'] == 403), 'moyenne : envoi refusé par le hub (403)')
    n = len(hub.demandes(route))
    ok(attendre(lambda: lien() and len(hub.demandes(route)) >= n + 1 and not lien()['busy'], 60), 'moyenne : hub relu après le refus')
    x = lien()
    ok(x['http'] == 403 and x['error_code'] == 'scope_missing', f'moyenne : le refus reste connu après cette lecture ({x["http"]})')
    demande = {'id': 1, 'state': 'pending', 'reason': 'other', 'comment': None, 'requested_at_utc': maintenant(),
               'decided_at_utc': None, 'refusal_reason': None, 'survey_id': None}
    hub.moyenne['GET'] = (200, {**enveloppe, 'request': demande})
    hub.moyenne['POST'] = (201, {**enveloppe, 'request': demande, 'replaced': None})
    ok(attendre(envoyer) and attendre(lambda: lien()['request'] and not lien()['busy']), 'moyenne : envoi accepté, demande en attente')
    x = lien()
    ok(x['http'] is None and x['error'] is None and x['request']['state'] == 'pending', 'moyenne : le refus est oublié après un envoi réussi')


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur', required=True)
    a.add_argument('--valgrind', action='store_true')
    a.add_argument('--garder', action='store_true', help='garder le dossier de la Station (captures)')
    a.add_argument('--captures', default='', help='dossier des captures d\'écran (facultatif)')
    a.add_argument('--prefixe', default='apres', help='début du nom des captures')
    o = a.parse_args()
    hub = FauxHub()
    st = Station(os.path.abspath(o.station), os.path.abspath(o.faux_recepteur), hub, o.valgrind)
    try:
        # Ses secrets existent déjà : le premier mot de passe demande d'en retaper un.
        s, _, _ = requete(st.url + '/api/login/setup', 'POST', json.dumps({'password': MOT_DE_PASSE}).encode())
        ok(s == 403, 'mot de passe d\'essai refusé sans secret retapé')
        s, _, _ = requete(st.url + '/api/login/setup', 'POST', json.dumps({'password': MOT_DE_PASSE, 'proof': 'essai-ntrip'}).encode())
        ok(s == 200, 'mot de passe d\'essai choisi')
        # La Station a lu le hub : contrôle de position et conseils dans /api/status.
        ok(attendre(lambda: any(((h.get('resources') or {}).get('stream_advice') or {}).get('body', {}).get('findings')
                                and ((h.get('resources') or {}).get('position_check') or {}).get('body', {}).get('suggested_delta_enu_m')
                                for h in jlire(st, '/api/status')['hubs'])),
           'Station reliée au faux hub : contrôle de position et conseils lus (/api/status)')
        moyenne(st, hub)
        toml0 = st.toml()
        n_toml0 = len(st.codes)
        cmd = ['node', str(RACINE / 'scripts' / 'test-station-vigie-hub.cjs'), '--station', st.url, '--mot-de-passe', MOT_DE_PASSE]
        if o.captures:
            cmd += ['--captures', os.path.abspath(o.captures), '--prefixe', o.prefixe]
        # Étape 1 : Position (correction) ; la Station redémarre ensuite (code 76) et revient.
        r = subprocess.run(cmd + ['--etape', 'position'], cwd=RACINE)
        ok(r.returncode == 0, 'État › Position dans Chromium (correction suggérée par le hub)')
        decl = hub.demandes('POST /api/v1/station/reference-change')
        ok(len(decl) == 1, f'faux hub : une seule déclaration de changement de référence ({len(decl)})')
        d0 = json.loads(decl[0]) if decl else {}
        ok(d0.get('reason') == 'network_suggestion' and d0.get('expected_reference_generation') == 3 and d0.get('mountpoint') == 'ESSAI0'
           and all(x in d0.get('comment', '') for x in ('+0.012', '-0.004', '+0.021')), f'faux hub : déclaration avec l\'écart suggéré ({d0.get("comment")})')
        ok(attendre(lambda: st.toml() != toml0 and len(st.codes) > n_toml0 and requete(st.url + '/api/status')[0] == 200), 'station.toml réécrit, Station relancée')
        ok('312.4210' in st.toml() or '312.421' in st.toml(), 'station.toml : hauteur corrigée de +0,021 m')
        ok((st.dir / 'corrections.jsonl').exists(), 'journal corrections.jsonl écrit')
        ok(attendre(lambda: any(c.get('pipeline') == 'mosaic-x5' for c in jlire(st, '/api/status')['corrections'])),
           '/api/status : correction de mosaic-x5 connue après la relance')
        r = subprocess.run(cmd + ['--etape', 'position-apres'], cwd=RACINE)
        ok(r.returncode == 0, 'État › Position après la correction (« Correction appliquée le … »)')
        # Étape 2 : Liaisons (conseils, échanges).
        toml1 = st.toml()
        n_toml1 = len(st.codes)
        r = subprocess.run(cmd + ['--etape', 'liaisons'], cwd=RACINE)
        ok(r.returncode == 0, 'État › Liaisons dans Chromium (conseils du hub, échanges avec le hub)')
        ok(attendre(lambda: st.toml() != toml1 and len(st.codes) > n_toml1 and requete(st.url + '/api/status')[0] == 200), 'conseil appliqué : station.toml réécrit, Station relancée')
        t = st.toml()
        ok(re.search(r'drop_types\s*=\s*\[\s*1077\s*,\s*1087\s*\]', t) is not None, 'station.toml : 1077 et 1087 retirés de la sortie vers ESSAI0 (le conseil cliqué)')
        ok('glonass' not in t.lower() and '1230' not in t, 'station.toml : le conseil voisin (GLONASS) n\'a pas été appliqué')
        ok(attendre(lambda: any(x.get('code') == 'msm_doublon' for x in jlire(st, '/api/status')['advice_applied'])),
           '/api/status : conseil msm_doublon noté appliqué')
        r = subprocess.run(cmd + ['--etape', 'liaisons-apres'], cwd=RACINE)
        ok(r.returncode == 0, 'État › Liaisons après le conseil (« Appliqué le … »)')
        # Étape 3 : Réglages (SSR, interrupteur, brouillon, chaînes sans changement).
        toml2 = st.toml()
        n_toml2 = len(st.codes)
        r = subprocess.run(cmd + ['--etape', 'reglages'], cwd=RACINE)
        ok(r.returncode == 0, 'Réglages › Avancé et Réglages du récepteur dans Chromium')
        etats = (st.dir / 'journal-etats.jsonl').read_text() if (st.dir / 'journal-etats.jsonl').exists() else ''
        ok('"ssr"' in etats, 'journal des états : changement d\'état du mode SSR noté (POST /api/settings/ssr-state)')
        ok(attendre(lambda: st.toml() != toml2 and len(st.codes) > n_toml2 and requete(st.url + '/api/status')[0] == 200), 'interrupteur : station.toml réécrit, Station relancée')
        t = st.toml()
        bloc = t.split('id = "um982"')[1]
        ok(re.search(r'kind\s*=\s*"chain"[^\[]*id\s*=\s*"mosaic-x5"', bloc) is not None, 'station.toml : um982 relayé par mosaic-x5 (choisi à la main)')
        ok('[pipeline.complete]' not in bloc, 'station.toml : complément refusé (pas le même groupe d\'antenne), rien d\'écrit')
        n_redem = len(st.codes)
        r = subprocess.run(cmd + ['--etape', 'chaines'], cwd=RACINE)
        ok(r.returncode == 0, 'Réglages du récepteur : « Enregistrer » des chaînes sans changement')
        time.sleep(3)
        ok(len(st.codes) == n_redem, f'aucun redémarrage pour un formulaire sans changement ({len(st.codes) - n_redem})')
        print('codes de sortie de la Station (relances) :', st.codes, flush=True)
        ok(all(c in (76,) for c in st.codes), 'la Station ne s\'est arrêtée que pour relire ses réglages (code 76)')
    finally:
        st.arreter()
        hub.fermer()
        if o.valgrind:
            ok(all(c in (0, 76) for c in st.codes), f'valgrind : aucune erreur (codes {st.codes})')
        if not o.garder:
            shutil.rmtree(st.dir, ignore_errors=True)
    if ECHECS:
        print(f'{len(ECHECS)} échec(s)')
        sys.exit(1)
    print('essai des fonctions du hub dans la Vigie : tout est bon')


if __name__ == '__main__':
    main()
