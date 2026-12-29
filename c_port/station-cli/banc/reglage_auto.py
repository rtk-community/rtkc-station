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
import fcntl
import http.client
import json
import os
from pathlib import Path
import re
import select
import socket
import runpy
import struct
import subprocess
import sys
import tempfile
import threading
import time

_ports = runpy.run_path(os.path.join(os.path.dirname(__file__), "ports.py"))
port_libre = _ports["port_libre"]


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
UNIQID = Banc.ubx(0x27, 0x03, b'')
VERSION = b'VERSIONA\r\n'
LIF = b'lif, Identification\r\n'
SECRET = 'secret-fictif-du-banc'
CLE_PERIODE = 0x30210001
# Profil brut USB : période, modèle fixe, protocole de sortie, RAWX, SFRBX, PVT, MON-RF.
CLES_USB = {CLE_PERIODE, 0x20110021, 0x10780001, 0x209102A7, 0x20910234, 0x20910009, 0x2091035C}
CLES_UART1 = {CLE_PERIODE, 0x20110021, 0x10740001, 0x209102A5, 0x20910232, 0x20910007, 0x2091035A}
TYPES = (1005, 1077, 1019, 1087, 1020, 1097, 1046, 1127, 1042, 1230, 1033)
# Chaque reprise part d'un vrai profil volatile accusé, interrompu avant
# les mesures. Un échange change uniquement la cible du lien série.
ECHANGES = {'echange-modele': ('f9p', 'x20p'), 'echange-serie': ('f9p', 'f9p'),
            'echange-x20p': ('x20p', 'x20p'),
            'echange-um': ('um980', 'um982'), 'echange-serie-um': ('um980', 'um980'),
            'echange-mosaic': ('mosaic', 'mosaic')}
# Port de la chaîne à 9600, récepteur à 115200 qui envoie déjà ses mesures.
VITESSES = {'vitesse-mosaic': 'mosaic', 'vitesse-f9p': 'f9p', 'vitesse-um980': 'um980'}
SANS_SERIE = {'sans-serie-ubx': 'f9p', 'sans-serie-um': 'um980', 'sans-serie-mosaic': 'mosaic'}
REPRISES = {**{k: v[0] for k, v in ECHANGES.items()}, 'arret': 'um980', 'arret-ubx': 'f9p',
            'arret-mosaic': 'mosaic', 'arret-x20p': 'x20p', 'arret-colle': 'um980',
            'cles-modifiees': 'f9p', 'cles-incompletes': 'f9p',
            'serie-absente': 'f9p', 'serie-tronquee': 'f9p', 'serie-absente-um': 'um980',
            'serie-absente-mosaic': 'mosaic',
            'entretien-ubx': 'f9p', 'entretien-um': 'um980', 'entretien-temporaire': 'um980', **SANS_SERIE}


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


def reponse_version(modele, numero, port):
    if modele in ('um980', 'um982'):
        # Le numéro d'appareil est le quatrième champ. Les deux appareils
        # gardent volontairement la même carte et la même version logicielle.
        serie = f'2310415000012-LR23A2{numero}' if numero else '-'
        return (f'#VERSIONA,{port},0,97.0,FINE,2290,375490,0,0,18,813;'
                f'"{modele.upper()}","R4.10Build15434","HRPT00-S10C-P","{serie}",'
                '"ff2740966a10124c","2024/08/08"*769fd54f\r\n').encode()
    if modele == 'mosaic':
        serie = f'Serial number: {numero}\r\n' if numero else ''
        return (f'$R: lif, Identification\r\nProduct: mosaic-X5\r\n{serie}'
                'Firmware version: 4.15.0\r\nUSB1>').encode()
    mod = {'f9p': 'ZED-F9P', 'x20p': 'ZED-X20P'}.get(modele, 'INCONNU')
    charge = b'EXT CORE 1.00'.ljust(30, b'\0') + b'00190000'.ljust(10, b'\0')
    return Banc.ubx(10, 4, charge + f'MOD={mod}'.encode().ljust(30, b'\0'))


