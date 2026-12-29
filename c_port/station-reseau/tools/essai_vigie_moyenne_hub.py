#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Demande de nouvelle moyenne au hub (contrat docs/contrat-api/23-demande-moyenne.md), de bout en
bout, sur 127.0.0.1 seulement : la vraie Station C et le vrai hub C (assainisseurs) sur une base
PostgreSQL jetable, jetons de station émis par le hub lui-même. Rien ne sort de la machine ; le levé
accepté n'est pas calculé (SURVEY_DOWNLOAD=0, aucun service gnss-ppp) : sa création est vérifiée.

1. Station A reliée au hub (base DMA) : contre-épreuves de la Station (sans connexion, motif hors
   liste, commentaire refusé, champ inconnu, chaîne sans hub).
2. Dans Chromium (scripts/test-station-vigie-moyenne.cjs, phase « envoyer ») : fenêtre, envoi,
   résultat, carte « en attente » ; côté hub : demande en attente, alerte ouverte, aucun levé.
3. Double demande : la nouvelle remplace l'ancienne (une seule en attente).
4. Débit : la quatrième demande de l'heure est refusée par le hub (429), la Station le montre.
5. Refus par l'opérateur du hub, avec motif : la page de la Station le montre (Chromium).
6. Acceptation par l'opérateur : le hub lance le levé de 24 h ; la page le montre (Chromium).
7. Autre base : la Station B (base DMB) ne touche pas aux demandes de DMA ; un jeton de DMB qui vise
   DMA est refusé par le hub.
8. Station non reliée (jeton inconnu du hub) : 409, bouton éteint avec la raison (Chromium).
9. Station sans hub : 409, bouton éteint avec la raison (Chromium).
10. Arrêt propre du hub, sans rapport des assainisseurs.

Usage (sous c/rtkc-hub/tools/base_jetable.sh, qui donne MH_PUB_DB_URL) :
  essai_vigie_moyenne_hub.py --station BIN --hub BIN [--depot-hub RACINE]
