# SPDX-License-Identifier: AGPL-3.0-or-later
"""Réglage depuis l'Accueil. API locale d'une vraie Station C, tous les ports sont simulés.

Dans le même espace réseau isolé que les autres bancs CLI, sous Linux :
  python3 -I station-cli/banc/reglage_auto.py /chemin/rtkc-station [cas ...]
Sans nom de cas, joue la suite complète. Aucun chemin de périphérique en argument.
"""
import ast
import concurrent.futures
import contextlib
import errno
import http.client
import json
import os
from pathlib import Path
import re
import select
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time


def definitions_cli():
    """Réutilise le simulateur du banc comparatif sans lancer son main ni les autres scénarios."""
    source = Path(__file__).with_name('cli.py')
    arbre = ast.parse(source.read_text(encoding='utf-8'), str(source))
    noms = {'Faux', 'fletcher', 'ubx', 'ksize', 'crc24q', 'rtcm', 'gga_ligne', 'ports_fictifs'}
    arbre.body = [noeud for noeud in arbre.body if getattr(noeud, 'name', '') in noms]
    espace = dict(os=os, time=time, threading=threading)
    exec(compile(arbre, str(source), 'exec'), espace)
    source = source.parents[2] / 'station' / 'controle' / 'detection-service.py'
    arbre = ast.parse(source.read_text(encoding='utf-8'), str(source))
    arbre.body = [noeud for noeud in arbre.body if getattr(noeud, 'name', '') == 'msm7']
    exec(compile(arbre, str(source), 'exec'), espace)
    return type('Banc', (), espace)


Banc = definitions_cli()
ROUTE = '/api/setup/receiver/configure'
MODELES = {'f9p': 'ublox_f9p', 'x20p': 'ublox_x20p', 'um980': 'unicore_um980',
           'um982': 'unicore_um982', 'mosaic': 'septentrio_mosaic'}
IDENTITE = Banc.ubx(10, 4, b'')
VERSION = b'VERSIONA\r\n'
LIF = b'lif, Identification\r\n'
SECRET = 'secret-fictif-du-banc'
CLE_PERIODE = 0x30210001
# Profil brut USB : période, modèle fixe, protocole de sortie, RAWX, SFRBX, PVT, MON-RF.
CLES_USB = {CLE_PERIODE, 0x20110021, 0x10780001, 0x209102A7, 0x20910234, 0x20910009, 0x2091035C}
TYPES = (1005, 1077, 1019, 1087, 1020, 1097, 1046, 1127, 1042, 1230, 1033)


def verifier(ok, detail):
    if not ok:
        raise AssertionError(detail)


def mesures_brutes(vide):
    # Même satellite G05 et même signal L1 C/A que la trame MSM7 du banc de détection.
    secondes = time.time() - 315964800 + 18
    semaine, tow = divmod(secondes, 604800)
    p = struct.pack('<dHbBBB2x', tow, int(semaine), 18, 0 if vide else 1, 1, 1)
    if not vide:
        p += struct.pack('<ddfBBBBHBBBBBB', 2.1e7, 1.1e8, -123., 0, 5, 0, 0, 250, 45, 1, 1, 1, 3, 0)
    return Banc.ubx(2, 0x15, p) + Banc.ubx(2, 0x13, bytes([0, 5, 0, 0, 10, 0, 2, 0]) + bytes(40))


def reponse_version(modele):
    if modele in ('um980', 'um982'):
        port = 'COM1' if modele == 'um980' else 'COM2'
        return (f'#VERSIONA,{port},0,97.0,FINE,2290,375490,0,0,18,813;'
                f'"{modele.upper()}","R4.10Build11833","ff"*a2d9\r\n').encode()
    if modele == 'mosaic':
        return (b'$R: lif, Identification\r\nProduct: mosaic-X5\r\nSerial number: 3081234\r\n'
                b'Firmware version: 4.15.0\r\nUSB1>')
    mod = {'f9p': 'ZED-F9P', 'x20p': 'ZED-X20P'}.get(modele, 'INCONNU')
    charge = b'EXT CORE 1.00'.ljust(30, b'\0') + b'00190000'.ljust(10, b'\0')
    return Banc.ubx(10, 4, charge + f'MOD={mod}'.encode().ljust(30, b'\0'))


