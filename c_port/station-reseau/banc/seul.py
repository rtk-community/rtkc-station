# SPDX-License-Identifier: AGPL-3.0-or-later
"""Essai de bout en bout de la Station C seule, sans Station Rust (sortie du Rust, étape 1 :
c_port/docs/station-sortie-du-rust.md). Il ne remplace pas la parité (bancs Rust contre C, dont le
dernier résultat est dans c_port/docs/station-parite-instantane.md) : il vérifie que l'exécutable
construit sans le Rust démarre, sert son interface et son API sur 127.0.0.1, refuse ce qu'il doit
refuser, et s'arrête proprement. Sert aussi à valgrind et aux sanitiseurs (préfixe).

  python3 -I banc/seul.py <rtkc-station C> <bibliotheques.json attendu> [préfixe…]

Code 0 si tout est conforme ; 1 sinon, avec la liste des écarts."""
import http.client
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time

CBIN, LIBS_ATTENDUES = sys.argv[1], sys.argv[2]
PREFIXE = sys.argv[3:]
LENT = 10.0 if PREFIXE else 1.0
COMPTE = {'controles': 0, 'echecs': 0}

UI = ['common.js', 'i18n-en.js', 'settings.js', 'hubx.js', 'monitor.js', 'agents.js', 'tabs.js', 'receiver.js',
      'system.js', 'diag.js', 'records.js', 'flux.js', 'webui.js', 'position.js', 'charte.css']

CONFIG = '''[station]
name = "Essai C seul"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"
enabled = false

[pipeline.station]
station_id = 1234
ecef = [4201000.5, 177000.25, 4779000.75]
antenna = "TRM59800.00     NONE"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:9"

[[pipeline.output]]
kind = "tcp_server"
listen = "127.0.0.1:{port2}"
'''


def controle(nom, ok, detail=''):
    COMPTE['controles'] += 1
    if not ok:
        COMPTE['echecs'] += 1
        print(f'ÉCHEC {nom}' + (f' : {detail}' if detail else ''))


def port_libre(pris=set()):
    while True:
        s = socket.socket()
        s.bind(('127.0.0.1', 0))
        p = s.getsockname()[1]
        s.close()
        if p not in pris:
            pris.add(p)
            return p


def requete(port, methode, chemin, corps=None, entetes=None):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=30 * LENT)
    h = {'Host': f'127.0.0.1:{port}'}
    h.update(entetes or {})
    try:
        c.request(methode, chemin, body=corps, headers=h)
        r = c.getresponse()
        return r.status, {k.lower(): v for k, v in r.getheaders()}, r.read()
    except (ConnectionError, http.client.HTTPException, socket.timeout) as e:
        return -1, {}, type(e).__name__.encode()
    finally:
        c.close()


def lancer(dossier, port):
    env = {k: v for k, v in os.environ.items() if k.lower() not in
           ('http_proxy', 'https_proxy', 'all_proxy', 'no_proxy', 'station_allowed_hosts')}
    env['STATION_CONFIG'] = os.path.join(dossier, 'station.toml')
    log = open(os.path.join(dossier, 'station.log'), 'w')
    p = subprocess.Popen(PREFIXE + [CBIN, '--config', env['STATION_CONFIG']], env=env, stdout=log, stderr=log,
                         cwd=dossier)
    fin = time.time() + 60 * LENT
    while time.time() < fin:
        try:
            socket.create_connection(('127.0.0.1', port), timeout=0.2).close()
            return p, log
        except OSError:
            time.sleep(0.1)
        if p.poll() is not None:
            break
    log.close()
    with open(log.name, errors='replace') as f:
        print(f.read()[-3000:])
    raise SystemExit(f'{CBIN} ne répond pas sur {port} (code {p.poll()})')