class Recepteur(Banc.Faux):
    """Le banc existant traite les commandes. Ce côté du PTY enregistre leur ordre."""

    def __init__(self, modele, cas):
        self.modele, self.cas = modele, cas
        self.entretien = False
        # Un récepteur n'est lisible, et ne comprend, qu'à sa propre vitesse.
        # Ailleurs la ligne porte des octets sans suite, ou rien.
        self.vitesse = 115200 if cas.startswith('vitesse-') else None
        self.colle = Banc.rtcm(1005) if cas.startswith('colle') else b''
        self.cles_lues = set()
        self.numero = '' if cas in SANS_SERIE else '3081234'
        self.port = 'COM2' if modele == 'um982' else 'COM1'
        self.mode = {'fixe': 'BASE', 'mode-virgule': 'BASE TIME,300,2', 'mode-espace': 'BASE TIME 300 2',
                     'mode-inconnu': 'HEADING2 FIXLENGTH'}.get(cas, 'ROVER SURVEY')
        self.tronquer = False
        self.cles = CLES_UART1 if cas.startswith('uart') else CLES_USB
        self.trace, self.valeurs, self.erreur = [], {}, None
        self.premier_envoi = threading.Event()
        self.profil_termine = threading.Event()
        self.suspendre = threading.Event()
        self.derniere_ecriture = None
        self.debut = time.monotonic()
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

    def ligne(self):
        # TCGETS2 du pseudo-terminal, y compris les débits BOTHER du port CLI.
        etat = fcntl.ioctl(self.maitre, 0x802c542a, bytes(44))
        return int.from_bytes(etat[-4:], sys.byteorder)

    def ecrire(self, data):
        if self.vitesse and self.ligne() != self.vitesse:
            if self.cas == 'vitesse-f9p':
                return
            data = bytes(0x80 | octet for octet in data[::12])
        verifier(os.write(self.maitre, data) == len(data), 'réponse incomplète du simulateur')

    def ubx_reglage(self, trame):
        verifier(Banc.fletcher(trame[2:-2]) == trame[-2:], 'somme UBX')
        if trame[2:4] == b'\x06\x8b':
            charge = trame[6:-2]
            verifier(charge[:4] == bytes(4) and len(charge) > 4 and len(charge) % 4 == 0,
                     'lecture VALGET en RAM attendue')
            cles = [k for k, in struct.iter_unpack('<I', charge[4:])]
            verifier(len(set(cles)) == len(cles) and set(cles) <= self.cles, 'lecture UBX hors profil')
            self.cles_lues.update(cles)
            return 'lecture'
        verifier(trame[2:4] == b'\x06\x8a', 'commande UBX hors profil')
        charge = trame[6:-2]
        verifier(charge[1] in (1, 7), 'couches VALSET')
        ensemble = {}
        suite = charge[4:]
        while suite:
            cle = int.from_bytes(suite[:4], 'little')
            taille = Banc.ksize(cle)
            verifier(cle in self.cles and cle not in ensemble and len(suite) >= 4 + taille,
                     f'clé UBX hors profil ou répétée {cle:#x}')
            ensemble[cle] = int.from_bytes(suite[4:4 + taille], 'little')
            suite = suite[4 + taille:]
        if charge[1] == 1:
            verifier(not self.entretien, 'un seul VALSET persistant attendu en entretien')
            self.valeurs.update(ensemble)
            return 'réglage'
        if self.entretien:
            # Entretien demande un profil brut à 5 Hz. MON-RF reste émis toutes les 10 s.
            attendu = {**self.valeurs, CLE_PERIODE: 200, 0x2091035C: 50}
            verifier(ensemble == attendu and set(ensemble) == CLES_USB, 'profil à 5 Hz incorrect')
            return 'entretien'
        if self.cas == 'retour' and 'enregistrement' in self.trace:
            verifier(ensemble == {k: 250 if k == CLE_PERIODE else 0 for k in CLES_USB}, 'valeurs à restaurer')
            return 'restauration'
        verifier(ensemble == self.valeurs and set(ensemble) == self.cles, 'couches persistantes différentes du profil vérifié')
        return 'enregistrement'

    def texte_reglage(self, ligne):
        if self.modele.startswith('um'):
            port = self.port.encode()
            if ligne == b'SAVECONFIG':
                return 'entretien' if self.entretien else 'enregistrement'
            verifier(ligne == b'UNLOG ' + port or re.fullmatch(rb'MODE BASE TIME \d+ 2', ligne) or
                     re.fullmatch(rb'RTCM\d+ ' + port + rb' [0-9.]+', ligne), 'commande Unicore hors profil')
            if self.cas == 'mode-reessayer' and ligne.startswith(b'MODE '):
                self.mode = ligne[5:].decode('ascii')
        else:
            verifier(self.modele == 'mosaic', 'commande texte hors profil')
            if ligne == b'exeCopyConfigFile, Current, Boot':
                return 'enregistrement'
            if ligne.startswith((b'login,', b'lgi,')):
                verifier(self.cas in ('utilisateur', 'reprise-mosaic') and SECRET.encode() in ligne, 'identifiants non sollicités')
                return 'utilisateur'
            verifier(ligne == b'setPVTMode, Static, , auto' or ligne.startswith((
                b'setDataInOut, USB1, ', b'setRTCMv3Output, USB1, ', b'setRTCMv3Interval, ',
                b'setSBFOutput, Stream10, USB1, ')), 'commande mosaic hors profil')
        return 'réglage'

    def commande(self, data):
        if self.vitesse and self.ligne() != self.vitesse:
            return
        if data == UNIQID:
            verifier(self.ublox and self.trace[-1] in ('MON-VER', 'mesures'), 'identifiant demandé hors u-blox')
            self.trace.append('SEC-UNIQID')
            if self.numero:
                # Deux identifiants fictifs qui ne diffèrent que du dernier octet.
                x20 = self.modele == 'x20p'
                uid = bytes.fromhex('8123456789' if x20 else '81234567') + bytes([int(self.numero[-1])])
                charge = bytes([2 if x20 else 1, 0, 0, 0]) + uid
                self.ecrire(Banc.ubx(0x27, 0x03, charge[:-1] if self.tronquer else charge))
            return
        if data == b'MODE\r\n':
            verifier(self.modele.startswith('um'), 'mode demandé hors Unicore')
            self.trace.append('mode')
            self.ecrire(self.colle + f'#MODE,81,GPS,FINE,2230,547967000,0,0,18,518;MODE {self.mode},*1B\r\n'.encode())
            return
        if data == b'getPVTMode\r\n':
            self.trace.append('mode')
            mode = 'Static, , Cartesian1' if self.cas == 'fixe-mosaic' else 'Rover, StandAlone, auto'
            self.ecrire(f'$R: getPVTMode\r\n  PVTMode, {mode}\r\nUSB1>'.encode())
            return
        if data in (VERSION, LIF, IDENTITE):
            self.trace.append({VERSION: 'VERSIONA', LIF: 'lif', IDENTITE: 'MON-VER'}[data])
            if self.cas in ('debit', 'uart9', 'uart38', 'usb38'):
                if self.ligne() != (460800 if self.cas == 'debit' else debit(self.cas)):
                    return
            if data == self.identification and self.cas != 'muet':
                version = self.colle + reponse_version(self.modele, self.numero, self.port)
                if self.cas == 'tardif':
                    self.trace.append('mesures')
                    self.ecrire(Banc.msm7(int(time.time())) + version)
                else:
                    self.ecrire(version)
            return
        etape = self.ubx_reglage(data) if data.startswith(b'\xb5\x62') else self.texte_reglage(data[:-2])
        self.trace.append(etape)
        if etape == 'enregistrement' and self.cas == 'reprise-mosaic' and 'utilisateur' not in self.trace:
            self.trace[-1] = 'enregistrement refusé'
            self.ecrire(b'$R? exeCopyConfigFile: Not Authorized (login first)\r\n')
            return
        if etape == 'utilisateur' and self.refuser_login:
            self.ecrire(b'USB1> $R? login: Invalid user name or password\r\n')
            return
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
        if (data in (b'RTCM1033 COM1 10\r\n', b'setSBFOutput, Stream10, USB1, ReceiverStatus, sec10\r\n')
                or (self.ublox and etape == 'réglage')):
            self.profil_termine.set()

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
                if self.cas == 'double' and self.suspendre.is_set():
                    continue
                if instant < prochaine:
                    continue
                prochaine = instant + 0.2
                delai = 14 if self.cas == 'quatorze' else .35
                regle = self.derniere_ecriture is not None and instant - self.derniere_ecriture > delai
                if self.cas in ('dix', 'trente') and instant - self.debut >= (10 if self.cas == 'dix' else 30):
                    self.ecrire(Banc.msm7(int(time.time())))
                    if 'mesures' not in self.trace:
                        self.trace.append('mesures')
                    continue
                if self.cas in ('deja', 'sans-clic', *VITESSES) or (self.cas == 'lent' and not self.suspendre.is_set()) or (
                        regle and self.cas not in REPRISES and self.cas not in ('sans-mesures', 'mode-reessayer', 'refus')):
                    vide = self.cas == 'rawx-vide'
                    self.ecrire(mesures_brutes(vide) if self.ublox else Banc.msm7(int(time.time())) + self.autres)
                    marque = 'époque vide' if vide else 'mesures'
                    if marque not in self.trace:
                        self.trace.append(marque)
                elif self.cas in ('nmea', 'sans-mesures', 'dix', 'trente', 'uart9', 'uart38', 'usb38', 'vitesse-nmea'):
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

    def interrogations(self):
        if self.ublox:
            return ['VERSIONA', 'lif', 'MON-VER', 'SEC-UNIQID']
        return ['VERSIONA', 'lif'] if self.modele == 'mosaic' else ['VERSIONA']

    def succes(self, bilan, dossier):
        self.controler()
        verifier(bilan['completed'] is True and bilan['persist'] is True, 'réglage non enregistré')
        verifier(bilan['model'] == MODELES[self.modele], f"modèle {bilan.get('model')}")
        attendu = self.interrogations() * (3 if self.cas == 'reprise-mosaic' else 1)
        verifier([x for x in self.trace if x in ('VERSIONA', 'lif', 'MON-VER', 'SEC-UNIQID')] == attendu,
                 ('ordre des requêtes de modèle et de série', self.trace))
        verifier(self.trace.index('réglage') < self.trace.index('mesures') and self.trace.count('enregistrement') == 1,
                 'réglage, mesures puis un enregistrement attendus')
        if self.ublox:
            verifier(self.trace.index('lecture') < self.trace.index('réglage'), 'réglages antérieurs non lus')
            off = 0 if self.cas.startswith('uart') else 2
            verifier(self.valeurs[0x209102A5 + off] == self.valeurs[0x20910232 + off] == 1, 'RAWX et SFRBX attendus')
            nom = bilan['backup']
            verifier(nom and Path(nom).name == nom and nom.startswith('ubx-config-avant-'), 'copie u-blox absente')
            document = json.loads((dossier / nom).read_text(encoding='utf-8'))
            avant = {v['key']: v['value'] for v in document['values']}
            attendu = {k: 250 if k == CLE_PERIODE else 0 for k in self.cles}
            verifier(document['kind'] == 'ublox_config_backup' and avant == attendu,
                     'les valeurs initiales ne sont pas toutes conservées')
        else:
            verifier(bilan['backup'] is None, 'copie inexistante annoncée')
        v = bilan['verification']
        verifier(bilan['satellites'] == 1 and v['ok'] is True, 'une observation du GPS G05 attendue')
        verifier(v['ubx_rawx'] > 0 if self.ublox else v['types'].get('1077'), 'aucune observation vérifiée')