class Recepteur(Banc.Faux):
    """Le banc existant traite les commandes. Ce côté du PTY enregistre leur ordre."""

    def __init__(self, modele, cas):
        self.modele, self.cas = modele, cas
        self.trace, self.valeurs, self.erreur = [], {}, None
        self.premier_envoi = threading.Event()
        self.suspendre = threading.Event()
        self.derniere_ecriture = None
        self.identification = VERSION if modele.startswith('um') else LIF if modele == 'mosaic' else IDENTITE
        self.ublox = modele in ('x20p', 'f9p')
        self.autres = b''.join(Banc.rtcm(t) for t in TYPES if t != 1077)
        self.nmea = Banc.gga_ligne(45, 5, 100, 45)
        conduite = {'kind': 'ublox' if self.ublox else 'septentrio' if modele == 'mosaic' else 'unicore',
                    'values': {CLE_PERIODE: 250}}
        if cas == 'refus':
            conduite['refus'] = 0
        if cas == 'lecture-partielle':
            conduite['unknown'] = [CLE_PERIODE]
        if cas == 'sauvegarde-refusee':
            conduite['refus'] = 1
        super().__init__(conduite, pty=True)
        verifier(self.chemin.startswith('/dev/pts/'), 'seul un pseudo-terminal est admis')

    def ecrire(self, data):
        verifier(os.write(self.maitre, data) == len(data), 'réponse incomplète du simulateur')

    def ubx_reglage(self, trame):
        verifier(Banc.fletcher(trame[2:-2]) == trame[-2:], 'somme UBX')
        if trame[2:4] == b'\x06\x8b':
            return 'lecture'
        verifier(trame[2:4] == b'\x06\x8a', 'commande UBX hors profil')
        charge = trame[6:-2]
        verifier(charge[1] in (1, 7), 'couches VALSET')
        ensemble = {}
        suite = charge[4:]
        while suite:
            cle = int.from_bytes(suite[:4], 'little')
            taille = Banc.ksize(cle)
            verifier(cle in CLES_USB and len(suite) >= 4 + taille, f'clé UBX hors profil brut USB {cle:#x}')
            ensemble[cle] = int.from_bytes(suite[4:4 + taille], 'little')
            suite = suite[4 + taille:]
        if charge[1] == 1:
            self.valeurs.update(ensemble)
            return 'réglage'
        if self.cas == 'retour' and 'enregistrement' in self.trace:
            verifier(ensemble == {k: 250 if k == CLE_PERIODE else 0 for k in CLES_USB}, 'valeurs à restaurer')
            return 'restauration'
        verifier(ensemble == self.valeurs and set(ensemble) == CLES_USB, 'couches persistantes différentes du profil vérifié')
        return 'enregistrement'

    def texte_reglage(self, ligne):
        if self.modele.startswith('um'):
            port = b'COM1' if self.modele == 'um980' else b'COM2'
            if ligne == b'SAVECONFIG':
                return 'enregistrement'
            verifier(ligne == b'UNLOG ' + port or re.fullmatch(rb'MODE BASE TIME \d+ 2', ligne) or
                     re.fullmatch(rb'RTCM\d+ ' + port + rb' [0-9.]+', ligne), 'commande Unicore hors profil')
        else:
            verifier(self.modele == 'mosaic', 'commande texte hors profil')
            if ligne == b'exeCopyConfigFile, Current, Boot':
                return 'enregistrement'
            if ligne.startswith((b'login,', b'lgi,')):
                verifier(self.cas == 'utilisateur' and SECRET.encode() in ligne, 'identifiants non sollicités')
                return 'utilisateur'
            verifier(ligne == b'setPVTMode, Static, , auto' or ligne.startswith((
                b'setDataInOut, USB1, ', b'setRTCMv3Output, USB1, ', b'setRTCMv3Interval, ',
                b'setSBFOutput, Stream10, USB1, ')), 'commande mosaic hors profil')
        return 'réglage'

    def commande(self, data):
        if data in (VERSION, LIF, IDENTITE):
            self.trace.append({VERSION: 'VERSIONA', LIF: 'lif', IDENTITE: 'MON-VER'}[data])
            if data == self.identification and self.cas != 'muet':
                if self.cas == 'tardif':
                    self.trace.append('mesures')
                    self.ecrire(Banc.msm7(int(time.time())) + reponse_version(self.modele))
                else:
                    self.ecrire(reponse_version(self.modele))
            return
        etape = self.ubx_reglage(data) if data.startswith(b'\xb5\x62') else self.texte_reglage(data[:-2])
        self.trace.append(etape)
        if etape == 'réglage':
            self.premier_envoi.set()
            if self.cas == 'debranche':
                os.close(self.maitre)
                del self.maitre
                return
            if self.cas == 'utilisateur' and 'utilisateur' not in self.trace:
                self.ecrire(b'$R? setPVTMode: Not Authorized (login first)\r\n')
                return
            self.derniere_ecriture = time.monotonic()
        verifier(self.traiter(data, self.ecrire) == b'', 'commande non consommée par le banc CLI')

    def lecture(self, tampon):
        while tampon:
            if tampon[0] == 0xb5:
                if len(tampon) < 6:
                    break
                fin = 8 + int.from_bytes(tampon[4:6], 'little')
                if len(tampon) < fin:
                    break
            else:
                if b'\r\n' not in tampon:
                    break
                fin = tampon.index(b'\r\n') + 2
            self.commande(tampon[:fin])
            tampon = tampon[fin:]
        return tampon

    def pty(self):
        # Le maître reste ouvert entre l'écoute passive, la maintenance et la relance.
        self.tampon = b''
        prochaine = 0
        try:
            while not self.fini and hasattr(self, 'maitre'):
                if select.select([self.maitre], [], [], 0.04)[0]:
                    try:
                        data = os.read(self.maitre, 4096)
                    except OSError as exc:
                        if exc.errno != errno.EIO:  # EIO tant que l'esclave est fermé
                            raise
                        time.sleep(0.03)
                        continue
                    self.recu.append(data)
                    self.tampon = self.lecture(self.tampon + data)
                    continue
                instant = time.monotonic()
                if instant < prochaine:
                    continue
                prochaine = instant + 0.2
                regle = self.derniere_ecriture is not None and instant - self.derniere_ecriture > 0.35
                if self.cas in ('deja', 'sans-clic') or (self.cas == 'lent' and not self.suspendre.is_set()) or (
                        regle and self.cas not in ('sans-mesures', 'refus', 'arret')):
                    vide = self.cas == 'rawx-vide'
                    self.ecrire(mesures_brutes(vide) if self.ublox else Banc.msm7(int(time.time())) + self.autres)
                    marque = 'époque vide' if vide else 'mesures'
                    if marque not in self.trace:
                        self.trace.append(marque)
                elif self.cas in ('nmea', 'sans-mesures'):
                    self.ecrire(self.nmea)
        except Exception as exc:
            self.erreur = exc

    def controler(self):
        if self.erreur:
            raise self.erreur
        verifier(not self.tampon, 'commande incomplète reçue')
        verifier('enregistrement' not in self.trace or (
            'mesures' in self.trace and self.trace.index('mesures') < self.trace.index('enregistrement')),
            'persistance sans mesures')

    def silence(self):
        self.controler()
        verifier(not self.recu, 'octets de commande reçus sans accord ou malgré les mesures')

    def succes(self, bilan, dossier):
        self.controler()
        verifier(bilan['completed'] is True and bilan['persist'] is True, 'réglage non enregistré')
        verifier(bilan['model'] == MODELES[self.modele], f"modèle {bilan.get('model')}")
        attendu = ['VERSIONA']
        if not self.modele.startswith('um'):
            attendu.append('lif')
        if self.ublox:
            attendu.append('MON-VER')
        verifier([x for x in self.trace if x in ('VERSIONA', 'lif', 'MON-VER')] == attendu, 'ordre des requêtes de modèle')
        verifier(self.trace.index('réglage') < self.trace.index('mesures') and self.trace.count('enregistrement') == 1,
                 'réglage, mesures puis un enregistrement attendus')
        if self.ublox:
            verifier(self.trace.index('lecture') < self.trace.index('réglage'), 'réglages antérieurs non lus')
            verifier(self.valeurs[0x209102A7] == self.valeurs[0x20910234] == 1, 'RAWX et SFRBX attendus')
            nom = bilan['backup']
            verifier(nom and Path(nom).name == nom and nom.startswith('ubx-config-avant-'), 'copie u-blox absente')
            document = json.loads((dossier / nom).read_text(encoding='utf-8'))
            avant = {v['key']: v['value'] for v in document['values']}
            attendu = {k: 250 if k == CLE_PERIODE else 0 for k in CLES_USB}
            verifier(document['kind'] == 'ublox_config_backup' and avant == attendu,
                     'les valeurs initiales ne sont pas toutes conservées')
        else:
            verifier(bilan['backup'] is None, 'copie inexistante annoncée')
        v = bilan['verification']
        verifier(bilan['satellites'] == 1 and v['ok'] is True, 'une observation du GPS G05 attendue')
        verifier(v['ubx_rawx'] > 0 if self.ublox else v['types'].get('1077'), 'aucune observation vérifiée')


