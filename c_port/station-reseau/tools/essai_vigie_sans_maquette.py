#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Pages Vigie SANS MAQUETTE de la Station C, de bout en bout, sur 127.0.0.1 seulement : aucun vrai
récepteur, aucun hub, aucun caster, jamais le serveur d’essai ni le poste d’essai.

Pages : demarrage (depuis l'Accueil), connexion (fenêtre du mot de passe), systeme-entretien (entretien et
micrologiciel des récepteurs). Et mots-de-passe : Station encore au mot de passe d'origine (sans rappel sur
l'Accueil ni dans Système, carte « Mots de passe »).

- Station « en service » : la vraie Station C, avec quatre récepteurs SIMULÉS LOCAUX (faux_recepteur,
  flux RTCM ; doublure Septentrio --simulate-septentrio, qui attend un fichier de micrologiciel fictif
  écrit ici ; doublure u-blox --simulate-ublox ; faux GGA de ce script, position fictive) ; relancée comme par le service quand elle s'arrête.
- Station neuve : la vraie Station C sans configuration, un faux récepteur
  RTCM, la doublure u-blox, le faux GGA et un faux caster NTRIP (ce script, 127.0.0.1) pour « Essayer la connexion ».
- HTTP sans navigateur : /vigie/ servi dès le premier démarrage (fichiers, redirection, 404, 405, politique).
- Dans Chromium : scripts/test-station-vigie-sans-maquette.cjs (chaque fonction, relue à l'API ; contrôle
  de style ; accessibilité ; captures si --captures).

Le mot de passe d'essai est factice (exception étroite dans .gitleaks.toml).

Usage : essai_vigie_sans_maquette.py --station BIN --faux-recepteur BIN --page NOM [--captures DOSSIER]
        essai_vigie_sans_maquette.py --station BIN --faux-recepteur BIN --servir (essai à la main)