def scenario(port):
    # Racine Vigie (lot Station Vigie, VIGIE_C de banc/api.py) : / renvoie vers la page d'accueil Vigie.
    st, h, b = requete(port, 'GET', '/')
    controle('GET / : renvoi vers /vigie/accueil.html', st == 302 and h.get('location') == '/vigie/accueil.html',
             f'{st} {h.get("location")}')
    st, h, b = requete(port, 'GET', '/vigie/accueil.html')
    controle('GET /vigie/accueil.html : page HTML',
             st == 200 and h.get('content-type', '').startswith('text/html') and b'<html' in b.lower(),
             f'{st} {h.get("content-type")}')
    for n in UI:
        st, _, b = requete(port, 'GET', '/ui/' + n)
        controle(f'/ui/{n} servi', st == 200 and len(b) > 0, str(st))
    st, h, b = requete(port, 'GET', '/ui/bibliotheques.json')
    with open(LIBS_ATTENDUES, 'rb') as f:
        attendu = json.loads(f.read())
    try:
        servi = json.loads(b)
    except ValueError:
        servi = None
    controle('/ui/bibliotheques.json : bibliothèques C liées', st == 200 and servi == attendu, f'{st} {b[:200]!r}')
    controle('/ui/bibliotheques.json : chaque entrée a une licence',
             isinstance(servi, list) and servi and all(len(e) == 3 and e[0] and e[2] for e in servi))
    for c in ['/ui/inconnu.js', '/ui/..%2Fapi', '/api/inconnue']:
        st, _, _ = requete(port, 'GET', c)
        controle(f'GET {c} : 404', st == 404, str(st))
    st, _, b = requete(port, 'GET', '/health')
    controle('/health répond', st in (200, 503), str(st))
    st, _, b = requete(port, 'GET', '/api/config')
    controle('/api/config : JSON', st == 200 and isinstance(json.loads(b or b'null'), dict), str(st))
    st, _, b = requete(port, 'GET', '/api/settings')
    v = json.loads(b) if st == 200 else {}
    controle('/api/settings : tout pro (16/12/2026)', v.get('mode') == 'pro', f'{st} {b[:200]!r}')
    st, _, _ = requete(port, 'GET', '/api/config', None, {'Host': 'attaquant.example'})
    controle('Host étranger refusé', st in (400, 403, 421), str(st))
    o = {'Origin': f'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}
    st, _, _ = requete(port, 'POST', '/api/login', b'{}', {'Content-Type': 'application/json',
                                                           'Origin': 'https://attaquant.example'})
    controle('Origin étranger refusé', st in (400, 403), str(st))
    st, h, _ = requete(port, 'POST', '/api/login/setup', b'{"password":"motdepasse-long"}', o)
    jeton = re.search(r'rtkc_session=([A-Za-z0-9_-]+);', h.get('set-cookie', ''))
    controle('création du mot de passe et session', st in (200, 204) and jeton is not None, f'{st} {h.get("set-cookie")}')
    st, _, _ = requete(port, 'POST', '/api/login/setup', b'{"password":"autre-mot-de-passe"}', o)
    controle('deuxième création refusée', st in (400, 403, 409), str(st))
    if jeton:
        st, _, b = requete(port, 'GET', '/api/status', None, {'Cookie': f'rtkc_session={jeton.group(1)}'})
        controle('/api/status avec la session', st == 200 and isinstance(json.loads(b or b'null'), dict), str(st))


def main():
    d = tempfile.mkdtemp(prefix='station-c-seul-')
    try:
        port, port2 = port_libre(), port_libre()
        os.makedirs(os.path.join(d, 'secrets'), mode=0o700)
        with open(os.path.join(d, 'station.toml'), 'w') as f:
            f.write(CONFIG.format(port=port, port2=port2))
        p, log = lancer(d, port)
        try:
            scenario(port)
        finally:
            p.send_signal(signal.SIGTERM)
            try:
                code = p.wait(timeout=30 * LENT)
            except subprocess.TimeoutExpired:
                p.kill()
                code = 'tué'
            log.close()
        controle('arrêt propre sur SIGTERM', code == 0, str(code))
        if COMPTE['echecs']:
            with open(os.path.join(d, 'station.log'), errors='replace') as f:
                print(f.read()[-3000:])
    finally:
        shutil.rmtree(d, ignore_errors=True)
    print(f"Station C seule : {COMPTE['controles']} contrôles, {COMPTE['echecs']} échecs")
    sys.exit(1 if COMPTE['echecs'] else 0)


main()
