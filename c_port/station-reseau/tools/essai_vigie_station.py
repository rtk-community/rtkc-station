#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Interface Vigie de la Station C, de bout en bout, sur 127.0.0.1 seulement (aucun vrai récepteur,
aucun hub, aucun caster) : la vraie Station C, deux faux récepteurs (station-paquet/banc/
faux_recepteur.c, flux RTCM simulé) et une sortie « caster local » par récepteur.

1. GET /vigie/{nom} : chaque fichier de la liste fermée (station-reseau/reseau.mk) est servi octet
   pour octet, avec son type, « nosniff », sa durée de garde et, pour les pages, la politique de
   sécurité Vigie ; /vigie et /vigie/ mènent à l'accueil ; tout autre nom → 404 ; écriture → 405 ;
   sans mot de passe (la page Vigie de connexion le demande quand il le faut) ; aucune page ne mène à
   l'ancienne interface hors des pages en attente (tools/vigie_liens_anciens.py). Vraies requêtes HTTP sur
   la compression : gzip, en-têtes répétés, 304, 406, longueur annoncée par HEAD.
2. GET /api/vigie (max_receivers, installed_ms, plus de champ « mode ») et GET /api/vigie/24h ; POST
   /api/outputs/reconnect (bouton « Relancer la liaison »).