"""
import argparse
import base64
import hashlib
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
POLITIQUE = ("default-src 'none'; script-src 'self'; script-src-attr 'none'; style-src 'self'; style-src-elem 'self'; "
             "style-src-attr 'unsafe-inline'; img-src 'self'; connect-src 'self'; font-src 'self'; frame-ancestors 'none'; "
             "base-uri 'none'; form-action 'none'")
MDP_ESSAI = 'essai-vigie-sans-maquette'                # factice, exception .gitleaks.toml
SOURCE_ESSAI = 'source-factice-essai'                  # mot de passe de source du faux caster, factice
FIRMWARE = bytes((i * 7 + 3) & 0xFF for i in range(6000))   # micrologiciel fictif de la doublure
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
    h = {'content-type': 'application/json'} if corps is not None else {}
    h.update(entetes or {})
    r = urllib.request.Request(url, method=methode, data=corps, headers=h)
    try:
        with OUVRIR.open(r, timeout=30) as rep:
            return rep.status, {k.lower(): v for k, v in rep.headers.items()}, rep.read()
    except urllib.error.HTTPError as e:
        return e.code, {k.lower(): v for k, v in e.headers.items()}, e.read()


def environ(d):
    e = {k: v for k, v in os.environ.items() if not k.startswith(('STATION_', 'RUST_', 'RTKC_'))}
    e['HOME'] = str(d)
    for cle, nom in [('STATION_DEV_DIR', 'dev'), ('STATION_SYS_DIR', 'sys'), ('STATION_SERIAL_BY_ID', 'dev/serial/by-id'),
                     ('STATION_SERIAL_BY_PATH', 'dev/serial/by-path')]:
        (d / nom).mkdir(parents=True, exist_ok=True)
        e[cle] = str(d / nom)
    # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
    e['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
    return e


def attendre_port(port, delai=20):
    fin = time.time() + delai
    while time.time() < fin:
        try:
            with socket.create_connection(('127.0.0.1', port), timeout=0.5):
                return True
        except OSError:
            time.sleep(0.1)
    return False


class Processus:
    def __init__(self):
        self.procs = []

    def lancer(self, args, **k):
        p = subprocess.Popen(args, **k)
        self.procs.append(p)
        return p

    def arreter(self):
        for p in reversed(self.procs):
            if p.poll() is None:
                p.send_signal(signal.SIGTERM)
                try:
                    p.wait(10)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()


def empreinte_origine():
    """Fichier secrets/ui-password d'une Station encore au mot de passe d'origine (« admin »)."""
    sel = os.urandom(16)
    h = hashlib.pbkdf2_hmac('sha256', b'admin', sel, 100000)
    return f'pbkdf2-sha256$100000${base64.b64encode(sel).decode()}${base64.b64encode(h).decode()}\n'


class Service(Processus):
    """La Station C en service : récepteurs « toit » (faux RTCM), « sept » (doublure Septentrio), « ubx »
    (doublure u-blox) et « pos » (faux GGA)."""

    def __init__(self, binaire, faux, origine=False):
        super().__init__()
        self.dir = Path(tempfile.mkdtemp(prefix='essai-vigie-sm-'))
        if origine:
            (self.dir / 'secrets').mkdir(mode=0o700)
            (self.dir / 'secrets' / 'ui-password').write_text(empreinte_origine())
            (self.dir / 'secrets' / 'ui-password').chmod(0o600)
        self.port = port_libre()
        self.url = f'http://127.0.0.1:{self.port}'
        self.journal = open(self.dir / 'station.log', 'wb')
        self.gga = FauxGga()
        self.gga.start()
        self.fin = False
        try:
            toml = ['[station]', 'name = "Essai sans maquette"', '', '[api]', f'listen = "127.0.0.1:{self.port}"', '']
            entrees = []
            pr = port_libre()
            self.lancer([faux, 'rtcm', '12471', str(pr)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            entrees.append(('toit', pr))
            (self.dir / 'essai.suf').write_bytes(FIRMWARE)
            ps, pu = port_libre(), port_libre()
            self.lancer([binaire, '--simulate-septentrio', f'127.0.0.1:{ps}', str(self.dir / 'essai.suf'), '4.14.4', '4.15.1'],
                        cwd=self.dir, env=environ(self.dir), stdout=self.journal, stderr=subprocess.STDOUT)
            self.lancer([binaire, '--simulate-ublox', f'127.0.0.1:{pu}'], cwd=self.dir, env=environ(self.dir),
                        stdout=self.journal, stderr=subprocess.STDOUT)
            attendre_port(ps)
            attendre_port(pu)
            entrees += [('sept', ps), ('ubx', pu)]
            entrees.append(('pos', self.gga.port))
            for cid, p in entrees:
                pc = port_libre()
                toml += ['[[pipeline]]', f'id = "{cid}"', '[[pipeline.input]]', 'kind = "tcp"', f'address = "127.0.0.1:{p}"',
                         '[[pipeline.output]]', 'kind = "ntrip_caster"', f'listen = "127.0.0.1:{pc}"', f'mountpoint = "{cid.upper()}"', '']
            (self.dir / 'station.toml').write_text('\n'.join(toml))
            self.binaire = binaire
            self.proc = self.lancer([binaire, '--config', str(self.dir / 'station.toml')], cwd=self.dir, env=environ(self.dir),
                                    stdout=self.journal, stderr=subprocess.STDOUT)
            # Comme le service (Restart=always) : la Station qui s'arrête après un changement de réglages
            # (« la station redémarre ») est relancée.
            threading.Thread(target=self.surveiller, daemon=True).start()
            for _ in range(150):
                try:
                    if requete(self.url + '/api/status')[0] == 200:
                        break
                except OSError:
                    pass
                time.sleep(0.2)
            else:
                raise SystemExit('la Station ne répond pas : ' + (self.dir / 'station.log').read_text(errors='replace')[-2000:])
        except BaseException:
            self.fermer()
            raise

    def surveiller(self):
        while not self.fin:
            if self.proc.poll() is not None:
                time.sleep(1)
                if self.fin:
                    return
                env = environ(self.dir)
                if hasattr(self, 'pid_fichier'):
                    env['STATION_LISTEN'] = f'127.0.0.1:{self.port}'
                self.proc = self.lancer([self.binaire, '--config', str(self.dir / 'station.toml')], cwd=self.dir,
                                        env=env, stdout=self.journal, stderr=subprocess.STDOUT)
                if hasattr(self, 'pid_fichier'):
                    self.pid_fichier.write_text(str(self.proc.pid))
            time.sleep(0.2)

    def fermer(self):
        self.fin = True
        self.arreter()
        self.gga.fermer()
        self.journal.close()
        shutil.rmtree(self.dir, ignore_errors=True)


def gga(t):
    """Phrase NMEA GGA d'une position FICTIVE (aucune vraie station : 46°30' N, 2°30' E, 150 m)."""
    c = f'GPGGA,{time.strftime("%H%M%S", time.gmtime(t))}.00,4630.0000,N,00230.0000,E,1,12,0.8,150.000,M,47.000,M,,'
    x = 0
    for b in c.encode():
        x ^= b
    return f'${c}*{x:02X}\r\n'.encode()