SESSIONS = {}  # port de la Station : cookie, une fois le mot de passe choisi


def requete(port, chemin, donnees=None, jeton=None, relais=False, texte_brut=False):
    """Comme la page : un geste protégé, refusé sans session, reprend après le choix du mot de passe."""
    st, rep = envoyer(port, chemin, donnees, jeton, relais, texte_brut)
    if st != 401 or relais or port in SESSIONS or rep.get('code') != 'session_required':
        return st, rep
    connexion = http.client.HTTPConnection('127.0.0.1', port, timeout=145)
    try:
        connexion.request('POST', '/api/login/setup', b'{"password":"motdepasse-du-banc"}', {'Content-Type': 'application/json'})
        r = connexion.getresponse()
        r.read()
        verifier(r.status == 200, 'mot de passe non choisi')
        SESSIONS[port] = r.getheader('Set-Cookie').split(';')[0]
    finally:
        connexion.close()
    return envoyer(port, chemin, donnees, jeton, relais, texte_brut)


def envoyer(port, chemin, donnees, jeton, relais, texte_brut):
    connexion = http.client.HTTPConnection('127.0.0.1', port, timeout=145)
    entetes = {'Origin': f'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}
    if jeton:
        entetes['X-Setup-Code'] = jeton
    if relais:
        entetes['Forwarded'] = 'for=127.0.0.1'
    elif port in SESSIONS:
        entetes['Cookie'] = SESSIONS[port]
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

    if rx.cas != 'double' and rx.cas not in REPRISES:
        return action()
    if rx.cas == 'double':
        # La vérification attend les mesures jusqu'au dernier contrôle.
        rx.suspendre.set()
    with concurrent.futures.ThreadPoolExecutor(max_workers=1) as groupe:
        clic = groupe.submit(action)
        verifier(rx.premier_envoi.wait(25), 'aucun réglage temporaire avant la deuxième action')
        if rx.cas == 'double':
            try:
                erreur(action(), 'busy', 409)
                change = {'op': 'station_name', 'name': 'Autre'}
                ecarts = []
                for route, champ in [('/api/settings/apply', {'change': change}),
                                      ('/api/vigie/settings/apply', {'changes': [change]}),
                                      ('/api/pairing/restart', {}),
                                      ('/api/vigie/restauration/appliquer', {}),
                                      ('/api/vigie/reset', {'confirm': True})]:
                    st, reponse = requete(port, route, champ)
                    if st != 409 or reponse.get('code') != 'maintenance_busy':
                        ecarts.append((route, st, reponse.get('code')))
                verifier(not ecarts, ('maintenance_busy attendu', ecarts))
            finally:
                rx.suspendre.clear()
            return clic.result()
        verifier(rx.profil_termine.wait(8), 'profil temporaire incomplet')
        arreter(proc)
        try:
            st, v = clic.result()
        except (ConnectionError, http.client.RemoteDisconnected):
            return None
        verifier(st != 200 or not v.get('completed'), 'succès après interruption')
        return None


def epreuve(proc, port, rx, autre, dossier):
    cas = rx.cas
    entree = {'kind': 'serial', 'device': rx.lien, 'baud': debit(cas)}
    demande = {'input': entree, 'confirm': True}
    if rx.ublox and cas != 'port':
        demande['port'] = 'uart1' if cas.startswith('uart') else 'usb'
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
        info, = requete(port, '/api/vigie')[1]['receiver_inputs']
        verifier(info['data'] and info['observations'], info)
        rx.suspendre.set()
        rx.silence()
    ouverture = {'pipeline': 'base', 'input': 0, 'quick': True}
    if cas == 'garde':
        erreur(requete(port, ROUTE, demande), 'maintenance_closed', 403)
        erreur(requete(port, '/api/maintenance/open', ouverture, relais=True), 'login_setup_required', 401)
    st, v = requete(port, '/api/maintenance/open', ouverture)
    verifier(st == 200 and v.get('token'), ('maintenance', st, v.get('code')))
    verifier(v['expires_in_s'] == 30, 'délai de maintenance rapide incorrect')
    token = v['token']
    time.sleep(0.25)
    rx.silence()
    if cas == 'garde':
        erreur(requete(port, ROUTE, demande), 'setup_code', 403)
        # Le mot de passe a été choisi à l'ouverture : la Station demande maintenant de se connecter.
        erreur(requete(port, ROUTE, demande, token, relais=True), 'login_required', 401)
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
    if cas == 'avant-envoi':
        fin = time.monotonic() + 38
        while requete(port, '/api/maintenance')[1]['open']:
            verifier(time.monotonic() < fin, 'maintenance laissée ouverte avant tout envoi')
            time.sleep(.5)
        rx.silence()
        return
    if cas == 'ferme':
        connexion = http.client.HTTPConnection('127.0.0.1', port, timeout=5)
        connexion.request('POST', ROUTE, json.dumps(demande), {
            'Origin': f'http://127.0.0.1:{port}', 'Content-Type': 'application/json', 'X-Setup-Code': token,
            'Cookie': SESSIONS[port]})
        time.sleep(1.5)
        connexion.close()
        fin = time.monotonic() + 22
        while requete(port, '/api/maintenance')[1]['open']:
            verifier(time.monotonic() < fin, 'maintenance non refermée par le service')
            time.sleep(.2)
        rx.controler()
        verifier(rx.trace.count('enregistrement') == 1, rx.trace)
        while '1077' not in requete(port, '/api/status')[1]['pipelines'][0].get('types', {}):
            verifier(time.monotonic() < fin, 'lecture non reprise à la fermeture de la page')
            time.sleep(.2)
        return
    rep = interroger(proc, port, rx, demande, token)
    rx.controler()
    if cas in REPRISES:
        verifier('réglage' in rx.trace and 'mesures' not in rx.trace and 'enregistrement' not in rx.trace,
                 'arrêt sans mesure')
        return
    st, v = rep
    verifier(requete(port, '/api/maintenance')[1]['open'] is False, 'maintenance laissée ouverte')
    if cas == 'mode-reessayer':
        erreur(rep, 'no_measurements', 422)
        verifier(rx.mode == 'BASE TIME 300 2' and 'réglage' in rx.trace and 'enregistrement' not in rx.trace,
                 ('mode temporaire attendu', rx.trace))
        # Le simulateur répond au deuxième MODE avec la commande exacte
        # qu'il a reçue au premier essai. Les mesures reviennent après envoi.
        rx.derniere_ecriture = None
        rx.trace.clear()
        rx.cas = 'mode-espace'
        token = requete(port, '/api/maintenance/open', ouverture)[1]['token']
        st, v = requete(port, ROUTE, demande, token)
        verifier(not requete(port, '/api/maintenance')[1]['open'], 'maintenance ouverte après nouvel essai')
        verifier(not requete(port, '/api/vigie')[1]['receiver_pending'], 'premier essai toujours à enregistrer')
    if cas in ('deja', 'lent', 'dix', 'trente'):
        verifier(st == 200 and v.get('already') is True and not v.get('persist'), (st, v.get('code')))
        verifier('mesures' in rx.trace, 'mesures non émises')
        rx.silence()
    elif cas in ('fixe', 'fixe-mosaic'):
        erreur(rep, 'fixed_position', 422)
        verifier('mode' in rx.trace and 'réglage' not in rx.trace, rx.trace)
    elif cas == 'mode-inconnu':
        erreur(rep, 'unknown_mode', 422)
        verifier(rx.trace == ['VERSIONA', 'mode'] and not v.get('completed') and not v.get('persist'), rx.trace)
        verifier(not requete(port, '/api/vigie')[1]['receiver_pending'], 'aucune marque pour un mode inconnu')
    elif cas.startswith('uart') and debit(cas) < 115200:
        erreur(rep, 'slow_link', 422)
        verifier('réglage' not in rx.trace, rx.trace)
    elif cas == 'debit':
        erreur(rep, 'baud_found', 409)
        verifier(v['baud'] == 460800 and 'réglage' not in rx.trace and rx.trace[0] == 'VERSIONA', rx.trace)
    elif cas in VITESSES:
        erreur(rep, 'baud_found', 409)
        verifier(v['baud'] == 115200 and v['model'] is None and not v['completed'] and not v['persist'], v)
        rx.silence()
    elif cas == 'vitesse-nmea':
        erreur(rep, 'baud_found', 409)
        verifier(v['baud'] == 115200 and v['model'] == MODELES['um980'] and rx.trace == ['VERSIONA'], (v, rx.trace))
        verifier(b''.join(rx.recu) == VERSION, 'commande envoyée à une autre vitesse')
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
        erreur(rep, {'port': 'port_required', 'inconnu': 'unknown_model', 'muet': 'no_response'}[cas], 422)
        verifier(rx.trace == ['VERSIONA', 'lif', 'MON-VER'] * (8 if cas == 'muet' else 1), rx.trace)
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
        if cas in ('mode-espace', 'mode-virgule', 'mode-reessayer'):
            verifier(rx.trace[:3] == ['VERSIONA', 'mode', 'réglage'], rx.trace)
        if cas == 'reprise-mosaic':
            erreur(rep, 'login_required_mosaic', 403)
            verifier(v.get('save_only') is True and rx.trace[-2:] == ['mesures', 'enregistrement refusé'], rx.trace)
            verifier(len(requete(port, '/api/vigie')[1]['receiver_pending']) == 1, 'marque absente')
            reprise = dict(demande, save_only=True)
            debut = len(rx.trace)
            token = requete(port, '/api/maintenance/open', ouverture)[1]['token']
            erreur(requete(port, ROUTE, reprise, token), 'login_required_mosaic', 403)
            verifier(rx.trace[debut:] == rx.interrogations() + ['enregistrement refusé'], rx.trace)
            debut = len(rx.trace)
            rx.refuser_login = False
            reprise['login'] = {'user': 'base', 'password': SECRET}
            token = requete(port, '/api/maintenance/open', ouverture)[1]['token']
            st, v = requete(port, ROUTE, reprise, token)
            verifier(rx.trace[debut:] == rx.interrogations() + ['utilisateur', 'enregistrement'], rx.trace)
            verifier(not requete(port, '/api/vigie')[1]['receiver_pending'], 'marque conservée')
        if cas == 'utilisateur':
            erreur(rep, 'login_required_mosaic', 403)
            verifier(v['unauthorized'] is True and v['persist'] is False, 'identifiants demandés après un refus')
            verifier('utilisateur' not in rx.trace and 'enregistrement' not in rx.trace, 'connexion spontanée')
            rx.trace.clear()
            demande['login'] = {'user': 'base', 'password': SECRET}
            rx.refuser_login = True
            token = requete(port, '/api/maintenance/open', ouverture)[1]['token']
            erreur(requete(port, ROUTE, demande, token), 'login_refused_mosaic', 403)
            verifier(rx.trace[-1] == 'utilisateur' and 'réglage' not in rx.trace, rx.trace)
            rx.trace.clear()
            rx.refuser_login = False
            token = requete(port, '/api/maintenance/open', ouverture)[1]['token']
            st, v = requete(port, ROUTE, demande, token)
            verifier('utilisateur' in rx.trace, 'identifiants non employés')
        verifier(st == 200, (st, v.get('code'), v.get('error')))
        rx.succes(v, dossier)
        if cas == 'retour':
            retour = {'input': entree, 'backup': v['backup'], 'confirm': True, 'persist': True}
            token = requete(port, '/api/maintenance/open', ouverture)[1]['token']
            code, verif = requete(port, '/api/setup/receiver/restore', retour, token)
            verifier(code == 200 and verif['completed'] and verif['conform'], 'retour non confirmé')
            verifier(rx.trace[-3:] == ['lecture', 'restauration', 'lecture'], rx.trace)
            verifier(rx.values[CLE_PERIODE] == 250, 'période initiale non retrouvée')
    print(f'  HTTP {st} {v.get("code") or v.get("model") or ""}', flush=True)


def debit(cas):
    if cas.startswith('vitesse-'):
        return 9600
    return {'uart9': 9600, 'uart38': 38400, 'usb38': 38400}.get(cas, 115200)


def remplacer(ressources, ancien, cas):
    # Deux maîtres PTY distincts. Ni le chemin enregistré, ni le débit, ni
    # les clés en RAM ne permettent de distinguer les deux récepteurs.
    nouveau = Recepteur(ECHANGES[cas][1], cas)
    ressources.callback(nouveau.fin)
    verifier(nouveau.chemin != ancien.chemin, 'un second pseudo-terminal est requis')
    if nouveau.modele == ancien.modele:
        nouveau.numero = '3081235'
    nouveau.port = ancien.port
    nouveau.values = ancien.values.copy()
    nouveau.valeurs = ancien.valeurs.copy()
    nouveau.lien = ancien.lien
    lien = Path(ancien.lien)
    verifier(lien.readlink() == Path(ancien.chemin), 'cible initiale inattendue')
    lien.unlink()
    lien.symlink_to(nouveau.chemin)
    return nouveau


def apres_relance(port, rx, cas):
    ouverture = {'pipeline': 'base', 'input': 0, 'quick': True}
    entree = {'kind': 'serial', 'device': rx.lien, 'baud': 115200}
    demande = {'input': entree, 'confirm': True, 'save_only': True}
    attentes = requete(port, '/api/vigie')[1]['receiver_pending']
    if cas in SANS_SERIE:
        verifier(not attentes, 'reprise proposée sans identité initiale')
        # L'identité redevient lisible à la relance. Elle ne prouve rien
        # sur le récepteur qui avait reçu le réglage temporaire.
        rx.numero = '3081234'
        rx.cas = 'deja'
        taille = len(rx.recu)
        token = requete(port, '/api/maintenance/open', ouverture)[1]['token']
        erreur(requete(port, ROUTE, demande, token), 'no_pending', 409)
        verifier(len(rx.recu) == taille, 'commande reçue sans identité initiale')
        rx.controler()
        return
    attente, = attentes
    verifier(attente == {'pipeline': 'base', 'index': 0, 'model': MODELES[REPRISES[cas]], 'baud': 115200}, attente)
    debut = len(rx.trace)
    rx.cles_lues.clear()
    if cas == 'cles-modifiees':
        rx.values[CLE_PERIODE] = 200
    if cas == 'cles-incompletes':
        rx.unknown.add(0x2091035C)
    if cas.startswith('serie-absente'):
        rx.numero = ''
    if cas == 'serie-tronquee':
        rx.tronquer = True
    avant = rx.values.copy()
    if cas == 'arret-colle':
        rx.colle = Banc.msm7(int(time.time()))
    rx.cas = 'deja'
    if cas.startswith('entretien-'):
        rx.entretien = True
        token = requete(port, '/api/maintenance/open', {'pipeline': 'base', 'input': 0})[1]['token']
        permanent = cas != 'entretien-temporaire'
        choix = {'input': entree, 'confirm': True, 'persist': permanent, 'rate_hz': 5 if rx.ublox else 1,
                 'model': 'ublox_brut' if rx.ublox else 'unicore_um980', 'port': 'usb' if rx.ublox else 'uart1'}
        st, bilan = requete(port, '/api/setup/receiver/apply', choix, token)
        rx.controler()
        verifier(st == 200 and bilan.get('completed') and bilan.get('persist') is permanent and bilan['not_sent'] == 0,
                 ('Entretien non confirmé', st, bilan.get('code')))
        verifier(rx.trace[debut:].count('entretien') == int(permanent), rx.trace)
        if not permanent:
            verifier('réglage' in rx.trace[debut:] and 'enregistrement' not in rx.trace[debut:], rx.trace)
        if rx.ublox:
            verifier(rx.values[CLE_PERIODE] == 200 and rx.cles_lues == CLES_USB, 'profil à 5 Hz absent')
        verifier(requete(port, '/api/maintenance/close', {'token': token})[0] == 200, 'fermeture Entretien')
    else:
        token = requete(port, '/api/maintenance/open', ouverture)[1]['token']
        st, bilan = requete(port, ROUTE, demande, token)
        rx.controler()
        trace = rx.trace[debut:]
        commandes = [x for x in trace if x != 'mesures']
        verifier(not requete(port, '/api/maintenance')[1]['open'], 'maintenance laissée ouverte à la reprise')
        if cas.startswith('arret'):
            verifier(st == 200 and bilan.get('persist') and bilan.get('completed'), (st, bilan.get('code')))
            verifier(bilan['model'] == MODELES[rx.modele] and bilan['verification']['ok'] and bilan['satellites'] == 1,
                     'identité ou vérification des mesures absente à la reprise')
            attendu = rx.interrogations() + (['lecture'] if rx.ublox else []) + ['enregistrement']
            verifier('mesures' in trace and commandes == attendu and trace[-1] == 'enregistrement', trace)
        else:
            verifier('enregistrement' not in trace and not bilan.get('persist') and not bilan.get('completed'),
                     ('enregistrement indu', st, trace))
            erreur((st, bilan), 'receiver_changed', 409)
            verifier(not bilan.get('backup'), 'la copie du premier récepteur ne doit pas être proposée au second')
            if cas.startswith('cles-'):
                verifier(commandes[:4] == rx.interrogations() and commandes[4:] and set(commandes[4:]) == {'lecture'},
                         ('relecture des clés après identification seule', trace))
            else:
                # Un autre modèle u-blox est déjà exclu par MON-VER.
                ident = rx.interrogations()[:-1] if cas == 'echange-modele' else rx.interrogations()
                verifier(commandes == ident, ('seule l’identification est autorisée', trace))
        verifier('réglage' not in trace and rx.values == avant, ('profil écrasé', trace))
        if rx.ublox and cas.startswith(('arret', 'cles-')):
            verifier(rx.cles_lues == CLES_USB, 'toutes les clés UBX doivent être relues')
    verifier(not requete(port, '/api/vigie')[1]['receiver_pending'], ('marque conservée', cas))
    taille = len(rx.recu)
    token = requete(port, '/api/maintenance/open', ouverture)[1]['token']
    erreur(requete(port, ROUTE, demande, token), 'no_pending', 409)
    verifier(len(rx.recu) == taille, 'commande reçue sans marque')
    rx.controler()


def scenario(programme, cas, modele):
    with contextlib.ExitStack() as ressources:
        tmp = ressources.enter_context(tempfile.TemporaryDirectory(prefix='station-reglage-'))
        dossier = Path(tmp) / 'station'
        dossier.mkdir()
        rx = Recepteur(modele, cas)
        ressources.callback(rx.fin)
        rx.lien = rx.chemin
        if cas in ECHANGES:
            lien = dossier / 'port-simule'
            lien.symlink_to(rx.chemin)
            rx.lien = str(lien)
        autre = None
        if cas == 'garde':
            autre = Recepteur('um980', 'garde')
            ressources.callback(autre.fin)
        port = port_libre()
        SESSIONS.pop(port, None)  # port déjà pris par un cas précédent : autre Station, autre session
        cfg = dossier / 'station.toml'
        with cfg.open('x', encoding='utf-8') as f:
            actif = 'true' if cas in ('sans-clic', 'lent', 'ferme') else 'false'
            f.write(f'version = 1\n[station]\nname = "Banc"\n[api]\nlisten = "127.0.0.1:{port}"\n'
                    f'[[pipeline]]\nid = "base"\nenabled = {actif}\n')
            for cible in ([rx, autre] if autre else [rx]):
                chemin = rx.lien if cible is rx else cible.chemin
                f.write(f'[[pipeline.input]]\nkind = "serial"\ndevice = "{chemin}"\nbaud = {debit(cas)}\n')
        cfg.chmod(0o600)
        try:
            with station(programme, dossier, port) as proc:
                epreuve(proc, port, rx, autre, dossier)
            rx.controler()
            if cas in REPRISES:
                premier = rx
                if cas in ECHANGES:
                    rx = remplacer(ressources, rx, cas)
                taille = len(rx.recu)
                with station(programme, dossier, port):
                    time.sleep(2 if cas == 'arret' else .2)
                    verifier(len(rx.recu) == taille and 'enregistrement' not in rx.trace, 'réglage rejoué après relance')
                    rx.controler()
                    apres_relance(port, rx, cas)
                    ident = premier.interrogations()
                    verifier(premier.trace[:len(ident)] == ident, ('identification initiale', premier.trace))
        finally:
            print(f'  {sum(map(len, rx.recu))} octets reçus, événements {rx.trace}', flush=True)


CAS = {**{k: k for k in MODELES}, 'garde': 'um980', 'sans-clic': 'um980', 'deja': 'x20p', 'nmea': 'um980',
       'muet': 'muet', 'inconnu': 'inconnu', 'port': 'x20p', 'refus': 'f9p', 'debranche': 'um980',
       **REPRISES, 'double': 'um982', 'sans-mesures': 'um980', 'rawx-vide': 'f9p', 'utilisateur': 'mosaic', 'reprise-mosaic': 'mosaic',
       'mode-inconnu': 'um982', 'mode-espace': 'um980', 'mode-virgule': 'um980', 'mode-reessayer': 'um980',
       **VITESSES, 'vitesse-nmea': 'um980', 'colle': 'um980', 'colle-mosaic': 'mosaic',
       'debit': 'um980', 'dix': 'um980', 'trente': 'um980', 'quatorze': 'um980',
       'uart115': 'f9p', 'ferme': 'um980', 'avant-envoi': 'um980', 'uart9': 'f9p', 'uart38': 'x20p', 'usb38': 'f9p', 'fixe': 'um980', 'fixe-mosaic': 'mosaic', 'retour': 'x20p', 'tardif': 'um980', 'lent': 'um980', 'lecture-partielle': 'f9p', 'sauvegarde-refusee': 'x20p'}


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