3. La page Accueil dans Chromium (scripts/test-station-vigie-accueil.cjs), politique de sécurité en
   mode bloquant, deux récepteurs (une seule Station, toutes les fonctions pour tous, décision du
   16/12/2026) ; la coquille commune (scripts/test-station-vigie-coquille.cjs : pastilles d'alerte, connexion),
   aussi sur une Station à lecture protégée ; le rendu partiel (scripts/test-station-vigie-rendu-partiel.cjs :
   relectures sans redessin complet, défilement et focus gardés, onglet caché sans relecture).
4. Avec --maquettes DOSSIER (docs/maquettes/station-accueil/vigie/ de la branche
   travail/maquettes-complements) : chaque jeu de tests/vigie/ et de tests/vigie/fenetres/ comparé à sa maquette par
   scripts/vigie-comparer.cjs (protocole, septième amendement), la page servie par cette Station.
5. Fonctions de l'ancienne page liées au hub et défauts des réglages, avec un faux hub local
   (tools/essai_vigie_hub.py, scripts/test-station-vigie-hub.cjs).

Usage : essai_vigie_station.py --station BIN --faux-recepteur BIN [--maquettes DOSSIER] [--jeu NOM]
Lancé par « make essai-vigie-station » (et « make essai-vigie-station-maquettes MAQUETTES=… »).
"""
import argparse
import gzip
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
CPORT = ICI.parent
RACINE = CPORT.parent
POLITIQUE = ("default-src 'none'; script-src 'self'; script-src-attr 'none'; style-src 'self'; style-src-elem 'self'; "
             "style-src-attr 'unsafe-inline'; img-src 'self'; connect-src 'self'; font-src 'self'; frame-ancestors 'none'; "
             "base-uri 'none'; form-action 'none'")
TYPES = {'.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8'}
POLICES = ['BricolageGrotesque-variable.ttf', 'IBMPlexSans-variable.ttf', 'IBMPlexMono-Regular.ttf',
           'IBMPlexMono-Medium.ttf', 'IBMPlexMono-SemiBold.ttf']
LICENCES = ['OFL-BricolageGrotesque.txt', 'OFL-IBMPlex.txt']
ECHECS = []


def ok(cond, quoi):
    print(('ok    ' if cond else 'ÉCHEC ') + quoi, flush=True)
    if not cond:
        ECHECS.append(quoi)


def port_libre():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


class SansSuite(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *a, **k):
        return None


OUVRIR = urllib.request.build_opener(SansSuite)


def requete(url, methode='GET', corps=None, entetes=None):
    assert url.startswith('http://127.0.0.1:')
    r = urllib.request.Request(url, method=methode, data=corps,
                               headers={'content-type': 'application/json'} if corps is not None else {})
    for k, v in (entetes or {}).items():
        r.add_header(k, v)
    try:
        with OUVRIR.open(r, timeout=20) as rep:
            return rep.status, dict(rep.headers), rep.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def environnement(d):
    env = os.environ.copy()
    for cle, nom in [('STATION_DEV_DIR', 'dev'), ('STATION_SYS_DIR', 'sys'), ('STATION_SERIAL_BY_ID', 'dev/serial/by-id'),
                     ('STATION_SERIAL_BY_PATH', 'dev/serial/by-path')]:
        (d / nom).mkdir(parents=True, exist_ok=True)
        env[cle] = str(d / nom)
    # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
    env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
    return env


class Station:
    """La Station C et ses deux faux récepteurs, dans un dossier jetable."""

    def __init__(self, binaire, faux, chaines, protegee=False, muette=False, *, diagnostics=False):
        self.dir = Path(tempfile.mkdtemp(prefix='essai-vigie-station-'))
        self.port = port_libre()
        self.url = f'http://127.0.0.1:{self.port}'
        self.proc, self.faux = None, []
        toml = ['[station]', 'name = "Essai Vigie"', '', '[api]', f'listen = "127.0.0.1:{self.port}"', '']
        if protegee:  # lecture protégée par le mot de passe (réglage [api] user)
            toml[-1:-1] = ['user = "essai"']
        for k, cid in enumerate(chaines):
            pr, pc = port_libre(), port_libre()
            # Station « muette » (états sans donnée des pages Flux) : récepteur déclaré, rien n'écoute à son
            # adresse ; la Station n'en reçoit jamais rien.
            if not muette:
                self.faux.append(subprocess.Popen([faux, 'rtcm', str(12471 + k), str(pr)], stdout=subprocess.DEVNULL,
                                                  stderr=subprocess.DEVNULL))
            toml += ['[[pipeline]]', f'id = "{cid}"', '[[pipeline.input]]', 'kind = "tcp"', f'address = "127.0.0.1:{pr}"',
                     '[[pipeline.output]]', 'kind = "file"', f'dir = "archives-{cid}"',
                     '[[pipeline.output]]', 'kind = "ntrip_caster"', f'listen = "127.0.0.1:{pc}"', f'mountpoint = "{cid.upper()}"', '']
        (self.dir / 'station.toml').write_text('\n'.join(toml))
        self.journal = open(self.dir / 'station.log', 'wb')
        self.muette = muette
        try:
            self.demarrer(binaire, protegee, diagnostics=diagnostics)
        except BaseException:
            self.arreter()
            raise

    def demarrer(self, binaire, protegee=False, *, diagnostics=False):
        env = environnement(self.dir)
        if diagnostics:
            # L'horloge simulée produit une vraie alerte du module monitor, même sur un hôte sain.
            # Ne pas changer l'environnement de Chromium, des autres Stations ou des simulateurs.
            machine = Path(binaire).with_name('machine_banc.so').resolve(strict=True)
            env['LD_PRELOAD'] = os.pathsep.join(filter(None, (str(machine), env.get('LD_PRELOAD'))))
        self.proc = subprocess.Popen([binaire, '--config', str(self.dir / 'station.toml')], cwd=self.dir,
                                     stdout=self.journal, stderr=subprocess.STDOUT, env=env)
        for _ in range(150):
            try:
                if requete(self.url + '/api/status')[0] in ((401,) if protegee else (200,)):
                    break
            except OSError:
                pass
            time.sleep(0.2)
        else:
            raise SystemExit('la Station ne répond pas : ' + (self.dir / 'station.log').read_text()[-2000:])
        # Les chaînes reçoivent (au plus 20 s).
        for _ in range(0 if protegee or self.muette else 100):
            st = json.loads(requete(self.url + '/api/status')[2])
            if all(p['inputs'] and p['inputs'][0]['state'] == 'receiving' and p.get('sky') for p in st['pipelines']):
                break
            time.sleep(0.2)

    def arreter(self):
        for p in [self.proc] + self.faux:
            if p and p.poll() is None:
                p.send_signal(signal.SIGTERM)
                try:
                    p.wait(10)
                except subprocess.TimeoutExpired:
                    p.kill()
        self.journal.close()
        shutil.rmtree(self.dir, ignore_errors=True)


def fichiers_servis(st, gen_pages):
    vigie = ICI / 'vigie'
    # L’ancienne adresse mène directement à l’accueil.
    attendus = [(f.name, TYPES[f.suffix], f.read_bytes(), 'no-cache' if f.suffix == '.html' else 'public, max-age=300')
                for f in sorted(vigie.iterdir()) if f.suffix in TYPES]
    attendus.append(('pages.js', 'text/javascript; charset=utf-8', Path(gen_pages).read_bytes(), 'public, max-age=300'))
    attendus += [(f'polices/{n}', 'font/ttf', (CPORT / 'vigie' / 'polices' / n).read_bytes(), 'public, max-age=31536000') for n in POLICES]
    attendus += [(f'polices/{n}', 'text/plain; charset=utf-8', (CPORT / 'vigie' / 'polices' / n).read_bytes(), 'public, max-age=31536000')
                 for n in LICENCES]
    for nom, typ, corps, garde in attendus:
        s, h, b = requete(f'{st.url}/vigie/{nom}')
        h = {k.lower(): v for k, v in h.items()}
        bon = s == 200 and b == corps and h.get('content-type') == typ and h.get('x-content-type-options') == 'nosniff' \
            and h.get('cache-control') == garde
        if nom.endswith('.html'):
            bon = bon and h.get('content-security-policy') == POLITIQUE and h.get('x-frame-options') == 'DENY'
        ok(bon, f'/vigie/{nom} : servi octet pour octet ({typ}, {garde})')
    for nom in ('', '/'):
        s, h, _ = requete(f'{st.url}/vigie{nom}')
        h = {k.lower(): v for k, v in h.items()}
        ok(s == 302 and h.get('location') == '/vigie/accueil.html', f'/vigie{nom} : redirigé vers l\'accueil')
    # Programme unique : plus d'ancienne page. La racine (et donc toute ancienne ancre « /#… », que le
    # navigateur garde) mène à l'accueil Vigie ; /pairing (lien du hub) à la page Vigie de l'appairage ;
    # l’ancienne adresse de mise en route à l’accueil. Sans corps.
    for m in ('GET', 'HEAD'):
        for chemin, statut, cible, garde in (('/', 302, '/vigie/accueil.html', 'no-store'),
                                            ('/pairing', 308, '/vigie/reglages-appairage.html', None),
                                            ('/vigie/mise-en-route.html', 302, '/vigie/accueil.html', 'no-store')):
            s, h, b = requete(st.url + chemin, m)
            h = {k.lower(): v for k, v in h.items()}
            ok(s == statut and h.get('location') == cible and h.get('cache-control') == garde and b == b'',
               f'{m} {chemin} : {statut} vers {cible} (page Vigie, plus l\'ancienne page)')
    for nom in ('absent.html', '../station.toml', '%2e%2e/station.toml', 'polices/', 'Accueil.html', 'accueil.html/', 'gen/vigie/pages.js'):
        ok(requete(f'{st.url}/vigie/{nom}')[0] == 404, f'/vigie/{nom} : 404')
    for m in ('POST', 'PUT', 'DELETE'):
        s, h, _ = requete(f'{st.url}/vigie/accueil.html', m, b'{}' if m != 'DELETE' else None)
        ok(s == 405, f'{m} /vigie/accueil.html : refusé (405)')


def brute(st, methode, chemin, *lignes):
    """Une requête écrite telle quelle (un en-tête peut y figurer sur plusieurs lignes) ; rend le statut, les
    en-têtes et tous les octets reçus après eux, jusqu'à la fermeture par la Station."""
    texte = '\r\n'.join([f'{methode} {chemin} HTTP/1.1', f'Host: 127.0.0.1:{st.port}', 'Connection: close', *lignes, '', ''])
    with socket.create_connection(('127.0.0.1', st.port), 20) as s:
        s.sendall(texte.encode('ascii'))
        recu = b''.join(iter(lambda: s.recv(65536), b''))
    tete, corps = recu.split(b'\r\n\r\n', 1)
    premiere, *reste = tete.decode('latin-1').split('\r\n')
    return int(premiere.split()[1]), {k.lower(): v.strip() for k, v in (x.split(':', 1) for x in reste)}, corps


def compression(st):
    """Pages, scripts et polices : la forme compressée ou d'origine selon la demande, sur de vraies requêtes."""
    for nom, source in (('accueil.html', ICI / 'vigie' / 'accueil.html'), ('coquille.js', ICI / 'vigie' / 'coquille.js'),
                        (f'polices/{POLICES[1]}', CPORT / 'vigie' / 'polices' / POLICES[1])):
        chemin, origine = f'/vigie/{nom}', source.read_bytes()

        def demande(methode, *lignes):
            s, h, b = brute(st, methode, chemin, *lignes)
            ok(h.get('vary') == 'Accept-Encoding', f'{nom}, {methode} {list(lignes)} : Vary dit de quoi dépend la réponse')
            return s, h, b

        s, h, b = demande('GET')
        etiquette = h.get('etag')
        ok(s == 200 and b == origine and 'content-encoding' not in h and h.get('content-length') == str(len(origine)) and etiquette,
           f'{nom} : sans Accept-Encoding, le fichier d\'origine')
        s, h, gz = demande('GET', 'Accept-Encoding: gzip, deflate, br')
        etiquette_gz = h.get('etag')
        ok(s == 200 and h.get('content-encoding') == 'gzip' and len(gz) < len(origine) and gzip.decompress(gz) == origine and
           h.get('content-length') == str(len(gz)), f'{nom} : gzip accepté, {len(gz)} octets au lieu de {len(origine)}, même contenu')
        ok(etiquette_gz and etiquette_gz != etiquette, f'{nom} : une étiquette ETag par forme')
        s, h, b = demande('GET', 'Accept-Encoding: br', 'Accept-Encoding: gzip')
        ok(s == 200 and h.get('content-encoding') == 'gzip' and b == gz, f'{nom} : gzip sur la seconde ligne Accept-Encoding, compris')
        s, h, b = demande('GET', 'Accept-Encoding: gzip;q=0', 'Accept-Encoding: br')
        ok(s == 200 and 'content-encoding' not in h and b == origine, f'{nom} : gzip refusé, le fichier d\'origine')
        for lignes in (('Accept-Encoding: gzip;q=0, identity;q=0',), ('Accept-Encoding: gzip;q=0', 'Accept-Encoding: identity;q=0')):
            s, h, b = demande('GET', *lignes)
            ok(s == 406 and b == b'' and 'content-encoding' not in h and 'etag' not in h, f'{nom} : aucune forme acceptée ({len(lignes)} ligne(s)), 406')
        for methode in ('GET', 'HEAD'):
            for quoi, code, etag in (('origine', 'identity', etiquette), ('gzip', 'gzip', etiquette_gz)):
                s, h, b = demande(methode, f'Accept-Encoding: {code}', f'If-None-Match: {etag}')
                ok(s == 304 and b == b'' and h.get('etag') == etag and 'content-length' not in h, f'{nom} : {methode}, déjà en mémoire ({quoi}), 304 sans corps')
        s, h, b = demande('GET', 'Accept-Encoding: gzip', 'If-None-Match: "autre"', f'If-None-Match: {etiquette_gz}')
        ok(s == 304 and b == b'', f'{nom} : étiquette sur la seconde ligne If-None-Match, 304')
        s, h, b = demande('GET', 'Accept-Encoding: gzip', f'If-None-Match: {etiquette}')
        ok(s == 200 and b == gz, f'{nom} : l\'étiquette de l\'autre forme ne donne pas de 304')
        for quoi, code, taille in (('origine', 'identity', len(origine)), ('gzip', 'gzip', len(gz))):
            s, h, b = demande('HEAD', f'Accept-Encoding: {code}')
            ok(s == 200 and b == b'' and h.get('content-length') == str(taille) and h.get('content-encoding') == (code if code == 'gzip' else None),
               f'{nom} : HEAD annonce la longueur de GET ({quoi}, {taille} octets), sans corps')


def ancien_nom_du_hub(binaire):
    """Une Station existante garde tout (décision du 17/12/2026, « tout renommer, anciens noms acceptés ») :
    station.toml écrit avant le renommage, sortie du hub nommée « Hub de RTK Community » (écrite par l'ancien
    appairage), et une autre nommée « RTKC Hub » (nouvel appairage). Le modèle « SSR » déplace vers la
    chaîne A les sorties de B qui ne vont pas au hub : les deux sorties du hub restent sur B (reconnues
    par leur nom : l'hôte du hub, 127.0.0.1, n'est pas celui des sorties, « localhost »), la sortie « Autre caster » part sur A. Relu dans
    station.toml après l'écriture."""
    import tomllib
    d = Path(tempfile.mkdtemp(prefix='essai-vigie-ancien-hub-'))
    port = port_libre()
    (d / 'secrets').mkdir(mode=0o700)
    for n in ('hub', 'c1', 'c2', 'c3'):
        (d / 'secrets' / n).write_text('essai\n')
        os.chmod(d / 'secrets' / n, 0o600)
    sortie = lambda nom, k: ['[[pipeline.output]]', 'kind = "ntrip"', 'host = "localhost"', f'port = {9 + k}',
                             f'mountpoint = "B{k}"', f'password_file = "secrets/c{k}"', f'name = "{nom}"']
    toml = ['[station]', 'name = "Ancienne"', '', '[api]', f'listen = "127.0.0.1:{port}"', '',
            '[[pipeline]]', 'id = "a"', '[[pipeline.input]]', 'kind = "tcp"', f'address = "127.0.0.1:{port_libre()}"', '',
            '[[pipeline]]', 'id = "b"', '[[pipeline.input]]', 'kind = "tcp"', f'address = "127.0.0.1:{port_libre()}"',
            *sortie('Hub de RTK Community', 1), *sortie('RTKC Hub', 2), *sortie('Autre caster', 3), '',
            '[[hub]]', 'url = "https://127.0.0.1:9"', 'token_file = "secrets/hub"', 'pipeline = "b"', 'telemetry = false',
            'events = false', 'reports = false', 'metadata = false', '']
    # AC jetable du hub (obligatoire en HTTPS) ; le hub n'existe pas : aucune connexion n'aboutit.
    subprocess.run(['openssl', 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes',
                    '-keyout', str(d / 'ac.key'), '-out', str(d / 'ac.pem'), '-days', '2', '-subj', '/CN=essai'],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    toml.insert(toml.index('pipeline = "b"'), f'ca_file = "{d / "ac.pem"}"')
    (d / 'station.toml').write_text('\n'.join(toml))
    url = f'http://127.0.0.1:{port}'
    journal = open(d / 'station.log', 'wb')
    p = subprocess.Popen([binaire, '--config', str(d / 'station.toml')], cwd=d, env=environnement(d), stdout=journal, stderr=subprocess.STDOUT)
    try:
        for _ in range(150):
            try:
                if requete(url + '/api/status')[0] == 200:
                    break
            except OSError:
                pass
            time.sleep(0.2)
        else:
            journal.flush()
            ok(False, 'ancien station.toml : la Station démarre (' + (d / 'station.log').read_text(errors='replace')[-600:] + ')')
            return
        st = json.loads(requete(url + '/api/settings')[2])
        noms = [o.get('name') for c in st['pipelines'] if c['id'] == 'b' for o in c.get('outputs', [])]
        ok(noms == ['Hub de RTK Community', 'RTKC Hub', 'Autre caster'],
           f'ancien station.toml : sorties relues telles quelles, ancien nom du hub gardé ({noms})')
        h = {'Content-Type': 'application/json', 'Origin': url}
        # Ses secrets existent déjà : le premier mot de passe demande d'en retaper un.
        r = urllib.request.Request(url + '/api/login/setup', data=json.dumps({'password': 'essai-ancien-1'}).encode(),
                                   method='POST', headers=h)
        try:
            with OUVRIR.open(r, timeout=20) as rep:
                statut = rep.status
        except urllib.error.HTTPError as e:
            statut = e.code
        ok(statut == 403, f'ancien station.toml : premier mot de passe refusé sans secret retapé ({statut})')
        c = http_cookie(url, '/api/login/setup', {'password': 'essai-ancien-1', 'proof': 'essai'}, h)
        corps = json.dumps({'change': {'op': 'model', 'model': 'ssr', 'a': 'a', 'b': 'b'}}).encode()
        r = urllib.request.Request(url + '/api/settings/apply', data=corps, method='POST', headers={**h, 'Cookie': c})
        try:
            with OUVRIR.open(r, timeout=20) as rep:
                statut = rep.status
        except urllib.error.HTTPError as e:
            statut = e.code
        ok(statut == 202, f'ancien station.toml : modèle « SSR » accepté ({statut})')
        cfg = tomllib.loads((d / 'station.toml').read_text())
        par = {c['id']: [o.get('name') for o in c.get('output', []) if o.get('kind') == 'ntrip'] for c in cfg['pipeline']}
        ok(par.get('b') == ['Hub de RTK Community', 'RTKC Hub'] and 'Autre caster' in par.get('a', []),
           f'ancien station.toml : les deux noms du hub reconnus (restent sur B), l\'autre caster passe sur A ({par})')
    finally:
        p.terminate()
        try:
            p.wait(timeout=20)
        except subprocess.TimeoutExpired:
            p.kill()
        journal.close()
        shutil.rmtree(d, ignore_errors=True)


def http_cookie(url, chemin, corps, entetes):
    """POST JSON ; rend le cookie de session posé par la Station (« nom=valeur »)."""
    r = urllib.request.Request(url + chemin, data=json.dumps(corps).encode(), method='POST', headers=entetes)
    with OUVRIR.open(r, timeout=20) as rep:
        return (rep.headers.get('set-cookie') or '').split(';')[0]


def api(st, n):
    v = json.loads(requete(st.url + '/api/vigie')[2])
    ok('mode' not in v, '/api/vigie : plus de champ « mode » (une seule Station, toutes les fonctions pour tous)')
    ok(v.get('max_receivers') == 4, '/api/vigie : 4 récepteurs au plus')
    ok(isinstance(v.get('installed_ms'), int) and v['installed_ms'] > 0, '/api/vigie : date d\'installation (exécutable)')
    ok(len(v.get('pipelines', [])) == n, f'/api/vigie : {n} chaîne(s)')
    s, _, b = requete(st.url + '/api/vigie/24h')
    j = json.loads(b)
    ok(s == 200 and j.get('step_s') == 300 and j.get('hours') == 24 and isinstance(j.get('points'), list) and j.get('enabled') is True,
       '/api/vigie/24h : pas de 5 min, 24 heures, historiques activés')
    s, _, b = requete(st.url + '/api/vigie/24h?chain=absente')
    ok(s == 200 and json.loads(b)['points'] == [], '/api/vigie/24h?chain=absente : aucun point')
    s, _, b = requete(st.url + '/api/outputs/reconnect', 'POST', b'{}')
    ok(s == 200 and isinstance(json.loads(b).get('reconnected'), int),
       'POST /api/outputs/reconnect : accès direct en local')
    s, _, _ = requete(st.url + '/api/outputs/reconnect', 'POST', b'{}', {'Origin': 'http://127.0.0.2:8123'})
    ok(s == 403, 'POST /api/outputs/reconnect : origine étrangère refusée')


def navigateur(st, neuve, muette=None):
    r = subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-accueil.cjs'), '--station', st.url], cwd=RACINE)
    ok(r.returncode == 0, 'page Accueil dans Chromium')
    for nom in ('fonctions', 'raccourcis', 'mobile', 'premier-reglage', 'demarrage', 'chargement', 'graphiques', 'courbes', 'debranches', 'confirmations', 'depot', 'conseiller', 'calcul'):
        script = RACINE / 'scripts' / f'test-station-vigie-{nom}.cjs'
        r = subprocess.run(['node', str(script), '--station', st.url], cwd=RACINE)
        ok(r.returncode == 0, f'{nom} dans Chromium (données simulées)')
    # Finitions : chaque groupe a sa propre Station d'essai neuve (`neuve()`). Plusieurs essais choisissent le
    # mot de passe de la Station (/api/login/setup) : sur une Station partagée, le second recevait 409 (échec,
    # ou partie de l'essai sautée).
    groupes = [('diagnostics', 'pages Diagnostics', False), ('enregistrements', 'pages Enregistrements', True),
               ('flux', 'pages Flux', False), ('etat', 'pages « État »', False),
               ('rendu-partiel', 'rendu partiel (relectures sans redessin complet, onglet caché)', False)]
    for nom, quoi, dossier in groupes:
        s2 = neuve(diagnostics=nom == 'diagnostics')
        try:
            c = ['node', str(RACINE / 'scripts' / f'test-station-vigie-{nom}.cjs'), '--station', s2.url]
            if dossier:
                c += ['--dossier', str(s2.dir), '--binaire', s2.proc.args[0]]
            s3 = muette() if nom == 'flux' and muette else None
            try:
                if s3:
                    c += ['--muette', s3.url]  # états « vide » sur une Station dont le récepteur n'envoie rien
                ok(subprocess.run(c, cwd=RACINE).returncode == 0, f'{quoi} dans Chromium (Station neuve' + (', Station muette' if s3 else '') + ')')
            finally:
                if s3:
                    s3.arreter()
        finally:
            s2.arreter()


def coquille(st, protegee=False):
    """Pastilles d'alerte, connexion par la page Vigie."""
    c = ['node', str(RACINE / 'scripts' / 'test-station-vigie-coquille.cjs'), '--station', st.url]
    r = subprocess.run(c + (['--protegee', 'oui'] if protegee else []), cwd=RACINE)
    ok(r.returncode == 0, f'coquille dans Chromium{" (lecture protégée)" if protegee else ""}')


def comparer(st, maquettes, jeux):
    for j in jeux:
        d = json.loads((ICI / 'tests' / 'vigie' / f'{j}.json').read_text())
        r = subprocess.run(['node', str(RACINE / 'scripts' / 'vigie-comparer.cjs'), '--maquette', str(Path(maquettes) / d['maquette']),
                            '--page', f'{st.url}/vigie/{d["page"]}', '--donnees', str(ICI / 'tests' / 'vigie' / f'{j}.json'),
                            '--maquettes', str(maquettes), '--feuille', 'vigie.css'], cwd=RACINE)
        ok(r.returncode == 0, f'{j} : conforme à sa maquette (protocole, version 2, septième amendement)')


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur', required=True)
    a.add_argument('--pages', required=True, help='pages.js produit à la construction')
    a.add_argument('--maquettes')
    a.add_argument('--jeu', action='append')
    o = a.parse_args()
    o.station, o.faux_recepteur = os.path.abspath(o.station), os.path.abspath(o.faux_recepteur)
    if o.maquettes:
        # Jeux des pages (tests/vigie/*.json) et des fenêtres (tests/vigie/fenetres/*.json).
        v = ICI / 'tests' / 'vigie'
        jeux = o.jeu or sorted(str(p.relative_to(v).with_suffix('')) for p in [*v.glob('*.json'), *v.glob('fenetres/*.json')])
        st = Station(o.station, o.faux_recepteur, ['toit', 'mat'])
        try:
            comparer(st, o.maquettes, jeux)
        finally:
            st.arreter()
    else:
        ok(subprocess.run([sys.executable, '-I', str(ICI / 'tools' / 'vigie_liens_anciens.py')], cwd=RACINE).returncode == 0,
           'aucune page Vigie ne mène à l\'ancienne interface (hors pages en attente)')
        st = Station(o.station, o.faux_recepteur, ['toit', 'mat'])
        try:
            fichiers_servis(st, o.pages)
            compression(st)
            api(st, 2)
            navigateur(st, lambda diagnostics=False: Station(o.station, o.faux_recepteur, ['toit', 'mat'], diagnostics=diagnostics),
                       lambda: Station(o.station, o.faux_recepteur, ['toit', 'mat'], muette=True))
            coquille(st)
        finally:
            st.arreter()
        ancien_nom_du_hub(o.station)
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-reglages.cjs'), '--station', o.station, '--faux', o.faux_recepteur, '--page', 'reglages.html'], cwd=RACINE).returncode == 0, 'reglages.html dans Chromium')
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-reglages.cjs'), '--station', o.station, '--faux', o.faux_recepteur, '--page', 'reglages-r2.html'], cwd=RACINE).returncode == 0, 'reglages-r2.html dans Chromium')
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-reglages.cjs'), '--station', o.station, '--faux', o.faux_recepteur, '--page', 'reglages-r3.html'], cwd=RACINE).returncode == 0, 'reglages-r3.html dans Chromium')
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-reglages.cjs'), '--station', o.station, '--faux', o.faux_recepteur, '--page', 'reglages-r4.html'], cwd=RACINE).returncode == 0, 'reglages-r4.html dans Chromium')
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-reglages.cjs'), '--station', o.station, '--faux', o.faux_recepteur, '--page', 'reglages-station.html'], cwd=RACINE).returncode == 0, 'reglages-station.html dans Chromium')
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-reglages.cjs'), '--station', o.station, '--faux', o.faux_recepteur, '--page', 'reglages-avance.html'], cwd=RACINE).returncode == 0, 'reglages-avance.html dans Chromium')
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-reglages.cjs'), '--station', o.station, '--faux', o.faux_recepteur, '--page', 'reglages-donnees.html'], cwd=RACINE).returncode == 0, 'reglages-donnees.html dans Chromium')
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-reglages.cjs'), '--station', o.station, '--faux', o.faux_recepteur, '--page', 'reglages-appairage.html'], cwd=RACINE).returncode == 0, 'reglages-appairage.html dans Chromium')
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-acces-local.cjs'),
                           '--station', o.station, '--faux', o.faux_recepteur], cwd=RACINE).returncode == 0,
           'Appairage et protection de la lecture dans Chromium sans cookie initial')
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-session.cjs'),
                           '--station', o.station, '--faux', o.faux_recepteur], cwd=RACINE).returncode == 0,
           'Session absente ou terminée pendant une saisie, premier mot de passe, dépôt masqué')
        ok(subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-reglages.cjs'), '--station', o.station, '--faux', o.faux_recepteur, '--page', 'reglages-etats-vides.html'], cwd=RACINE).returncode == 0, 'reglages-etats-vides.html dans Chromium')
        st = Station(o.station, o.faux_recepteur, ['toit', 'mat'], protegee=True)
        try:
            coquille(st, protegee=True)
        finally:
            st.arreter()
        __import__('runpy').run_path(str(ICI / 'tools' / 'essai_vigie_systeme.py'))['page'](o, 'systeme', Station, requete, ok, RACINE)
        __import__('runpy').run_path(str(ICI / 'tools' / 'essai_vigie_systeme.py'))['page'](o, 'systeme-programme', Station, requete, ok, RACINE)
        __import__('runpy').run_path(str(ICI / 'tools' / 'essai_vigie_systeme.py'))['page'](o, 'systeme-recepteurs', Station, requete, ok, RACINE)
        __import__('runpy').run_path(str(ICI / 'tools' / 'essai_vigie_systeme.py'))['page'](o, 'systeme-maj', Station, requete, ok, RACINE)
        __import__('runpy').run_path(str(ICI / 'tools' / 'essai_vigie_systeme.py'))['page'](o, 'systeme-sauvegardes', Station, requete, ok, RACINE)
        __import__('runpy').run_path(str(ICI / 'tools' / 'essai_vigie_systeme.py'))['page'](o, 'systeme-disques', Station, requete, ok, RACINE)
        __import__('runpy').run_path(str(ICI / 'tools' / 'essai_vigie_systeme.py'))['page'](o, 'systeme-arret', Station, requete, ok, RACINE)
        __import__('runpy').run_path(str(ICI / 'tools' / 'essai_vigie_systeme.py'))['page'](o, 'systeme-etats-vides', Station, requete, ok, RACINE)
        ok(subprocess.run([sys.executable, '-I', str(ICI / 'tools' / 'essai_vigie_maj_hub.py'), '--station', o.station + '-publication'], cwd=RACINE).returncode == 0, 'systeme-maj avec un hub local (accord, Installer, faux paquet signé) dans Chromium')
        ok(subprocess.run([sys.executable, '-I', str(ICI / 'tools' / 'essai_vigie_hub.py'), '--station', o.station, '--faux-recepteur', o.faux_recepteur], cwd=RACINE).returncode == 0,
           'fonctions du hub de l\'ancienne page (correction, conseils, échanges, SSR) et défauts des réglages, avec un hub local, dans Chromium')
        ok(subprocess.run([sys.executable, '-I', str(ICI / 'tools' / 'essai_vigie_restauration.py'), '--station', o.station], cwd=RACINE).returncode == 0,
           'garder et restaurer ses réglages, en service et sur une Station neuve, dans Chromium')
        ok(subprocess.run([sys.executable, '-I', str(ICI / 'tools' / 'essai_vigie_sans_maquette.py'), '--station', o.station, '--faux-recepteur', o.faux_recepteur, '--page', 'demarrage'], cwd=RACINE).returncode == 0, 'démarrage depuis l’accueil dans Chromium')
        ok(subprocess.run([sys.executable, '-I', str(ICI / 'tools' / 'essai_vigie_sans_maquette.py'), '--station', o.station, '--faux-recepteur', o.faux_recepteur, '--page', 'connexion'], cwd=RACINE).returncode == 0, 'connexion.html (sans maquette) dans Chromium')
        ok(subprocess.run([sys.executable, '-I', str(ICI / 'tools' / 'essai_vigie_sans_maquette.py'), '--station', o.station, '--faux-recepteur', o.faux_recepteur, '--page', 'mots-de-passe'], cwd=RACINE).returncode == 0, 'mot de passe d\'origine : accès direct et carte « Mots de passe » dans Chromium')
        ok(subprocess.run([sys.executable, '-I', str(ICI / 'tools' / 'essai_vigie_sans_maquette.py'), '--station', o.station, '--faux-recepteur', o.faux_recepteur, '--page', 'systeme-entretien'], cwd=RACINE).returncode == 0, 'systeme-entretien.html (sans maquette) dans Chromium')
    if ECHECS:
        print(f'{len(ECHECS)} échec(s)')
        sys.exit(1)
    print('essai Vigie de la Station : tout est bon')


if __name__ == '__main__':
    main()