--depot-hub : racine du dépôt dont viennent le hub et ses migrations (défaut : ce dépôt).
"""
import argparse
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ICI = Path(__file__).resolve().parent.parent          # c_port/station-reseau
RACINE = ICI.parent.parent
MOT_DE_PASSE = 'essai-moyenne-hub-4321'
ADMIN = 'MotDePasseAdminFactice-0001'
MDP = 'MotDePasseFactice-0003'
PORTEES = ['status:read', 'telemetry:write', 'reference:declare', 'metadata:write', 'operations:read']
ECHECS = []
ENVELOPPE = []  # --valgrind : la Station tourne sous valgrind


def ok(cond, quoi):
    print(('ok    ' if cond else 'ÉCHEC ') + quoi, flush=True)
    if not cond:
        ECHECS.append(quoi)


def port_libre():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


CONFIG = '''[station]
name = "Essai moyenne"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"
enabled = false

[[pipeline.input]]
kind = "file"
path = "/dev/null"
'''
HUB = '''
[[hub]]
url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
telemetry = false
events = false
reports = false
'''


class Station:
    def __init__(self, binaire, hub_port, jeton):
        self.dir = Path(tempfile.mkdtemp(prefix='essai-vigie-moyenne-'))
        (self.dir / 'secrets').mkdir(mode=0o700)
        self.port = port_libre()
        self.url = f'http://127.0.0.1:{self.port}'
        texte = CONFIG.format(port=self.port)
        if hub_port:
            (self.dir / 'secrets' / 'hub').write_text(jeton + '\n')
            os.chmod(self.dir / 'secrets' / 'hub', 0o600)
            texte += HUB.format(h=hub_port)
        (self.dir / 'station.toml').write_text(texte)
        env = dict(os.environ, STATION_BASE_DIR=str(self.dir), RUST_LOG='warn')
        for cle, nom in [('STATION_DEV_DIR', 'dev'), ('STATION_SYS_DIR', 'sys'), ('STATION_SERIAL_BY_ID', 'dev/serial/by-id'),
                         ('STATION_SERIAL_BY_PATH', 'dev/serial/by-path')]:
            (self.dir / nom).mkdir(parents=True, exist_ok=True)
            env[cle] = str(self.dir / nom)
        self.log = open(self.dir / 'station.log', 'wb')
        self.proc = subprocess.Popen(ENVELOPPE + [binaire, '--config', str(self.dir / 'station.toml')], cwd=self.dir, env=env,
                                     stdout=self.log, stderr=subprocess.STDOUT)
        for _ in range(1500 if ENVELOPPE else 150):
            try:
                if requete(self.url + '/api/status')[0] == 200:
                    break
            except OSError:
                pass
            time.sleep(0.2)
        else:
            raise SystemExit('la Station ne répond pas : ' + (self.dir / 'station.log').read_text()[-2000:])
        s, _, _ = jrequete(self.url + '/api/login/setup', 'POST', {'password': MOT_DE_PASSE, **({'proof': jeton} if hub_port else {})})
        ok(s == 200, 'Station : mot de passe d\'essai choisi')
        s, h, _ = jrequete(self.url + '/api/login', 'POST', {'password': MOT_DE_PASSE})
        self.biscuit = {'cookie': (h.get('Set-Cookie') or h.get('set-cookie') or '').split(';')[0]}
        ok(s == 200 and self.biscuit['cookie'], 'Station : connexion, biscuit de session reçu')

        s, _, _ = jrequete(self.url + '/api/login/local', 'POST', {'required': True}, self.biscuit)
        ok(s == 200, 'Station : mot de passe local requis')

    def moyenne(self, corps=None, connecte=True):
        if corps is None:
            return jrequete(self.url + '/api/vigie/hub/moyenne', entetes=self.biscuit if connecte else None)
        return jrequete(self.url + '/api/vigie/hub/moyenne', 'POST', corps, self.biscuit if connecte else None)

    def attendre(self, cond, delai=75):
        fin = time.time() + delai
        m = None
        while time.time() < fin:
            m = self.moyenne()[2]
            if m and m.get('links') and cond(m['links'][0]):
                return m['links'][0]
            time.sleep(1)
        return (m or {}).get('links', [None])[0] if m else None

    def chromium(self, phase, motif=None):
        r = subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-moyenne.cjs'), '--station', self.url,
                            '--mot-de-passe', MOT_DE_PASSE, '--phase', phase] + (['--motif', motif] if motif else []),
                           cwd=RACINE, timeout=300)
        return r.returncode == 0

    def arreter(self):
        if self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(120 if ENVELOPPE else 15)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.log.close()
        journal = (self.dir / 'station.log').read_text(errors='replace')
        shutil.rmtree(self.dir, ignore_errors=True)
        return journal, self.proc.returncode


def requete(url, methode='GET', corps=None, entetes=None):
    assert url.startswith('http://127.0.0.1:')
    h = {'content-type': 'application/json'} if corps is not None else {}
    h.update(entetes or {})
    r = urllib.request.Request(url, method=methode, data=corps, headers=h)
    try:
        with urllib.request.urlopen(r, timeout=30) as x:
            return x.status, dict(x.headers), x.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def jrequete(url, methode='GET', corps=None, entetes=None):
    s, h, b = requete(url, methode, None if corps is None else json.dumps(corps).encode(), entetes)
    try:
        return s, h, json.loads(b)
    except ValueError:
        return s, h, None


def jouer(a, base_url, racine):
    sys.path.insert(0, str(Path(a.depot_hub).resolve() / 'c' / 'rtkc-hub' / 'tools'))
    import essai_premier_mdp as socle  # noqa: E402  (Hub, psql)
    from essai_journaux_d4 import requete as hreq, login  # noqa: E402
    socle.psql(base_url, 'postgres', 'CREATE DATABASE essai_moyenne_station')
    q = lambda sql: socle.psql(base_url, 'essai_moyenne_station', sql)  # noqa: E731
    h = socle.Hub(Path(a.hub).resolve(), base_url, 'essai_moyenne_station', racine / 'hub', {'ADMIN_PASSWORD': ADMIN})
    stations = []
    try:
        ok(h.attendre(), 'le hub C démarre')
        st, js = login(h.port, 'admin', ADMIN, None)
        admin = (js or {}).get('token', '')
        ok(st == 200 and admin, 'hub : connexion de « admin »')
        st, _ = hreq(h.port, 'POST', '/api/v1/users', {'username': 'operateur', 'password': MDP, 'role': 'operator'}, jeton=admin)
        ok(st == 200, 'hub : compte « operateur » créé')
        st, js = login(h.port, 'operateur', MDP, None)
        op = (js or {}).get('token', '')
        q("INSERT INTO bases (mountpoint, origin, state, antenna_real, arp_height_m) VALUES"
          " ('DMA', 'local', 'active', 'TRM59800.00     NONE', 1.5), ('DMB', 'local', 'active', NULL, NULL)")
        jetons = {}
        for mp in ('DMA', 'DMB'):
            st, js = hreq(h.port, 'POST', f'/api/v1/bases/{mp}/station-tokens', {'scopes': PORTEES}, jeton=admin)
            jetons[mp] = (js or {}).get('token', '')
            ok(st == 200 and jetons[mp].startswith('st1.'), f'hub : jeton de station émis pour {mp}')
        en_attente = lambda mp='DMA': q(f"SELECT count(*) FROM base_survey_requests WHERE mountpoint = '{mp}' AND state = 'pending'")  # noqa: E731,E501
        leves = lambda: q("SELECT count(*) FROM abs_surveys")  # noqa: E731

        # 1. Station A reliée, contre-épreuves
        sa = Station(a.station, h.port, jetons['DMA'])
        stations.append(sa)
        lien = sa.attendre(lambda x: x.get('linked') and x.get('known'))
        ok(lien and lien.get('linked') and lien.get('mountpoint') == 'DMA' and lien.get('pipeline') == 'base',
           f'Station A reliée au hub C, base DMA, chaîne « base » ({lien})')
        ok(lien and lien.get('known') and lien.get('request') is None, 'Station A : état lu auprès du hub, aucune demande')
        s, _, j = sa.moyenne({'reason': 'antenna_moved'}, connecte=False)
        ok(s == 401 and j and j.get('code') in ('login_required', 'login_setup_required'), f'POST sans connexion : 401 ({s})')
        for corps, code, quoi in (({'reason': 'moved'}, 'invalid_reason', 'motif hors liste'),
                                  ({}, 'invalid_reason', 'motif absent'),
                                  ({'reason': 'other', 'comment': 'a\nb'}, 'invalid_comment', 'commentaire sur deux lignes'),
                                  ({'reason': 'other', 'comment': 'x' * 281}, 'invalid_comment', 'commentaire trop long'),
                                  ({'reason': 'other', 'comment': 'a\u0085b'}, 'invalid_comment', 'commentaire avec un caractère C1'),
                                  ({'reason': 'other', 'mountpoint': 'DMB'}, 'payload_fields', 'champ inconnu (mountpoint)')):
            s, _, j = sa.moyenne(corps)
            ok(s == 422 and j and j.get('code') == code, f'POST refusé par la Station : {quoi} (422 {code})')
        s, _, j = sa.moyenne({'pipeline': 'autre', 'reason': 'other'})
        ok(s == 409 and j and j.get('code') == 'no_hub', 'POST pour une chaîne sans hub : 409 no_hub')
        ok(en_attente() == '0', 'contre-épreuves : rien n\'est arrivé au hub')

        # 2. Chromium : envoi
        ok(sa.chromium('envoyer'), 'page Position dans Chromium : demande envoyée, carte « en attente »')
        ok(en_attente() == '1' and q("SELECT reason || '|' || comment FROM base_survey_requests WHERE state = 'pending'")
           == 'antenna_replaced|antenne neuve, même mât', 'hub : demande en attente, motif et commentaire de la page')
        ok(q("SELECT count(*) FROM alerts WHERE key LIKE 'survey-request:%' AND resolved_at IS NULL") == '1',
           'hub : alerte ouverte pour l\'opérateur')
        ok(leves() == '0', 'hub : aucun levé lancé sans l\'opérateur')

        # 3. Double demande
        avant = sa.moyenne()[2]['links'][0]['request']['id']
        s, _, j = sa.moyenne({'pipeline': 'base', 'reason': 'antenna_moved', 'comment': 'mât déplacé'})
        ok(s == 202 and j and j.get('pipeline') == 'base', f'deuxième demande : 202 ({s})')
        lien = sa.attendre(lambda x: not x.get('busy') and (x.get('request') or {}).get('id', avant) != avant)
        ok(lien and lien['request']['state'] == 'pending' and lien['request']['reason'] == 'antenna_moved',
           'deuxième demande : en attente, lue par la Station')
        ok(en_attente() == '1' and q("SELECT state FROM base_survey_requests WHERE id = %d" % avant) == 'replaced',
           'hub : une seule demande en attente, l\'ancienne remplacée')

        # 4. Débit : 3 demandes par heure et par base
        s, _, _ = sa.moyenne({'reason': 'other'})
        lien = sa.attendre(lambda x: not x.get('busy') and (x.get('request') or {}).get('reason') == 'other')
        ok(s == 202 and lien and not lien.get('error'), 'troisième demande de l\'heure : acceptée par le hub')
        s, _, _ = sa.moyenne({'reason': 'antenna_moved'})
        lien = sa.attendre(lambda x: not x.get('busy') and x.get('error_code'))
        ok(s == 202 and lien and lien.get('error_code') == 'rate_limited' and lien.get('http') == 429
           and isinstance(lien.get('retry_after_s'), int) and lien['retry_after_s'] > 0,
           f'quatrième demande : refusée par le hub (429 rate_limited, attente {lien and lien.get("retry_after_s")} s), montrée par la Station')
        ok(lien and (lien.get('request') or {}).get('reason') == 'other', 'débit : la demande en attente reste celle d\'avant')
        s, _, j = sa.moyenne({'reason': 'other'})
        s2, _, j2 = sa.moyenne({'reason': 'other'})
        ok(s == 202 and s2 == 409 and j2 and j2.get('code') == 'busy', f'envoi pendant un échange en cours : 409 busy ({s}, {s2})')
        sa.attendre(lambda x: not x.get('busy'))

        # 5. Refus par l'opérateur du hub
        motif = 'Levé prévu après les travaux du toit'
        rid = q("SELECT id FROM base_survey_requests WHERE mountpoint = 'DMA' AND state = 'pending'")
        st, js = hreq(h.port, 'POST', f'/api/v1/survey-requests/{rid}/refuse', {'reason': motif}, jeton=op)
        ok(st == 200 and js and js['request']['state'] == 'refused', f'hub : refus de l\'opérateur ({st})')
        ok(sa.chromium('refusee', motif), 'page Position dans Chromium : refus et motif de l\'opérateur')
        ok(leves() == '0', 'refus : aucun levé')

        # 6. Acceptation : les demandes de l'heure sont vieillies (le débit n'est pas l'objet de l'étape)
        q("UPDATE base_survey_requests SET requested_at = requested_at - interval '2 hours'")
        s, _, _ = sa.moyenne({'reason': 'receiver_replaced'})
        lien = sa.attendre(lambda x: not x.get('busy') and (x.get('request') or {}).get('state') == 'pending')
        ok(s == 202 and lien and lien['request']['reason'] == 'receiver_replaced', 'nouvelle demande (récepteur changé) en attente')
        rid = lien['request']['id'] if lien else 0
        st, js = hreq(h.port, 'POST', f'/api/v1/survey-requests/{rid}/accept', {}, jeton=op)
        ok(st == 200 and js and isinstance(js.get('survey_id'), int), f'hub : acceptation de l\'opérateur, levé lancé ({st})')
        ok(leves() == '1' and q("SELECT mountpoint || '|' || created_by FROM abs_surveys") == 'DMA|operateur',
           'hub : un levé de DMA, lancé par l\'opérateur')
        ok(sa.chromium('acceptee'), 'page Position dans Chromium : acceptée, numéro du levé')

        # 7. Autre base
        sb = Station(a.station, h.port, jetons['DMB'])
        stations.append(sb)
        lien = sb.attendre(lambda x: x.get('linked') and x.get('known'))
        ok(lien and lien.get('mountpoint') == 'DMB', 'Station B reliée au hub C, base DMB')
        dma = q("SELECT count(*) FROM base_survey_requests WHERE mountpoint = 'DMA'")
        s, _, _ = sb.moyenne({'reason': 'antenna_moved'})
        lien = sb.attendre(lambda x: not x.get('busy') and x.get('request'))
        ok(s == 202 and lien and lien['request']['state'] == 'pending', 'Station B : sa demande est en attente')
        ok(en_attente('DMB') == '1' and q("SELECT count(*) FROM base_survey_requests WHERE mountpoint = 'DMA'") == dma,
           'hub : la demande de B est sur DMB, celles de DMA inchangées')
        st, js = hreq(h.port, 'POST', '/api/v1/station/survey-request', {'mountpoint': 'DMA', 'reason': 'other'}, jeton=jetons['DMB'])
        ok(st == 403 and js and js.get('code') == 'payload_identity', 'jeton de DMB qui vise DMA : refusé par le hub (403)')

        # 8. Station non reliée (jeton inconnu du hub)
        sc = Station(a.station, h.port, 'st1.abcdefghijkl.' + 'x' * 43)
        stations.append(sc)
        lien = sc.attendre(lambda x: x.get('state') not in ('starting', 'ok'), 60)
        ok(lien and not lien.get('linked'), f'Station C : jeton refusé par le hub, pas reliée (état {lien and lien.get("state")})')
        s, _, j = sc.moyenne({'reason': 'antenna_moved'})
        ok(s == 409 and j and j.get('code') == 'hub_not_linked', 'Station non reliée : 409 hub_not_linked')
        ok(sc.chromium('non-reliee'), 'page Position dans Chromium : bouton éteint, « pas reliée au hub »')

        # 9. Station sans hub
        sd = Station(a.station, None, None)
        stations.append(sd)
        s, _, j = sd.moyenne({'reason': 'antenna_moved'})
        ok(s == 409 and j and j.get('code') == 'no_hub', 'Station sans hub : 409 no_hub')
        s, _, j = sd.moyenne()
        ok(s == 200 and j == {'links': []}, 'Station sans hub : aucune liaison')
        ok(sd.chromium('sans-hub'), 'page Position dans Chromium : bouton éteint, « aucun hub réglé »')
        # A : envoi de la page, double, troisième, celle de l'acceptation (la quatrième de l'heure et
        # celle de l'essai « busy » sont refusées par le débit) ; B : une.
        n = q("SELECT count(*) FROM base_survey_requests")
        ok(n == '5', f'hub : cinq demandes notées en tout, quatre de A et une de B ({n})')
    finally:
        for k, s in enumerate(stations):
            j, code = s.arreter()
            ok(code == 0, f'Station {"ABCD"[k]} : arrêt propre (code {code}{", valgrind" if ENVELOPPE else ""})')
            for mot in ('AddressSanitizer', 'LeakSanitizer', 'runtime error:'):
                ok(mot not in j, f'journal de la Station : aucun rapport « {mot} »')
        code = h.arreter()
        ok(code == 0, f'le hub s\'arrête proprement (code {code})')
        journal = h.chemin_journal.read_text(errors='replace')
        for mot in ('AddressSanitizer', 'LeakSanitizer', 'runtime error:'):
            ok(mot not in journal, f'journal du hub : aucun rapport « {mot} »')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    ap.add_argument('--station', required=True)
    ap.add_argument('--hub', required=True)
    ap.add_argument('--depot-hub', default=str(RACINE))
    ap.add_argument('--valgrind', action='store_true', help='Stations sous valgrind (fuites et erreurs : code 99)')
    a = ap.parse_args()
    if a.valgrind:
        ENVELOPPE.extend(['valgrind', '-q', '--error-exitcode=99', '--leak-check=full', '--show-leak-kinds=definite,indirect',
                          '--errors-for-leak-kinds=definite,indirect'])
    a.station = str(Path(a.station).resolve())
    base_url = os.environ.get('MH_PUB_DB_URL')
    if not base_url:
        raise SystemExit('MH_PUB_DB_URL absent : lancer sous c/rtkc-hub/tools/base_jetable.sh')
    with tempfile.TemporaryDirectory(prefix='essai-moyenne-hub-') as d:
        jouer(a, base_url, Path(d))
    print(f'\ndemande de nouvelle moyenne, hub C et Station C : {len(ECHECS)} échec(s)')
    sys.exit(1 if ECHECS else 0)


if __name__ == '__main__':
    main()