def requete(port, chemin, donnees=None, jeton=None, relais=False, texte_brut=False):
    connexion = http.client.HTTPConnection('127.0.0.1', port, timeout=90)
    entetes = {'Origin': f'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}
    if jeton:
        entetes['X-Setup-Code'] = jeton
    if relais:
        entetes['Forwarded'] = 'for=127.0.0.1'
    try:
        corps = None if donnees is None else json.dumps(donnees).encode()
        connexion.request('GET' if corps is None else 'POST', chemin, body=corps, headers=entetes)
        rep = connexion.getresponse()
        texte = rep.read()
        verifier(SECRET.encode() not in texte, 'mot de passe révélé dans la réponse')
        return rep.status, texte if texte_brut else json.loads(texte)
    finally:
        connexion.close()


def arreter(proc):
    if proc.poll() is None:
        proc.terminate()
    try:
        proc.wait(timeout=25)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
        raise
    verifier(proc.returncode == 0, f'arrêt inattendu de la Station {proc.returncode}')


@contextlib.contextmanager
def station(programme, dossier, port):
    chemin = dossier / 'station.toml'
    contenu = chemin.read_bytes()
    env = {k: os.environ[k] for k in ('PATH', 'LANG', 'LD_LIBRARY_PATH', 'ASAN_OPTIONS', 'UBSAN_OPTIONS') if k in os.environ}
    env.update(STATION_CONFIG=str(chemin), HOME=str(dossier))
    Banc.ports_fictifs(env, str(dossier))
    journal = dossier / 'journal'
    with journal.open('ab') as log:
        proc = subprocess.Popen([programme, '--config', str(chemin)], cwd=dossier, env=env,
                                stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        try:
            fin = time.monotonic() + 30
            while proc.poll() is None and time.monotonic() < fin:
                try:
                    with socket.create_connection(('127.0.0.1', port), 0.3):
                        break
                except OSError:
                    time.sleep(0.05)
            else:
                raise RuntimeError('démarrage impossible')
            yield proc
        finally:
            if proc.poll() is None:
                arreter(proc)
            verifier(proc.returncode == 0, f'Station arrêtée avec le code {proc.returncode}')
            verifier(chemin.read_bytes() == contenu, 'configuration ou position modifiée')
            brut = journal.read_bytes()
            verifier(SECRET.encode() not in brut, 'mot de passe dans le journal')
            verifier(b'AddressSanitizer' not in brut and b'runtime error:' not in brut, 'diagnostic mémoire')


def erreur(rep, code, statut=None):
    st, v = rep
    verifier((st == statut if statut else 400 <= st < 600) and v.get('code') == code, (code, st, v.get('code')))


def interroger(proc, port, rx, demande, token):
    def action():
        return requete(port, ROUTE, demande, token)

    if rx.cas not in ('double', 'arret'):
        return action()
    with concurrent.futures.ThreadPoolExecutor(max_workers=1) as groupe:
        clic = groupe.submit(action)
        verifier(rx.premier_envoi.wait(25), 'aucun réglage temporaire avant la deuxième action')
        if rx.cas == 'double':
            erreur(action(), 'busy', 409)
            return clic.result()
        arreter(proc)
        try:
            st, v = clic.result()
        except (ConnectionError, http.client.RemoteDisconnected):
            return None
        verifier(st != 200 or not v.get('completed'), 'succès après interruption')
        return None


def epreuve(proc, port, rx, autre, dossier):
    cas = rx.cas
    entree = {'kind': 'serial', 'device': rx.chemin, 'baud': 115200}
    demande = {'input': entree, 'confirm': True}
    if rx.ublox and cas != 'port':
        demande['port'] = 'usb'
    if cas == 'sans-clic':
        time.sleep(2)
        verifier('mesures' in rx.trace, 'port du récepteur déjà réglé non lu')
        rx.silence()
        return
    if cas == 'lent':
        fin = time.monotonic() + 10
        while True:
            code, etat = requete(port, '/api/status')
            if code == 200 and '1077' in etat['pipelines'][0].get('types', {}):
                break
            verifier(time.monotonic() < fin, 'mesure initiale absente')
            time.sleep(.2)
        rx.suspendre.set()
        rx.silence()
    ouverture = {'pipeline': 'base', 'input': 0}
    if cas == 'garde':
        erreur(requete(port, ROUTE, demande), 'maintenance_closed', 403)
        erreur(requete(port, '/api/maintenance/open', ouverture, relais=True), 'login_setup_required', 401)
    st, v = requete(port, '/api/maintenance/open', ouverture)
    verifier(st == 200 and v.get('token'), ('maintenance', st, v.get('code')))
    token = v['token']
    time.sleep(0.25)
    rx.silence()
    if cas == 'garde':
        erreur(requete(port, ROUTE, demande), 'setup_code', 403)
        erreur(requete(port, ROUTE, demande, token, relais=True), 'login_setup_required', 401)
        erreur(requete(port, ROUTE, dict(demande, confirm=False), token), 'not_confirmed', 400)
        autre_debit = dict(entree, baud=9600)
        erreur(requete(port, ROUTE, dict(demande, input=autre_debit), token), 'port_not_in_maintenance', 403)
        autre_entree = dict(entree, device=autre.chemin)
        erreur(requete(port, ROUTE, dict(demande, input=autre_entree), token), 'port_not_in_maintenance', 403)
        for option in ({'model': 'um980'}, {'persist': True}, {'rate_hz': 5}, {'uart_baud': 9600}):
            rep = requete(port, ROUTE, dict(demande, **option), token, texte_brut=True)
            verifier(rep == (422, b'Failed to deserialize the JSON body into the target type'), option)
        autre.silence()
        rx.silence()
        return
    rep = interroger(proc, port, rx, demande, token)
    rx.controler()
    if cas == 'arret':
        verifier('réglage' in rx.trace and 'enregistrement' not in rx.trace, 'arrêt sans mesure')
        return
    st, v = rep
    if cas in ('deja', 'lent'):
        verifier(st == 200 and v.get('already') is True and not v.get('persist'), (st, v.get('code')))
        verifier('mesures' in rx.trace, 'mesures non émises')
        rx.silence()
    elif cas == 'tardif':
        verifier(st == 200 and v.get('already') is True and not v.get('persist'), (st, v.get('code')))
        verifier(rx.trace == ['VERSIONA', 'mesures'], rx.trace)
    elif cas == 'lecture-partielle':
        erreur(rep, 'backup_failed', 502)
        verifier('lecture' in rx.trace and 'réglage' not in rx.trace and not v['backup'], rx.trace)
    elif cas == 'sauvegarde-refusee':
        erreur(rep, 'save_failed', 502)
        verifier(not v['persist'] and v['backup'] and rx.trace[-2:] == ['mesures', 'enregistrement'], rx.trace)
    elif cas in ('muet', 'inconnu', 'port'):
        erreur(rep, 'port_required' if cas == 'port' else 'unknown_model', 422)
        verifier(rx.trace == ['VERSIONA', 'lif', 'MON-VER'], 'identification seule attendue')
    elif cas in ('sans-mesures', 'rawx-vide'):
        erreur(rep, 'no_measurements', 422)
        verifier('réglage' in rx.trace and 'enregistrement' not in rx.trace and not v.get('persist'), 'persistance indue')
        verifier(v['satellites'] == 0 and v['verification']['ok'] is False, 'satellite fictif compté')
        if cas == 'rawx-vide':
            verifier('époque vide' in rx.trace and v['verification']['ubx_rawx'] > 0, 'pas de trame RAWX vide')
    elif cas in ('refus', 'debranche'):
        verifier('réglage' in rx.trace and 'enregistrement' not in rx.trace, 'persistance après échec')
        codes = ('command_refused',) if cas == 'refus' else ('receiver',)
        verifier(st == 502 and v['code'] in codes and v['completed'] is False and v['persist'] is False, (st, v.get('code')))
    else:
        if cas == 'utilisateur':
            erreur(rep, 'login_required_mosaic', 403)
            verifier(v['unauthorized'] is True and v['persist'] is False, 'identifiants demandés après un refus')
            verifier('utilisateur' not in rx.trace and 'enregistrement' not in rx.trace, 'connexion spontanée')
            rx.trace.clear()
            demande['login'] = {'user': 'base', 'password': SECRET}
            st, v = requete(port, ROUTE, demande, token)
            verifier('utilisateur' in rx.trace, 'identifiants non employés')
        verifier(st == 200, (st, v.get('code'), v.get('error')))
        rx.succes(v, dossier)
        if cas == 'retour':
            retour = {'input': entree, 'backup': v['backup'], 'confirm': True, 'persist': True}
            code, verif = requete(port, '/api/setup/receiver/restore', retour, token)
            verifier(code == 200 and verif['completed'] and verif['conform'], 'retour non confirmé')
            verifier(rx.trace[-3:] == ['lecture', 'restauration', 'lecture'], rx.trace)
            verifier(rx.values[CLE_PERIODE] == 250, 'période initiale non retrouvée')
    print(f'  HTTP {st} {v.get("code") or v.get("model") or ""}', flush=True)


def scenario(programme, cas, modele):
    with contextlib.ExitStack() as ressources:
        tmp = ressources.enter_context(tempfile.TemporaryDirectory(prefix='station-reglage-'))
        dossier = Path(tmp) / 'station'
        dossier.mkdir()
        rx = Recepteur(modele, cas)
        ressources.callback(rx.fin)
        autre = None
        if cas == 'garde':
            autre = Recepteur('um980', 'garde')
            ressources.callback(autre.fin)
        with socket.socket() as s:
            s.bind(('127.0.0.1', 0))
            port = s.getsockname()[1]
        cfg = dossier / 'station.toml'
        with cfg.open('x', encoding='utf-8') as f:
            actif = 'true' if cas in ('sans-clic', 'lent') else 'false'
            f.write(f'version = 1\n[station]\nname = "Banc"\n[api]\nlisten = "127.0.0.1:{port}"\n'
                    f'[[pipeline]]\nid = "base"\nenabled = {actif}\n')
            for cible in ([rx, autre] if autre else [rx]):
                f.write(f'[[pipeline.input]]\nkind = "serial"\ndevice = "{cible.chemin}"\nbaud = 115200\n')
        cfg.chmod(0o600)
        try:
            with station(programme, dossier, port) as proc:
                epreuve(proc, port, rx, autre, dossier)
            rx.controler()
            if cas == 'arret':
                taille = len(rx.recu)
                with station(programme, dossier, port):
                    time.sleep(2)
                verifier(len(rx.recu) == taille and 'enregistrement' not in rx.trace, 'réglage rejoué après relance')
                rx.controler()
        finally:
            print(f'  {sum(map(len, rx.recu))} octets reçus, événements {rx.trace}', flush=True)


CAS = {**{k: k for k in MODELES}, 'garde': 'um980', 'sans-clic': 'um980', 'deja': 'x20p', 'nmea': 'um980',
       'muet': 'muet', 'inconnu': 'inconnu', 'port': 'x20p', 'refus': 'f9p', 'debranche': 'um980',
       'arret': 'um980', 'double': 'um982', 'sans-mesures': 'um980', 'rawx-vide': 'f9p', 'utilisateur': 'mosaic',
       'retour': 'x20p', 'tardif': 'um980', 'lent': 'um980', 'lecture-partielle': 'f9p', 'sauvegarde-refusee': 'x20p'}


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    if {n for i, n in socket.if_nameindex()} != {'lo'}:
        sys.exit("Réseau isolé requis. Lancer make test-reglage-recepteur.")
    programme = str(Path(sys.argv[1]).resolve(strict=True))
    selection = sys.argv[2:] or list(CAS)
    invalide = set(selection) - CAS.keys()
    if invalide:
        sys.exit(f'Cas inconnus {sorted(invalide)}. Choisir parmi {list(CAS)}')
    echecs = []
    for cas in selection:
        print(f'Essai {cas}', flush=True)
        try:
            scenario(programme, cas, CAS[cas])
        except Exception as exc:
            print(f'ÉCHEC {cas} : {exc!r}', flush=True)
            echecs.append(cas)
    if echecs:
        sys.exit(f'Échecs {echecs}')
    print(f'Réglage sur pseudo-terminaux, {len(selection)} scénarios réussis')


if __name__ == '__main__':
    main()