class FauxGga(threading.Thread):
    """Récepteur SIMULÉ LOCAL qui donne sa position en NMEA GGA (5 par seconde), pour la mesure de la
    position (démarrage et entretien) : le faux RTCM et les doublures n'envoient pas de position."""

    def __init__(self):
        super().__init__(daemon=True)
        self.s = socket.socket()
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.s.bind(('127.0.0.1', 0))
        self.s.listen(8)
        self.port = self.s.getsockname()[1]

    def run(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            threading.Thread(target=self.servir, args=(c,), daemon=True).start()

    @staticmethod
    def servir(c):
        with c:
            try:
                while True:
                    c.sendall(gga(time.time()))
                    time.sleep(0.2)
            except OSError:
                return

    def fermer(self):
        self.s.close()


class FauxCaster(threading.Thread):
    """Faux caster NTRIP sur 127.0.0.1 (« Essayer la connexion ») : v2 (POST, Basic) et v1 (SOURCE).
    Accepte le point de montage ESSAI avec le mot de passe de source factice, refuse le reste."""

    def __init__(self):
        super().__init__(daemon=True)
        self.s = socket.socket()
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.s.bind(('127.0.0.1', 0))
        self.s.listen(8)
        self.port = self.s.getsockname()[1]
        self.vus = []

    def run(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            with c:
                c.settimeout(5)
                d = b''
                try:
                    while b'\r\n\r\n' not in d and b'\n\n' not in d and len(d) < 8192:
                        x = c.recv(4096)
                        if not x:
                            break
                        d += x
                except OSError:
                    continue
                t = d.decode('latin-1')
                self.vus.append(t.split('\r\n')[0])
                bon = False
                if t.startswith('POST /ESSAI '):
                    m = re.search(r'(?im)^authorization: basic (\S+)', t)
                    bon = bool(m) and base64.b64decode(m.group(1)).decode(errors='replace').endswith(':' + SOURCE_ESSAI)
                    rep = b'HTTP/1.1 200 OK\r\nNtrip-Version: Ntrip/2.0\r\n\r\n' if bon else b'HTTP/1.1 401 Unauthorized\r\n\r\n'
                elif t.startswith('SOURCE '):
                    bon = t.startswith(f'SOURCE {SOURCE_ESSAI} /ESSAI') or t.startswith(f'SOURCE {SOURCE_ESSAI} ESSAI')
                    rep = b'ICY 200 OK\r\n\r\n' if bon else b'ERROR - Bad Password\r\n'
                else:
                    rep = b'HTTP/1.1 404 Not Found\r\n\r\n'
                try:
                    c.sendall(rep)
                    time.sleep(0.3)
                except OSError:
                    pass

    def fermer(self):
        self.s.close()


class Neuve(Processus):
    """La Station C dès le premier démarrage sans configuration."""

    def __init__(self, binaire, faux):
        super().__init__()
        self.dir = Path(tempfile.mkdtemp(prefix='essai-vigie-sm-neuve-'))
        self.port = port_libre()
        self.url = f'http://127.0.0.1:{self.port}'
        self.binaire, self.fin = binaire, False
        self.config = self.dir / 'station.toml'
        self.journal_chemin = self.dir / 'neuve.log'
        self.journal = open(self.journal_chemin, 'wb')
        self.caster = FauxCaster()
        self.caster.start()
        self.gga = FauxGga()
        self.gga.start()
        try:
            self.rtcm = port_libre()
            self.lancer([faux, 'rtcm', '12473', str(self.rtcm)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            self.ubx = port_libre()
            self.lancer([binaire, '--simulate-ublox', f'127.0.0.1:{self.ubx}'], cwd=self.dir, env=environ(self.dir),
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            attendre_port(self.rtcm)
            attendre_port(self.ubx)
            e = environ(self.dir)
            e['STATION_LISTEN'] = f'127.0.0.1:{self.port}'
            self.proc = self.lancer([binaire, '--config', str(self.config)], cwd=self.dir, env=e, stdout=self.journal,
                                    stderr=subprocess.STDOUT)
            for _ in range(150):
                if attendre_port(self.port, 1) and requete(self.url + '/api/status')[0] == 200:
                    self.pid_fichier = self.dir / 'service-essai.pid'
                    self.pid_fichier.write_text(str(self.proc.pid))
                    threading.Thread(target=Service.surveiller, args=(self,), daemon=True).start()
                    break
                time.sleep(0.2)
            else:
                raise SystemExit("la Station ne répond pas : " + self.journal_chemin.read_text(errors='replace')[-2000:])
        except BaseException:
            self.fermer()
            raise

    def fermer(self):
        self.fin = True
        self.arreter()
        self.caster.fermer()
        self.gga.fermer()
        self.journal.close()
        shutil.rmtree(self.dir, ignore_errors=True)


def http_neuve(a):
    """/vigie/ dès le premier démarrage (route propre au C)."""
    vigie = ICI / 'vigie'
    for f in sorted(vigie.iterdir()):
        if f.suffix not in ('.html', '.js', '.css'):
            continue
        s, h, b = requete(f'{a.url}/vigie/{f.name}')
        bon = s == 200 and b == f.read_bytes() and h.get('x-content-type-options') == 'nosniff'
        if f.suffix == '.html':
            bon = bon and h.get('content-security-policy') == POLITIQUE and h.get('x-frame-options') == 'DENY'
        ok(bon, f'neuve : /vigie/{f.name} servi octet pour octet')
    for nom in ('', '/'):
        s, h, _ = requete(f'{a.url}/vigie{nom}')
        ok(s == 302 and h.get('location') == '/vigie/accueil.html', f"neuve : /vigie{nom} mène à l'accueil")
    for nom in ('absent.html', '../station.toml', 'Mise-en-route.html'):
        ok(requete(f'{a.url}/vigie/{nom}')[0] == 404, f'neuve : /vigie/{nom} : 404')
    ok(requete(f'{a.url}/vigie/mise-en-route.html', 'POST', b'{}')[0] == 405, 'assistant : POST /vigie/mise-en-route.html : 405')
    for chemin in ('/', '/vigie/mise-en-route.html'):
        for m in ('GET', 'HEAD'):
            s, h, b = requete(a.url + chemin, m)
            ok(s == 302 and h.get('location') == '/vigie/accueil.html' and h.get('cache-control') == 'no-store' and b == b'',
               f"neuve : {m} {chemin} mène à l'accueil")
    s, _, b = requete(f'{a.url}/api/status')
    etat = json.loads(b)
    ok(s == 200 and etat.get('pipelines') == [] and etat.get('logged_in') and etat.get('local_access'),
       'neuve : aucune chaîne et accès local direct')
    vigie = json.loads(requete(a.url + '/api/vigie')[2])
    ok(vigie.get('demarrage', {}).get('masque') is False, 'neuve : premiers réglages proposés')


def navigateur(page, quoi, captures, **k):
    args = ['node', str(RACINE / 'scripts' / 'test-station-vigie-sans-maquette.cjs'), '--page', page]
    for c, v in k.items():
        args += ['--' + c.replace('_', '-'), str(v)]
    if captures:
        args += ['--captures', captures]
    r = subprocess.run(args, cwd=RACINE)
    ok(r.returncode == 0, f'{page} dans Chromium ({quoi})')


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur', required=True)
    a.add_argument('--page', choices=['demarrage', 'connexion', 'mots-de-passe', 'systeme-entretien'])
    a.add_argument('--captures')
    a.add_argument('--servir', action='store_true')
    o = a.parse_args()
    o.station, o.faux_recepteur = os.path.abspath(o.station), os.path.abspath(o.faux_recepteur)
    if o.servir:
        st, asst = Service(o.station, o.faux_recepteur), Neuve(o.station, o.faux_recepteur)
        print(json.dumps({'service': st.url, 'demarrage': asst.url, 'rtcm': asst.rtcm, 'ubx': asst.ubx, 'gga': asst.gga.port,
                          'caster': asst.caster.port, 'dossier': str(st.dir)}), flush=True)
        signal.signal(signal.SIGTERM, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt))
        try:
            signal.pause()
        except KeyboardInterrupt:
            pass
        st.fermer()
        asst.fermer()
        return
    if o.page == 'demarrage':
        asst = Neuve(o.station, o.faux_recepteur)
        try:
            http_neuve(asst)
            pid = asst.proc.pid
            navigateur('demarrage', 'démarrage sans configuration', o.captures, station=asst.url, rtcm=asst.rtcm,
                       ubx=asst.ubx, gga=asst.gga.port, caster=asst.caster.port, config=asst.config, pid=asst.pid_fichier, mdp_source=SOURCE_ESSAI)
            ok(asst.proc.pid != pid and asst.proc.poll() is None, 'neuve : relancée après les premiers réglages')
            reg = json.loads(requete(asst.url + '/api/settings')[2])
            ok(len(reg['pipelines']) == 1, 'neuve : premier récepteur conservé après redémarrage')
            ok(any(r.startswith('POST /ESSAI ') for r in asst.caster.vus) and any(r.startswith('SOURCE ') for r in asst.caster.vus),
               'neuve : tentatives NTRIP v2 et v1 reçues par le faux caster local')
        finally:
            asst.fermer()
    else:
        st = Service(o.station, o.faux_recepteur, origine=o.page == 'mots-de-passe')
        try:
            navigateur(o.page, 'Station en service', o.captures, station=st.url, mdp=MDP_ESSAI, dossier=st.dir)
        finally:
            st.fermer()
    if ECHECS:
        print(f'{len(ECHECS)} échec(s)')
        sys.exit(1)
    print(f'essai Vigie {o.page} : tout est bon')


if __name__ == '__main__':
    main()
